/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "archive.h"
#include <string.h>

typedef enum { AR_NONE, AR_TAR, AR_ZIP, AR_ZIPLIKE, AR_7Z, AR_RAR, AR_SINGLE } Kind;

/* One compressed file, not an archive of several: "notes.txt.gz" */
static const struct { const char *ext; const char *prog; } single[] = {
	{ ".gz", "gzip" }, { ".bz2", "bzip2" }, { ".xz", "xz" }, { ".zst", "zstd" }, { ".lz4", "lz4" },
};

static gboolean
ends(const char *lower, const char *ext)
{
	/* ".zip" alone is a hidden file, not an archive */
	return g_str_has_suffix(lower, ext) && strlen(lower) > strlen(ext);
}

/* `*ext_len`: how much to cut off the name of a single file to get the one inside */
static Kind
kind_of(const char *name, const char **prog, gsize *ext_len)
{
	static const struct { const char *ext; Kind kind; } table[] = {
		{ ".tar", AR_TAR }, { ".tar.gz", AR_TAR }, { ".tgz", AR_TAR }, { ".tar.bz2", AR_TAR }, { ".tbz2", AR_TAR },
		{ ".tbz", AR_TAR }, { ".tar.xz", AR_TAR }, { ".txz", AR_TAR }, { ".tar.zst", AR_TAR }, { ".tzst", AR_TAR },
		{ ".tar.lz4", AR_TAR }, { ".tar.lz", AR_TAR }, { ".tar.lzma", AR_TAR }, { ".tar.z", AR_TAR },
		{ ".zip", AR_ZIP }, { ".7z", AR_7Z }, { ".rar", AR_RAR },
		{ ".jar", AR_ZIPLIKE }, { ".war", AR_ZIPLIKE }, { ".apk", AR_ZIPLIKE }, { ".whl", AR_ZIPLIKE },
		{ ".xpi", AR_ZIPLIKE }, { ".cbz", AR_ZIPLIKE },
	};
	char *lower = g_ascii_strdown(name, -1);
	Kind kind = AR_NONE;
	for (guint i = 0; i < G_N_ELEMENTS(table) && kind == AR_NONE; i++)
		if (ends(lower, table[i].ext)) kind = table[i].kind;
	for (guint i = 0; i < G_N_ELEMENTS(single) && kind == AR_NONE; i++)
		if (ends(lower, single[i].ext)) {
			kind = AR_SINGLE;
			if (prog) *prog = single[i].prog;
			if (ext_len) *ext_len = strlen(single[i].ext);
		}
	g_free(lower);
	return kind;
}

gboolean
fhi_archive_is(const char *name)
{
	Kind k = kind_of(name, NULL, NULL);
	return k != AR_NONE && k != AR_ZIPLIKE;
}

gboolean
fhi_archive_can_list(const char *name)
{
	return kind_of(name, NULL, NULL) != AR_NONE;
}

/* ---- which program --------------------------------------------------------- */

typedef struct {
	const char *prog;
	const char *list[6];    /* arguments that list the archive, its path comes last */
	const char *command;    /* %s = the program, then the archive */
} Tool;

#define AFTER_MKDIR "mkdir -p  && "

/* -p / -p-: a password that is wrong, so that an encrypted archive fails instead of asking for one */
static const Tool tool_tar    = { "tar",    { "--quoting-style=literal", "-tf" }, AFTER_MKDIR "%s -xf %s -C $_" };
static const Tool tool_bsdtar = { "bsdtar", { "-tf" },                            AFTER_MKDIR "%s -xf %s -C $_" };
static const Tool tool_unzip  = { "unzip",  { "-Z1" },                            "%s %s -d " };
static const Tool tool_unrar  = { "unrar",  { "lb", "-p-", "--" },                AFTER_MKDIR "%s x %s $_/" };
#define SEVENZIP(name)          { name,     { "l", "-ba", "-slt", "-pfhi", "--" }, AFTER_MKDIR "%s x %s -o$_" }
static const Tool tool_7z = SEVENZIP("7z"), tool_7zz = SEVENZIP("7zz"), tool_7za = SEVENZIP("7za");

static const Tool *
tool_for(Kind kind, const char **missing)
{
	const Tool *tar[] = { &tool_tar, &tool_bsdtar, NULL };
	const Tool *zip[] = { &tool_unzip, &tool_7z, &tool_7zz, &tool_7za, &tool_bsdtar, NULL };
	const Tool *seven[] = { &tool_7z, &tool_7zz, &tool_7za, &tool_bsdtar, NULL };
	const Tool *rar[] = { &tool_unrar, &tool_bsdtar, &tool_7z, &tool_7zz, NULL };
	const Tool **try = kind == AR_TAR ? tar : kind == AR_7Z ? seven : kind == AR_RAR ? rar : zip;
	for (int i = 0; try[i]; i++) {
		char *path = g_find_program_in_path(try[i]->prog);
		g_free(path);
		if (path) return try[i];
	}
	if (missing) *missing = try[0]->prog;
	return NULL;
}

char *
fhi_archive_command(const char *name, const char *quoted, const char **missing)
{
	const char *prog = NULL;
	Kind kind = kind_of(name, &prog, NULL);
	if (kind == AR_NONE) return NULL;
	if (kind == AR_SINGLE) {
		char *path = g_find_program_in_path(prog);
		g_free(path);
		if (path) return g_strdup_printf("%s -dc %s > ", prog, quoted);
		*missing = prog;
		return NULL;
	}
	const Tool *t = tool_for(kind, missing);
	if (t == NULL) return NULL;
	return g_strdup_printf(t->command, t->prog, quoted);   /* one of the constants above */
}

/* ---- listing --------------------------------------------------------------- */

#define MAX_MEMBERS 20000   /* then it stops reading: nobody scrolls through more */

