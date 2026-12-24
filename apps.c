/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "apps.h"

#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define GROUP    "App"
#define DEFAULTS "Default Applications"

typedef struct {
	char *id, *name, *command, *types, *categories, *icon;
	FhiAppWhere where;
	gboolean hold;   /* stay open when the program has ended */
} App;

/* ---- the app files ---------------------------------------------------------- */

static gboolean
good_id(const char *id)
{
	if (*id == '\0' || strlen(id) > 64) return FALSE;
	for (const char *c = id; *c; c++)
		if (!g_ascii_islower(*c) && !g_ascii_isdigit(*c) && *c != '-' && *c != '_') return FALSE;
	return TRUE;
}

static char *
app_file(const char *id, gboolean user)
{
	char *name = g_strconcat(id, ".ini", NULL);
	char *path = user ? g_build_filename(g_get_user_config_dir(), "fhi", "apps", name, NULL)
	                  : g_build_filename(FHI_APPS_DIR, name, NULL);
	g_free(name);
	return path;
}

static void
app_free(App *a)
{
	if (a == NULL) return;
	g_free(a->id);
	g_free(a->name);
	g_free(a->command);
	g_free(a->types);
	g_free(a->categories);
	g_free(a->icon);
	g_free(a);
}

/* FHI's file, with what the user's one says on top. NULL: there is neither. */
static App *
app_load(const char *id)
{
	if (!good_id(id)) return NULL;
	GKeyFile *kf[2] = { g_key_file_new(), g_key_file_new() };
	gboolean any = FALSE;
	for (int i = 0; i < 2; i++) {
		char *path = app_file(id, i == 0);
		GError *error = NULL;
		if (g_key_file_load_from_file(kf[i], path, G_KEY_FILE_NONE, &error)) any = TRUE;
		else if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) g_printerr("FHI: %s: %s\n", path, error->message);
		g_clear_error(&error);
		g_free(path);
	}
	App *a = NULL;
	if (any) {
		a = g_new0(App, 1);
		a->id = g_strdup(id);
		char *where = NULL, *hold = NULL;
		struct { const char *key; char **to; } keys[] = {
			{ "Name", &a->name }, { "Command", &a->command }, { "Types", &a->types }, { "Categories", &a->categories },
			{ "Icon", &a->icon }, { "Where", &where }, { "Hold", &hold },
		};
		for (guint k = 0; k < G_N_ELEMENTS(keys); k++)
			for (int i = 0; i < 2 && *keys[k].to == NULL; i++) {
				char *v = g_key_file_get_value(kf[i], GROUP, keys[k].key, NULL);   /* no escapes: backslashes are the shell's */
				if (v) *keys[k].to = g_strstrip(v);
			}
		if (a->name == NULL) a->name = g_strdup(id);
		a->where = g_strcmp0(where, "window") == 0 ? FHI_APP_WINDOW : g_strcmp0(where, "background") == 0 ? FHI_APP_BACKGROUND : FHI_APP_TAB;
		a->hold = g_strcmp0(hold, "true") == 0;
		g_free(where);
		g_free(hold);
	}
	g_key_file_unref(kf[0]);
	g_key_file_unref(kf[1]);
	return a;
}

/* ---- starting one ------------------------------------------------------------ */

/* Where the program is (new string), NULL if it is not installed. A desktop session often has a
 * shorter PATH than the shell, so the usual places in the home folder are tried too. */
static char *
find_program(const char *name)
{
	if (g_str_has_prefix(name, "~/")) {
		char *path = g_build_filename(g_get_home_dir(), name + 2, NULL);
		if (g_file_test(path, G_FILE_TEST_IS_EXECUTABLE) && !g_file_test(path, G_FILE_TEST_IS_DIR)) return path;
		g_free(path);
		return NULL;
	}
	char *found = g_find_program_in_path(name);
	static const char *const dirs[] = { ".local/bin", "bin", ".cargo/bin", "go/bin" };
	for (guint i = 0; i < G_N_ELEMENTS(dirs) && found == NULL && !strchr(name, '/'); i++) {
		char *path = g_build_filename(g_get_home_dir(), dirs[i], name, NULL);
		if (g_file_test(path, G_FILE_TEST_IS_EXECUTABLE) && !g_file_test(path, G_FILE_TEST_IS_DIR)) found = path;
		else g_free(path);
	}
	return found;
}

