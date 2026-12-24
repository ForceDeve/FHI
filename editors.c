/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "editors.h"

#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
#include <signal.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define MAX_DEPTH 4

/* ---- editors.ini ----------------------------------------------------------- */

/* FHI's file, or the user's. Read again every time: it is small, it only happens on a key press,
 * and this way a change works right away. */
static GKeyFile *
load(gboolean user)
{
	GKeyFile *kf = g_key_file_new();
	char *path = user ? g_build_filename(g_get_user_config_dir(), "fhi", "editors.ini", NULL) : g_strdup(FHI_EDITORS_FILE);
	GError *error = NULL;
	if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &error)) {
		if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) g_printerr("fhi: %s: %s\n", path, error->message);
		g_error_free(error);
	}
	g_free(path);
	return kf;
}

/* The value as it is in the file (no backslash escapes), NULL if it is not there */
static char *
get(GKeyFile *kf, const char *group, const char *key)
{
	char *v = g_key_file_get_value(kf, group, key, NULL);
	return v ? g_strstrip(v) : NULL;
}

static gboolean
in_list(const char *list, const char *name)
{
	gboolean found = FALSE;
	char **v = g_strsplit_set(list ? list : "", " ;,\t", -1);
	for (char **p = v; *p && !found; p++) found = **p && strcmp(*p, name) == 0;
	g_strfreev(v);
	return found;
}

/* Is it in "programs" of this section? A section of that name in the user's file goes first. */
static gboolean
section_has(GKeyFile *user, GKeyFile *sys, const char *group, GPtrArray *names)
{
	char *list = get(user, group, "programs");
	if (list == NULL) list = get(sys, group, "programs");
	gboolean yes = FALSE;
	for (guint i = 0; i < names->len && !yes; i++) yes = in_list(list ? list : group, names->pdata[i]);
	g_free(list);
	return yes;
}

#define NOT_EDITORS "not editors"

static FhiEditor *
find_known(GPtrArray *names)
{
	GKeyFile *kf[2] = { load(TRUE), load(FALSE) };
	FhiEditor *ed = NULL;
	for (int f = 0; f < 2 && ed == NULL; f++) {
		char **groups = g_key_file_get_groups(kf[f], NULL);
		for (char **g = groups; *g && ed == NULL; g++) {
			if (strcmp(*g, NOT_EDITORS) == 0 || !section_has(kf[0], kf[1], *g, names)) continue;
			ed = g_new0(FhiEditor, 1);
			ed->name = g_strdup(strcmp(*g, "others") == 0 ? (char *)names->pdata[0] : *g);
			ed->open = get(kf[0], *g, "open");
			if (ed->open == NULL) ed->open = get(kf[1], *g, "open");
			ed->quote = get(kf[0], *g, "quote");
			if (ed->quote == NULL) ed->quote = get(kf[1], *g, "quote");
			if (ed->open && *ed->open == '\0') g_clear_pointer(&ed->open, g_free);
		}
		g_strfreev(groups);
	}
	g_key_file_unref(kf[0]);
	g_key_file_unref(kf[1]);
	return ed;
}

static gboolean
known_not(GPtrArray *names)
{
	GKeyFile *user = load(TRUE), *sys = load(FALSE);
	gboolean yes = FALSE;
	for (int f = 0; f < 2 && !yes; f++) {   /* the user's list adds to ours */
		char *list = get(f ? sys : user, NOT_EDITORS, "programs");
		for (guint i = 0; i < names->len && !yes; i++) yes = in_list(list, names->pdata[i]);
		g_free(list);
	}
	g_key_file_unref(user);
	g_key_file_unref(sys);
	return yes;
}

void
fhi_editor_free(FhiEditor *ed)
{
	if (ed == NULL) return;
	g_free(ed->name);
	g_free(ed->open);
	g_free(ed->quote);
	g_free(ed);
}

/* ---- looking at a process -------------------------------------------------- */

static char *
read_proc(pid_t pid, const char *what, gsize *len)
{
	char *file = g_strdup_printf("/proc/%d/%s", (int)pid, what);
	char *data = NULL;
	if (!g_file_get_contents(file, &data, len, NULL)) data = NULL;
	g_free(file);
	return data;
}

