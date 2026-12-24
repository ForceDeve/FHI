/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#define _GNU_SOURCE   /* FNM_CASEFOLD */
#include "filecalls.h"
#include <fnmatch.h>
#include <string.h>

#define MAX_FOLDERS 5   /* one call may not open a hundred tabs */

#define WIN_NAME  "dev.forcedev.FHI"
#define WIN_PATH  "/dev/forcedev/FHI"
#define FM_NAME   "org.freedesktop.FileManager1"
#define FM_PATH   "/org/freedesktop/FileManager1"

/* ---- command line -------------------------------------------------------- */

static void
usage(void)
{
	g_print("Usage: FHI [OPTION]... [FOLDER | FILE | URI]...\n"
	        "Opens the folders (for a file: the folder it is in) in a tab of the last used FHI window.\n\n"
	        "  --select                  highlight the files or folders where they are\n"
	        "  -n, --new-window          always open a new window\n"
	        "  --working-directory=DIR   a new window in DIR\n"
	        "  --pick                    let the user select a file, and print its path (exit status 1: none selected);\n"
	        "                            starts in the current folder, or in FOLDER\n"
	        "  --multiple                with --pick: several files can be selected, one path per line\n"
	        "  --directory               with --pick: select a folder\n"
	        "  --save NAME               with --pick: choose where to save a file, called NAME to begin with; asks before\n"
	        "                            an existing one is replaced (it only prints the path, saving is up to you)\n"
	        "  --filter 'NAME|PATTERNS'  with --pick: show only these files: 'Pictures|*.png *.jpg' or 'Pictures|image/*'.\n"
	        "                            Can be given several times, the user then chooses\n"
	        "  --title TEXT              with --pick: the title of the window\n"
	        "  --print0                  with --pick: end paths with a NUL byte instead of a line break\n"
	        "  -e COMMAND [ARG]...       run COMMAND in a new window instead of zsh\n"
	        "  --run APP [FILE]...       open the files with an app of FHI's, see --apps\n"
	        "  --service                 answer \"Show in folder\" (org.freedesktop.FileManager1)\n"
	        "  -h, --help\n\n"
	        "Terminal programs and scripts as default apps:\n"
	        "  --apps                    list them\n"
	        "  --app-set APP COMMAND     the program APP starts, like: --app-set text-editor micro\n"
	        "  --app-set APP --types='image/png image/jpeg' COMMAND      a new app\n"
	        "  --app-default APP         let the desktop open the files with it\n"
	        "  --app-reset APP           undo that\n");
}

static void
pick_filter_free(gpointer p)
{
	FhiPickFilter *f = p;
	g_free(f->name);
	g_strfreev(f->patterns);
	g_free(f);
}

/* "Pictures|*.png *.jpg" or just "*.png *.jpg" */
static FhiPickFilter *
pick_filter_new(const char *text)
{
	const char *bar = strrchr(text, '|');
	FhiPickFilter *f = g_new0(FhiPickFilter, 1);
	f->name = g_strstrip(bar ? g_strndup(text, (gsize)(bar - text)) : g_strdup(text));
	char **words = g_strsplit_set(bar ? bar + 1 : text, " ;\t\n", -1);
	GPtrArray *keep = g_ptr_array_new();
	for (char **w = words; *w; w++) {
		if (**w) g_ptr_array_add(keep, *w);
		else g_free(*w);
	}
	g_free(words);
	g_ptr_array_add(keep, NULL);
	f->patterns = (char **)g_ptr_array_free(keep, FALSE);
	return f;
}

gboolean
fhi_pick_wants_mime(const FhiPickFilter *f)
{
	for (char **p = f->patterns; *p; p++)
		if (strchr(*p, '/')) return TRUE;
	return FALSE;
}