/* The command line with the files filled in. NULL, with *problem set, if it makes no sense. */
static GPtrArray *
app_argv(const App *a, GPtrArray *files, const char *dir, char **problem)
{
	char **words = NULL;
	GError *error = NULL;
	if (a->command == NULL || *a->command == '\0') {
		*problem = g_strdup_printf("The app \"%s\" has no Command.", a->id);
		return NULL;
	}
	if (!g_shell_parse_argv(a->command, NULL, &words, &error)) {
		*problem = g_strdup_printf("The Command of the app \"%s\" is wrong: %s", a->id, error->message);
		g_error_free(error);
		return NULL;
	}
	GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
	char *program = find_program(words[0]);
	if (program == NULL) {
		*problem = g_strdup_printf("%s is not installed. Install it, or choose another program:  FHI --app-set %s PROGRAM", words[0], a->id);
		g_ptr_array_unref(argv);
		g_strfreev(words);
		return NULL;
	}
	g_ptr_array_add(argv, program);
	gboolean placed = FALSE;
	for (char **w = words + 1; *w; w++) {
		if (strlen(*w) == 2 && (*w)[0] == '%' && strchr("fFuU", (*w)[1])) {
			for (guint i = 0; i < files->len; i++) g_ptr_array_add(argv, g_strdup(files->pdata[i]));
			placed = TRUE;
		} else if (strcmp(*w, "%d") == 0) {
			g_ptr_array_add(argv, g_strdup(dir));
		} else if (g_str_has_prefix(*w, "~/")) {
			g_ptr_array_add(argv, g_build_filename(g_get_home_dir(), *w + 2, NULL));
		} else {
			g_ptr_array_add(argv, g_strdup(*w));
		}
	}
	for (guint i = 0; i < files->len && !placed; i++) g_ptr_array_add(argv, g_strdup(files->pdata[i]));
	g_strfreev(words);
	return argv;
}

FhiAppRun *
fhi_app_run_new(const char *id, const char *const *uris)
{
	FhiAppRun *r = g_new0(FhiAppRun, 1);
	GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
	for (; uris && *uris; uris++) {
		GFile *f = g_file_new_for_uri(*uris);
		char *path = g_file_get_path(f);   /* mounted shares have one too */
		g_ptr_array_add(files, path ? path : g_strdup(*uris));
		g_object_unref(f);
	}
	const char *first = files->len ? files->pdata[0] : NULL;
	char *dir = first && *first == '/' ? g_path_get_dirname(first) : NULL;
	r->cwd = g_strdup(dir && g_file_test(dir, G_FILE_TEST_IS_DIR) ? dir : g_get_home_dir());
	g_free(dir);

	char *problem = NULL;
	App *a = app_load(id);
	GPtrArray *argv = NULL;
	if (a) argv = app_argv(a, files, r->cwd, &problem);
	else problem = g_strdup_printf("There is no app \"%s\". FHI --apps shows the ones there are.", id);

	if (a) r->where = a->where;
	r->title = first ? g_path_get_basename(first) : g_strdup(a ? a->name : id);
	if (argv == NULL) {
		argv = g_ptr_array_new_with_free_func(g_free);
		g_ptr_array_add(argv, g_strdup("/bin/sh"));
		g_ptr_array_add(argv, g_strdup("-c"));
		g_ptr_array_add(argv, g_strdup("printf '%s\\n\\nPress Enter to close ' \"$1\"; read -r _"));
		g_ptr_array_add(argv, g_strdup("fhi"));
		g_ptr_array_add(argv, problem);
		r->where = FHI_APP_TAB;
	} else if (a->hold && r->where != FHI_APP_BACKGROUND) {
		static const char *const front[] = { "/bin/sh", "-c",
			"\"$@\"; s=$?; printf '\\n[ended with status %s] Press Enter to close ' \"$s\"; read -r _", "fhi" };
		for (guint i = G_N_ELEMENTS(front); i-- > 0; ) g_ptr_array_insert(argv, 0, g_strdup(front[i]));
	}
	g_ptr_array_add(argv, NULL);
	r->argv = (char **)g_ptr_array_free(argv, FALSE);
	g_ptr_array_unref(files);
	app_free(a);
	return r;
}

