/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "llmcli.h"

#include <gio/gio.h>
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

/* ======================================================================== */
/* Recognising the tools                                                      */
/* ======================================================================== */

/*
 * `names`: the file name the program is started as (`claude`), plus the names of its
 * npm / pip package when it is started through node or python (`claude-code`).
 * `mention`: the tool has @file mentions. Tools not marked get the plain path.
 */
static const FhiLlmTool tools[] = {
	/* the well known ones */
	{ "Claude Code",    "claude,claude-code",        TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Codex",          "codex,codex-cli",           TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Gemini CLI",     "gemini,gemini-cli",         TRUE,  FHI_LLM_SPACES_BACKSLASH },
	{ "GitHub Copilot", "copilot,copilot-cli",       TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Cursor Agent",   "cursor-agent",              TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Amp",            "amp",                       TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Droid",          "droid",                     TRUE,  FHI_LLM_SPACES_QUOTE     },
	/* open source */
	{ "Qwen Code",      "qwen,qwen-code",            TRUE,  FHI_LLM_SPACES_BACKSLASH },
	{ "opencode",       "opencode,opencode-ai",      TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Kimi CLI",       "kimi,kimi-cli",             TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Kilo Code",      "kilo,kilocode",             TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Mistral Vibe",   "vibe",                      TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Continue",       "cn",                        TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Auggie",         "auggie",                    TRUE,  FHI_LLM_SPACES_QUOTE     },
	{ "Crush",          "crush",                     FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "aider",          "aider,aider-chat",          FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "goose",          "goose",                     FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "Cline",          "cline",                     FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "OpenHands",      "openhands",                 FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "Plandex",        "plandex,pdx",               FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "Open Interpreter", "interpreter",             FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "gptme",          "gptme",                     FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "RA.Aid",         "ra-aid",                    FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "Forge",          "forge",                     FALSE, FHI_LLM_SPACES_QUOTE     },
	/* plain chat clients: no file access, but pasting a path is still handy */
	{ "Ollama",         "ollama",                    FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "llm",            "llm",                       FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "aichat",         "aichat",                    FALSE, FHI_LLM_SPACES_QUOTE     },
	{ "ShellGPT",       "sgpt",                      FALSE, FHI_LLM_SPACES_QUOTE     },
};

static gboolean
name_in_list(const char *list, const char *name)
{
	gsize len = strlen(name);
	if (len == 0) return FALSE;
	for (const char *p = list; p && *p; ) {
		const char *end = strchr(p, ',');
		gsize n = end ? (gsize)(end - p) : strlen(p);
		if (n == len && strncmp(p, name, n) == 0) return TRUE;
		p = end ? end + 1 : NULL;
	}
	return FALSE;
}

static const FhiLlmTool *
tool_by_name(const char *name)
{
	for (guint i = 0; i < G_N_ELEMENTS(tools); i++)
		if (name_in_list(tools[i].names, name)) return &tools[i];
	return NULL;
}

/* "cli.js" -> "cli", "/a/b/aider" -> "aider" (new string) */
static char *
base_name(const char *path)
{
	char *base = g_path_get_basename(path);
	char *dot = strrchr(base, '.');
	if (dot && dot != base && (strcmp(dot, ".js") == 0 || strcmp(dot, ".mjs") == 0 ||
	                           strcmp(dot, ".cjs") == 0 || strcmp(dot, ".py") == 0))
		*dot = '\0';
	return base;
}

static gboolean
is_interpreter(const char *base)
{
	return strcmp(base, "node") == 0 || strcmp(base, "nodejs") == 0 || strcmp(base, "bun") == 0 ||
	       strcmp(base, "deno") == 0 || strcmp(base, "uv") == 0 || g_str_has_prefix(base, "python");
}

const FhiLlmTool *
fhi_llm_detect(pid_t pid)
{
	if (pid <= 0) return NULL;

	char *file = g_strdup_printf("/proc/%d/cmdline", (int)pid);
	char *raw = NULL;
	gsize len = 0;
	gboolean ok = g_file_get_contents(file, &raw, &len, NULL);
	g_free(file);
	if (!ok || len == 0) {
		g_free(raw);
		return NULL;
	}

	/* the arguments are separated by NUL bytes: look at the first few */
	const char *args[6] = { 0 };
	int n = 0;
	for (gsize off = 0; off < len && n < 6; ) {
		args[n++] = raw + off;
		off += strlen(raw + off) + 1;
	}

	const FhiLlmTool *found = NULL;
	char *prog = base_name(args[0][0] == '-' ? args[0] + 1 : args[0]);   /* login shells start with - */
	found = tool_by_name(prog);

	/* started under another name (a symlink, a renamed binary): ask the executable itself */
	if (!found) {
		char *link = g_strdup_printf("/proc/%d/exe", (int)pid);
		char *exe = g_file_read_link(link, NULL);
		g_free(link);
		if (exe) {
			char *eb = base_name(exe);
			found = tool_by_name(eb);
			g_free(eb);
			g_free(exe);
		}
	}

	/* `node …/@anthropic-ai/claude-code/cli.js`, `python …/bin/aider` */
	if (!found && is_interpreter(prog)) {
		for (int i = 1; i < n && !found; i++) {
			if (args[i][0] == '-') continue;          /* an option of the interpreter */
			char *script = base_name(args[i]);
			found = tool_by_name(script);
			g_free(script);
			if (!found && strstr(args[i], "/node_modules/")) {
				char **parts = g_strsplit(args[i], "/", -1);
				for (int k = 0; parts[k] && !found; k++)
					if (parts[k][0]) found = tool_by_name(parts[k]);
				g_strfreev(parts);
			}
			break;   /* only the script argument counts */
		}
	}

	g_free(prog);
	g_free(raw);
	return found;
}

char *
fhi_llm_cwd(pid_t pid)
{
	char *link = g_strdup_printf("/proc/%d/cwd", (int)pid);
	char *cwd = g_file_read_link(link, NULL);
	g_free(link);
	return cwd;
}

/* ======================================================================== */
/* Writing a path                                                             */
/* ======================================================================== */

char *
fhi_llm_format_path(const FhiLlmTool *tool, const char *path, gboolean is_dir, const char *cwd)
{
	for (const char *c = path; *c; c++)
		if ((unsigned char)*c < 0x20 || *c == 0x7f) return NULL;

	/* inside the project: relative, like the assistant itself writes it */
	const char *shown = path;
	if (cwd && cwd[0]) {
		gsize cl = strlen(cwd);
		while (cl > 1 && cwd[cl - 1] == '/') cl--;
		if (strncmp(path, cwd, cl) == 0 && path[cl] == '/' && path[cl + 1] != '\0') shown = path + cl + 1;
	}

	GString *out = g_string_new(NULL);
	if (tool->mention) g_string_append_c(out, '@');

	gboolean spaced = strpbrk(shown, " \t") != NULL;
	gboolean quote = spaced && (tool->spaces == FHI_LLM_SPACES_QUOTE || !tool->mention) && !strchr(shown, '"');
	if (quote) g_string_append_c(out, '"');
	for (const char *c = shown; *c; c++) {
		if (!quote && spaced && (*c == ' ' || *c == '\t')) g_string_append_c(out, '\\');
		g_string_append_c(out, *c);
	}
	if (is_dir && !g_str_has_suffix(shown, "/")) g_string_append_c(out, '/');
	if (quote) g_string_append_c(out, '"');
	g_string_append_c(out, ' ');   /* ready for the next word */
	return g_string_free(out, FALSE);
}

/* ======================================================================== */
/* Watching a project                                                         */
/* ======================================================================== */

/*
 * The first look walks the whole tree. From then on the kernel says which names changed
 * (inotify) and only those are looked at, so a quiet project costs nothing. Where it can't
 * (no watches left, the folder itself was moved), the tree is walked again every second.
 */
#define SCAN_MAX_ENTRIES 8000
#define WALK_EVERY       (900 * G_TIME_SPAN_MILLISECOND)
#define MAX_CHANGES      300

typedef struct {
	gint64 mtime;      /* ns */
	gint64 size;
	gboolean dir;
} Entry;

struct FhiLlmWatch {
	gint refs;                 /* the owner + every running scan */
	gboolean dead;             /* the owner let go: do not call back */
	gboolean busy;             /* a scan is running */
	char *root;
	FhiLlmWatchFunc func;
	gpointer user_data;
	gint64 walked;             /* when the last scan started */
	/* only the running scan touches these (there is never more than one) */
	GHashTable *prev;          /* last snapshot (relative path -> Entry), NULL before the first scan */
	int fd;                    /* inotify, -1: walk the tree every time */
	gboolean no_events;        /* it didn't work out here: don't try again */
	GHashTable *wd_dir;        /* watch number -> folder (relative path, "" is the root) */
	GHashTable *dir_wd;        /* and back */
};

typedef struct {
	FhiLlmWatch *w;
	GPtrArray *changes;
} ScanJob;

/* Not worth walking: caches, dependencies and build output are noise to the user */
static gboolean
skip_dir(const char *name)
{
	static const char *const skip[] = {
		".git", "node_modules", "target", "__pycache__", ".venv", "venv", ".cache", "dist", "build",
		".idea", ".next", ".gradle", ".mypy_cache", ".pytest_cache", ".ruff_cache", ".tox", ".svn", ".hg"
	};
	for (guint i = 0; i < G_N_ELEMENTS(skip); i++)
		if (strcmp(name, skip[i]) == 0) return TRUE;
	return g_str_has_prefix(name, "cmake-build-");
}

static int
cmp_str(gconstpointer a, gconstpointer b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static GHashTable *
snapshot_new(void)
{
	return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

/* Stop using events; the next scans walk the tree */
static void
events_off(FhiLlmWatch *w)
{
	if (w->fd >= 0) close(w->fd);
	w->fd = -1;
	g_clear_pointer(&w->wd_dir, g_hash_table_unref);
	g_clear_pointer(&w->dir_wd, g_hash_table_unref);
}

static void
events_on(FhiLlmWatch *w)
{
	events_off(w);
	if (w->no_events) return;
	w->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (w->fd < 0) {
		w->no_events = TRUE;
		return;
	}
	w->wd_dir = g_hash_table_new_full(NULL, NULL, NULL, g_free);
	w->dir_wd = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

static void
watch_dir(FhiLlmWatch *w, const char *rel, const char *abs)
{
	if (w->fd < 0) return;
	int wd = inotify_add_watch(w->fd, abs, IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MODIFY | IN_ATTRIB |
	                           IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_DONT_FOLLOW);
	if (wd >= 0) {
		g_hash_table_replace(w->wd_dir, GINT_TO_POINTER(wd), g_strdup(rel));
		g_hash_table_replace(w->dir_wd, g_strdup(rel), GINT_TO_POINTER(wd));
	} else if ((errno != ENOENT && errno != ENOTDIR && errno != EACCES) || rel[0] == '\0') {
		w->no_events = TRUE;   /* no watches left (ENOSPC): half a tree watched would miss changes */
		events_off(w);
	}
}

static Entry *
entry_read(const char *abs)
{
	struct stat sb;
	if (lstat(abs, &sb) != 0) return NULL;
	Entry *en = g_new(Entry, 1);
	en->dir = S_ISDIR(sb.st_mode);
	en->mtime = (gint64)sb.st_mtim.tv_sec * 1000000000 + sb.st_mtim.tv_nsec;
	en->size = sb.st_size;
	return en;
}

/* Everything below the folder `top` ("" is the root) into `snap`, breadth first so a cut-off
 * tree still has its top levels. Each folder is watched before it's read: nothing slips between. */
static void
scan_tree(FhiLlmWatch *w, const char *top, GHashTable *snap)
{
	GQueue todo = G_QUEUE_INIT;
	g_queue_push_tail(&todo, g_strdup(top));

	while (!g_queue_is_empty(&todo) && g_hash_table_size(snap) < SCAN_MAX_ENTRIES) {
		char *rel = g_queue_pop_head(&todo);
		char *abs = rel[0] ? g_build_filename(w->root, rel, NULL) : g_strdup(w->root);
		watch_dir(w, rel, abs);
		DIR *d = opendir(abs);
		if (d) {
			GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
			struct dirent *e;
			while ((e = readdir(d)) != NULL) {
				if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
				g_ptr_array_add(names, g_strdup(e->d_name));
			}
			closedir(d);
			g_ptr_array_sort(names, cmp_str);   /* the same order every time, so a cut-off stays put */

			for (guint i = 0; i < names->len && g_hash_table_size(snap) < SCAN_MAX_ENTRIES; i++) {
				const char *name = names->pdata[i];
				char *full = g_build_filename(abs, name, NULL);
				Entry *en = entry_read(full);
				g_free(full);
				if (en == NULL) continue;
				char *child = rel[0] ? g_strconcat(rel, "/", name, NULL) : g_strdup(name);
				if (en->dir && !skip_dir(name)) g_queue_push_tail(&todo, g_strdup(child));
				g_hash_table_replace(snap, child, en);
			}
			g_ptr_array_unref(names);
		}
		g_free(abs);
		g_free(rel);
	}
	g_queue_clear_full(&todo, g_free);
}

static void
change_free(gpointer p)
{
	FhiLlmChange *c = p;
	g_free(c->path);
	g_free(c);
}

static void
add_change(GPtrArray *changes, const char *path, gboolean created, gboolean removed)
{
	if (changes->len >= MAX_CHANGES) return;
	FhiLlmChange *c = g_new0(FhiLlmChange, 1);
	c->path = g_strdup(path);
	c->created = created;
	c->removed = removed;
	g_ptr_array_add(changes, c);
}

static void
compare(GHashTable *before, GHashTable *after, GPtrArray *changes)
{
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, after);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		const Entry *now = v;
		const Entry *old = g_hash_table_lookup(before, k);
		/* a folder's own mtime changes whenever something in it does: only its birth counts */
		gboolean edited = old && !now->dir && (old->mtime != now->mtime || old->size != now->size);
		if (old == NULL || edited) add_change(changes, k, old == NULL, FALSE);
	}
	/* things that disappeared */
	g_hash_table_iter_init(&it, before);
	while (g_hash_table_iter_next(&it, &k, NULL))
		if (!g_hash_table_contains(after, k)) add_change(changes, k, FALSE, TRUE);
}

/* The whole tree, and compare it with last time */
static void
walk(FhiLlmWatch *w, GPtrArray *changes)
{
	GHashTable *now = snapshot_new();
	events_on(w);
	scan_tree(w, "", now);
	if (w->prev) {
		compare(w->prev, now, changes);
		g_hash_table_unref(w->prev);
	}
	w->prev = now;
}

/* The names that changed since last time: path -> whether it came, went or was replaced
 * (else only what's in it changed). NULL: the kernel lost track, walk the tree. */
static GHashTable *
events_read(FhiLlmWatch *w)
{
	GHashTable *touched = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	char buf[16384] __attribute__((aligned(__alignof__(struct inotify_event))));
	ssize_t n;
	while ((n = read(w->fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)) {
		const struct inotify_event *ev;
		for (char *p = buf; n > 0 && p < buf + n; p += sizeof *ev + ev->len) {
			ev = (const struct inotify_event *)p;
			const char *dir = g_hash_table_lookup(w->wd_dir, GINT_TO_POINTER(ev->wd));
			gboolean root_gone = dir && dir[0] == '\0' && (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT));
			if (root_gone) w->no_events = TRUE;
			if (root_gone || (ev->mask & IN_Q_OVERFLOW)) {
				g_hash_table_unref(touched);
				return NULL;
			}
			if (dir == NULL || ev->len == 0) continue;
			gboolean moved = (ev->mask & (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO)) != 0;
			if (!moved && (ev->mask & IN_ISDIR)) continue;
			char *path = dir[0] ? g_strconcat(dir, "/", ev->name, NULL) : g_strdup(ev->name);
			if (moved || !g_hash_table_contains(touched, path)) g_hash_table_replace(touched, path, GINT_TO_POINTER(moved));
			else g_free(path);
		}
	}
	return touched;
}

static gboolean
is_below(const char *path, const char *dir, gsize len)
{
	return strncmp(path, dir, len) == 0 && path[len] == '/';
}

/* Take `path`, and what's below it, out of the snapshot into `before`, and stop watching it */
static void
take_out(FhiLlmWatch *w, const char *path, GHashTable *before)
{
	gpointer k, v;
	if (!g_hash_table_steal_extended(w->prev, path, &k, &v)) return;
	gboolean dir = ((Entry *)v)->dir;
	g_hash_table_replace(before, k, v);
	if (!dir) return;

	gsize len = strlen(path);
	GHashTableIter it;
	g_hash_table_iter_init(&it, w->prev);
	while (g_hash_table_iter_next(&it, &k, &v))
		if (is_below(k, path, len)) {
			g_hash_table_iter_steal(&it);
			g_hash_table_replace(before, k, v);
		}
	g_hash_table_iter_init(&it, w->dir_wd);
	while (g_hash_table_iter_next(&it, &k, &v))
		if (strcmp(k, path) == 0 || is_below(k, path, len)) {
			inotify_rm_watch(w->fd, GPOINTER_TO_INT(v));   /* fails if it was deleted: gone already */
			g_hash_table_remove(w->wd_dir, v);
			g_hash_table_iter_remove(&it);
		}
}

/* Is the folder `path` is in one we know (it may have been deleted since)? */
static gboolean
parent_known(FhiLlmWatch *w, const char *path, GHashTable *after)
{
	const char *slash = strrchr(path, '/');
	if (slash == NULL) return TRUE;
	char *parent = g_strndup(path, slash - path);
	const Entry *en = g_hash_table_lookup(after, parent);
	if (en == NULL) en = g_hash_table_lookup(w->prev, parent);
	g_free(parent);
	return en && en->dir;
}

/* Look only at what the kernel says has changed */
static void
follow(FhiLlmWatch *w, GPtrArray *changes)
{
	GHashTable *touched = events_read(w);
	if (touched == NULL) {
		walk(w, changes);
		return;
	}
	GHashTable *before = snapshot_new(), *after = snapshot_new();
	GPtrArray *paths = g_hash_table_get_keys_as_ptr_array(touched);
	g_ptr_array_sort(paths, cmp_str);   /* a folder before what's in it */

	/* First everything old goes, then the new is read: a renamed folder keeps its watch
	 * number, so its old name must be forgotten before the new one is watched. */
	for (guint i = 0; i < paths->len; i++)
		if (g_hash_table_lookup(touched, paths->pdata[i])) take_out(w, paths->pdata[i], before);

	for (guint i = 0; i < paths->len; i++) {
		const char *path = paths->pdata[i];
		if (g_hash_table_contains(after, path) || !parent_known(w, path, after)) continue;
		char *abs = g_build_filename(w->root, path, NULL);
		Entry *now = entry_read(abs);
		g_free(abs);
		if (!g_hash_table_lookup(touched, path)) {
			if (now == NULL || now->dir) {   /* its own event is still to come */
				g_free(now);
				continue;
			}
			take_out(w, path, before);
			/* past the cut-off, so not seen before, but edited is what it is */
			if (!g_hash_table_contains(before, path)) g_hash_table_replace(before, g_strdup(path), g_new0(Entry, 1));
		}
		if (now == NULL) continue;
		const char *slash = strrchr(path, '/');
		gboolean enter = now->dir && !skip_dir(slash ? slash + 1 : path);
		g_hash_table_replace(after, g_strdup(path), now);
		if (enter) scan_tree(w, path, after);
	}
	compare(before, after, changes);

	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, after);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		g_hash_table_iter_steal(&it);
		g_hash_table_replace(w->prev, k, v);
	}
	g_ptr_array_unref(paths);
	g_hash_table_unref(before);
	g_hash_table_unref(after);
	g_hash_table_unref(touched);
}

static void
scan_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	ScanJob *job = data;
	job->changes = g_ptr_array_new_with_free_func(change_free);
	if (job->w->fd >= 0) follow(job->w, job->changes);
	else walk(job->w, job->changes);
	g_task_return_boolean(task, TRUE);
}