gboolean
fhi_pick_matches(const FhiPickFilter *f, const char *name, const char *mime)
{
	if (f->patterns[0] == NULL) return TRUE;
	for (char **p = f->patterns; *p; p++) {
		if (strchr(*p, '/') == NULL) {
			if (fnmatch(*p, name, FNM_CASEFOLD) == 0) return TRUE;
		} else if (mime) {
			if (fnmatch(*p, mime, 0) == 0) return TRUE;   /* also image and a star */
			char *type = g_content_type_from_mime_type(*p);
			gboolean is = type && g_content_type_is_a(mime, type);   /* C code is also text/plain */
			g_free(type);
			if (is) return TRUE;
		}
	}
	return FALSE;
}

/* The options that only go with --pick, and with each other */
static const char *
pick_mistake(const FhiArgs *a)
{
	if (a->pick && (a->command || a->service)) return "--pick does not go with -e or --service";
	if (!a->pick && a->multiple) return "--multiple needs --pick";
	if (!a->pick && a->directory) return "--directory needs --pick";
	if (!a->pick && a->save) return "--save needs --pick";
	if (!a->pick && a->filters->len) return "--filter needs --pick";
	if (!a->pick && a->print0) return "--print0 needs --pick";
	if (a->save && (a->multiple || a->directory)) return "--save does not go with --multiple or --directory";
	return NULL;
}

gboolean
fhi_args_parse(int argc, char **argv, FhiArgs *out, int *status)
{
	memset(out, 0, sizeof *out);
	*status = 0;
	out->filters = g_ptr_array_new_with_free_func(pick_filter_free);
	GPtrArray *uris = g_ptr_array_new();
	gboolean only_files = FALSE;   /* after "--" */

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char *bad = NULL;
		if (only_files || a[0] != '-' || a[1] == '\0') {
			GFile *f = g_file_new_for_commandline_arg(a);
			g_ptr_array_add(uris, g_file_get_uri(f));
			g_object_unref(f);
		} else if (strcmp(a, "--") == 0) {
			only_files = TRUE;
		} else if (strcmp(a, "--select") == 0) {
			out->select = TRUE;
		} else if (strcmp(a, "--new-window") == 0 || strcmp(a, "-n") == 0) {
			out->new_window = TRUE;
		} else if (strcmp(a, "--pick") == 0) {
			out->pick = TRUE;
		} else if (strcmp(a, "--multiple") == 0) {
			out->multiple = TRUE;
		} else if (strcmp(a, "--directory") == 0) {
			out->directory = TRUE;
		} else if (strcmp(a, "--print0") == 0) {
			out->print0 = TRUE;
		} else if (g_str_has_prefix(a, "--save=") || (strcmp(a, "--save") == 0 && i + 1 < argc)) {
			g_free(out->save);   /* a name, never a folder to go to */
			const char *name = a[6] ? a + 7 : argv[++i];
			out->save = name[0] ? g_path_get_basename(name) : g_strdup("");
		} else if (g_str_has_prefix(a, "--filter=") || (strcmp(a, "--filter") == 0 && i + 1 < argc)) {
			g_ptr_array_add(out->filters, pick_filter_new(a[8] ? a + 9 : argv[++i]));
		} else if (strcmp(a, "--run") == 0 && i + 1 < argc) {
			g_free(out->run_app);
			out->run_app = g_strdup(argv[++i]);
			only_files = TRUE;   /* whatever they are called */
			if (i + 1 < argc && strcmp(argv[i + 1], "--") == 0) i++;
		} else if (strcmp(a, "--apps") == 0 || strcmp(a, "--app-set") == 0 || strcmp(a, "--app-default") == 0 ||
		           strcmp(a, "--app-reset") == 0) {
			out->app_verb = a;
			out->app_args = g_strdupv(argv + i + 1);
			break;
		} else if (strcmp(a, "--service") == 0) {
			out->service = TRUE;
		} else if (g_str_has_prefix(a, "--working-directory=")) {
			out->workdir = g_strdup(strchr(a, '=') + 1);
		} else if (strcmp(a, "--working-directory") == 0 && i + 1 < argc) {
			out->workdir = g_strdup(argv[++i]);
		} else if (g_str_has_prefix(a, "--title=")) {
			/* other terminals have it; FHI's title is its own, except with --pick */
			g_free(out->title);
			out->title = g_strdup(a + strlen("--title="));
		} else if ((strcmp(a, "-T") == 0 || strcmp(a, "-t") == 0 || strcmp(a, "--title") == 0) && i + 1 < argc) {
			g_free(out->title);
			out->title = g_strdup(argv[++i]);
		} else if ((strcmp(a, "-e") == 0 || strcmp(a, "-x") == 0 || strcmp(a, "--execute") == 0) && i + 1 < argc) {
			out->command = g_strdupv(argv + i + 1);
			break;   /* everything after it belongs to the command */
		} else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
			usage();
			return FALSE;
		} else {
			bad = a;
		}
		if (bad) {
			g_printerr("FHI: unknown or incomplete option %s (see FHI --help)\n", bad);
			*status = 2;
			return FALSE;
		}
	}
	const char *mistake = pick_mistake(out);
	if (mistake) {
		g_printerr("FHI: %s\n", mistake);
		*status = 2;
		return FALSE;
	}
	g_ptr_array_add(uris, NULL);
	out->uris = (char **)g_ptr_array_free(uris, FALSE);
	if (out->pick && out->workdir == NULL) out->workdir = g_get_current_dir();
	if (out->workdir) {   /* relative to where we were started */
		char *abs = g_canonicalize_filename(out->workdir, NULL);
		g_free(out->workdir);
		out->workdir = abs;
	}

	/* `-e "htop -d 5"`: one argument that is really a command line */
	if (out->command && out->command[1] == NULL && strchr(out->command[0], ' ')) {
		char *found = g_find_program_in_path(out->command[0]);
		if (found == NULL) {
			char *line = out->command[0];
			g_free(out->command);
			out->command = g_new0(char *, 4);
			out->command[0] = g_strdup("/bin/sh");
			out->command[1] = g_strdup("-c");
			out->command[2] = line;
		}
		g_free(found);
	}

	const char *token = g_getenv("XDG_ACTIVATION_TOKEN");
	if (token == NULL) token = g_getenv("DESKTOP_STARTUP_ID");
	out->token = g_strdup(token ? token : "");
	return TRUE;
}