void
fhi_app_run_free(FhiAppRun *r)
{
	if (r == NULL) return;
	g_strfreev(r->argv);
	g_free(r->cwd);
	g_free(r->title);
	g_free(r);
}

/* ---- being the default -------------------------------------------------------- */

/* Text by any name. Not in here although they are text too: web pages, pictures, documents,
 * calendars, tables... which have programs of their own. */
static gboolean
is_plain_text(const char *type)
{
	static const char *const no[] = { "text/html", "text/calendar", "text/x-vcalendar", "text/vcard", "text/x-vcard", "text/directory",
	                                  "text/rtf", "text/richtext", "text/csv", "text/tab-separated-values", "text/spreadsheet",
	                                  "text/x-opml", "text/x-opml+xml", "text/x-uri", "text/uri-list" };
	static const char *const yes[] = { "application/json", "application/xml", "application/x-shellscript", "application/x-yaml", "application/yaml",
	                                   "application/toml", "application/javascript", "application/x-perl", "application/x-ruby", "application/x-php",
	                                   "application/sql", "application/x-zerosize", "application/x-python", "application/x-awk", "application/x-lua",
	                                   "application/typescript", "application/x-tcl", "application/x-cue" };
	for (guint i = 0; i < G_N_ELEMENTS(no); i++) if (strcmp(type, no[i]) == 0) return FALSE;
	for (guint i = 0; i < G_N_ELEMENTS(yes); i++) if (strcmp(type, yes[i]) == 0) return TRUE;
	return g_str_has_prefix(type, "text/");
}

static gboolean
type_matches(const char *pattern, const char *type)
{
	if (strcmp(pattern, "@text") == 0) return is_plain_text(type);
	return g_pattern_match_simple(pattern, type);
}

/* "@text !text/x-log image/svg+xml" -> all the types that means */
static GPtrArray *
app_types(const App *a)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	char **words = g_strsplit_set(a->types ? a->types : "", " ;,\t", -1);
	GList *all = g_content_types_get_registered();
	GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
	for (char **w = words; *w; w++) {
		if (**w == '\0' || **w == '!') continue;
		GPtrArray *some = g_ptr_array_new_with_free_func(g_free);
		if (**w == '@' || strpbrk(*w, "*?")) {
			for (GList *l = all; l; l = l->next) {
				char *mime = g_content_type_get_mime_type(l->data);
				if (mime && type_matches(*w, mime)) g_ptr_array_add(some, g_strdup(mime));
				g_free(mime);
			}
			if (strcmp(*w, "@text") == 0) g_ptr_array_add(some, g_strdup("text/plain"));   /* even if nothing is registered */
		} else if (strchr(*w, '/')) {
			g_ptr_array_add(some, g_strdup(*w));
		}
		for (guint i = 0; i < some->len; i++) {
			gboolean skip = g_hash_table_contains(seen, some->pdata[i]);
			for (char **n = words; *n && !skip; n++) skip = **n == '!' && type_matches(*n + 1, some->pdata[i]);
			if (skip) continue;
			char *t = g_strdup(some->pdata[i]);
			g_hash_table_add(seen, t);
			g_ptr_array_add(out, t);
		}
		g_ptr_array_unref(some);
	}
	g_hash_table_unref(seen);
	g_list_free_full(all, g_free);
	g_strfreev(words);
	return out;
}

static char *
desktop_id(const char *id)
{
	return g_strdup_printf("fhi-%s.desktop", id);
}

static char *
desktop_path(const char *id)
{
	char *name = desktop_id(id);
	char *path = g_build_filename(g_get_user_data_dir(), "applications", name, NULL);
	g_free(name);
	return path;
}

/* What was the default before, to put it back one day */
static char *
before_path(const char *id)
{
	char *name = g_strconcat(id, ".ini", NULL);
	char *path = g_build_filename(g_get_user_data_dir(), "fhi", "before", name, NULL);
	g_free(name);
	return path;
}

/* The files the desktop's defaults are in, the one that counts most first. Besides mimeapps.list
 * there can be one for each desktop (gnome-mimeapps.list). */