static void
member_free(gpointer p)
{
	FhiMember *m = p;
	g_free(m->path);
	g_free(m);
}

static FhiMember *
member_new(const char *path, gsize len, gboolean is_dir)
{
	FhiMember *m = g_new0(FhiMember, 1);
	m->path = g_utf8_make_valid(path, (gssize)len);
	m->is_dir = is_dir;
	return m;
}

/* Add a path as a program printed it: "./src/", "src/main.c" */
static void
add_member(GPtrArray *out, const char *line, gboolean is_dir)
{
	while (g_str_has_prefix(line, "./") || line[0] == '/') line += line[0] == '/' ? 1 : 2;
	gsize len = strlen(line);
	while (len > 0 && line[len - 1] == '/') {
		len--;
		is_dir = TRUE;
	}
	if (len == 0 || (len == 1 && line[0] == '.')) return;
	g_ptr_array_add(out, member_new(line, len, is_dir));
}

static void
list_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	const char *path = data;
	char *name = g_path_get_basename(path);
	GPtrArray *out = g_ptr_array_new_with_free_func(member_free);
	GError *error = NULL;
	gsize cut = 0;
	Kind kind = kind_of(name, NULL, &cut);
	const char *missing = NULL;

	if (kind == AR_SINGLE) {   /* just the one file, there is nothing to ask */
		g_ptr_array_add(out, member_new(name, strlen(name) - cut, FALSE));
		g_task_return_pointer(task, out, (GDestroyNotify)g_ptr_array_unref);
		g_free(name);
		return;
	}
	const Tool *t = tool_for(kind, &missing);
	if (t == NULL) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Install %s to look into this archive", missing);
		g_ptr_array_unref(out);
		g_free(name);
		return;
	}

	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, (char *)t->prog);
	for (guint i = 0; i < G_N_ELEMENTS(t->list) && t->list[i]; i++) g_ptr_array_add(argv, (char *)t->list[i]);
	g_ptr_array_add(argv, (char *)path);   /* absolute, so it can't be taken for an option */
	g_ptr_array_add(argv, NULL);
	GSubprocessLauncher *launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	g_subprocess_launcher_setenv(launcher, "LC_ALL", "C.UTF-8", TRUE);
	GSubprocess *proc = g_subprocess_launcher_spawnv(launcher, (const char *const *)argv->pdata, &error);
	g_object_unref(launcher);
	g_ptr_array_unref(argv);

	if (proc) {
		gboolean seven = strcmp(t->list[0], "l") == 0;   /* "Path = x", "Folder = +" instead of plain names */
		GDataInputStream *in = g_data_input_stream_new(g_subprocess_get_stdout_pipe(proc));
		char *line;
		while (out->len < MAX_MEMBERS && (line = g_data_input_stream_read_line(in, NULL, cancel, &error)) != NULL) {
			if (!seven) {
				add_member(out, line, FALSE);
			} else if (g_str_has_prefix(line, "Path = ")) {
				add_member(out, line + strlen("Path = "), FALSE);
			} else if (out->len > 0 && (strcmp(line, "Folder = +") == 0 || g_str_has_prefix(line, "Attributes = D"))) {
				((FhiMember *)out->pdata[out->len - 1])->is_dir = TRUE;
			}
			g_free(line);
		}
		if (error || out->len >= MAX_MEMBERS) {
			g_subprocess_force_exit(proc);   /* cancelled, or enough */
			g_subprocess_wait(proc, NULL, NULL);
		} else if (g_subprocess_wait(proc, NULL, &error) && !(g_subprocess_get_if_exited(proc) &&
		           g_subprocess_get_exit_status(proc) == 0) && out->len == 0) {
			/* (a broken archive that listed something is still worth showing) */
			g_set_error(&error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s can't read %s", t->prog, name);
		}
		g_object_unref(in);
		g_object_unref(proc);
	}
	g_free(name);
	if (error) {
		g_ptr_array_unref(out);
		g_task_return_error(task, error);
	} else {
		g_task_return_pointer(task, out, (GDestroyNotify)g_ptr_array_unref);
	}
}

void
fhi_archive_list(const char *path, GCancellable *cancel, GAsyncReadyCallback done, gpointer data)
{
	GTask *task = g_task_new(NULL, cancel, done, data);
	g_task_set_task_data(task, g_strdup(path), g_free);
	g_task_run_in_thread(task, list_thread);
	g_object_unref(task);
}

GPtrArray *
fhi_archive_list_finish(GAsyncResult *res, GError **error)
{
	return g_task_propagate_pointer(G_TASK(res), error);
}

GPtrArray *
fhi_archive_children(GPtrArray *members, const char *inner)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(member_free);
	GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);   /* name -> its FhiMember in `out` */
	char *prefix = inner[0] ? g_strconcat(inner, "/", NULL) : g_strdup("");
	gsize skip = strlen(prefix);
	for (guint i = 0; i < members->len; i++) {
		const FhiMember *m = members->pdata[i];
		if (strncmp(m->path, prefix, skip) != 0) continue;
		const char *rest = m->path + skip;
		const char *slash = strchr(rest, '/');   /* something deeper: its folder is what's here */
		gsize len = slash ? (gsize)(slash - rest) : strlen(rest);
		if (len == 0) continue;
		char *name = g_strndup(rest, len);
		FhiMember *have = g_hash_table_lookup(seen, name);
		if (have) {
			have->is_dir |= slash != NULL || m->is_dir;
		} else {
			have = member_new(name, len, slash != NULL || m->is_dir);
			g_ptr_array_add(out, have);
			g_hash_table_insert(seen, have->path, have);
		}
		g_free(name);
	}
	g_free(prefix);
	g_hash_table_unref(seen);
	return out;
}