/* ---- which folder to show ------------------------------------------------- */

static void
show_free(gpointer p)
{
	FhiShow *s = p;
	g_free(s->dir);
	g_ptr_array_unref(s->names);
	g_clear_object(&s->remote);
	g_free(s);
}

static FhiShow *
show_for(GPtrArray *list, char *dir /* taken */, GFile *remote)
{
	for (guint i = 0; dir && i < list->len; i++) {
		FhiShow *s = list->pdata[i];
		if (g_strcmp0(s->dir, dir) == 0) {
			g_free(dir);
			return s;
		}
	}
	if (list->len >= MAX_FOLDERS) {
		g_free(dir);
		return NULL;
	}
	FhiShow *s = g_new0(FhiShow, 1);
	s->dir = dir;
	s->names = g_ptr_array_new_with_free_func(g_free);
	s->remote = remote ? g_object_ref(remote) : NULL;
	g_ptr_array_add(list, s);
	return s;
}

GPtrArray *
fhi_calls_group(const char *const *uris, gboolean select)
{
	GPtrArray *list = g_ptr_array_new_with_free_func(show_free);
	for (; uris && *uris; uris++) {
		GFile *f = g_file_new_for_uri(*uris);
		char *path = NULL;
		gboolean trash = g_file_has_uri_scheme(f, "trash");
		if (trash)
			path = g_build_filename(g_get_user_data_dir(), "Trash", "files", NULL);
		else
			path = g_file_get_path(f);   /* mounted shares and phones have one too (gvfs-fuse) */

		if (path == NULL) {
			show_for(list, NULL, f);
		} else if ((!select || trash) && g_file_test(path, G_FILE_TEST_IS_DIR)) {
			show_for(list, g_strdup(path), NULL);
		} else if (strcmp(path, "/") == 0) {
			show_for(list, g_strdup("/"), NULL);
		} else {
			/* in its folder; if that is gone too (a download that was moved), the closest one left */
			char *dir = g_path_get_dirname(path);
			gboolean moved = FALSE;
			while (!g_file_test(dir, G_FILE_TEST_IS_DIR) && strcmp(dir, "/") != 0) {
				char *up = g_path_get_dirname(dir);
				g_free(dir);
				dir = up;
				moved = TRUE;
			}
			FhiShow *s = show_for(list, dir, NULL);
			if (s && !moved) g_ptr_array_add(s->names, g_path_get_basename(path));
		}
		g_free(path);
		g_object_unref(f);
	}
	return list;
}

