/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "sedinfo.h"

#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_FILES 50
#define MAX_SIZE  (1024 * 1024)
#define MAX_MS    1500      /* for all files: a sed script can loop forever */
#define MAX_CELLS 1000000   /* size of the comparison table */

typedef struct {
	FhiSedJob *job;
	FhiSedFunc func;
	gpointer user_data;
} Run;

static void
run_free(gpointer p)
{
	Run *r = p;
	fhi_sed_job_free(r->job);
	g_free(r);
}

static void
file_free(gpointer p)
{
	FhiSedFile *f = p;
	g_free(f->path);
	g_free(f->before);
	g_free(f->after);
	g_free(f);
}

/* What sed prints for `path`. NULL: it failed, took too long or printed too much. */
static char *
sed_output(const FhiSedJob *job, const char *path, gint64 deadline, GCancellable *cancel)
{
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, "sed");
	g_ptr_array_add(argv, "--sandbox");
	for (char **a = job->args; *a; a++) g_ptr_array_add(argv, *a);
	g_ptr_array_add(argv, "--");
	g_ptr_array_add(argv, (char *)path);
	g_ptr_array_add(argv, NULL);

	GPid pid;
	int fd;
	gboolean ok = g_spawn_async_with_pipes(job->cwd, (char **)argv->pdata, NULL,
	    G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &pid, NULL, &fd, NULL, NULL);
	g_ptr_array_unref(argv);
	if (!ok) return NULL;

	GString *out = g_string_new(NULL);
	gboolean ended = FALSE;
	while (!ended) {
		gint64 left = deadline - g_get_monotonic_time() / 1000;
		if (left <= 0 || out->len > 4 * MAX_SIZE || g_cancellable_is_cancelled(cancel)) break;
		struct pollfd p = { fd, POLLIN, 0 };
		if (poll(&p, 1, (int)MIN(left, 50)) <= 0) continue;
		char buf[16384];
		ssize_t n = read(fd, buf, sizeof buf);
		if (n > 0) g_string_append_len(out, buf, n);
		else ended = TRUE;
	}
	close(fd);
	if (!ended) kill(pid, SIGKILL);
	int status = -1;
	waitpid(pid, &status, 0);
	g_spawn_close_pid(pid);
	if (!ended || !WIFEXITED(status) || WEXITSTATUS(status) != 0 || memchr(out->str, '\0', out->len)) {
		g_string_free(out, TRUE);
		return NULL;
	}
	return g_string_free(out, FALSE);
}

static char *
show_line(const char *line)
{
	char *cut = g_strndup(line, 300);
	char *valid = g_utf8_make_valid(cut, -1);
	g_free(cut);
	return g_strchug(valid);
}

static void
compare(FhiSedFile *f, const char *before, const char *after)
{
	if (strcmp(before, after) == 0) return;
	char **a = g_strsplit(before, "\n", -1), **b = g_strsplit(after, "\n", -1);
	guint na = g_strv_length(a), nb = g_strv_length(b), start = 0;
	/* the same lines at the start and the end */
	while (start < na && start < nb && strcmp(a[start], b[start]) == 0) start++;
	while (na > start && nb > start && strcmp(a[na - 1], b[nb - 1]) == 0) na--, nb--;
	guint ra = na - start, rb = nb - start;
	guint same = 0;   /* lines in between that stay */
	if (ra == rb) {
		for (guint i = start; i < na; i++) same += strcmp(a[i], b[i]) == 0;
	} else if (ra > 0 && rb > 0 && (guint64)ra * rb <= MAX_CELLS) {   /* longest common subsequence */
		guint *row = g_new0(guint, rb + 1);
		for (guint i = 0; i < ra; i++) {
			guint diag = 0;
			for (guint k = 1; k <= rb; k++) {
				guint old = row[k];
				row[k] = strcmp(a[start + i], b[start + k - 1]) == 0 ? diag + 1 : MAX(row[k], row[k - 1]);
				diag = old;
			}
		}
		same = row[rb];
		g_free(row);
	}
	f->removed = (int)(ra - same);
	f->added = (int)(rb - same);
	f->line = (int)start + 1;
	if (ra > 0) f->before = show_line(a[start]);
	if (rb > 0) f->after = show_line(b[start]);
	g_strfreev(a);
	g_strfreev(b);
}

static void
run_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	Run *r = data;
	GPtrArray *files = g_ptr_array_new_with_free_func(file_free);
	gint64 deadline = g_get_monotonic_time() / 1000 + MAX_MS;
	for (guint i = 0; r->job->files[i] && i < MAX_FILES; i++) {
		const char *path = r->job->files[i];
		struct stat sb;
		char *before = NULL, *after = NULL;
		gsize len = 0;
		if (g_cancellable_is_cancelled(cancel)) break;
		if (stat(path, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_size <= MAX_SIZE &&
		    g_file_get_contents(path, &before, &len, NULL) && memchr(before, '\0', len) == NULL)
			after = sed_output(r->job, path, deadline, cancel);
		if (after) {
			FhiSedFile *f = g_new0(FhiSedFile, 1);
			f->path = g_strdup(path);
			compare(f, before, after);
			g_ptr_array_add(files, f);
		}
		g_free(before);
		g_free(after);
	}
	g_task_return_pointer(task, files, (GDestroyNotify)g_ptr_array_unref);
}

static void
run_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
	Run *r = g_task_get_task_data(G_TASK(res));
	GPtrArray *files = g_task_propagate_pointer(G_TASK(res), NULL);   /* NULL if it was cancelled */
	if (files == NULL) return;
	r->func(files, r->user_data);
	g_ptr_array_unref(files);
}

void
fhi_sed_run(FhiSedJob *job, GCancellable *cancel, FhiSedFunc func, gpointer user_data)
{
	Run *r = g_new0(Run, 1);
	r->job = job;
	r->func = func;
	r->user_data = user_data;
	GTask *task = g_task_new(NULL, cancel, run_done, NULL);
	g_task_set_task_data(task, r, run_free);
	g_task_run_in_thread(task, run_thread);
	g_object_unref(task);
}
