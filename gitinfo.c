/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "gitinfo.h"
#include <gio/gio.h>
#include <string.h>

/* Run `git -C cwd <args...>` and return its output (one name per line), or NULL on failure */
static char *
run_git(const char *cwd, gsize *len, const char *const *args)
{
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, (gpointer)"git");
	g_ptr_array_add(argv, (gpointer)"--no-optional-locks");   /* do not disturb a running git */
	g_ptr_array_add(argv, (gpointer)"-C");
	g_ptr_array_add(argv, (gpointer)cwd);
	g_ptr_array_add(argv, (gpointer)"-c");
	g_ptr_array_add(argv, (gpointer)"core.quotepath=off");
	for (; *args; args++) g_ptr_array_add(argv, (gpointer)*args);
	g_ptr_array_add(argv, NULL);

	char *out = NULL;
	int status = 0;
	gboolean ok = g_spawn_sync(NULL, (char **)argv->pdata, NULL,
	                           G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL | G_SPAWN_STDIN_FROM_DEV_NULL,
	                           NULL, NULL, &out, NULL, &status, NULL);
	g_ptr_array_unref(argv);
	if (ok && g_spawn_check_wait_status(status, NULL)) {
		*len = out ? strlen(out) : 0;
		return out;
	}
	g_free(out);
	return NULL;
}

/* Cut `text` into lines and keep the first path component of each (one entry per name) */
static void
add_names(GHashTable *set, GPtrArray *out, const char *text, const char *cwd)
{
	char **lines = g_strsplit(text, "\n", -1);
	for (char **l = lines; *l; l++) {
		if (**l == '\0') continue;
		char *first = g_strdup(*l);
		char *slash = strchr(first, '/');
		if (slash) *slash = '\0';
		char *full = g_build_filename(cwd, first, NULL);
		/* only things that still exist: a deleted file has no row to light up */
		if (!g_hash_table_contains(set, first) && g_file_test(full, G_FILE_TEST_EXISTS)) {
			g_hash_table_add(set, first);
			g_ptr_array_add(out, g_strdup(first));
		} else {
			g_free(first);
		}
		g_free(full);
	}
	g_strfreev(lines);
}

static GPtrArray *
query(const char *cwd, FhiGitKind kind)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	GHashTable *set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	gsize len;
	char *text = NULL;

	switch (kind) {
	case FHI_GIT_STAGED: {
		const char *const a[] = { "diff", "--cached", "--name-only", "--relative", NULL };
		text = run_git(cwd, &len, a);
		break;
	}
	case FHI_GIT_TRACKED: {
		/* staged + unstaged changes of tracked files (before the first commit there is no HEAD) */
		const char *const a[] = { "diff", "HEAD", "--name-only", "--relative", NULL };
		text = run_git(cwd, &len, a);
		if (!text) {
			const char *const b[] = { "diff", "--cached", "--name-only", "--relative", NULL };
			text = run_git(cwd, &len, b);
		}
		break;
	}
	case FHI_GIT_UNPUSHED: {
		const char *const a[] = { "diff", "@{upstream}..HEAD", "--name-only", "--relative", NULL };
		text = run_git(cwd, &len, a);
		if (!text) {   /* no upstream yet: everything no remote branch has */
			const char *const b[] = { "log", "HEAD", "--not", "--remotes", "--name-only",
			                          "--pretty=format:", "--relative", NULL };
			text = run_git(cwd, &len, b);
		}
		break;
	}
	}
	if (text) add_names(set, out, text, cwd);
	g_free(text);
	g_hash_table_unref(set);
	return out;
}

/* ---- the cache and the worker threads -------------------------------------- */

/*
 * git can take seconds in a big repository, so it never runs on the main loop. One cache
 * slot per kind (`git commit && git push` asks for two kinds at once and they must not
 * evict each other). Only the main thread touches the slots; a worker just gets its
 * arguments and hands the finished list back through its GTask.
 *
 *   - fresh entry               -> returned at once
 *   - older than the lifetime   -> returned at once (the highlights stay) AND refreshed
 *   - missing                   -> NULL now, `ready` is called when the answer is in
 */