/* ---- one FHI to another --------------------------------------------------- */

gboolean
fhi_calls_hand_over(const FhiArgs *args)
{
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (bus == NULL) return FALSE;
	GVariant *params = args->run_app ? g_variant_new("(s^ass)", args->run_app, args->uris, args->token)
	                                 : g_variant_new("(^asbs)", args->uris, args->select, args->token);
	GVariant *r = g_dbus_connection_call_sync(bus, WIN_NAME, WIN_PATH, WIN_NAME, args->run_app ? "Run" : "Open", params, NULL,
	    G_DBUS_CALL_FLAGS_NO_AUTO_START, 3000, NULL, NULL);
	g_object_unref(bus);
	if (r == NULL) return FALSE;   /* no window (or a stuck one) */
	g_variant_unref(r);
	return TRUE;
}

static const char win_xml[] =
	"<node><interface name='" WIN_NAME "'>"
	"<method name='Open'><arg type='as' direction='in'/><arg type='b' direction='in'/><arg type='s' direction='in'/></method>"
	/* only the name of an app: which command that is, is in the user's own files */
	"<method name='Run'><arg type='s' direction='in'/><arg type='as' direction='in'/><arg type='s' direction='in'/></method>"
	"</interface></node>";

static FhiOpenFunc open_func;
static FhiRunFunc run_func;
static gpointer open_data;
static gboolean listening;

static void
on_win_call(GDBusConnection *bus, const char *sender, const char *path, const char *iface, const char *method,
            GVariant *params, GDBusMethodInvocation *inv, gpointer user_data)
{
	const char **uris = NULL;
	gboolean select = FALSE;
	const char *token = NULL, *app = NULL;
	if (strcmp(method, "Run") == 0) {
		g_variant_get(params, "(&s^a&s&s)", &app, &uris, &token);
		run_func(app, uris, token, open_data);
	} else {
		g_variant_get(params, "(^a&sb&s)", &uris, &select, &token);
		open_func(uris, select, token, open_data);
	}
	g_free(uris);
	g_dbus_method_invocation_return_value(inv, NULL);
}

void
fhi_calls_listen(FhiOpenFunc open, FhiRunFunc run, gpointer data)
{
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (bus == NULL) return;   /* no session bus: every launch gets its own window */
	open_func = open;
	run_func = run;
	open_data = data;
	GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(win_xml, NULL);
	static const GDBusInterfaceVTable vtable = { on_win_call, NULL, NULL, { 0 } };
	listening = g_dbus_connection_register_object(bus, WIN_PATH, node->interfaces[0], &vtable, NULL, NULL, NULL) != 0;
	g_dbus_node_info_unref(node);   /* the connection keeps the interface */
	g_object_unref(bus);            /* GIO keeps the shared session connection */
	fhi_calls_claim();
}

/*
 * Every FHI asks for the same name on the bus, with "may be replaced" + "replace whoever has it"
 * (1 | 2). The bus puts the one that lost it in a queue and gives it back when the new owner quits,
 * so the name always belongs to the window that was used last.
 */
void
fhi_calls_claim(void)
{
	if (!listening) return;
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (bus == NULL) return;
	g_dbus_connection_call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
	    "RequestName", g_variant_new("(su)", WIN_NAME, 1u | 2u), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
	g_object_unref(bus);
}