static GPtrArray *
mimeapps_files(void)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	char **names = g_strsplit(g_getenv("XDG_CURRENT_DESKTOP") ? g_getenv("XDG_CURRENT_DESKTOP") : "", ":", -1);
	for (char **n = names; *n; n++) {
		char *low = g_ascii_strdown(*n, -1);
		char *file = g_strconcat(low, "-mimeapps.list", NULL);
		if (*low && !strchr(low, '/')) g_ptr_array_add(out, g_build_filename(g_get_user_config_dir(), file, NULL));
		g_free(file);
		g_free(low);
	}
	g_strfreev(names);
	g_ptr_array_add(out, g_build_filename(g_get_user_config_dir(), "mimeapps.list", NULL));
	return out;
}

/* Save to where `path` really is: it may be a link into someone's dotfiles */
static gboolean
save_keyfile(GKeyFile *kf, const char *path)
{
	char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_free(dir);
	char *real = realpath(path, NULL);
	GError *error = NULL;
	gboolean ok = g_key_file_save_to_file(kf, real ? real : path, &error);
	if (!ok) {
		g_printerr("FHI: could not save %s: %s\n", path, error->message);
		g_error_free(error);
	}
	free(real);
	return ok;
}

/* Read a file that may not be there yet. FALSE: it is there, but cannot be read: leave it alone. */
static gboolean
load_keyfile(GKeyFile *kf, const char *path)
{
	GError *error = NULL;
	if (g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_COMMENTS, &error)) return TRUE;
	gboolean missing = g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT);
	if (!missing) g_printerr("FHI: could not read %s: %s\n", path, error->message);
	g_error_free(error);
	return missing;
}

/* Is `desktop` the first one in a "a.desktop;b.desktop;" list? */
static gboolean
list_starts_with(const char *list, const char *desktop)
{
	gsize n = strlen(desktop);
	return list && strncmp(list, desktop, n) == 0 && (list[n] == '\0' || list[n] == ';');
}

static void
refresh_desktop(void)
{
	char *dir = g_build_filename(g_get_user_data_dir(), "applications", NULL);
	char *argv[] = { "update-desktop-database", dir, NULL };   /* not there: only slower lookups */
	g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL, NULL, NULL);
	g_free(dir);
}

static gboolean
write_desktop(const App *a, GPtrArray *types)
{
	char *self = g_file_read_link("/proc/self/exe", NULL);
	GString *exec = g_string_new("\"");   /* quoted as the Desktop Entry spec wants it */
	for (const char *c = self ? self : "FHI"; *c; c++) {
		if (strchr("\"`$\\", *c)) g_string_append_c(exec, '\\');
		if (*c == '%') g_string_append_c(exec, '%');
		g_string_append_c(exec, *c);
	}
	gboolean urls = FALSE;
	GString *mimes = g_string_new(NULL);
	for (guint i = 0; i < types->len; i++) {
		g_string_append_printf(mimes, "%s;", (char *)types->pdata[i]);
		urls |= g_str_has_prefix(types->pdata[i], "x-scheme-handler/");
	}
	g_string_append_printf(exec, "\" --run %s %s", a->id, urls ? "%U" : "%F");

	GKeyFile *kf = g_key_file_new();
	const char *g = G_KEY_FILE_DESKTOP_GROUP;
	char *name = g_strdup_printf("%s (FHI)", a->name);
	g_key_file_set_string(kf, g, "Type", "Application");
	g_key_file_set_string(kf, g, "Name", name);
	g_key_file_set_string(kf, g, "Exec", exec->str);
	g_key_file_set_string(kf, g, "Icon", a->icon && *a->icon ? a->icon : "fhi");
	g_key_file_set_string(kf, g, "Terminal", "false");
	if (a->categories) g_key_file_set_value(kf, g, "Categories", a->categories);
	g_key_file_set_value(kf, g, "MimeType", mimes->str);
	char *path = desktop_path(a->id);
	gboolean ok = save_keyfile(kf, path);
	g_free(path);
	g_free(name);
	g_key_file_unref(kf);
	g_string_free(mimes, TRUE);
	g_string_free(exec, TRUE);
	g_free(self);
	return ok;
}

static guint
count_default(const App *a, GPtrArray *types)
{
	guint n = 0;
	char *id = desktop_id(a->id);
	for (guint i = 0; i < types->len; i++) {
		char *ct = g_content_type_from_mime_type(types->pdata[i]);
		GAppInfo *app = g_str_has_prefix(types->pdata[i], "x-scheme-handler/")
		    ? g_app_info_get_default_for_uri_scheme((char *)types->pdata[i] + strlen("x-scheme-handler/"))
		    : g_app_info_get_default_for_type(ct ? ct : types->pdata[i], FALSE);
		if (app && g_strcmp0(g_app_info_get_id(app), id) == 0) n++;
		g_clear_object(&app);
		g_free(ct);
	}
	g_free(id);
	return n;
}