/* Its command line (NULL-terminated; empty if it cannot be read) */
static char **
proc_args(pid_t pid, const char *what)
{
	GPtrArray *out = g_ptr_array_new();
	gsize len = 0;
	char *raw = read_proc(pid, what, &len);
	for (gsize off = 0; raw && off < len; off += strlen(raw + off) + 1) g_ptr_array_add(out, g_strdup(raw + off));
	g_free(raw);
	g_ptr_array_add(out, NULL);
	return (char **)g_ptr_array_free(out, FALSE);
}

static gboolean
is_interpreter(const char *name)
{
	static const char *const list[] = { "python", "node", "bun", "deno", "perl", "ruby", "lua", "guile", "java", "sh", "bash",
	                                    "dash", "zsh", "fish", "ksh", "busybox", "emacs-lisp", "sbcl", "racket" };
	for (guint i = 0; i < G_N_ELEMENTS(list); i++) {
		gsize n = strlen(list[i]);
		if (strncmp(name, list[i], n) == 0 && (name[n] == '\0' || g_ascii_isdigit(name[n]))) return TRUE;
	}
	return FALSE;
}

static void
add_name(GPtrArray *names, const char *path)
{
	if (path == NULL || *path == '\0') return;
	char *base = g_path_get_basename(path);
	if (base[0] == '-') memmove(base, base + 1, strlen(base));   /* a login shell */
	static const char *const ends[] = { ".js", ".mjs", ".cjs", ".py", ".pl", ".rb", ".sh" };
	for (guint i = 0; i < G_N_ELEMENTS(ends); i++)
		if (g_str_has_suffix(base, ends[i]) && strlen(base) > strlen(ends[i])) base[strlen(base) - strlen(ends[i])] = '\0';
	g_ptr_array_add(names, base);
}

/* What the program is called: as it was started, what it calls itself, what its file is called,
 * and for a script (python, node...) the name of the script */
static GPtrArray *
proc_names(pid_t pid)
{
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	char **args = proc_args(pid, "cmdline");
	char *comm = read_proc(pid, "comm", NULL);
	char *link = g_strdup_printf("/proc/%d/exe", (int)pid);
	char *exe = g_file_read_link(link, NULL);   /* NULL for another user's, such as root's */
	if (comm) g_strstrip(comm);
	char *first = args[0] ? g_path_get_basename(args[0]) : NULL;
	if (first && is_interpreter(first)) {
		for (char **a = args + 1; *a; a++)
			if (**a != '-') {
				add_name(names, *a);
				break;
			}
	} else {
		add_name(names, args[0]);
		add_name(names, exe);
	}
	add_name(names, comm);
	g_free(first);
	g_free(exe);
	g_free(link);
	g_free(comm);
	g_strfreev(args);
	return names;
}

/* The processes it started */
static GArray *
proc_children(pid_t pid)
{
	GArray *out = g_array_new(FALSE, FALSE, sizeof(pid_t));
	char *what = g_strdup_printf("task/%d/children", (int)pid);
	char *text = read_proc(pid, what, NULL);
	g_free(what);
	char **v = g_strsplit(text ? text : "", " ", -1);
	for (char **c = v; *c; c++) {
		pid_t child = (pid_t)g_ascii_strtoll(*c, NULL, 10);
		if (child > 0) g_array_append_val(out, child);
	}
	g_strfreev(v);
	g_free(text);
	return out;
}

/* ---- editors this system knows --------------------------------------------- */

static gboolean
named(GPtrArray *names, const char *command)
{
	if (command == NULL) return FALSE;
	while (*command == ' ') command++;
	char *word = g_strndup(command, strcspn(command, " \t\n"));   /* "micro -wordwrap true" */
	char *base = g_path_get_basename(word);
	gboolean yes = FALSE;
	for (guint i = 0; i < names->len && !yes; i++) yes = *word && strcmp(names->pdata[i], base) == 0;
	g_free(base);
	g_free(word);
	return yes;
}