static void
watch_unref(FhiLlmWatch *w)
{
	if (!g_atomic_int_dec_and_test(&w->refs)) return;
	events_off(w);
	if (w->prev) g_hash_table_unref(w->prev);
	g_free(w->root);
	g_free(w);
}

static void
job_free(gpointer data)
{
	ScanJob *job = data;
	if (job->changes) g_ptr_array_unref(job->changes);
	watch_unref(job->w);
	g_free(job);
}

static void
scan_done(GObject *source, GAsyncResult *res, gpointer unused)
{
	ScanJob *job = g_task_get_task_data(G_TASK(res));
	FhiLlmWatch *w = job->w;
	w->busy = FALSE;
	if (!w->dead && job->changes->len > 0 && w->func) {
		GPtrArray *changes = job->changes;
		job->changes = NULL;
		w->func(w->root, changes, w->user_data);
	}
}

FhiLlmWatch *
fhi_llm_watch_new(const char *root, FhiLlmWatchFunc func, gpointer user_data)
{
	FhiLlmWatch *w = g_new0(FhiLlmWatch, 1);
	w->refs = 1;
	w->fd = -1;
	w->root = g_strdup(root);
	w->func = func;
	w->user_data = user_data;
	return w;
}

void
fhi_llm_watch_poll(FhiLlmWatch *w)
{
	if (w->busy || w->dead) return;
	gint64 now = g_get_monotonic_time();
	struct pollfd p = { .fd = w->fd, .events = POLLIN };
	if (w->fd >= 0 ? poll(&p, 1, 0) <= 0 : w->walked && now - w->walked < WALK_EVERY) return;   /* nothing new */
	w->walked = now;
	w->busy = TRUE;
	ScanJob *job = g_new0(ScanJob, 1);
	job->w = w;
	g_atomic_int_inc(&w->refs);
	GTask *task = g_task_new(NULL, NULL, scan_done, NULL);
	g_task_set_task_data(task, job, job_free);
	g_task_run_in_thread(task, scan_thread);
	g_object_unref(task);   /* the running task keeps its own reference */
}

void
fhi_llm_watch_free(FhiLlmWatch *w)
{
	if (w == NULL) return;
	w->dead = TRUE;
	watch_unref(w);
}