static int
make_default(const App *a)
{
	GPtrArray *types = app_types(a);
	if (types->len == 0) {
		g_printerr("FHI: the app \"%s\" has no Types: say which ones, for example\n"
		           "  FHI --app-set %s --types=image/png %s\n", a->id, a->id, a->command ? a->command : "PROGRAM");
		return 1;
	}
	if (!write_desktop(a, types)) return 1;

	char *ours = desktop_id(a->id), *bpath = before_path(a->id);
	GKeyFile *before = g_key_file_new();
	if (!load_keyfile(before, bpath)) return 1;
	GPtrArray *files = mimeapps_files();
	GPtrArray *changed = g_ptr_array_new();   /* GKeyFile*, one for each of the files; NULL = stays */
	for (guint f = 0; f < files->len; f++) {
		const char *path = files->pdata[f];
		gboolean main_file = f + 1 == files->len, dirty = FALSE;
		GKeyFile *kf = g_key_file_new();
		if (!load_keyfile(kf, path)) {
			if (main_file) return 1;
		} else for (guint i = 0; i < types->len; i++) {
			const char *t = types->pdata[i];
			char *now = g_key_file_get_value(kf, DEFAULTS, t, NULL);
			/* in a desktop's own file, only what it says something else about */
			if ((now || main_file) && !list_starts_with(now, ours)) {
				g_key_file_set_value(before, path, t, now ? now : "");
				char *list = now && *now ? g_strdup_printf("%s;%s", ours, now) : g_strdup(ours);   /* the old one steps in if FHI is gone */
				g_key_file_set_value(kf, DEFAULTS, t, list);
				g_free(list);
				dirty = TRUE;
			}
			g_free(now);
		}
		if (!dirty) g_clear_pointer(&kf, g_key_file_unref);
		g_ptr_array_add(changed, kf);
	}
	/* first the way back, then the change */
	gboolean ok = save_keyfile(before, bpath);
	for (guint f = 0; f < files->len && ok; f++)
		if (changed->pdata[f]) ok = save_keyfile(changed->pdata[f], files->pdata[f]);
	if (!ok) return 1;
	refresh_desktop();

	g_print("%s now opens %u kinds of files, with: %s\n"
	        "  another program:  FHI --app-set %s PROGRAM\n"
	        "  back to before:   FHI --app-reset %s\n", a->name, types->len, a->command ? a->command : "(no Command yet!)", a->id, a->id);
	return 0;   /* the program ends here, and everything is freed */
}

static int
undo_default(const char *id)
{
	char *ours = desktop_id(id), *bpath = before_path(id), *dpath = desktop_path(id);
	GKeyFile *before = g_key_file_new();
	if (!g_key_file_load_from_file(before, bpath, G_KEY_FILE_NONE, NULL)) {
		g_printerr("FHI: \"%s\" is not a default app\n", id);
		return 1;
	}
	char **files = g_key_file_get_groups(before, NULL);
	for (char **f = files; *f; f++) {
		GKeyFile *kf = g_key_file_new();
		if (!load_keyfile(kf, *f)) return 1;
		char **types = g_key_file_get_keys(before, *f, NULL, NULL);
		for (char **t = types; t && *t; t++) {
			char *now = g_key_file_get_value(kf, DEFAULTS, *t, NULL);
			char *old = g_key_file_get_value(before, *f, *t, NULL);
			if (list_starts_with(now, ours)) {   /* else it was changed since: not ours to touch */
				if (old && *old) g_key_file_set_value(kf, DEFAULTS, *t, old);
				else g_key_file_remove_key(kf, DEFAULTS, *t, NULL);
			}
			g_free(now);
			g_free(old);
		}
		g_strfreev(types);
		if (!save_keyfile(kf, *f)) return 1;
		g_key_file_unref(kf);
	}
	g_unlink(bpath);
	g_unlink(dpath);
	refresh_desktop();
	g_print("\"%s\" is no longer a default app; what was used before is back.\n", id);
	return 0;
}