static gboolean
system_editor(pid_t pid, GPtrArray *names)
{
	gboolean yes = FALSE;

	/* $EDITOR and friends, as the program itself sees them */
	char **env = proc_args(pid, "environ");
	static const char *const vars[] = { "EDITOR=", "VISUAL=", "SUDO_EDITOR=", "GIT_EDITOR=" };
	for (char **e = env; *e && !yes; e++)
		for (guint i = 0; i < G_N_ELEMENTS(vars) && !yes; i++)
			yes = g_str_has_prefix(*e, vars[i]) && named(names, *e + strlen(vars[i]));
	g_strfreev(env);

	/* Debian: what `update-alternatives --config editor` offers */
	char *alt = NULL;
	if (!yes && g_file_get_contents("/var/lib/dpkg/alternatives/editor", &alt, NULL, NULL)) {
		char **lines = g_strsplit(alt, "\n", -1);
		for (char **l = lines; *l && !yes; l++) yes = **l == '/' && !strstr(*l, "/man/") && named(names, *l);
		g_strfreev(lines);
	}
	g_free(alt);
	if (yes) return TRUE;

	/* installed apps that say they are a text editor for the terminal */
	GList *apps = g_app_info_get_all();
	for (GList *l = apps; l && !yes; l = l->next) {
		if (!G_IS_DESKTOP_APP_INFO(l->data)) continue;
		GDesktopAppInfo *app = l->data;
		const char *cats = g_desktop_app_info_get_categories(app);
		yes = g_desktop_app_info_get_boolean(app, "Terminal") && in_list(cats, "TextEditor") &&
		      named(names, g_app_info_get_executable(G_APP_INFO(app)));
	}
	g_list_free_full(apps, g_object_unref);
	return yes;
}

/* Was it started with a text file? */
static gboolean
has_text_file(pid_t pid)
{
	char *link = g_strdup_printf("/proc/%d/cwd", (int)pid);
	char *cwd = g_file_read_link(link, NULL);
	char **args = proc_args(pid, "cmdline");
	gboolean yes = FALSE;
	for (char **a = args[0] ? args + 1 : args; *a && cwd && !yes; a++) {
		if (**a == '-' || **a == '+' || **a == '\0') continue;
		char *path = g_canonicalize_filename(*a, cwd);
		if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
			GFile *f = g_file_new_for_path(path);
			GFileInputStream *in = g_file_read(f, NULL, NULL);
			char buf[4096];
			gssize n = in ? g_input_stream_read(G_INPUT_STREAM(in), buf, sizeof buf, NULL, NULL) : -1;
			yes = n >= 0 && memchr(buf, '\0', (gsize)n) == NULL;
			g_clear_object(&in);
			g_object_unref(f);
		}
		g_free(path);
	}
	g_strfreev(args);
	g_free(cwd);
	g_free(link);
	return yes;
}

/* ---- */

FhiEditor *
fhi_editor_known(pid_t pid)
{
	if (pid <= 0) return NULL;
	GPtrArray *names = proc_names(pid);
	FhiEditor *ed = names->len ? find_known(names) : NULL;
	g_ptr_array_unref(names);
	return ed;
}

/* `direct`: nothing but sudo and the like between the terminal and this process */
static FhiEditor *
detect_in(pid_t pid, int depth, gboolean direct)
{
	GPtrArray *names = proc_names(pid);
	FhiEditor *ed = NULL;
	if (names->len > 0) {
		ed = find_known(names);
		if (ed == NULL && !known_not(names) && system_editor(pid, names)) {
			ed = g_new0(FhiEditor, 1);
			ed->name = g_strdup(names->pdata[0]);
		}
		/* `git commit` waits for this very file: do not lead its editor away from it */
		if (ed && !direct) g_clear_pointer(&ed->open, g_free);
	}
	if (ed == NULL && depth < MAX_DEPTH) {
		static const char *const pass[] = { "sudo", "doas", "su", "sh", "bash", "dash", "zsh", "env", "time", "nohup" };
		gboolean passes = FALSE;
		for (guint i = 0; i < names->len; i++)
			for (guint k = 0; k < G_N_ELEMENTS(pass); k++) passes |= strcmp(names->pdata[i], pass[k]) == 0;
		GArray *kids = proc_children(pid);
		for (guint i = 0; i < kids->len && i < 16 && ed == NULL; i++)
			ed = detect_in(g_array_index(kids, pid_t, i), depth + 1, direct && passes);
		g_array_unref(kids);
	}
	g_ptr_array_unref(names);
	return ed;
}