/* ---- org.freedesktop.FileManager1 ------------------------------------------ */

static const char fm_xml[] =
	"<node><interface name='" FM_NAME "'>"
	"<method name='ShowFolders'><arg name='URIs' type='as' direction='in'/><arg name='StartupId' type='s' direction='in'/></method>"
	"<method name='ShowItems'><arg name='URIs' type='as' direction='in'/><arg name='StartupId' type='s' direction='in'/></method>"
	"<method name='ShowItemProperties'><arg name='URIs' type='as' direction='in'/><arg name='StartupId' type='s' direction='in'/></method>"
	"</interface></node>";

typedef struct {
	GMainLoop *loop;
	gboolean had_name;
} Service;

/* Start `FHI [--select] -- URIs`: it finds the open window, or becomes one */
static void
on_fm_call(GDBusConnection *bus, const char *sender, const char *path, const char *iface, const char *method,
           GVariant *params, GDBusMethodInvocation *inv, gpointer user_data)
{
	const char **uris = NULL;
	const char *token = NULL;
	g_variant_get(params, "(^a&s&s)", &uris, &token);

	char *self = g_file_read_link("/proc/self/exe", NULL);
	if (self && g_str_has_suffix(self, " (deleted)"))   /* FHI was updated while we ran */
		self[strlen(self) - strlen(" (deleted)")] = '\0';
	GPtrArray *argv = g_ptr_array_new();
	g_ptr_array_add(argv, self ? self : "FHI");
	if (strcmp(method, "ShowFolders") != 0) g_ptr_array_add(argv, "--select");
	g_ptr_array_add(argv, "--");
	for (const char **u = uris; *u; u++) g_ptr_array_add(argv, (char *)*u);
	g_ptr_array_add(argv, NULL);

	char **env = g_get_environ();
	if (token[0]) {
		env = g_environ_setenv(env, "XDG_ACTIVATION_TOKEN", token, TRUE);
		env = g_environ_setenv(env, "DESKTOP_STARTUP_ID", token, TRUE);
	}
	GError *error = NULL;
	if (uris[0] == NULL) {
		g_dbus_method_invocation_return_value(inv, NULL);
	} else if (g_spawn_async(g_get_home_dir(), (char **)argv->pdata, env, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &error)) {
		g_dbus_method_invocation_return_value(inv, NULL);
	} else {
		g_dbus_method_invocation_take_error(inv, error);
	}
	g_strfreev(env);
	g_ptr_array_unref(argv);
	g_free(self);
	g_free(uris);
}

static void
on_fm_acquired(GDBusConnection *bus, const char *name, gpointer user_data)
{
	((Service *)user_data)->had_name = TRUE;
}

static void
on_fm_lost(GDBusConnection *bus, const char *name, gpointer user_data)
{
	Service *s = user_data;
	if (!s->had_name) g_printerr("FHI: another file manager answers %s\n", name);
	g_main_loop_quit(s->loop);
}

int
fhi_calls_serve(void)
{
	GError *error = NULL;
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
	if (bus == NULL) {
		g_printerr("FHI: %s\n", error->message);
		return 1;
	}
	Service s = { g_main_loop_new(NULL, FALSE), FALSE };
	GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(fm_xml, NULL);
	static const GDBusInterfaceVTable vtable = { on_fm_call, NULL, NULL, { 0 } };
	g_dbus_connection_register_object(bus, FM_PATH, node->interfaces[0], &vtable, NULL, NULL, NULL);
	/* DO_NOT_QUEUE: if someone holds on to it, say so and end instead of lurking */
	g_bus_own_name_on_connection(bus, FM_NAME,
	    G_BUS_NAME_OWNER_FLAGS_REPLACE | G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT | G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
	    on_fm_acquired, on_fm_lost, &s, NULL);
	g_main_loop_run(s.loop);
	return s.had_name ? 0 : 1;
}