/* ---- the commands --------------------------------------------------------------- */

static int
list_apps(void)
{
	GHashTable *ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	char *user = g_build_filename(g_get_user_config_dir(), "fhi", "apps", NULL);
	const char *dirs[] = { FHI_APPS_DIR, user };
	for (guint i = 0; i < G_N_ELEMENTS(dirs); i++) {
		GDir *d = g_dir_open(dirs[i], 0, NULL);
		const char *name;
		while (d && (name = g_dir_read_name(d)) != NULL)
			if (g_str_has_suffix(name, ".ini")) g_hash_table_add(ids, g_strndup(name, strlen(name) - 4));
		if (d) g_dir_close(d);
	}
	GList *sorted = g_list_sort(g_hash_table_get_keys(ids), (GCompareFunc)strcmp);
	for (GList *l = sorted; l; l = l->next) {
		App *a = app_load(l->data);
		if (a == NULL) continue;
		GPtrArray *types = app_types(a);
		guint n = count_default(a, types);
		g_print("%-16s %-28s ", a->id, a->command ? a->command : "(no Command)");
		if (n == 0) g_print("not the default (FHI --app-default %s)\n", a->id);
		else g_print("the default for %u of its %u types\n", n, types->len);
		g_ptr_array_unref(types);
		app_free(a);
	}
	g_print("\nYour own: %s/NAME.ini\n", user);
	g_list_free(sorted);
	g_free(user);
	g_hash_table_unref(ids);
	return 0;
}

/* --app-set ID [--types=TYPES] [--name=NAME] [COMMAND...] */
static int
set_app(const char *id, char **words)
{
	char *path = app_file(id, TRUE);
	GKeyFile *kf = g_key_file_new();
	if (!load_keyfile(kf, path)) return 1;
	for (; *words; words++) {
		if (g_str_has_prefix(*words, "--types=")) g_key_file_set_value(kf, GROUP, "Types", *words + strlen("--types="));
		else if (g_str_has_prefix(*words, "--name=")) g_key_file_set_value(kf, GROUP, "Name", *words + strlen("--name="));
		else break;
	}
	if (*words) {
		GString *line = g_string_new(NULL);
		for (char **w = words; *w; w++) {
			/* one word may be a whole command line: 'micro -wordwrap true %F' */
			gboolean plain = words[1] == NULL || strspn(*w, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_./%~=+:,@") == strlen(*w);
			char *q = plain && **w ? g_strdup(*w) : g_shell_quote(*w);
			g_string_append_printf(line, "%s%s", line->len ? " " : "", q);
			g_free(q);
		}
		char **argv = NULL;
		GError *error = NULL;
		if (!g_shell_parse_argv(line->str, NULL, &argv, &error)) {
			g_printerr("FHI: %s\n", error->message);
			return 1;
		}
		char *program = find_program(argv[0]);
		if (program == NULL) g_printerr("FHI: note: %s is not installed (yet)\n", argv[0]);
		g_key_file_set_value(kf, GROUP, "Command", line->str);
		g_free(program);
		g_strfreev(argv);
		g_string_free(line, TRUE);
	}
	if (!save_keyfile(kf, path)) return 1;
	g_print("Saved in %s\n", path);
	g_key_file_unref(kf);
	g_free(path);
	return 0;
}

int
fhi_apps_main(const FhiArgs *args)
{
	if (strcmp(args->app_verb, "--apps") == 0) return list_apps();
	const char *id = args->app_args[0];
	if (id == NULL) {
		g_printerr("FHI: %s needs the name of an app (see FHI --apps)\n", args->app_verb);
		return 2;
	}
	if (!good_id(id)) {
		g_printerr("FHI: \"%s\" can't be the name of an app: use a-z, 0-9, - and _\n", id);
		return 2;
	}
	if (strcmp(args->app_verb, "--app-reset") == 0) return undo_default(id);
	if (strcmp(args->app_verb, "--app-set") == 0) {
		if (args->app_args[1] == NULL) {
			g_printerr("FHI: --app-set %s needs a command\n", id);
			return 2;
		}
		return set_app(id, args->app_args + 1);
	}
	App *a = app_load(id);
	if (a == NULL) {
		g_printerr("FHI: there is no app \"%s\" (see FHI --apps)\n", id);
		return 1;
	}
	return make_default(a);
}