FhiEditor *
fhi_editor_detect(pid_t pid)
{
	if (pid <= 0) return NULL;
	FhiEditor *ed = detect_in(pid, 0, TRUE);
	if (ed) return ed;

	GPtrArray *names = proc_names(pid);
	gboolean script = FALSE;
	char *comm = read_proc(pid, "comm", NULL);
	if (comm) script = is_interpreter(g_strstrip(comm));
	if (names->len > 0 && !script && !known_not(names) && has_text_file(pid)) {
		ed = g_new0(FhiEditor, 1);
		ed->name = g_strdup(names->pdata[0]);
	}
	g_free(comm);
	g_ptr_array_unref(names);
	return ed;
}

gboolean
fhi_editor_tty_is_raw(int fd)
{
	struct termios t;
	return fd >= 0 && tcgetattr(fd, &t) == 0 && !(t.c_lflag & ICANON);
}

/* ---- opening a file -------------------------------------------------------- */

static char *
quoted(const char *how, const char *path)
{
	GString *out = g_string_new(NULL);
	if (g_strcmp0(how, "vim") == 0) {   /* like vim's fnameescape() */
		for (const char *c = path; *c; c++) {
			if (strchr(" \t*?[{`$\\%#'\"|!<", *c)) g_string_append_c(out, '\\');
			g_string_append_c(out, *c);
		}
	} else if (g_strcmp0(how, "shell") == 0) {
		char *q = g_shell_quote(path);
		g_string_append(out, q);
		g_free(q);
	} else if (g_strcmp0(how, "double") == 0) {   /* 'it''s' */
		g_string_append_c(out, '\'');
		for (const char *c = path; *c; c++) {
			if (*c == '\'') g_string_append_c(out, '\'');
			g_string_append_c(out, *c);
		}
		g_string_append_c(out, '\'');
	} else {
		g_string_append(out, path);
	}
	return g_string_free(out, FALSE);
}

GPtrArray *
fhi_editor_keys(const FhiEditor *ed, const char *path)
{
	if (ed->open == NULL || !strstr(ed->open, "{file}")) return NULL;
	for (const char *c = path; *c; c++)
		if ((unsigned char)*c < 0x20 || *c == 0x7f) return NULL;   /* would be typed as keys */

	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	GString *s = g_string_new(NULL);
	for (const char *c = ed->open; *c; ) {
		const char *end = *c == '<' ? strchr(c + 1, '>') : NULL;
		char *key = end ? g_strndup(c + 1, (gsize)(end - c - 1)) : NULL;
		gboolean known = TRUE;
		if (g_str_has_prefix(c, "{file}")) {
			char *q = quoted(ed->quote, path);
			g_string_append(s, q);
			g_free(q);
			end = c + strlen("{file}") - 1;
		} else if (key == NULL) {
			known = FALSE;
		} else if (strcmp(key, "wait") == 0) {
			if (s->len) g_ptr_array_add(out, g_strdup(s->str));
			g_string_truncate(s, 0);
		} else if (g_ascii_strcasecmp(key, "Enter") == 0 || g_ascii_strcasecmp(key, "CR") == 0) {
			g_string_append_c(s, '\r');
		} else if (g_ascii_strcasecmp(key, "Esc") == 0) {
			g_string_append_c(s, '\033');
		} else if (g_ascii_strcasecmp(key, "Tab") == 0) {
			g_string_append_c(s, '\t');
		} else if (g_ascii_strcasecmp(key, "lt") == 0) {
			g_string_append_c(s, '<');
		} else if (g_ascii_strncasecmp(key, "C-", 2) == 0 && strlen(key) == 3 && (key[2] & 0x1f)) {
			g_string_append_c(s, key[2] & 0x1f);
		} else if ((g_ascii_strncasecmp(key, "M-", 2) == 0 || g_ascii_strncasecmp(key, "A-", 2) == 0) && strlen(key) == 3) {
			g_string_append_c(s, '\033');
			g_string_append_c(s, key[2]);
		} else {
			known = FALSE;
		}
		g_free(key);
		if (known) {
			c = end + 1;
		} else {
			g_string_append_c(s, *c);
			c++;
		}
	}
	if (s->len) g_ptr_array_add(out, g_strdup(s->str));
	g_string_free(s, TRUE);
	return out;
}