#define LIFETIME (5 * G_USEC_PER_SEC)
#define KINDS 3

typedef struct {
	char *cwd;            /* folder the files belong to */
	gint64 when;
	GPtrArray *files;
	char *pending_cwd;    /* folder of the query that is running, NULL if none */
} Slot;

static Slot slots[KINDS];
static guint generation;   /* bumped by fhi_git_invalidate(): answers of older queries are dropped */

typedef struct {
	char *cwd;
	FhiGitKind kind;
	guint generation;
	FhiGitReadyFunc ready;
	gpointer user_data;
} Job;

static void
job_free(gpointer data)
{
	Job *job = data;
	g_free(job->cwd);
	g_free(job);
}

static void
job_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	Job *job = data;
	g_task_return_pointer(task, query(job->cwd, job->kind), (GDestroyNotify)g_ptr_array_unref);
}

static void
job_done(GObject *source, GAsyncResult *res, gpointer unused)
{
	Job *job = g_task_get_task_data(G_TASK(res));
	GPtrArray *files = g_task_propagate_pointer(G_TASK(res), NULL);
	Slot *slot = &slots[job->kind];

	/* still the query this slot waits for? (not invalidated, not replaced by another folder) */
	if (files && job->generation == generation && g_strcmp0(slot->pending_cwd, job->cwd) == 0) {
		g_clear_pointer(&slot->files, g_ptr_array_unref);
		g_free(slot->cwd);
		g_clear_pointer(&slot->pending_cwd, g_free);
		slot->cwd = g_strdup(job->cwd);
		slot->files = g_steal_pointer(&files);
		slot->when = g_get_monotonic_time();   /* after the query: it may have been slow */
	}
	if (files) g_ptr_array_unref(files);
	if (job->ready) job->ready(job->user_data);   /* the caller asks again and gets the cache (or a newer query) */
}

static void
start_job(const char *cwd, FhiGitKind kind, FhiGitReadyFunc ready, gpointer user_data)
{
	Slot *slot = &slots[kind];
	g_free(slot->pending_cwd);
	slot->pending_cwd = g_strdup(cwd);

	Job *job = g_new0(Job, 1);
	job->cwd = g_strdup(cwd);
	job->kind = kind;
	job->generation = generation;
	job->ready = ready;
	job->user_data = user_data;
	GTask *task = g_task_new(NULL, NULL, job_done, NULL);
	g_task_set_task_data(task, job, job_free);
	g_task_run_in_thread(task, job_thread);
	g_object_unref(task);
}

void
fhi_git_invalidate(void)
{
	generation++;
	for (int k = 0; k < KINDS; k++) {
		g_clear_pointer(&slots[k].files, g_ptr_array_unref);
		g_clear_pointer(&slots[k].cwd, g_free);
		g_clear_pointer(&slots[k].pending_cwd, g_free);   /* its answer will be dropped */
	}
}

GPtrArray *
fhi_git_files(const char *cwd, FhiGitKind kind, FhiGitReadyFunc ready, gpointer user_data)
{
	Slot *slot = &slots[kind];
	gboolean pending_here = g_strcmp0(slot->pending_cwd, cwd) == 0;

	if (slot->files && g_strcmp0(slot->cwd, cwd) == 0) {
		if (g_get_monotonic_time() - slot->when > LIFETIME && !pending_here)
			start_job(cwd, kind, ready, user_data);   /* refresh quietly, keep showing the old list */
		return g_ptr_array_ref(slot->files);
	}

	/* nothing usable (first use, or another folder) */
	g_clear_pointer(&slot->files, g_ptr_array_unref);
	g_clear_pointer(&slot->cwd, g_free);
	if (!pending_here) start_job(cwd, kind, ready, user_data);
	return NULL;
}
