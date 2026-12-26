/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include <gtk/gtk.h>
#include <vte/vte.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h> /* tcgetpgrp() */
#include <stdio.h>
#include <glib/gstdio.h>
#include "preview.h"
#include "filetype.h"
#include "gitinfo.h"
#include "sshinfo.h"
#include "llmcli.h"
#include "tmuxinfo.h"
#include <signal.h>
#include "theme.h"
#include "filecalls.h"
#include "fileops.h"
#include "archive.h"
#include "thumb.h"
#include "sedinfo.h"
#include "editors.h"
#include "apps.h"
#include "links.h"
#include <strings.h>

/* Sort modes. For size / dates the "normal" direction is largest / newest first. */
enum { SORT_NAME, SORT_SIZE, SORT_MODIFIED, SORT_CREATED, SORT_TYPE, SORT_COUNT };
static const char *const sort_name[SORT_COUNT] = { "Name", "Size", "Modified", "Created", "Type" };
static const char *const sort_dir_text[SORT_COUNT][2] = {
	{ "A to Z", "Z to A" }, { "largest first", "smallest first" },
	{ "newest first", "oldest first" }, { "newest first", "oldest first" },
	{ "A to Z", "Z to A" },
};

/* What to do with files starting with ".": the order is that of the menu */
enum { HIDDEN_SHOW, HIDDEN_GROUP, HIDDEN_HIDE, HIDDEN_COUNT };
static const char *const hidden_id[] = { "show", "group", "hide" };   /* in settings.ini */
static const char *const hidden_name[] = { "Show", "Group system files", "Hide", NULL };

/* Everything the hamburger menu can change. Saved in ~/.config/fhi/settings.ini */
typedef struct {
	FhiTheme theme;             /* colors, scheme, corners, opacity (see theme.h) */
	int hidden_mode;            /* HIDDEN_*: files starting with "." */
	gboolean info_type, info_size, info_created, info_accessed;
	gboolean thumbs;            /* preview the highlighted image or video in the list */
	gboolean info_wrap;         /* wrap the info bar instead of cutting it off */
	int info_font;              /* font size of the info bar, in points */
	int sort_mode;              /* SORT_* */
	gboolean sort_reverse;
	gboolean folders_first;
	char *term_font;            /* terminal font from settings.ini ("term_font"), NULL = default */
} Settings;

/*
 * Everything the callbacks need to share. GTK callbacks only receive ONE
 * user_data pointer, so we bundle our variables in a struct and pass a pointer
 * to it. activate() creates one of these and hands it to every callback.
 */
typedef struct {
	GtkWidget *window;
	GtkWidget *terminal;
	GtkWidget *list_view;            /* the file list (left panel) */
	GtkDirectoryList *dir_list;      /* the folder the list is showing */
	GtkSingleSelection *selection;   /* which row is highlighted */
	GPid shell_pid;                  /* process id of zsh in the current tab, 0 until it started */
	GtkWidget *notebook;             /* the tabs; every page is a VteTerminal, st->terminal is the shown one */

	/* --- tmux in the terminal: the file list follows the pane that has focus --- */
	pid_t tmux_client;               /* the tmux client these belong to, 0 = tmux is not in front */
	pid_t tmux_pane_pid;             /* first process of the active pane (its shell) */
	char *tmux_tty;                  /* the pane's terminal, NULL until the first answer */
	char *tmux_path;                 /* the pane's folder */
	gboolean tmux_fhi;               /* the pane's shell has FHI's zsh hooks */

	/* --- command preview (highlighting files the typed command affects) --- */
	GListStore *ghosts;              /* fake rows for files that do not exist yet */
	GListStore *peeks;               /* rows of opened ("peeked") folders, shown indented */
	GHashTable *expanded;            /* paths of the folders that are peeked open (a set) */
	GHashTable *peek_info;           /* path -> GFileInfo of a peeked folder's own row, for sorting */
	GHashTable *roles;               /* file name -> FhiRole, for the highlighting */
	GHashTable *bound_rows;          /* the row widgets currently on screen */
	char *last_buffer;               /* the last command line text we received */
	GPtrArray *names_cache;          /* NULL-terminated names of the listed files; NULL = rebuild (see update_preview) */
	GHashTable *notes;               /* path -> what is shown behind the name: "→ b.txt", "3 lines" */
	GtkWidget *warn_label;           /* "Overwrites a.txt", under the list */
	GtkWidget *sed_label;            /* the first lines a typed sed changes */
	char *sed_key;                   /* the sed command the preview is of, NULL = none */
	FhiSedJob *sed_job;              /* waiting for sed_timer */
	guint sed_timer;
	GCancellable *sed_cancel;
	char *sed_text;                  /* for sed_label */
	GHashTable *sed_notes;           /* path -> note, from sed */
	char *ghost_key;                 /* names of the current ghosts, to spot changes */
	guint preview_idle;              /* id of a scheduled update_preview(), 0 if none */
	guint resync_timer;              /* id of a scheduled resync_directory(), 0 if none */
	gboolean resync_busy, resync_again;   /* a thread is reading the folder / asked again meanwhile */

	/* --- hamburger menu --- */
	Settings cfg;
	gboolean system_dark;            /* the system's dark-theme setting at startup */
	GtkCssProvider *css;             /* rebuilt whenever a theme setting changes */
	GtkFilter *hidden_filter;        /* hides dotfiles (cfg.hidden_mode), and what the closed group holds */

	/* --- "System files": the constant dotfiles of the home folder as one row --- */
	GHashTable *system_names;        /* the names that belong in it (a set), see system-files */
	GListStore *group_store;         /* holds group_row while there is something to group */
	GFileInfo *group_row;            /* the row itself; it is no file, so row_path() is NULL */
	gboolean group_active;           /* the list shows the home folder, and groups */
	gboolean group_open;
	GtkWidget *info_label;           /* the file info bar under the list */
	GCancellable *dirsize_cancel;    /* running folder size calculation, if any */
	char *dirsize_path;              /* folder whose size dirsize_bytes holds (NULL = none) */
	guint64 dirsize_bytes;
	guint64 dirsize_files;
	GtkWidget *menu_button;          /* toggle button in the title bar */
	GtkWidget *menu_layer;           /* the menu panel + click-away area, over the window */
	GtkWidget *menu_stack;
	GtkWidget *menu_first;           /* first button of the main page, gets focus on open */
	GtkWidget *left_panel;           /* the file list side: dimmed when an unsupported shell runs */
	GtkWidget *unsupported_label;    /* "bash is not supported", over the panel */
	char *unsupported_shell;         /* name of that shell, NULL while all is fine */
	FhiSsh *ssh;                     /* the ssh session in front of the terminal, NULL if none */
	GtkWidget *ssh_card;             /* session info, over the dimmed panel */

	/* --- AI assistant in the terminal (claude, codex, aider...), see llmcli.c --- */
	const FhiLlmTool *llm;           /* the assistant in front of the terminal, NULL if none */
	pid_t llm_pid;
	FhiLlmWatch *llm_watch;          /* looks for files it creates or edits */
	GHashTable *marked;              /* full paths of the files marked with Space (a set) */
	GtkWidget *mark_label;           /* "3 selected" under the list */
	GHashTable *llm_act;             /* path (relative to the list's folder) -> LlmAct, shown as lit rows */
	guint llm_tick;
	GtkWidget *llm_label;            /* "Claude Code" under the list while one runs */
	GtkWidget *last_pane;            /* list or terminal: where focus goes after the menu closes */
	GtkWidget *font_btn;             /* terminal font chooser */
	/* theme page widgets, kept so they can follow the settings (see theme_sync_widgets) */
	GtkWidget *scheme_dd;
	GtkWidget *theme_dd;
	GtkWidget *opt_btn[TC_COUNT];    /* one color button per theme color */
	GtkWidget *opt_clear[TC_COUNT];  /* "follow the system" button next to it (NULL if none) */
	GtkWidget *pal_switch, *pal_box, *pal_btn[FHI_PALETTE_SIZE];
	GtkWidget *radius_scale, *radius_clear, *opacity_scale;
	GtkWidget *radius_label, *opacity_label;   /* "Corners 12 px", "Opacity 85%" */
	GtkWidget *theme_entry;          /* name for "Save as theme" */
	GtkStringList *theme_names;      /* what theme_dd shows */
	GPtrArray *themes;               /* FhiThemeInfo*, same order as theme_names (after "Default") */
	char *theme_id;                  /* the theme chosen in theme_dd, NULL = none */
	gboolean syncing;                /* TRUE while we set widgets ourselves: their signals are ignored */
	guint save_timer;                /* pending save_settings() after a slider moved */
	GtkCssProvider *user_css;        /* ~/.config/fhi/user.css, loaded last */
	GFileMonitor *user_css_mon;      /* reloads it when it is saved */

	/* --- sorting and filtering --- */
	GtkSorter *sorter;
	FhiFilter *filter;               /* from the filter box, NULL = show everything */
	GtkWidget *filter_entry;
	GtkWidget *filter_bar;           /* holds filter_entry; hidden until you type */
	GtkWidget *sort_label;           /* faint "Size ↓" text, only shown when not the default sort */
	GtkWidget *sort_dd;              /* sorting page widgets, so the keyboard can drive them */
	GtkWidget *reverse_switch;

	/* --- file manager: showing files for other programs, file operations --- */
	char *pick_dir;                  /* "show these files in this folder": highlighted once the list has loaded */
	GHashTable *pick_names;          /* their names (a set), shown even if hidden; NULL = none */
	gint64 pick_until;               /* after this moment a reloaded list is left alone */
	gboolean pick_applied;           /* done for the list as it is now */
	GPtrArray *undo;                 /* Undo*, the newest last */
	GtkWidget *status_label;         /* "Moved 2 files to the trash", for a few seconds */
	guint status_timer;
	GtkWidget *drop_row;             /* the folder row a dragged file hovers over */
	GtkWidget *places_box;           /* the Places page of the menu */
	GVolumeMonitor *volumes;         /* drives and phones; made when Places is first opened */
	GtkWidget *server_entry;

	/* --- archives, see archive.c --- */
	GHashTable *archives;            /* path -> Archive: the listings of the opened ones */
	GHashTable *archives_busy;       /* paths being listed right now (a set) */
	GCancellable *archive_cancel;    /* stops those when the folder changes */
	char *archive_line;              /* the extract command we typed last */

	/* --- preview of the image or video that is highlighted, or under the mouse --- */
	char *thumb_path;                /* the file whose row shows one, NULL = none */
	GdkTexture *thumb_tex;           /* the preview itself */
	char *thumb_want;                /* the file that should get one next, NULL = none */
	guint thumb_timer;               /* pending thumb_start() */
	GCancellable *thumb_cancel;      /* the one being made */
	GHashTable *thumb_cache;         /* path -> Thumb */
	gboolean thumb_mouse;            /* the mouse is what is being used in the list, not the keyboard */
	double thumb_x, thumb_y;         /* where the mouse was */

	FhiArgs *picker;                 /* `FHI --pick`: Enter on a file selects it and ends FHI; NULL = normal FHI */
	guint picker_filter;             /* which of picker->filters is active */
	GtkWidget *picker_filter_label;  /* its name */
	GtkWidget *picker_entry;         /* --save: the name of the file */
} State;

static void tab_close_later(State *st, GtkWidget *terminal);
static void show_status(State *st, const char *text);
static void pick_forget(State *st);
static void select_row(State *st, guint pos);
static void thumb_row_update(State *st, GtkWidget *box);
static void ask_first(State *st, const char *question, const char *yes, GCallback func, gpointer data, GDestroyNotify free_data);
static gboolean list_has_focus(State *st);

static void
child_ready(VteTerminal *terminal, GPid pid, GError *error, gpointer user_data)
{
	State *st = user_data;
	if (error) {
		g_printerr("failed to spawn shell: %s\n", error->message);
		g_clear_error(&error);
	}
	if (pid == -1) {
		tab_close_later(st, GTK_WIDGET(terminal));
		return;
	}
	/* remember zsh's PID (see shell_is_foreground()); every tab has its own */
	g_object_set_data(G_OBJECT(terminal), "fhi-shell-pid", GINT_TO_POINTER(pid));
	if (GTK_WIDGET(terminal) == st->terminal) st->shell_pid = pid;
}

/* The shell of a tab ended (`exit`, Ctrl+D): close that tab, or the window if it was the last */
static void
child_exited(VteTerminal *terminal, int status, gpointer user_data)
{
	tab_close_later(user_data, GTK_WIDGET(terminal));
}


/* What we ask the file system about every file (the list and peeked folders) */
#define FHI_ATTRS "standard::name,standard::display-name,standard::icon,standard::type,standard::size,time::modified,time::created"

/* ======================================================================== */
/* Folder peeking                                                             */
/*                                                                            */
/* Right arrow opens the highlighted folder INSIDE the list, indented, without */
/* changing directory; Left arrow closes it. The opened rows live in their own */
/* model (st->peeks) next to the real files. Each peeked row carries extra     */
/* attributes: "fhi::depth" (indent level), "fhi::parent" (path of the folder  */
/* it is in) and "fhi::path" (its own full path).                             */
/* ======================================================================== */

static guint
row_depth(GFileInfo *info)
{
	return g_file_info_has_attribute(info, "fhi::depth")
	       ? g_file_info_get_attribute_uint32(info, "fhi::depth") : 0;
}

/* Full path of the file a row stands for (new string, free it); NULL for what is not a file that
 * can be used: ghosts, and what is inside an archive */
static char *
row_path(GFileInfo *info)
{
	if (g_file_info_get_attribute_boolean(info, "fhi::ghost") ||
	    g_file_info_has_attribute(info, "fhi::archive")) return NULL;
	const char *p = g_file_info_get_attribute_string(info, "fhi::path");
	if (p) return g_strdup(p);
	GFile *file = G_FILE(g_file_info_get_attribute_object(info, "standard::file"));
	return file ? g_file_get_path(file) : NULL;
}

/* The same, but inside an archive too ("/home/me/a.zip/src/main.c"): only to find rows by */
static char *
peek_path(GFileInfo *info)
{
	if (g_file_info_has_attribute(info, "fhi::archive"))
		return g_strdup(g_file_info_get_attribute_string(info, "fhi::path"));
	return row_path(info);
}

/* Name that tells two siblings apart: the plain name at top level, the full path inside a peeked folder */
static const char *
row_key(GFileInfo *info)
{
	const char *p = g_file_info_get_attribute_string(info, "fhi::path");
	return p ? p : g_file_info_get_name(info);
}

#define PEEK_MAX_DEPTH 24

/* Does this row belong in "System files"? Only the files themselves, not what is in an opened folder */
static gboolean
in_system_group(State *st, GFileInfo *info)
{
	return st->group_active && info != st->group_row &&
	       !g_file_info_has_attribute(info, "fhi::parent") && !g_file_info_get_attribute_boolean(info, "fhi::ghost") &&
	       g_hash_table_contains(st->system_names, g_file_info_get_name(info));
}

/* The folders a row sits in (and "System files"), outermost first, ending with the row itself. Returns the length. */
static int
row_chain(State *st, GFileInfo *row, GFileInfo **chain)
{
	GFileInfo *tmp[PEEK_MAX_DEPTH];
	int n = 0;
	GFileInfo *cur = row;
	while (cur != NULL && n < PEEK_MAX_DEPTH) {
		tmp[n++] = cur;
		const char *parent = g_file_info_get_attribute_string(cur, "fhi::parent");
		if (parent == NULL) {
			if (n < PEEK_MAX_DEPTH && in_system_group(st, cur)) tmp[n++] = st->group_row;
			break;
		}
		cur = g_hash_table_lookup(st->peek_info, parent);
	}
	for (int i = 0; i < n; i++) chain[i] = tmp[n - 1 - i];
	return n;
}

/* Is the row somewhere in "System files", itself or the opened folder it is in? */
static gboolean
under_system_group(State *st, GFileInfo *info)
{
	if (!st->group_active) return FALSE;
	GFileInfo *chain[PEEK_MAX_DEPTH];
	int n = row_chain(st, info, chain);
	return n > 1 && chain[0] == st->group_row;
}

static void
row_indent_update(State *st, GtkWidget *box, GFileInfo *info)
{
	gtk_widget_set_margin_start(box, (row_depth(info) + under_system_group(st, info)) * 18);
}

/* The CSS classes used to color a row, indexed by FhiRole (see style in activate) */
static const char *const role_class[] = {
	NULL, "fhi-touch", "fhi-create", "fhi-dest", "fhi-overwrite", "fhi-remove"
};

/* A file an AI assistant just created or edited; the row stays lit for a few seconds */
typedef struct {
	gint64 time;        /* g_get_monotonic_time() of the last change */
	gboolean created;
} LlmAct;

#define LLM_LIT_SECONDS 12

/* Path of the folder the list shows (new string, free it), NULL if unknown */
static char *
list_dir_path(State *st)
{
	GFile *dir = gtk_directory_list_get_file(st->dir_list);   /* not ours */
	return dir ? g_file_get_path(dir) : NULL;
}

/* The assistant's activity on the file a row shows, NULL if none. */
static const LlmAct *
row_llm_act(State *st, GtkWidget *box)
{
	if (g_hash_table_size(st->llm_act) == 0) return NULL;
	const char *name = g_object_get_data(G_OBJECT(box), "fhi-name");
	if (name) return g_hash_table_lookup(st->llm_act, name);

	/* a row inside a peeked folder: its key is the path below the list's folder */
	const char *path = g_object_get_data(G_OBJECT(box), "fhi-path");
	if (path == NULL) return NULL;
	const LlmAct *act = NULL;
	char *dir = list_dir_path(st);
	if (dir && g_str_has_prefix(path, dir) && path[strlen(dir)] == '/')
		act = g_hash_table_lookup(st->llm_act, path + strlen(dir) + 1);
	g_free(dir);
	return act;
}

/* The name, with what the typed command does to it behind it: "a.txt  → b.txt" */
static void
row_note_update(State *st, GtkWidget *box)
{
	GFileInfo *info = g_object_get_data(G_OBJECT(box), "fhi-info");
	const char *path = g_object_get_data(G_OBJECT(box), "fhi-path");
	const char *note = path ? g_hash_table_lookup(st->notes, path) : NULL;
	if (info == NULL || g_strcmp0(note, g_object_get_data(G_OBJECT(box), "fhi-note")) == 0) return;
	g_object_set_data_full(G_OBJECT(box), "fhi-note", g_strdup(note), g_free);
	GtkWidget *label = gtk_widget_get_next_sibling(gtk_widget_get_first_child(box));
	if (note == NULL) {
		gtk_label_set_text(GTK_LABEL(label), g_file_info_get_display_name(info));
		return;
	}
	char *valid = g_utf8_make_valid(note, -1);
	char *markup = g_markup_printf_escaped("%s  <span alpha=\"70%%\"><i>%s</i></span>", g_file_info_get_display_name(info), valid);
	gtk_label_set_markup(GTK_LABEL(label), markup);
	g_free(markup);
	g_free(valid);
}

/* The closed group stands for its files: the strongest thing the typed command does to one of them,
 * so that `rm -r .config` is red here too. */
static FhiRole
group_role(State *st)
{
	FhiRole role = FHI_ROLE_NONE;
	GHashTableIter it;
	gpointer name, value;
	g_hash_table_iter_init(&it, st->roles);
	while (g_hash_table_iter_next(&it, &name, &value))
		if ((FhiRole)GPOINTER_TO_INT(value) > role && g_hash_table_contains(st->system_names, name))
			role = GPOINTER_TO_INT(value);
	return role;
}

/* Give one row the color that matches what the typed command does to its file. */
static void
apply_row_style(State *st, GtkWidget *box)
{
	row_note_update(st, box);
	for (guint i = 1; i < G_N_ELEMENTS(role_class); i++)
		gtk_widget_remove_css_class(box, role_class[i]);
	gtk_widget_remove_css_class(box, "fhi-llm-new");
	gtk_widget_remove_css_class(box, "fhi-llm-mod");
	gtk_widget_remove_css_class(box, "fhi-marked");

	const char *own_path = g_object_get_data(G_OBJECT(box), "fhi-path");
	if (own_path && g_hash_table_size(st->marked) > 0 && g_hash_table_contains(st->marked, own_path))
		gtk_widget_add_css_class(box, "fhi-marked");   /* on top of any other color */

	const char *name = g_object_get_data(G_OBJECT(box), "fhi-name");
	FhiRole role = name ? GPOINTER_TO_INT(g_hash_table_lookup(st->roles, name)) : FHI_ROLE_NONE;
	if (g_object_get_data(G_OBJECT(box), "fhi-info") == st->group_row && !st->group_open) role = group_role(st);
	if (role != FHI_ROLE_NONE) {   /* what the typed command does wins over the assistant's work */
		gtk_widget_add_css_class(box, role_class[role]);
		return;
	}
	const LlmAct *act = row_llm_act(st, box);
	if (act) gtk_widget_add_css_class(box, act->created ? "fhi-llm-new" : "fhi-llm-mod");
}

static void
refresh_all_rows(State *st)
{
	GHashTableIter it;
	gpointer box;
	g_hash_table_iter_init(&it, st->bound_rows);
	while (g_hash_table_iter_next(&it, &box, NULL)) apply_row_style(st, box);
}

/* ---- marking files (Space) ------------------------------------------------ */

static int
cmp_strings(gconstpointer a, gconstpointer b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The marked files that still exist, sorted (new array of new strings; may be empty) */
static GPtrArray *
marked_paths(State *st)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	GHashTableIter it;
	gpointer key;
	g_hash_table_iter_init(&it, st->marked);
	while (g_hash_table_iter_next(&it, &key, NULL))
		if (g_file_test(key, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK)) g_ptr_array_add(out, g_strdup(key));
	g_ptr_array_sort(out, cmp_strings);
	return out;
}

/* The set of marks changed: recolor the rows and update the counter */
static void
marks_changed(State *st)
{
	guint n = g_hash_table_size(st->marked);
	if (n > 0) {
		char *text = g_strdup_printf("%u selected", n);
		gtk_label_set_text(GTK_LABEL(st->mark_label), text);
		g_free(text);
	}
	gtk_widget_set_visible(st->mark_label, n > 0);
	refresh_all_rows(st);
}

static void
marks_clear(State *st)
{
	if (g_hash_table_size(st->marked) == 0) return;
	g_hash_table_remove_all(st->marked);
	marks_changed(st);
}

/* Is this row's file marked? */
static gboolean
info_is_marked(State *st, GFileInfo *info)
{
	char *path = row_path(info);
	gboolean yes = path && g_hash_table_contains(st->marked, path);
	g_free(path);
	return yes;
}

/* `FHI --pick` is for one file, unless it was started with --multiple */
static gboolean
marks_allowed(State *st)
{
	return st->picker == NULL || st->picker->multiple;
}

/* Can this file be marked? With `FHI --pick` folders are only there to go into; with --directory, files to look at. */
static gboolean
can_mark(State *st, const char *path)
{
	return marks_allowed(st) && (st->picker == NULL || g_file_test(path, G_FILE_TEST_IS_DIR) == st->picker->directory);
}

/* Space: mark or unmark the highlighted file and step down to the next one */
static void
toggle_mark_selected(State *st)
{
	GFileInfo *info = gtk_single_selection_get_selected_item(st->selection);   /* not ours */
	if (info == NULL) return;
	char *path = row_path(info);   /* NULL for a ghost row */
	if (path == NULL) return;
	if (!g_hash_table_remove(st->marked, path) && can_mark(st, path)) g_hash_table_add(st->marked, g_strdup(path));
	g_free(path);
	marks_changed(st);

	guint pos = gtk_single_selection_get_selected(st->selection);
	if (pos + 1 < g_list_model_get_n_items(G_LIST_MODEL(st->selection)))
		select_row(st, pos + 1);
}

/* Ctrl+A: mark everything the list shows (or unmark all if everything already is) */
static void
mark_all_visible(State *st)
{
	GListModel *m = G_LIST_MODEL(st->selection);
	guint n = g_list_model_get_n_items(m);
	gboolean all = TRUE;
	for (guint i = 0; i < n && all; i++) {
		GFileInfo *info = g_list_model_get_item(m, i);
		char *path = row_path(info);
		if (path && can_mark(st, path) && !g_hash_table_contains(st->marked, path)) all = FALSE;
		g_free(path);
		g_object_unref(info);
	}
	for (guint i = 0; i < n; i++) {
		GFileInfo *info = g_list_model_get_item(m, i);
		char *path = row_path(info);
		if (path && can_mark(st, path)) {
			if (all) g_hash_table_remove(st->marked, path);
			else g_hash_table_add(st->marked, g_strdup(path));   /* the set keeps a path it has */
		}
		g_free(path);
		g_object_unref(info);
	}
	marks_changed(st);
}

/*
 * Dragging a row out of the window (to a browser, Discord, a file manager...).
 * We offer the file as a GdkFileList, which GTK turns into the standard
 * "text/uri-list" other apps understand. The row widget is reused for different
 * files, so we look up which file it shows at the moment the drag starts.
 */
static GdkContentProvider *
on_drag_prepare(GtkDragSource *source, double x, double y, gpointer user_data)
{
	GtkWidget *box = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(source));
	GFileInfo *info = g_object_get_data(G_OBJECT(box), "fhi-info");
	if (info == NULL || g_file_info_get_attribute_boolean(info, "fhi::ghost")) return NULL;   /* nothing to drag */
	GFile *file = G_FILE(g_file_info_get_attribute_object(info, "standard::file"));
	if (file == NULL) return NULL;

	/*
	 * Like a file manager: with files marked, the drag carries ALL of them. The highlighted row
	 * looks selected too (it is the blue one, usually the row after the last Space), so grabbing
	 * it joins the marked files; grabbing any other row drags just that row.
	 */
	State *st = user_data;
	GdkFileList *list = NULL;
	if (st && g_hash_table_size(st->marked) > 0 &&
	    (info_is_marked(st, info) || info == gtk_single_selection_get_selected_item(st->selection))) {
		GPtrArray *paths = marked_paths(st);
		char *own = row_path(info);
		if (own) {
			gboolean listed = FALSE;
			for (guint i = 0; i < paths->len && !listed; i++) listed = strcmp(paths->pdata[i], own) == 0;
			if (!listed) g_ptr_array_add(paths, own);
			else g_free(own);
		}
		GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
		for (guint i = 0; i < paths->len; i++) g_ptr_array_add(files, g_file_new_for_path(paths->pdata[i]));
		if (files->len > 1) {
			list = gdk_file_list_new_from_array((GFile **)files->pdata, files->len);
			g_object_set_data(G_OBJECT(source), "fhi-multi", GINT_TO_POINTER(1));   /* see on_drag_end */
			g_object_set_data(G_OBJECT(source), "fhi-cancelled", NULL);
		}
		g_ptr_array_unref(files);
		g_ptr_array_unref(paths);
	}
	if (list == NULL) {
		GFile *one[1] = { file };
		list = gdk_file_list_new_from_array(one, 1);
		g_object_set_data(G_OBJECT(source), "fhi-multi", NULL);
	}
	GdkContentProvider *provider = gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, list);
	g_boxed_free(GDK_TYPE_FILE_LIST, list);   /* not a GObject */
	return provider;
}

/* The drop did not happen (nobody took it, Esc): the marks stay so you can try again */
static gboolean
on_drag_cancel(GtkDragSource *source, GdkDrag *drag, GdkDragCancelReason reason, gpointer user_data)
{
	g_object_set_data(G_OBJECT(source), "fhi-cancelled", GINT_TO_POINTER(1));
	return FALSE;   /* GTK's own "snap back" animation */
}

/* A drag of several files was dropped: that is what the marks were for, so forget them */
static void
on_drag_end(GtkDragSource *source, GdkDrag *drag, gboolean delete_data, gpointer user_data)
{
	State *st = user_data;
	if (g_object_get_data(G_OBJECT(source), "fhi-multi") && !g_object_get_data(G_OBJECT(source), "fhi-cancelled")) {
		g_object_set_data(G_OBJECT(source), "fhi-multi", NULL);
		marks_clear(st);
	}
}

/* While dragging, the pointer carries a picture of the row */
static void
on_drag_begin(GtkDragSource *source, GdkDrag *drag, gpointer user_data)
{
	GtkWidget *box = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(source));
	GdkPaintable *paintable = gtk_widget_paintable_new(box);
	gtk_drag_source_set_icon(source, paintable, 0, 0);
	g_object_unref(paintable);
}

/* "setup": GTK needs an empty row. Called once per row WIDGET (they get reused). */
static void
setup_item(GtkSignalListItemFactory *factory, GtkListItem *item, gpointer user_data)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *icon = gtk_label_new(NULL);   /* a Nerd Font glyph, see filetype.c */
	GtkWidget *label = gtk_label_new(NULL);
	gtk_widget_add_css_class(icon, "fhi-icon");
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_add_css_class(box, "fhi-row");
	gtk_box_append(GTK_BOX(box), icon);
	gtk_box_append(GTK_BOX(box), label);

	GtkDragSource *drag = gtk_drag_source_new();
	/* MOVE is for dropping on a folder, here or in another file manager; whoever takes the
	 * files moves them. FHI itself never deletes the original when a drag ends. */
	gtk_drag_source_set_actions(drag, GDK_ACTION_COPY | GDK_ACTION_MOVE);
	g_signal_connect(drag, "prepare", G_CALLBACK(on_drag_prepare), user_data);
	g_signal_connect(drag, "drag-begin", G_CALLBACK(on_drag_begin), NULL);
	g_signal_connect(drag, "drag-cancel", G_CALLBACK(on_drag_cancel), NULL);
	g_signal_connect(drag, "drag-end", G_CALLBACK(on_drag_end), user_data);
	gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(drag));

	gtk_list_item_set_child(item, box);
}

/* (Re)draw the icon of a bound row: Nerd Font glyph, "open folder" while the folder is peeked open */
static void
update_row_icon(State *st, GtkWidget *box)
{
	GFileInfo *info = g_object_get_data(G_OBJECT(box), "fhi-info");
	GtkWidget *icon = gtk_widget_get_first_child(box);
	if (info == NULL) return;
	gboolean is_dir = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
	const char *color;
	const char *glyph = fhi_file_icon(g_file_info_get_name(info), is_dir, &color);
	if (info == st->group_row) glyph = st->group_open ? "\uf07c" : "\uf013";   /* open folder, cog */
	if (is_dir && g_hash_table_size(st->expanded) > 0) {
		char *path = peek_path(info);
		if (path && g_hash_table_contains(st->expanded, path)) glyph = "\uf07c";   /* open folder */
		g_free(path);
	}
	char *markup = g_markup_printf_escaped("<span foreground=\"%s\">%s</span>", color, glyph);
	gtk_label_set_markup(GTK_LABEL(icon), markup);
	g_free(markup);
}

/* "bind": a row widget now has to show this particular file. */
static void
bind_item(GtkSignalListItemFactory *factory, GtkListItem *item, gpointer user_data)
{
	State *st = user_data;
	GFileInfo *info = G_FILE_INFO(gtk_list_item_get_item(item));
	GtkWidget *box = gtk_list_item_get_child(item);
	GtkWidget *label = gtk_widget_get_last_child(box);

	gboolean peeked = g_file_info_has_attribute(info, "fhi::depth");
	g_object_set_data(G_OBJECT(box), "fhi-info", info);   /* borrowed: valid while the row is bound */
	update_row_icon(st, box);
	row_indent_update(st, box, info);
	gtk_label_set_text(GTK_LABEL(label), g_file_info_get_display_name(info));
	g_object_set_data(G_OBJECT(box), "fhi-note", NULL);

	/* Remember which file this row shows, and keep track of the row, so that
	 * update_preview() can recolor it later without GTK asking again. */
	g_object_set_data_full(G_OBJECT(box), "fhi-name",
	                       peeked || info == st->group_row ? NULL : g_strdup(g_file_info_get_name(info)),
	                       g_free);   /* peeked rows are never highlighted */
	g_object_set_data_full(G_OBJECT(box), "fhi-path", row_path(info), g_free);   /* NULL for ghosts */
	g_hash_table_add(st->bound_rows, box);

	if (g_file_info_get_attribute_boolean(info, "fhi::ghost"))
		gtk_widget_add_css_class(box, "fhi-ghost");
	else
		gtk_widget_remove_css_class(box, "fhi-ghost");
	if (g_file_info_has_attribute(info, "fhi::archive"))
		gtk_widget_add_css_class(box, "fhi-inarchive");
	else
		gtk_widget_remove_css_class(box, "fhi-inarchive");

	apply_row_style(st, box);
	thumb_row_update(st, box);
}

/* "unbind": the row widget is about to be reused for another file (or destroyed) */
static void
unbind_item(GtkSignalListItemFactory *factory, GtkListItem *item, gpointer user_data)
{
	State *st = user_data;
	GtkWidget *box = gtk_list_item_get_child(item);
	g_hash_table_remove(st->bound_rows, box);
	g_object_set_data(G_OBJECT(box), "fhi-path", NULL);
	thumb_row_update(st, box);   /* back to a plain row */
}

/* ======================================================================== */
/* Previews of images and videos                                              */
/*                                                                            */
/* The row of the highlighted file, or of the one under the mouse, grows to    */
/* three lines and shows a small picture at its right side (made in thumb.c).   */
/* ======================================================================== */

#define THUMB_LINES 3
#define THUMB_DELAY 120        /* ms to stay on a file before anything happens */
#define THUMB_CACHE_MAX 100

typedef struct {
	gint64 mtime;          /* of the file, to notice that it changed */
	gint64 size;
	GdkTexture *texture;   /* NULL: there is no preview of it */
} Thumb;

static void
thumb_free(gpointer p)
{
	Thumb *t = p;
	g_clear_object(&t->texture);
	g_free(t);
}

/* Show the preview in this row if it is the one that has it, else make it a plain row */
static void
thumb_row_update(State *st, GtkWidget *box)
{
	GtkWidget *label = gtk_widget_get_next_sibling(gtk_widget_get_first_child(box));
	GtkWidget *name = gtk_widget_get_next_sibling(label);   /* NULL in a plain row, like the picture */
	GtkWidget *pic = name ? gtk_widget_get_next_sibling(name) : NULL;
	const char *path = g_object_get_data(G_OBJECT(box), "fhi-path");
	gboolean show = st->thumb_tex != NULL && path && g_strcmp0(path, st->thumb_path) == 0;
	if (!show) {
		if (pic == NULL) return;
		gtk_box_remove(GTK_BOX(box), name);
		gtk_box_remove(GTK_BOX(box), pic);
		gtk_widget_set_visible(label, TRUE);
		gtk_widget_set_halign(box, GTK_ALIGN_FILL);
		gtk_widget_set_size_request(box, -1, -1);
		return;
	}

	/* As wide as the panel, even if a long name elsewhere makes the list wider than that:
	 * the picture has to be in sight. */
	GtkAdjustment *h = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(st->list_view));
	double x = 0, y = 0;
	gtk_widget_translate_coordinates(box, st->list_view, 0, 0, &x, &y);
	int margin = gtk_widget_get_margin_start(box);
	int pad = CLAMP((int)(x + gtk_adjustment_get_value(h)) - margin, 8, 40);   /* the row's own space, same on both sides */
	int width = MAX((int)gtk_adjustment_get_page_size(h) - margin - 2 * pad, 60);

	PangoFontMetrics *fm = pango_context_get_metrics(gtk_widget_get_pango_context(label), NULL, NULL);
	int max_h = THUMB_LINES * (pango_font_metrics_get_ascent(fm) + pango_font_metrics_get_descent(fm)) / PANGO_SCALE;
	pango_font_metrics_unref(fm);
	double max_w = MIN(width / 2.0, max_h * 16.0 / 9.0);
	double tw = gdk_texture_get_width(st->thumb_tex), th = gdk_texture_get_height(st->thumb_tex);
	double scale = MIN(1.0, MIN(max_w / tw, max_h / th));
	tw = MAX(1.0, tw * scale);
	th = MAX(1.0, th * scale);
	/* always the full height, with the picture in the middle: GTK would enlarge a lower one to fill the row */
	graphene_size_t size = GRAPHENE_SIZE_INIT((float)tw, (float)max_h);
	/* the texture has more pixels than that, so it is sharp on a HiDPI screen too */
	GtkSnapshot *snap = gtk_snapshot_new();
	gtk_snapshot_translate(snap, &GRAPHENE_POINT_INIT(0, (float)((max_h - th) / 2)));
	gdk_paintable_snapshot(GDK_PAINTABLE(st->thumb_tex), GDK_SNAPSHOT(snap), tw, th);
	GdkPaintable *scaled = gtk_snapshot_free_to_paintable(snap, &size);

	if (pic == NULL) {
		pic = gtk_picture_new();
		gtk_picture_set_can_shrink(GTK_PICTURE(pic), FALSE);
		gtk_widget_set_valign(pic, GTK_ALIGN_CENTER);
		gtk_widget_set_can_target(pic, FALSE);
		gtk_widget_add_css_class(pic, "fhi-thumb");
		/* The name gets the rest, on up to as many lines. A GtkLabel would insist on the width of its
		 * longest word and push the picture out of sight, a GtkInscription takes what there is. */
		name = gtk_inscription_new(gtk_label_get_text(GTK_LABEL(label)));
		gtk_inscription_set_min_chars(GTK_INSCRIPTION(name), 1);
		gtk_inscription_set_nat_chars(GTK_INSCRIPTION(name), 1);
		gtk_inscription_set_min_lines(GTK_INSCRIPTION(name), THUMB_LINES);
		gtk_inscription_set_wrap_mode(GTK_INSCRIPTION(name), PANGO_WRAP_WORD_CHAR);
		gtk_inscription_set_text_overflow(GTK_INSCRIPTION(name), GTK_INSCRIPTION_OVERFLOW_ELLIPSIZE_END);
		gtk_widget_set_hexpand(name, TRUE);
		gtk_box_append(GTK_BOX(box), name);
		gtk_box_append(GTK_BOX(box), pic);
		gtk_widget_set_visible(label, FALSE);
		gtk_widget_set_halign(box, GTK_ALIGN_START);
	}
	gtk_picture_set_paintable(GTK_PICTURE(pic), scaled);
	g_object_unref(scaled);
	gtk_widget_set_size_request(box, width, -1);
}

static gboolean
thumb_rows_update(gpointer user_data)
{
	State *st = user_data;
	if (st->notebook == NULL) return G_SOURCE_REMOVE;   /* the window was closed */
	GHashTableIter it;
	gpointer box;
	g_hash_table_iter_init(&it, st->bound_rows);
	while (g_hash_table_iter_next(&it, &box, NULL)) thumb_row_update(st, box);
	return G_SOURCE_REMOVE;
}

/* The panel got another width */
static void
on_list_resized(GObject *adjustment, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	if (st->thumb_path) g_idle_add(thumb_rows_update, st);   /* not in the middle of the layout */
}

/* The highlighted row just grew: at the bottom of the panel that part would be out of sight */
static gboolean
thumb_scroll(gpointer user_data)
{
	State *st = user_data;
	if (st->notebook == NULL || st->thumb_mouse) return G_SOURCE_REMOVE;
	guint pos = gtk_single_selection_get_selected(st->selection);
	if (pos != GTK_INVALID_LIST_POSITION) gtk_widget_activate_action(st->list_view, "list.scroll-to-item", "u", pos);
	return G_SOURCE_REMOVE;
}

/* `texture` NULL: show none. With the mouse in the list an open preview then stays: closing it would
 * move the rows below it, and the click (or second click) would hit another file. */
static void
thumb_show(State *st, const char *path, GdkTexture *texture)
{
	if (texture == NULL && st->thumb_mouse) return;
	if (texture == NULL) path = NULL;
	if (texture == st->thumb_tex && g_strcmp0(path, st->thumb_path) == 0) return;
	g_set_object(&st->thumb_tex, texture);
	char *copy = g_strdup(path);
	g_free(st->thumb_path);
	st->thumb_path = copy;
	thumb_rows_update(st);
	if (texture && !st->thumb_mouse) g_timeout_add(60, thumb_scroll, st);
}

static void
on_thumb_made(const char *path, GdkTexture *texture, gpointer user_data)
{
	State *st = user_data;
	if (st->notebook == NULL) return;
	struct stat sb;
	if (stat(path, &sb) == 0) {
		if (g_hash_table_size(st->thumb_cache) >= THUMB_CACHE_MAX) g_hash_table_remove_all(st->thumb_cache);
		Thumb *t = g_new0(Thumb, 1);
		t->mtime = sb.st_mtime;
		t->size = sb.st_size;
		t->texture = texture ? g_object_ref(texture) : NULL;
		g_hash_table_replace(st->thumb_cache, g_strdup(path), t);
	}
	if (g_strcmp0(path, st->thumb_want) == 0) thumb_show(st, path, texture);
}

static gboolean
thumb_start(gpointer user_data)
{
	State *st = user_data;
	st->thumb_timer = 0;
	if (st->notebook == NULL) return G_SOURCE_REMOVE;
	const char *path = st->thumb_want;
	struct stat sb;
	if (path == NULL || stat(path, &sb) != 0) {
		thumb_show(st, NULL, NULL);
		return G_SOURCE_REMOVE;
	}
	Thumb *t = g_hash_table_lookup(st->thumb_cache, path);
	if (t && t->mtime == sb.st_mtime && t->size == sb.st_size) {
		thumb_show(st, path, t->texture);
		return G_SOURCE_REMOVE;
	}
	thumb_show(st, NULL, NULL);
	st->thumb_cancel = g_cancellable_new();
	fhi_thumb_load(path, st->thumb_cancel, on_thumb_made, st);
	return G_SOURCE_REMOVE;
}

/* This file is the one now (NULL: none) */
static void
thumb_request(State *st, const char *path)
{
	if (path && (!st->cfg.thumbs || !fhi_thumb_possible(path))) path = NULL;
	if (path && g_strcmp0(path, st->thumb_want) == 0 && (st->thumb_timer || st->thumb_cancel)) return;   /* on it */
	if (st->thumb_cancel) g_cancellable_cancel(st->thumb_cancel);
	g_clear_object(&st->thumb_cancel);
	char *copy = g_strdup(path);
	g_free(st->thumb_want);
	st->thumb_want = copy;
	if (st->thumb_timer) g_source_remove(st->thumb_timer);
	st->thumb_timer = g_timeout_add(THUMB_DELAY, thumb_start, st);
}

/* The highlighted file */
static void
thumb_request_selected(State *st)
{
	GFileInfo *info = st->selection ? gtk_single_selection_get_selected_item(st->selection) : NULL;   /* not ours */
	char *path = info ? row_path(info) : NULL;   /* NULL for a ghost, or inside an archive */
	thumb_request(st, path);
	g_free(path);
}

/* The part of the name after the last dot ("" if none; a leading dot is no extension) */
static const char *
extension_of(const char *name)
{
	const char *dot = strrchr(name, '.');
	return (dot && dot != name) ? dot + 1 : "";
}

static int
cmp_u64(guint64 a, guint64 b)
{
	return a < b ? -1 : a > b;
}

/* Order two files that sit in the same folder, by the chosen sort mode */
static int
compare_siblings(State *st, GFileInfo *a, GFileInfo *b)
{
	const Settings *c = &st->cfg;

	/* "System files" is the last one, however the list is sorted */
	if (a == st->group_row || b == st->group_row) return (a == st->group_row) - (b == st->group_row);

	if (c->folders_first) {
		gboolean da = g_file_info_get_file_type(a) == G_FILE_TYPE_DIRECTORY;
		gboolean db = g_file_info_get_file_type(b) == G_FILE_TYPE_DIRECTORY;
		if (da != db) return da ? -1 : 1;   /* not flipped by "reverse" */
	}

	int r = 0;
	switch (c->sort_mode) {
	case SORT_SIZE:     /* biggest first */
		r = -cmp_u64(g_file_info_get_size(a), g_file_info_get_size(b));
		break;
	case SORT_MODIFIED: /* newest first */
		r = -cmp_u64(g_file_info_get_attribute_uint64(a, "time::modified"),
		             g_file_info_get_attribute_uint64(b, "time::modified"));
		break;
	case SORT_CREATED:
		r = -cmp_u64(g_file_info_get_attribute_uint64(a, "time::created"),
		             g_file_info_get_attribute_uint64(b, "time::created"));
		break;
	case SORT_TYPE:
		r = strcasecmp(extension_of(g_file_info_get_name(a)), extension_of(g_file_info_get_name(b)));
		break;
	default:
		break;
	}
	if (r == 0)   /* same size / date / type: fall back to the name */
		r = g_utf8_collate(g_file_info_get_display_name(a), g_file_info_get_display_name(b));
	return c->sort_reverse ? -r : r;
}

/*
 * The sorter of the whole list. A peeked row must stay right below its folder, so
 * we compare the two "paths" folder by folder: the first place where they differ
 * is a pair of siblings, which compare_siblings() orders. If one path is just the
 * start of the other, the shorter one (the folder itself) comes first.
 */
static int
compare_info(gconstpointer pa, gconstpointer pb, gpointer user_data)
{
	State *st = user_data;
	GFileInfo *a = G_FILE_INFO((gpointer)pa), *b = G_FILE_INFO((gpointer)pb);
	GFileInfo *ca[PEEK_MAX_DEPTH], *cb[PEEK_MAX_DEPTH];
	int na = row_chain(st, a, ca), nb = row_chain(st, b, cb);

	for (int i = 0; i < na && i < nb; i++) {
		if (ca[i] == cb[i]) continue;
		if (g_strcmp0(row_key(ca[i]), row_key(cb[i])) != 0)
			return compare_siblings(st, ca[i], cb[i]);
	}
	return na < nb ? -1 : na > nb;
}

/* A row for a file that does not exist yet but the typed command would create. */
static GFileInfo *
make_ghost(GFile *dir, const char *name)
{
	GFileInfo *info = g_file_info_new();
	GIcon *icon = g_themed_icon_new("text-x-generic");
	GFile *file = g_file_get_child(dir, name);

	g_file_info_set_name(info, name);
	g_file_info_set_display_name(info, name);
	g_file_info_set_icon(info, icon);
	g_file_info_set_attribute_object(info, "standard::file", G_OBJECT(file));
	g_file_info_set_attribute_boolean(info, "fhi::ghost", TRUE);

	g_object_unref(icon);
	g_object_unref(file);
	return info;
}

/* Mark the files of `files` (takes the reference) with `role` in the preview result.
 * NULL = git is still working on it: nothing to mark yet, on_git_ready() runs the preview again. */
static void
add_git_hits(GPtrArray *hits, GPtrArray *files, FhiRole role)
{
	if (files == NULL) return;
	for (guint i = 0; i < files->len; i++) {
		const char *name = files->pdata[i];
		FhiHit *hit = NULL;
		for (guint k = 0; k < hits->len && !hit; k++)
			if (strcmp(((FhiHit *)hits->pdata[k])->name, name) == 0) hit = hits->pdata[k];
		if (hit == NULL) {
			hit = g_new0(FhiHit, 1);
			hit->name = g_strdup(name);
			hit->exists = TRUE;
			g_ptr_array_add(hits, hit);
		}
		if (role > hit->role) hit->role = role;
	}
	g_ptr_array_unref(files);
}

static void update_preview(State *st, const char *buffer);
static gboolean same_dir(const char *a, const char *b);
static void sed_request(State *st, FhiSedJob *job);

/* The worker thread finished a git query (see gitinfo.c): redo the preview with its answer */
static void
on_git_ready(gpointer user_data)
{
	State *st = user_data;
	update_preview(st, st->last_buffer ? st->last_buffer : "");
}

/* `git restore`: of the mentioned files (or of all), the ones with changes lose them */
static void
add_discards(GPtrArray *hits, GPtrArray *files, gboolean all, GPtrArray *names)
{
	if (files == NULL) return;   /* git is still working on it */
	GPtrArray *lost = g_ptr_array_new_with_free_func(g_free);
	for (guint i = 0; i < files->len; i++) {
		gboolean yes = all;
		for (guint k = 0; k < hits->len && !yes; k++) yes = strcmp(((FhiHit *)hits->pdata[k])->name, files->pdata[i]) == 0;
		if (!yes) continue;
		g_ptr_array_add(lost, g_strdup(files->pdata[i]));
		g_ptr_array_add(names, g_strdup(files->pdata[i]));
	}
	g_ptr_array_unref(files);
	add_git_hits(hits, lost, FHI_ROLE_OVERWRITE);
}

/* "Overwrites a.txt, b.txt and 3 more" */
static void
warn_line(GString *out, const char *what, GPtrArray *names, const char *end)
{
	if (names->len == 0) return;
	g_string_append_printf(out, "%s⚠ %s ", out->len ? "\n" : "", what);
	for (guint i = 0; i < names->len && i < 3; i++) g_string_append_printf(out, "%s%s", i ? ", " : "", (char *)names->pdata[i]);
	if (names->len > 3) g_string_append_printf(out, " and %u more", names->len - 3);
	g_string_append(out, end);
}

/* What would be lost, under the list */
static void
warn_update(State *st, const FhiPreview *p, GPtrArray *discards)
{
	GString *text = g_string_new(NULL);
	warn_line(text, "Empties", p->empties, " before reading it");
	GPtrArray *rest = g_ptr_array_new();
	for (guint i = 0; i < p->overwrites->len; i++)
		if (!g_ptr_array_find_with_equal_func(p->empties, p->overwrites->pdata[i], g_str_equal, NULL)) g_ptr_array_add(rest, p->overwrites->pdata[i]);
	warn_line(text, "Overwrites", rest, "");
	warn_line(text, "Throws away your changes to", discards, "");
	char *valid = g_utf8_make_valid(text->str, -1);
	gtk_label_set_text(GTK_LABEL(st->warn_label), valid);
	gtk_widget_set_visible(st->warn_label, *valid != '\0');
	g_free(valid);
	g_ptr_array_unref(rest);
	g_string_free(text, TRUE);
}

/* ---- what a sed command changes (see sedinfo.c) ---- */

static void
on_sed_done(GPtrArray *files, gpointer user_data)
{
	State *st = user_data;
	if (st->notebook == NULL) return;
	GString *text = g_string_new(NULL);
	guint shown = 0;
	for (guint i = 0; i < files->len; i++) {
		const FhiSedFile *f = files->pdata[i];
		char *note;
		if (f->removed == 0 && f->added == 0) note = g_strdup("no change");
		else if (f->removed == f->added) note = g_strdup_printf("%d line%s", f->added, f->added == 1 ? "" : "s");
		else if (f->added == 0) note = g_strdup_printf("−%d line%s", f->removed, f->removed == 1 ? "" : "s");
		else note = g_strdup_printf("+%d −%d lines", f->added, f->removed);
		g_hash_table_insert(st->sed_notes, g_strdup(f->path), note);
		if ((f->removed || f->added) && shown++ < 3) {
			char *base = g_path_get_basename(f->path);
			g_string_append_printf(text, "%s%s:%d", text->len ? "\n" : "", base, f->line);
			if (f->before) g_string_append_printf(text, "\n− %s", f->before);
			if (f->after) g_string_append_printf(text, "\n+ %s", f->after);
			g_free(base);
		}
	}
	g_free(st->sed_text);
	st->sed_text = g_utf8_make_valid(text->str, -1);
	g_string_free(text, TRUE);
	gtk_label_set_text(GTK_LABEL(st->sed_label), st->sed_text);
	gtk_widget_set_visible(st->sed_label, st->sed_text[0] != '\0');
	update_preview(st, st->last_buffer ? st->last_buffer : "");   /* the notes on the rows */
}

static gboolean
sed_start(gpointer user_data)
{
	State *st = user_data;
	st->sed_timer = 0;
	st->sed_cancel = g_cancellable_new();
	fhi_sed_run(st->sed_job, st->sed_cancel, on_sed_done, st);
	st->sed_job = NULL;
	return G_SOURCE_REMOVE;
}

/* This is the sed command now (`job` is taken; NULL: there is none) */
static void
sed_request(State *st, FhiSedJob *job)
{
	char *key = NULL;
	if (job) {
		char *args = g_strjoinv("\n", job->args), *files = g_strjoinv("\n", job->files);
		key = g_strconcat(args, "\n\n", files, NULL);
		g_free(args);
		g_free(files);
	}
	if (g_strcmp0(key, st->sed_key) == 0) {
		g_free(key);
		fhi_sed_job_free(job);
		return;
	}
	g_free(st->sed_key);
	st->sed_key = key;
	if (st->sed_cancel) g_cancellable_cancel(st->sed_cancel);
	g_clear_object(&st->sed_cancel);
	fhi_sed_job_free(st->sed_job);
	st->sed_job = job;
	g_hash_table_remove_all(st->sed_notes);
	gtk_widget_set_visible(st->sed_label, FALSE);
	if (st->sed_timer) g_source_remove(st->sed_timer);
	st->sed_timer = job ? g_timeout_add(250, sed_start, st) : 0;   /* once the typing pauses */
}

/*
 * Re-read the command line `buffer`, work out which files it affects (see
 * preview.c) and update the file list: color the real rows and add "ghost"
 * rows for the files that would be created.
 */
static void
update_preview(State *st, const char *buffer)
{
	if (st->notebook == NULL) return;   /* the window was closed */
	/* copy first: `buffer` may be st->last_buffer itself */
	char *copy = g_strdup(buffer);
	g_free(st->last_buffer);
	st->last_buffer = copy;

	GFile *dir = gtk_directory_list_get_file(st->dir_list);   /* not ours */
	if (dir == NULL) return;
	char *cwd = g_file_get_path(dir);
	if (cwd == NULL) return;

	/*
	 * Names of the files currently listed, as a NULL-terminated array. Walking the whole
	 * list on every keystroke is what made typing slow in big folders, so the array is kept
	 * until the folder's contents change (on_dir_items_changed drops it). It costs about
	 * the length of the names plus 8 bytes each: ~1 MB for 20000 files.
	 */
	if (st->names_cache == NULL) {
		GPtrArray *fresh = g_ptr_array_new_with_free_func(g_free);
		GListModel *model = G_LIST_MODEL(st->dir_list);
		guint n = g_list_model_get_n_items(model);
		for (guint i = 0; i < n; i++) {
			GFileInfo *info = g_list_model_get_item(model, i);   /* new reference */
			g_ptr_array_add(fresh, g_strdup(g_file_info_get_name(info)));
			g_object_unref(info);
		}
		g_ptr_array_add(fresh, NULL);
		st->names_cache = fresh;
	}
	GPtrArray *names = st->names_cache;

	FhiPreview *preview = fhi_preview_new(copy, cwd, (const char *const *)names->pdata);
	GPtrArray *hits = preview->hits;
	FhiGitAction git = preview->git;

	/* `git commit` / `git push` do not name their files: ask git (see gitinfo.c) */
	if (git.commit && !git.has_paths)
		add_git_hits(hits, fhi_git_files(cwd, git.commit_all ? FHI_GIT_TRACKED : FHI_GIT_STAGED, on_git_ready, st), FHI_ROLE_CREATE);
	if (git.push)
		add_git_hits(hits, fhi_git_files(cwd, FHI_GIT_UNPUSHED, on_git_ready, st), FHI_ROLE_DEST);
	GPtrArray *discards = g_ptr_array_new_with_free_func(g_free);
	if (git.discard) add_discards(hits, fhi_git_files(cwd, FHI_GIT_TRACKED, on_git_ready, st), git.discard_all, discards);

	sed_request(st, preview->sed);
	preview->sed = NULL;   /* it is sed_request()'s now */
	g_hash_table_remove_all(st->notes);
	GHashTableIter it;
	gpointer path, note;
	g_hash_table_iter_init(&it, st->sed_notes);
	while (g_hash_table_iter_next(&it, &path, &note)) g_hash_table_insert(st->notes, g_strdup(path), g_strdup(note));
	for (guint i = 0; i < preview->renames->len; i++) {
		FhiRename *r = preview->renames->pdata[i];
		g_hash_table_insert(st->notes, g_strdup(r->from), g_strconcat("→ ", r->to, NULL));
	}
	warn_update(st, preview, discards);
	g_ptr_array_unref(discards);

	g_hash_table_remove_all(st->roles);
	GString *key = g_string_new(NULL);
	for (guint i = 0; i < hits->len; i++) {
		FhiHit *hit = hits->pdata[i];
		g_hash_table_insert(st->roles, g_strdup(hit->name), GINT_TO_POINTER(hit->role));
		if (!hit->exists && g_utf8_validate(hit->name, -1, NULL))
			g_string_append_printf(key, "%s\n", hit->name);
	}

	/* Only touch the model when the set of ghosts changed, otherwise the list
	 * would be rebuilt (and flicker) on every single keystroke. */
	if (g_strcmp0(key->str, st->ghost_key) != 0) {
		g_list_store_remove_all(st->ghosts);
		for (guint i = 0; i < hits->len; i++) {
			FhiHit *hit = hits->pdata[i];
			if (hit->exists || !g_utf8_validate(hit->name, -1, NULL)) continue;
			GFileInfo *ghost = make_ghost(dir, hit->name);
			g_list_store_append(st->ghosts, ghost);
			g_object_unref(ghost);   /* the store keeps its own reference */
		}
		g_free(st->ghost_key);
		st->ghost_key = g_strdup(key->str);
	}

	refresh_all_rows(st);

	g_string_free(key, TRUE);
	fhi_preview_free(preview);
	g_free(cwd);
}

/* Worker: the names that are really in the folder (the task data is its path) */
static void
resync_read_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	GDir *handle = g_dir_open(data, 0, NULL);   /* can block on a slow mount: that is why it is here */
	if (handle == NULL) {
		g_task_return_pointer(task, NULL, NULL);
		return;
	}
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	const char *name;
	while ((name = g_dir_read_name(handle)) != NULL) g_ptr_array_add(names, g_strdup(name));
	g_dir_close(handle);
	g_task_return_pointer(task, names, (GDestroyNotify)g_ptr_array_unref);
}

static gboolean resync_directory(gpointer user_data);

static void
resync_read_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
	State *st = user_data;
	const char *read_path = g_task_get_task_data(G_TASK(res));
	GPtrArray *names = g_task_propagate_pointer(G_TASK(res), NULL);
	st->resync_busy = FALSE;

	GFile *dir = gtk_directory_list_get_file(st->dir_list);   /* not ours */
	char *now = dir ? g_file_get_path(dir) : NULL;
	/* the list may have moved to another folder, or still be loading, while the thread read */
	if (names && dir && g_strcmp0(now, read_path) == 0 && !gtk_directory_list_is_loading(st->dir_list)) {
		GHashTable *on_disk = g_hash_table_new(g_str_hash, g_str_equal);   /* the names stay owned by `names` */
		for (guint i = 0; i < names->len; i++) g_hash_table_add(on_disk, names->pdata[i]);

		/* the same number of names, and every listed name exists on disk? */
		GListModel *model = G_LIST_MODEL(st->dir_list);
		guint n = g_list_model_get_n_items(model);
		gboolean same = (n == g_hash_table_size(on_disk));
		for (guint i = 0; same && i < n; i++) {
			GFileInfo *info = g_list_model_get_item(model, i);   /* new reference */
			same = g_hash_table_contains(on_disk, g_file_info_get_name(info));
			g_object_unref(info);
		}
		g_hash_table_unref(on_disk);

		if (!same) {
			/* Reload. `dir` belongs to the list, which lets go of it on set_file(NULL),
			 * so take our own reference first. */
			g_object_ref(dir);
			gtk_directory_list_set_file(st->dir_list, NULL);
			gtk_directory_list_set_file(st->dir_list, dir);
			g_object_unref(dir);
		}
	}
	g_free(now);
	if (names) g_ptr_array_unref(names);

	if (st->resync_again) {   /* something asked while the thread was reading: look again */
		st->resync_again = FALSE;
		resync_directory(st);
	}
}

/*
 * Safety net: make sure the file list matches what is really on disk.
 *
 * GtkDirectoryList normally keeps itself up to date by watching the folder, but
 * that can miss changes (many files changed at once, for example). So after
 * every command we compare the names in the folder with the names in the list,
 * and if they differ we reload the list, which is the same thing that
 * happens when you change directory. Reading the folder happens in a thread
 * (a big or slow folder must not freeze the window); the comparison is here.
 */
static gboolean
resync_directory(gpointer user_data)
{
	State *st = user_data;
	st->resync_timer = 0;
	if (st->resync_busy) {
		st->resync_again = TRUE;
		return G_SOURCE_REMOVE;
	}

	GFile *dir = gtk_directory_list_get_file(st->dir_list);   /* not ours */
	if (dir == NULL || gtk_directory_list_is_loading(st->dir_list)) return G_SOURCE_REMOVE;
	char *path = g_file_get_path(dir);
	if (path == NULL) return G_SOURCE_REMOVE;

	st->resync_busy = TRUE;
	GTask *task = g_task_new(NULL, NULL, resync_read_done, st);
	g_task_set_task_data(task, path, g_free);
	g_task_run_in_thread(task, resync_read_thread);
	g_object_unref(task);
	return G_SOURCE_REMOVE;
}

/*
 * zsh (see zsh/.zshrc) puts the command line being typed into the terminal
 * title as "FHI-BUF:<text>". VTE reports each title change with this signal.
 */
static void
on_title_changed(VteTerminal *terminal, gpointer user_data)
{
	State *st = user_data;
	if (GTK_WIDGET(terminal) != st->terminal) return;   /* a tab in the background */
	const char *title = vte_terminal_get_window_title(terminal);
	if (title == NULL) return;

	/* "FHI-PROMPT:n" is sent by zsh each time a command has finished and the
	 * prompt is back. Wait a moment, so GTK can finish its own file watching
	 * first, then check that the list is right. */
	if (g_str_has_prefix(title, "FHI-PROMPT:")) {
		fhi_git_invalidate();   /* the command may have staged, committed or pushed something */
		if (st->resync_timer == 0) st->resync_timer = g_timeout_add(300, resync_directory, st);
		return;
	}

	if (!g_str_has_prefix(title, "FHI-BUF:")) return;

	char *buffer = g_uri_unescape_string(title + strlen("FHI-BUF:"), NULL);   /* undo %0A etc. */
	if (buffer == NULL) return;
	update_preview(st, buffer);
	g_free(buffer);
}

static void peek_refresh(State *st);
static void peek_clear_all(State *st);
static void archives_clear(State *st);

static void group_update(State *st);

/* Runs once GTK is idle, i.e. after it has finished handling the file change. */
static gboolean
preview_idle_cb(gpointer user_data)
{
	State *st = user_data;
	st->preview_idle = 0;
	group_update(st);
	peek_refresh(st);
	update_preview(st, st->last_buffer ? st->last_buffer : "");
	return G_SOURCE_REMOVE;   /* run only once */
}

/*
 * The list of files itself changed (new folder, or a file was created/deleted):
 * run the preview again so ghosts and colors match the new situation.
 *
 * We must NOT call update_preview() right here. This signal is emitted while
 * GTK's list models are in the middle of processing the change, and update_preview()
 * edits another of those models (the ghost rows): doing that now crashes GTK.
 * g_idle_add() asks the main loop to call us back a moment later instead, and
 * several changes in a row only schedule one update.
 */
static void
on_dir_items_changed(GListModel *model, guint position, guint removed, guint added, gpointer user_data)
{
	State *st = user_data;
	g_clear_pointer(&st->names_cache, g_ptr_array_unref);   /* the folder's contents changed */
	if (st->preview_idle == 0) st->preview_idle = g_idle_add(preview_idle_cb, st);
}

static gboolean tmux_mode(State *st);

/* Tab title: the folder's name ("~" for the home folder) */
static void
tab_set_title(State *st, GtkWidget *terminal, const char *path)
{
	if (st->notebook == NULL) return;
	char *base = NULL;
	if (path == NULL) base = g_strdup("shell");
	else if (strcmp(path, g_get_home_dir()) == 0) base = g_strdup("~");
	else if (strcmp(path, "/") == 0) base = g_strdup("/");
	else if (fhi_trash_is_dir(path)) base = g_strdup("Trash");
	else base = g_path_get_basename(path);
	gtk_notebook_set_tab_label_text(GTK_NOTEBOOK(st->notebook), terminal, base);
	g_free(base);
}

/* Make the file list show folder `file` (does nothing if it already does) */
static void
sidebar_set_dir(State *st, GFile *file)
{
	GtkDirectoryList *list = st->dir_list;
	/* Only reload the list when the directory really is a different one. */
	GFile *current = gtk_directory_list_get_file(list); /* not ours: do not unref */
	if (current == NULL || !g_file_equal(current, file)) {
		/* The focused row is thrown away with the old list, and GTK would then
		 * hand the focus to the terminal. Take it back afterwards. */
		gboolean had_focus = list_has_focus(st);
		peek_clear_all(st);
		archives_clear(st);
		gtk_directory_list_set_file(list, file);
		group_update(st);   /* at once: names like ".config" mean nothing special elsewhere */
		if (had_focus) gtk_widget_grab_focus(st->list_view);
	}
}

static void
on_cwd_changed(VteTerminal *terminal, gpointer user_data)
{
	State *st = user_data;

	/* VTE owns this string, so we must not free it. NULL means "unknown". */
	const char *uri = vte_terminal_get_current_directory_uri(terminal);
	if (uri == NULL) return;

	/* g_file_new_for_uri() decodes "file://" and the %20-style escapes for us */
	GFile *file = g_file_new_for_uri(uri);
	char *path = g_file_get_path(file);
	tab_set_title(st, GTK_WIDGET(terminal), path);
	g_free(path);

	/* The signal fires before every prompt, even if we did not change folder. Only the tab
	 * in front drives the file list; inside tmux the focused pane does (see on_tmux_pane). */
	if (GTK_WIDGET(terminal) == st->terminal && !tmux_mode(st)) sidebar_set_dir(st, file);

	/* We created "file", so we release it. The list took its own reference. */
	g_object_unref(file);
}

/*
 * Is zsh itself waiting for a command right now?
 *
 * A terminal can be running something else in front of the shell, like vim or
 * a long program. In that case we must NOT type "cd ..." or a path into it,
 * because that text would land inside vim.
 *
 * How it works: every terminal has one "foreground process group", the
 * program that currently receives the keyboard. tcgetpgrp() asks the pty
 * (the pseudo-terminal VTE created) who that is. When zsh is sitting at its
 * prompt it is the foreground program, and its process group id equals its
 * PID. While vim runs, the foreground group is vim's, so the numbers differ.
 */
/* Name of the program in front of the terminal (new string, free it), NULL if unknown */
/* Process id of the program in front of the terminal (0 if unknown) */
static pid_t
vte_fg_pid(State *st)   /* what the terminal itself has in front: tmux, not the program inside tmux */
{
	VtePty *pty = vte_terminal_get_pty(VTE_TERMINAL(st->terminal));
	if (pty == NULL || st->shell_pid <= 0) return 0;
	pid_t pgid = tcgetpgrp(vte_pty_get_fd(pty));
	return pgid > 0 ? pgid : 0;
}

/* tmux is in front and we know which pane has focus */
static gboolean
tmux_mode(State *st)
{
	return st->tmux_tty != NULL && st->tmux_client > 0 && st->tmux_client == vte_fg_pid(st);
}

/* The program that receives the keyboard: inside tmux, the one in the focused pane */
static pid_t
foreground_pid(State *st)
{
	pid_t pid = vte_fg_pid(st);
	if (pid > 0 && st->tmux_tty != NULL && pid == st->tmux_client) {
		pid_t inner = fhi_tmux_pane_foreground(st->tmux_pane_pid);
		if (inner > 0) return inner;
	}
	return pid;
}

/* The shell to compare the foreground with: the tab's, or the focused tmux pane's */
static pid_t
effective_shell_pid(State *st)
{
	if (tmux_mode(st)) return st->tmux_pane_pid;
	/* `FHI -e vim`: there is no shell in this tab, so never type a cd into it */
	if (g_object_get_data(G_OBJECT(st->terminal), "fhi-command")) return -1;
	return st->shell_pid;
}

static char *
foreground_comm(State *st)
{
	pid_t pgid = foreground_pid(st);
	if (pgid <= 0) return NULL;
	/* The leader of the foreground process group is the program itself; its name is in /proc */
	char *file = g_strdup_printf("/proc/%d/comm", (int)pgid);
	char *comm = NULL;
	g_file_get_contents(file, &comm, NULL, NULL);
	g_free(file);
	if (comm) g_strstrip(comm);
	return comm;
}

/* Other shells: FHI only understands zsh (its hooks live in zsh/.zshrc) */
static gboolean
is_unsupported_shell(const char *comm)
{
	static const char *const shells[] = { "bash", "sh", "dash", "fish", "ksh", "csh", "tcsh" };
	for (guint i = 0; i < G_N_ELEMENTS(shells); i++)
		if (strcmp(comm, shells[i]) == 0) return TRUE;
	return FALSE;
}

static gboolean
shell_is_foreground(State *st)
{
	pid_t shell = effective_shell_pid(st);
	if (shell <= 0 || foreground_pid(st) != shell) return FALSE;
	/* a tmux pane whose shell was not started by FHI would type our "push-line" key into the void */
	if (tmux_mode(st) && !st->tmux_fhi) return FALSE;
	return st->unsupported_shell == NULL;   /* `exec bash` keeps the pid, so look at the name too */
}

/* Send text to the shell exactly as if the user had typed it. */
static void
type_into_terminal(State *st, const char *text)
{
	vte_terminal_feed_child(VTE_TERMINAL(st->terminal), text, -1);
}

static void
refresh_row_icons(State *st)
{
	GHashTableIter it;
	gpointer box;
	g_hash_table_iter_init(&it, st->bound_rows);
	while (g_hash_table_iter_next(&it, &box, NULL)) update_row_icon(st, box);
}

static gboolean
list_has_focus(State *st)
{
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(st->window));
	return focus != NULL && (focus == st->list_view || gtk_widget_is_ancestor(focus, st->list_view));
}

/* ---- "System files": the constant dotfiles of the home folder as one row ---- */

/* One of the two lists of names, the second one changes the first: see system-files */
static void
system_names_read(GHashTable *names, const char *path)
{
	char *text = NULL;
	if (!g_file_get_contents(path, &text, NULL, NULL)) return;
	char **lines = g_strsplit(text, "\n", -1);
	for (char **l = lines; *l; l++) {
		char *name = g_strstrip(*l);
		if (*name == '\0' || *name == '#') continue;
		if (*name == '!') g_hash_table_remove(names, name + 1);
		else g_hash_table_add(names, g_strdup(name));
	}
	g_strfreev(lines);
	g_free(text);
}

static void
group_init(State *st)
{
	st->system_names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	system_names_read(st->system_names, FHI_SYSTEM_FILES);
	char *own = g_build_filename(g_get_user_config_dir(), "fhi", "system-files", NULL);
	system_names_read(st->system_names, own);
	g_free(own);

	st->group_store = g_list_store_new(G_TYPE_FILE_INFO);
	st->group_row = g_file_info_new();
	g_file_info_set_name(st->group_row, "System files");
	g_file_info_set_display_name(st->group_row, "System files");
	g_file_info_set_file_type(st->group_row, G_FILE_TYPE_DIRECTORY);
	g_file_info_set_size(st->group_row, 0);
}

/* Files you no longer see must not stay marked: Delete would take them along */
static void
group_unmark(State *st)
{
	if (g_hash_table_size(st->marked) == 0) return;
	char *home = list_dir_path(st);
	char *prefix = g_strdup_printf("%s/", home ? home : "");
	GHashTableIter it;
	gpointer path;
	g_hash_table_iter_init(&it, st->marked);
	while (g_hash_table_iter_next(&it, &path, NULL)) {
		if (!g_str_has_prefix(path, prefix)) continue;
		const char *rest = (char *)path + strlen(prefix);
		char *first = g_strndup(rest, strcspn(rest, "/"));
		if (g_hash_table_contains(st->system_names, first)) g_hash_table_iter_remove(&it);
		g_free(first);
	}
	g_free(prefix);
	g_free(home);
	marks_changed(st);
}

static void
group_set_open(State *st, gboolean open)
{
	if (st->group_open == open) return;
	st->group_open = open;
	if (!open) group_unmark(st);
	gtk_filter_changed(st->hidden_filter, GTK_FILTER_CHANGE_DIFFERENT);
	refresh_row_icons(st);
	refresh_all_rows(st);
}

/*
 * The folder, its files, the filter or the setting changed: is there something to group, and how much?
 * Only at the top of the home folder. While you filter the list there is no group, so that typing
 * ".con" finds .config. Not to be called while GTK's models are changing (see on_dir_items_changed).
 */
static void
group_update(State *st)
{
	char *dir = list_dir_path(st);
	const char *home = g_get_home_dir();
	gboolean active = st->cfg.hidden_mode == HIDDEN_GROUP && st->filter == NULL && dir &&
	                  (strcmp(dir, home) == 0 || same_dir(dir, home));
	g_free(dir);

	guint count = 0;
	GListModel *files = G_LIST_MODEL(st->dir_list);
	for (guint i = 0, n = active ? g_list_model_get_n_items(files) : 0; i < n; i++) {
		GFileInfo *info = g_list_model_get_item(files, i);
		count += g_hash_table_contains(st->system_names, g_file_info_get_name(info));
		g_object_unref(info);
	}
	gboolean changed = active != st->group_active;
	/* The list is being read again: the row stays (and stays highlighted), its files are coming */
	if (!changed && count == 0 && gtk_directory_list_is_loading(st->dir_list)) return;

	st->group_active = active;
	if (changed) gtk_filter_changed(st->hidden_filter, GTK_FILTER_CHANGE_DIFFERENT);

	char *text = g_strdup_printf("System files (%u)", count);
	gboolean new_text = strcmp(text, g_file_info_get_display_name(st->group_row)) != 0;
	if (new_text) g_file_info_set_display_name(st->group_row, text);
	gboolean there = g_list_model_get_n_items(G_LIST_MODEL(st->group_store)) > 0;
	if (count > 0 && !there) g_list_store_append(st->group_store, st->group_row);
	else if (count == 0 && there) g_list_store_remove_all(st->group_store);

	if (changed) {
		if (active && !st->group_open) group_unmark(st);
		gtk_sorter_changed(st->sorter, GTK_SORTER_CHANGE_DIFFERENT);
	}
	if (changed || new_text) {
		GHashTableIter it;
		gpointer box;
		g_hash_table_iter_init(&it, st->bound_rows);
		while (g_hash_table_iter_next(&it, &box, NULL)) {
			GFileInfo *info = g_object_get_data(G_OBJECT(box), "fhi-info");
			row_indent_update(st, box, info);
			if (info == st->group_row)
				gtk_label_set_text(GTK_LABEL(gtk_widget_get_next_sibling(gtk_widget_get_first_child(box))), text);
		}
	}
	g_free(text);
}

/* Close every peeked folder (used when the directory changes) */
static void
peek_clear_all(State *st)
{
	g_hash_table_remove_all(st->expanded);
	g_hash_table_remove_all(st->peek_info);
	g_list_store_remove_all(st->peeks);
}

/* ---- archives: the same, but the rows come from the archive's listing ---- */

typedef struct {
	gint64 mtime, size;     /* of the archive when it was listed */
	GPtrArray *members;     /* FhiMember */
} Archive;

static void
archive_free(gpointer p)
{
	Archive *a = p;
	g_ptr_array_unref(a->members);
	g_free(a);
}

typedef struct { State *st; char *path; } ArchiveJob;

static void peek_open(State *st, GFileInfo *info);

static void
on_archive_listed(GObject *source, GAsyncResult *res, gpointer user_data)
{
	ArchiveJob *job = user_data;
	State *st = job->st;
	GError *error = NULL;
	GPtrArray *members = fhi_archive_list_finish(res, &error);
	struct stat sb;
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		/* the list went to another folder; it forgot about us already */
	} else {
		g_hash_table_remove(st->archives_busy, job->path);
		if (error) {
			show_status(st, error->message);
		} else if (stat(job->path, &sb) == 0) {
			if (members->len == 0) show_status(st, "The archive is empty");
			Archive *a = g_new0(Archive, 1);
			a->mtime = sb.st_mtime;
			a->size = sb.st_size;
			a->members = g_steal_pointer(&members);
			g_hash_table_replace(st->archives, g_strdup(job->path), a);

			/* now open it, if its row is still there */
			GFileInfo *found = NULL;
			guint n = g_list_model_get_n_items(G_LIST_MODEL(st->selection));
			for (guint i = 0; i < n && found == NULL; i++) {
				GFileInfo *row = g_list_model_get_item(G_LIST_MODEL(st->selection), i);
				char *rp = row_path(row);
				if (g_strcmp0(rp, job->path) == 0) found = g_object_ref(row);
				g_free(rp);
				g_object_unref(row);
			}
			if (found) peek_open(st, found);
			g_clear_object(&found);
		}
	}
	g_clear_error(&error);
	if (members) g_ptr_array_unref(members);
	g_free(job->path);
	g_free(job);
}

/* Forget the listings (the list shows another folder now) */
static void
archives_clear(State *st)
{
	g_cancellable_cancel(st->archive_cancel);
	g_object_unref(st->archive_cancel);
	st->archive_cancel = g_cancellable_new();
	g_hash_table_remove_all(st->archives);
	g_hash_table_remove_all(st->archives_busy);
}

/*
 * Open the archive, or the folder inside one, that `info` is the row of: `path` as peek_path()
 * says. An archive that was not listed yet is listed first, in the background.
 */
static void
peek_open_archive(State *st, GFileInfo *info, const char *path)
{
	const char *in = g_file_info_get_attribute_string(info, "fhi::archive");
	const char *archive = in ? in : path;
	struct stat sb;
	if (stat(archive, &sb) != 0) return;
	Archive *a = g_hash_table_lookup(st->archives, archive);
	if (a == NULL || a->mtime != sb.st_mtime || a->size != sb.st_size) {
		if (g_hash_table_contains(st->archives_busy, archive)) return;
		g_hash_table_add(st->archives_busy, g_strdup(archive));
		ArchiveJob *job = g_new0(ArchiveJob, 1);
		job->st = st;
		job->path = g_strdup(archive);
		fhi_archive_list(archive, st->archive_cancel, on_archive_listed, job);
		return;
	}

	GPtrArray *children = fhi_archive_children(a->members, in ? path + strlen(archive) + 1 : "");
	GPtrArray *rows = g_ptr_array_new_with_free_func(g_object_unref);
	for (guint i = 0; i < children->len && rows->len < 2000; i++) {
		const FhiMember *m = children->pdata[i];
		GFileInfo *row = g_file_info_new();
		char *full = g_strconcat(path, "/", m->path, NULL);
		g_file_info_set_name(row, m->path);
		g_file_info_set_display_name(row, m->path);
		g_file_info_set_file_type(row, m->is_dir ? G_FILE_TYPE_DIRECTORY : G_FILE_TYPE_REGULAR);
		g_file_info_set_size(row, 0);
		g_file_info_set_attribute_uint32(row, "fhi::depth", row_depth(info) + 1);
		g_file_info_set_attribute_string(row, "fhi::parent", path);
		g_file_info_set_attribute_string(row, "fhi::path", full);
		g_file_info_set_attribute_string(row, "fhi::archive", archive);
		g_ptr_array_add(rows, row);
		g_free(full);
	}
	/* like in peek_open: the sorter needs the opened row first */
	g_hash_table_replace(st->peek_info, g_strdup(path), g_object_ref(info));
	g_hash_table_add(st->expanded, g_strdup(path));
	g_list_store_splice(st->peeks, g_list_model_get_n_items(G_LIST_MODEL(st->peeks)), 0, rows->pdata, rows->len);
	g_ptr_array_unref(rows);
	g_ptr_array_unref(children);
	refresh_row_icons(st);
}

static void
peek_open(State *st, GFileInfo *info)
{
	if (g_file_info_get_attribute_boolean(info, "fhi::ghost")) return;
	gboolean in_archive = g_file_info_has_attribute(info, "fhi::archive");
	gboolean is_dir = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
	if (in_archive ? is_dir : !is_dir && fhi_archive_can_list(g_file_info_get_name(info))) {
		char *ap = peek_path(info);
		if (ap && row_depth(info) + 1 < PEEK_MAX_DEPTH && !g_hash_table_contains(st->expanded, ap) &&
		    (in_archive || g_file_test(ap, G_FILE_TEST_IS_REGULAR)))
			peek_open_archive(st, info, ap);
		gboolean folder = ap && !in_archive && g_file_test(ap, G_FILE_TEST_IS_DIR);   /* a link to a folder called x.zip */
		g_free(ap);
		if (!folder) return;
	}
	GFile *file = G_FILE(g_file_info_get_attribute_object(info, "standard::file"));
	char *path = row_path(info);
	guint depth = row_depth(info) + 1;
	if (file == NULL || path == NULL || depth >= PEEK_MAX_DEPTH || g_hash_table_contains(st->expanded, path) ||
	    g_file_query_file_type(file, G_FILE_QUERY_INFO_NONE, NULL) != G_FILE_TYPE_DIRECTORY) {
		g_free(path);
		return;
	}
	GFileEnumerator *en = g_file_enumerate_children(file, FHI_ATTRS, G_FILE_QUERY_INFO_NONE, NULL, NULL);
	if (en == NULL) {   /* no permission, for example */
		g_free(path);
		return;
	}

	GPtrArray *rows = g_ptr_array_new_with_free_func(g_object_unref);
	GFileInfo *child;
	while (rows->len < 2000 && (child = g_file_enumerator_next_file(en, NULL, NULL)) != NULL) {
		GFile *cf = g_file_get_child(file, g_file_info_get_name(child));
		char *cp = g_file_get_path(cf);
		if (cp == NULL) {
			g_object_unref(child);
			g_object_unref(cf);
			continue;
		}
		g_file_info_set_attribute_object(child, "standard::file", G_OBJECT(cf));
		g_file_info_set_attribute_uint32(child, "fhi::depth", depth);
		g_file_info_set_attribute_string(child, "fhi::parent", path);
		g_file_info_set_attribute_string(child, "fhi::path", cp);
		g_free(cp);
		g_object_unref(cf);
		g_ptr_array_add(rows, child);
	}
	g_object_unref(en);

	/* the sorter looks the folder's own row up here, so register it BEFORE adding the children */
	g_hash_table_replace(st->peek_info, g_strdup(path), g_object_ref(info));
	g_hash_table_add(st->expanded, path);   /* the set keeps `path` */
	g_list_store_splice(st->peeks, g_list_model_get_n_items(G_LIST_MODEL(st->peeks)), 0,
	                    rows->pdata, rows->len);
	g_ptr_array_unref(rows);
	refresh_row_icons(st);   /* the folder icon changes to "open" */
}

static void
peek_close(State *st, const char *path_in)
{
	char *path = g_strdup(path_in);
	char *prefix = g_strdup_printf("%s/", path);
	GHashTable *tables[2] = { st->expanded, st->peek_info };
	for (int t = 0; t < 2; t++) {
		GHashTableIter it;
		gpointer key;
		g_hash_table_iter_init(&it, tables[t]);
		while (g_hash_table_iter_next(&it, &key, NULL))
			if (g_str_has_prefix(key, prefix) || strcmp(key, path) == 0) g_hash_table_iter_remove(&it);
	}
	for (guint i = g_list_model_get_n_items(G_LIST_MODEL(st->peeks)); i-- > 0; ) {
		GFileInfo *row = g_list_model_get_item(G_LIST_MODEL(st->peeks), i);
		const char *p = g_file_info_get_attribute_string(row, "fhi::path");
		if (p && g_str_has_prefix(p, prefix)) g_list_store_remove(st->peeks, i);
		g_object_unref(row);
	}
	g_free(prefix);
	g_free(path);
	refresh_row_icons(st);
}

/* Give the highlighted row the keyboard focus too, if the list has it. FALSE: the row has no widget (yet) */
static gboolean
focus_selected_row(State *st)
{
	gpointer info = gtk_single_selection_get_selected_item(st->selection);
	if (info == NULL || !list_has_focus(st)) return TRUE;
	GHashTableIter it;
	gpointer box;
	g_hash_table_iter_init(&it, st->bound_rows);
	while (g_hash_table_iter_next(&it, &box, NULL))
		if (g_object_get_data(G_OBJECT(box), "fhi-info") == info) {
			GtkWidget *row = gtk_widget_get_parent(box);
			if (row) gtk_widget_grab_focus(row);
			return TRUE;
		}
	return FALSE;
}

static gboolean
focus_row_later(gpointer user_data)
{
	focus_selected_row(user_data);
	return G_SOURCE_REMOVE;
}

/*
 * Highlight the row at `pos` and make sure it is on screen. GTK keeps a separate "focused" row,
 * which is where the arrow keys start from: it has to move along. A row that is far away only
 * gets a widget once it was scrolled to.
 */
static void
select_row(State *st, guint pos)
{
	gtk_single_selection_set_selected(st->selection, pos);
	gtk_widget_activate_action(st->list_view, "list.scroll-to-item", "u", pos);
	if (!focus_selected_row(st)) g_timeout_add(60, focus_row_later, st);
}

/*
 * Right arrow: open the highlighted folder (or step into it when already open).
 * Left arrow:  close it (or, on a file inside a peeked folder, jump to that folder).
 */
static void
peek_key(State *st, gboolean open)
{
	GFileInfo *info = gtk_single_selection_get_selected_item(st->selection);   /* not ours */
	if (info == NULL) return;
	guint pos = gtk_single_selection_get_selected(st->selection);
	guint n = g_list_model_get_n_items(G_LIST_MODEL(st->selection));
	if (info == st->group_row) {
		if (open && st->group_open && pos + 1 < n) select_row(st, pos + 1);
		else group_set_open(st, open);
		return;
	}
	char *path = peek_path(info);
	if (path == NULL) return;   /* ghost */
	gboolean is_open = g_hash_table_contains(st->expanded, path);

	if (open) {
		if (!is_open) peek_open(st, info);
		else if (pos + 1 < n) select_row(st, pos + 1);
	} else if (is_open) {
		peek_close(st, path);
	} else if (row_depth(info) > 0) {
		const char *parent = g_file_info_get_attribute_string(info, "fhi::parent");
		for (guint i = 0; parent && i < pos; i++) {
			GFileInfo *row = g_list_model_get_item(G_LIST_MODEL(st->selection), i);
			char *rp = peek_path(row);
			gboolean hit = g_strcmp0(rp, parent) == 0;
			g_free(rp);
			g_object_unref(row);
			if (hit) {
				select_row(st, i);
				break;
			}
		}
	} else if (in_system_group(st, info)) {
		for (guint i = 0; i < pos; i++) {
			gpointer row = g_list_model_get_item(G_LIST_MODEL(st->selection), i);
			g_object_unref(row);   /* the model keeps it alive */
			if (row == st->group_row) {
				select_row(st, i);
				break;
			}
		}
	}
	g_free(path);
}

/*
 * After the files of the current folder were (re)loaded: point the sorter at the new
 * rows of the opened folders, and close peeks whose folder has disappeared.
 */
static void
peek_refresh(State *st)
{
	if (g_hash_table_size(st->expanded) == 0) return;
	GFile *dir = gtk_directory_list_get_file(st->dir_list);
	if (dir == NULL || gtk_directory_list_is_loading(st->dir_list)) return;
	char *cwd = g_file_get_path(dir);
	if (cwd == NULL) return;

	GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GListModel *model = G_LIST_MODEL(st->dir_list);
	guint n = g_list_model_get_n_items(model);
	for (guint i = 0; i < n; i++) {
		GFileInfo *info = g_list_model_get_item(model, i);
		char *path = g_build_filename(cwd, g_file_info_get_name(info), NULL);
		if (g_hash_table_contains(st->expanded, path)) {
			g_hash_table_replace(st->peek_info, g_strdup(path), g_object_ref(info));
			g_hash_table_add(seen, path);
		} else {
			g_free(path);
		}
		g_object_unref(info);
	}

	/* opened folders directly inside cwd that are gone now */
	GPtrArray *gone = g_ptr_array_new_with_free_func(g_free);
	char *prefix = g_strdup_printf("%s/", cwd);
	GHashTableIter it;
	gpointer key;
	g_hash_table_iter_init(&it, st->expanded);
	while (g_hash_table_iter_next(&it, &key, NULL))
		if (g_str_has_prefix(key, prefix) && strchr((char *)key + strlen(prefix), '/') == NULL &&
		    !g_hash_table_contains(seen, key))
			g_ptr_array_add(gone, g_strdup(key));
	for (guint i = 0; i < gone->len; i++) peek_close(st, gone->pdata[i]);

	gtk_sorter_changed(st->sorter, GTK_SORTER_CHANGE_DIFFERENT);
	g_ptr_array_unref(gone);
	g_hash_table_unref(seen);
	g_free(prefix);
	g_free(cwd);
}

static int
cmp_path_len(gconstpointer a, gconstpointer b)
{
	return (int)strlen(*(char *const *)a) - (int)strlen(*(char *const *)b);
}

/*
 * Read the opened ("peeked") folders again from disk. peek_open() lists a folder once, so
 * files that appear inside one later (an assistant writing src/new.c while src/ is open)
 * would not show up. Outer folders are reopened first, so nesting survives.
 */
static void
peek_rescan(State *st)
{
	if (g_hash_table_size(st->expanded) == 0) return;

	GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
	GHashTable *infos = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	GHashTableIter it;
	gpointer key, value;
	g_hash_table_iter_init(&it, st->peek_info);
	while (g_hash_table_iter_next(&it, &key, &value)) {
		g_ptr_array_add(paths, g_strdup(key));
		g_hash_table_insert(infos, g_strdup(key), g_object_ref(value));
	}
	g_ptr_array_sort(paths, cmp_path_len);

	/* keep the highlighted row on the same file */
	GFileInfo *sel = gtk_single_selection_get_selected_item(st->selection);
	char *sel_path = sel ? peek_path(sel) : NULL;
	gboolean had_focus = list_has_focus(st);

	peek_clear_all(st);
	for (guint i = 0; i < paths->len; i++) {
		GFileInfo *info = g_hash_table_lookup(infos, paths->pdata[i]);
		if (info) peek_open(st, info);
	}

	if (sel_path) {
		GListModel *m = G_LIST_MODEL(st->selection);
		guint n = g_list_model_get_n_items(m);
		for (guint i = 0; i < n; i++) {
			GFileInfo *row = g_list_model_get_item(m, i);
			char *rp = peek_path(row);
			gboolean hit = g_strcmp0(rp, sel_path) == 0;
			g_free(rp);
			g_object_unref(row);
			if (hit) {
				select_row(st, i);
				break;
			}
		}
	}
	if (had_focus) gtk_widget_grab_focus(st->list_view);
	g_free(sel_path);
	g_hash_table_unref(infos);
	g_ptr_array_unref(paths);
}

/*
 * `path` quoted for typing into zsh. Normally 'single quotes'. A name holding control
 * characters (a Ctrl-C inside a folder name would abort the line and run whatever follows
 * as a new command) is written in zsh's $'...' form with every control byte as \xNN, so
 * only printable characters ever go through the pty.
 */
static char *
shell_quote_typed(const char *path)
{
	gboolean control = FALSE;
	for (const char *c = path; *c; c++)
		if ((unsigned char)*c < 0x20 || *c == 0x7f) control = TRUE;
	if (!control) return g_shell_quote(path);

	GString *out = g_string_new("$'");
	for (const char *c = path; *c; c++) {
		unsigned char ch = (unsigned char)*c;
		if (ch == '\\' || ch == '\'') g_string_append_c(out, '\\'), g_string_append_c(out, ch);
		else if (ch < 0x20 || ch == 0x7f) g_string_append_printf(out, "\\x%02x", ch);
		else g_string_append_c(out, ch);
	}
	g_string_append_c(out, '\'');
	return g_string_free(out, FALSE);
}

/*
 * Run `line` (a command ending in \r) in the shell without destroying what the
 * user has typed: zsh/.zshrc binds ESC [ 7000 ~ to "push-line", which puts the
 * half-typed command aside and brings it back at the next prompt. Focus stays
 * where it was (the file list, normally).
 */
static void
run_in_shell(State *st, const char *line)
{
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(st->window));
	type_into_terminal(st, "\033[7000~");
	type_into_terminal(st, line);
	if (focus != NULL) gtk_widget_grab_focus(focus);
}

/* Who is in front of the terminal right now? */
typedef enum { FG_OTHER, FG_SHELL, FG_EDITOR, FG_PYTHON, FG_LLM } Foreground;
static Foreground foreground_kind(State *st, FhiEditor **editor);

/* Is this a file we would edit in a text editor? (source code, config, notes...) */
static gboolean
is_text_file(GFile *file)
{
	GFileInfo *fi = g_file_query_info(file, "standard::content-type,standard::type", 0, NULL, NULL);
	if (fi == NULL) return FALSE;
	gboolean regular = g_file_info_get_file_type(fi) == G_FILE_TYPE_REGULAR;
	const char *ct = g_file_info_get_content_type(fi);
	gboolean text = regular && ct != NULL && g_content_type_is_a(ct, "text/plain");
	gboolean other_media = ct != NULL && (g_str_has_prefix(ct, "image/") || g_str_has_prefix(ct, "audio/") ||
	                                      g_str_has_prefix(ct, "video/") || g_str_has_prefix(ct, "font/"));
	g_object_unref(fi);
	if (text || !regular || other_media) return text;

	/* Not a known text type (a *.toml, a Makefile.in, a PKGBUILD...): text if the start has no NUL byte */
	gboolean ok = FALSE;
	GFileInputStream *in = g_file_read(file, NULL, NULL);
	if (in) {
		char buf[8192];
		gssize n = g_input_stream_read(G_INPUT_STREAM(in), buf, sizeof buf, NULL, NULL);
		ok = n >= 0 && memchr(buf, '\0', (gsize)n) == NULL;
		g_object_unref(in);
	}
	return ok;
}

/* Keys on their way into an editor, see fhi_editor_keys() */
typedef struct {
	State *st;
	GtkWidget *terminal;
	pid_t pid;
	GPtrArray *keys;
	guint next;
} Typing;

static void
typing_free(gpointer p)
{
	Typing *t = p;
	g_object_unref(t->terminal);
	g_ptr_array_unref(t->keys);
	g_free(t);
}

static gboolean
typing_step(gpointer user_data)
{
	Typing *t = user_data;
	State *st = t->st;
	/* still that program, in that tab? */
	if (st->notebook == NULL || st->terminal != t->terminal || foreground_pid(st) != t->pid) return G_SOURCE_REMOVE;
	type_into_terminal(st, t->keys->pdata[t->next++]);
	return t->next < t->keys->len ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

/*
 * An editor is in front and a text file was chosen in the list: open it there, as if you had
 * typed it. How that goes is in editors.ini. Returns FALSE if it can't be done (then the caller
 * opens the file normally).
 */
static gboolean
editor_open_file(State *st, const FhiEditor *editor, const char *path)
{
	GPtrArray *keys = fhi_editor_keys(editor, path);
	if (keys == NULL || keys->len == 0) {
		if (keys) g_ptr_array_unref(keys);
		return FALSE;
	}
	Typing *t = g_new0(Typing, 1);
	t->st = st;
	t->terminal = g_object_ref(st->terminal);
	t->pid = foreground_pid(st);
	t->keys = keys;
	/* tmux holds an Esc back for half a second, to see if it is Alt + the next key */
	if (typing_step(t) == G_SOURCE_CONTINUE) g_timeout_add_full(G_PRIORITY_DEFAULT, tmux_mode(st) ? 700 : 150, typing_step, t, typing_free);
	else typing_free(t);
	gtk_widget_grab_focus(st->terminal);   /* you will want to keep typing in the editor */
	return TRUE;
}

/*
 * Type the command that extracts the archive `path`, with the cursor where the destination
 * goes. It does not run: that is up to you. Whatever was on the line is set aside.
 */
static void
type_extract_command(State *st, const char *path)
{
	if (!shell_is_foreground(st)) {
		show_status(st, "The terminal is busy with another program");
		return;
	}
	char *dir = list_dir_path(st);
	char *parent = g_path_get_dirname(path);
	char *base = g_path_get_basename(path);
	char *word;
	if (g_strcmp0(dir, parent) != 0) word = g_strdup(path);   /* in a folder opened with the right arrow */
	else if (strchr("-@", base[0]) || strchr(base, ':'))      /* would be an option, or another computer (tar) */
		word = g_strconcat("./", base, NULL);
	else word = g_strdup(base);
	char *quoted = shell_quote_typed(word);
	const char *missing = NULL;
	char *line = fhi_archive_command(base, quoted, &missing);
	if (line) {
		/* Enter on one archive after the other: replace our own line, keep what you typed */
		gboolean ours = st->archive_line && g_strcmp0(st->last_buffer, st->archive_line) == 0;
		type_into_terminal(st, ours ? "\033[7002~" : "\033[7000~");
		/* pasted, not typed: plugins that complete quotes and the like keep out of it */
		vte_terminal_paste_text(VTE_TERMINAL(st->terminal), line);
		type_into_terminal(st, "\033[7001~");
		g_free(st->archive_line);
		st->archive_line = line;
		gtk_widget_grab_focus(st->terminal);
	} else if (missing) {
		char *text = g_strdup_printf("Install %s to extract this", missing);
		show_status(st, text);
		g_free(text);
	}
	g_free(quoted);
	g_free(word);
	g_free(base);
	g_free(parent);
	g_free(dir);
}

static gboolean
picker_close(gpointer user_data)
{
	State *st = user_data;
	if (st->notebook) gtk_window_destroy(GTK_WINDOW(st->window));   /* unless it is gone already */
	return G_SOURCE_REMOVE;
}

/* `FHI --pick`: that was it. main() prints the paths. */
static void
picker_finish(State *st, GPtrArray *paths /* taken */)
{
	if (st->picker->picked) {   /* already closing */
		g_ptr_array_unref(paths);
		return;
	}
	st->picker->picked = paths;
	g_idle_add(picker_close, st);   /* not from inside the list's own signal */
}

static void
picker_finish_one(State *st, gpointer path /* taken */)
{
	GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(paths, path);
	picker_finish(st, paths);
}

/* --save: the name is there, the folder is the one in the list */
static void
picker_save(State *st)
{
	const char *name = gtk_editable_get_text(GTK_EDITABLE(st->picker_entry));
	char *dir = list_dir_path(st);
	if (name[0] == '\0' || dir == NULL) {
		show_status(st, dir ? "Type a name for the file" : "Files can't be saved here");
		gtk_widget_grab_focus(st->picker_entry);
		g_free(dir);
		return;
	}
	char *path = g_str_has_prefix(name, "~/") ? g_build_filename(g_get_home_dir(), name + 2, NULL)
	                                          : g_canonicalize_filename(name, dir);   /* "../x" and "/tmp/x" work too */
	char *parent = g_path_get_dirname(path);
	gboolean there = g_file_test(path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK);
	if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
		show_status(st, "There is a folder with that name");
	} else if (!g_file_test(parent, G_FILE_TEST_IS_DIR)) {
		show_status(st, "That folder doesn't exist");
	} else if (access(there && g_file_test(path, G_FILE_TEST_EXISTS) ? path : parent, W_OK) != 0) {
		show_status(st, "You are not allowed to save there");
	} else if (there) {
		char *base = g_path_get_basename(path);
		char *q = g_strdup_printf("%s exists already. Replace it?", base);
		ask_first(st, q, "Replace", G_CALLBACK(picker_finish_one), g_strdup(path), g_free);
		g_free(q);
		g_free(base);
	} else {
		picker_finish_one(st, g_strdup(path));
	}
	g_free(parent);
	g_free(path);
	g_free(dir);
}

/* --save, Enter on a file: that name, probably to replace it */
static void
picker_take_name(State *st, GFileInfo *info)
{
	char *path = row_path(info), *dir = list_dir_path(st);
	if (path) {
		gsize n = dir ? strlen(dir) : 0;
		gboolean below = n > 0 && g_str_has_prefix(path, dir) && path[n] == '/';
		gtk_editable_set_text(GTK_EDITABLE(st->picker_entry), below ? path + n + 1 : path);
		gtk_widget_grab_focus(st->picker_entry);
		gtk_editable_set_position(GTK_EDITABLE(st->picker_entry), -1);
	}
	g_free(dir);
	g_free(path);
}

/* The button under the list, or Ctrl+Enter: save, or select the folder the list shows */
static void
picker_button(State *st)
{
	if (st->picker == NULL) return;
	if (st->picker->save) {
		picker_save(st);
	} else if (st->picker->directory) {
		char *dir = list_dir_path(st);
		if (dir) picker_finish_one(st, dir);
		else show_status(st, "This folder can't be selected");
	}
}

static const FhiPickFilter *
picker_filter(State *st)
{
	return st->picker && st->picker->filters->len ? st->picker->filters->pdata[st->picker_filter] : NULL;
}

static void
picker_filter_changed(State *st)
{
	const FhiPickFilter *f = picker_filter(st);
	gtk_label_set_text(GTK_LABEL(st->picker_filter_label), f->name);
	gtk_filter_changed(st->hidden_filter, GTK_FILTER_CHANGE_DIFFERENT);
}

/* The next kind of files */
static void
picker_filter_next(State *st)
{
	if (picker_filter(st) == NULL) return;
	st->picker_filter = (st->picker_filter + 1) % st->picker->filters->len;
	picker_filter_changed(st);
}

/* --filter: is this a file the program wants? Folders always stay, to go into. */
static gboolean
picker_filter_shows(State *st, GFileInfo *info)
{
	const FhiPickFilter *f = picker_filter(st);
	if (f == NULL || g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY ||
	    g_file_info_get_attribute_boolean(info, "fhi::ghost") || g_file_info_has_attribute(info, "fhi::archive")) return TRUE;
	const char *name = g_file_info_get_name(info);
	if (!fhi_pick_wants_mime(f)) return fhi_pick_matches(f, name, NULL);

	const char *mime = g_file_info_get_attribute_string(info, "fhi::mime");   /* what we found last time */
	if (mime == NULL) {
		gboolean unsure = FALSE;
		char *type = g_content_type_guess(name, NULL, 0, &unsure);
		GFile *file = G_FILE(g_file_info_get_attribute_object(info, "standard::file"));
		GFileInfo *fi = (unsure || g_content_type_is_unknown(type)) && file   /* the name doesn't tell: look inside */
		    ? g_file_query_info(file, "standard::content-type", 0, NULL, NULL) : NULL;
		const char *real = fi ? g_file_info_get_content_type(fi) : NULL;
		char *found = g_content_type_get_mime_type(real ? real : type);
		g_file_info_set_attribute_string(info, "fhi::mime", found ? found : "");
		g_free(found);
		g_clear_object(&fi);
		g_free(type);
		mime = g_file_info_get_attribute_string(info, "fhi::mime");
	}
	return fhi_pick_matches(f, name, mime);
}

/* What `FHI --pick` has under the list, NULL if nothing */
static GtkWidget *
picker_bar_new(State *st)
{
	const FhiArgs *a = st->picker;
	if (a == NULL || (a->filters->len == 0 && !a->save && !a->directory)) return NULL;
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_widget_add_css_class(bar, "fhi-top");

	if (a->filters->len > 0) {
		st->picker_filter_label = gtk_label_new(((FhiPickFilter *)a->filters->pdata[0])->name);
		gtk_label_set_ellipsize(GTK_LABEL(st->picker_filter_label), PANGO_ELLIPSIZE_END);   /* never widens the panel */
		if (a->filters->len > 1) {
			GtkWidget *b = gtk_button_new();
			gtk_button_set_child(GTK_BUTTON(b), st->picker_filter_label);
			gtk_widget_set_focus_on_click(b, FALSE);
			gtk_widget_set_tooltip_text(b, "Click, or Ctrl+F in the list: show the next kind of files");
			g_signal_connect_swapped(b, "clicked", G_CALLBACK(picker_filter_next), st);
			gtk_box_append(GTK_BOX(bar), b);
		} else {
			gtk_widget_add_css_class(st->picker_filter_label, "dim-label");
			gtk_box_append(GTK_BOX(bar), st->picker_filter_label);
		}
	}
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	if (a->save) {
		st->picker_entry = gtk_entry_new();
		gtk_editable_set_text(GTK_EDITABLE(st->picker_entry), a->save);
		gtk_editable_set_width_chars(GTK_EDITABLE(st->picker_entry), 1);   /* takes what the panel has, see filter_entry */
		gtk_editable_set_max_width_chars(GTK_EDITABLE(st->picker_entry), 1);
		gtk_widget_set_hexpand(st->picker_entry, TRUE);
		g_signal_connect_swapped(st->picker_entry, "activate", G_CALLBACK(picker_save), st);
		gtk_box_append(GTK_BOX(row), st->picker_entry);
	}
	if (a->save || a->directory) {
		GtkWidget *label = gtk_label_new(a->save ? "Save" : "Select this folder");
		gtk_label_set_ellipsize(GTK_LABEL(label), a->save ? PANGO_ELLIPSIZE_NONE : PANGO_ELLIPSIZE_END);
		GtkWidget *b = gtk_button_new();
		gtk_button_set_child(GTK_BUTTON(b), label);
		gtk_widget_add_css_class(b, "suggested-action");
		gtk_widget_set_focus_on_click(b, FALSE);
		gtk_widget_set_hexpand(b, a->save == NULL);
		gtk_widget_set_tooltip_text(b, a->save ? "Save in the folder the list shows (Ctrl+Enter in the list)"
		                                       : "The one the list shows (Ctrl+Enter in the list)");
		g_signal_connect_swapped(b, "clicked", G_CALLBACK(picker_button), st);
		gtk_box_append(GTK_BOX(row), b);
	}
	if (gtk_widget_get_first_child(row)) gtk_box_append(GTK_BOX(bar), row);
	else g_object_unref(g_object_ref_sink(row));
	return bar;
}

/* `FHI --pick`: the files marked with Space, or else this one, are selected. */
static void
picker_accept(State *st, GFileInfo *info)
{
	GPtrArray *paths = marked_paths(st);
	if (paths->len == 0) {
		char *path = row_path(info);
		if (path && g_file_test(path, G_FILE_TEST_EXISTS)) {
			g_ptr_array_add(paths, path);
		} else {
			show_status(st, "That file doesn't exist");
			g_free(path);
			g_ptr_array_unref(paths);
			return;
		}
	}
	picker_finish(st, paths);
}

/*
 * Enter (or double click) on a row of the file list.
 * GtkListView emits "activate" with the row number ("position").
 *   - "System files" -> open or close it
 *   - directory -> make the terminal cd into it (the list follows by itself,
 *                  through on_cwd_changed, once the next prompt appears)
 *   - archive   -> type the command that extracts it, for you to finish
 *   - text file while an editor (vim, nano, micro...) is open -> continue in that file
 *   - file      -> open it with the default application
 * With `FHI --pick`, any file (--directory: folder) -> that is the one: hand it over and quit.
 */
static void
on_row_activated(GtkListView *view, guint position, gpointer user_data)
{
	State *st = user_data;

	/* get_item returns a new reference, so we unref it at the end */
	GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(st->selection), position);
	if (info == NULL) return;
	if (info == st->group_row) {
		group_set_open(st, !st->group_open);
		g_object_unref(info);
		return;
	}

	/* GtkDirectoryList stores the GFile of every entry in this attribute.
	 * The object belongs to "info", so we must not unref it. */
	GFile *file = G_FILE(g_file_info_get_attribute_object(info, "standard::file"));

	/* a "ghost" row is a file that does not exist yet: nothing to open */
	if (g_file_info_get_attribute_boolean(info, "fhi::ghost")) file = NULL;

	if (file != NULL) {
		/* Follows symlinks, so a link to a folder counts as a folder */
		if (g_file_query_file_type(file, G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY) {
			if (st->picker && st->picker->directory && view == NULL) {   /* a double click still goes into it */
				picker_accept(st, info);
			} else if (shell_is_foreground(st)) {
				char *path = g_file_get_path(file);
				char *quoted = shell_quote_typed(path); /* safe to type, whatever the name holds */
				/* "\r" is what the Enter key sends */
				char *text = g_strdup_printf("cd -- %s\r", quoted);
				run_in_shell(st, text);
				g_free(text);
				g_free(quoted);
				g_free(path);
			}
		} else if (st->picker) {
			if (st->picker->directory) show_status(st, "That is a file: select a folder");
			else if (st->picker->save) picker_take_name(st, info);
			else picker_accept(st, info);
		} else if (fhi_archive_is(g_file_info_get_name(info)) && g_file_peek_path(file) != NULL) {
			type_extract_command(st, g_file_peek_path(file));
		} else {
			FhiEditor *editor = NULL;
			foreground_kind(st, &editor);
			char *path = editor && is_text_file(file) ? g_file_get_path(file) : NULL;
			gboolean opened = path && editor_open_file(st, editor, path);
			fhi_editor_free(editor);
			if (opened) {
				/* done: the editor took over */
			} else {
				char *uri = g_file_get_uri(file);
				GError *error = NULL;
				if (!g_app_info_launch_default_for_uri(uri, NULL, &error)) {
					g_printerr("could not open %s: %s\n", uri, error->message);
					g_clear_error(&error);
				}
				g_free(uri);
			}
			g_free(path);
		}
	}

	g_object_unref(info);
}

/* Does the program in front read single keys? Then what we send it are not commands for the shell. */
static gboolean
foreground_is_raw(State *st)
{
	if (tmux_mode(st)) {   /* the pane's own terminal, not the one tmux runs in */
		int fd = open(st->tmux_tty, O_RDONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
		gboolean raw = fhi_editor_tty_is_raw(fd);
		if (fd >= 0) close(fd);
		return raw;
	}
	VtePty *pty = vte_terminal_get_pty(VTE_TERMINAL(st->terminal));
	return pty && fhi_editor_tty_is_raw(vte_pty_get_fd(pty));
}

/* `editor` (may be NULL) gets the editor if it is one; free it with fhi_editor_free() */
static Foreground
foreground_kind(State *st, FhiEditor **editor)
{
	if (editor) *editor = NULL;
	pid_t pgid = foreground_pid(st);
	if (pgid <= 0) return FG_OTHER;
	if (pgid == effective_shell_pid(st)) return st->unsupported_shell ? FG_OTHER : FG_SHELL;

	char *comm = foreground_comm(st);
	if (comm == NULL) return FG_OTHER;

	Foreground kind = FG_OTHER;
	gboolean raw = foreground_is_raw(st);
	FhiEditor *ed = raw ? fhi_editor_known(pgid) : NULL;
	if (ed) kind = FG_EDITOR;
	else if (g_str_has_prefix(comm, "python") || g_str_has_prefix(comm, "ipython") ||
	    g_str_has_prefix(comm, "bpython") || g_str_has_prefix(comm, "ptpython"))
		kind = FG_PYTHON;
	g_free(comm);
	if (kind == FG_OTHER && fhi_llm_detect(pgid)) kind = FG_LLM;   /* claude, codex, aider... */
	if (kind == FG_OTHER && raw && st->ssh == NULL && (ed = fhi_editor_detect(pgid)) != NULL) kind = FG_EDITOR;
	if (editor) *editor = ed;
	else fhi_editor_free(ed);
	return kind;
}

/* `path` as a Python string literal: 'it\'s a file.txt' */
static char *
python_literal(const char *path)
{
	GString *out = g_string_new("'");
	for (const char *c = path; *c; c++) {
		unsigned char ch = (unsigned char)*c;
		if (ch == '\\' || ch == '\'') g_string_append_c(out, '\\'), g_string_append_c(out, ch);
		else if (ch == '\n') g_string_append(out, "\\n");
		else if (ch == '\r') g_string_append(out, "\\r");
		else if (ch == '\t') g_string_append(out, "\\t");
		else if (ch < 0x20 || ch == 0x7f) g_string_append_printf(out, "\\x%02x", ch);
		else g_string_append_c(out, ch);   /* UTF-8 bytes pass through unchanged */
	}
	g_string_append_c(out, '\'');
	return g_string_free(out, FALSE);
}

/* Ctrl+Shift+C: copy the terminal selection (nothing selected: nothing happens) */
static void
copy_from_terminal(State *st)
{
	VteTerminal *terminal = VTE_TERMINAL(st->terminal);
	if (vte_terminal_get_has_selection(terminal))
		vte_terminal_copy_clipboard_format(terminal, VTE_FORMAT_TEXT);
}

/* Ctrl+Shift+V */
static void
paste_from_clipboard(State *st)
{
	vte_terminal_paste_clipboard(VTE_TERMINAL(st->terminal));
}

/*
 * Shift+Enter: put the highlighted file's path where the program in the terminal wants it.
 *   shell   -> quoted for the shell, with a space after it, typed as keys
 *   editors -> the plain path, pasted (bracketed paste: in vim it lands in the text in any mode)
 *   python  -> a quoted string literal 'path', pasted
 *   AI assistant (claude, codex...) -> `@relative/path ` where it has @-mentions, else the path
 * Any other program in front: do nothing, we would only type garbage into it.
 */
static void
paste_paths(State *st, GPtrArray *paths /* taken */)
{
	Foreground fg = foreground_kind(st, NULL);
	if (fg == FG_OTHER) {
		g_ptr_array_unref(paths);
		return;
	}
	/* a path with control characters would be typed as keys */
	for (guint i = paths->len; i-- > 0; )
		for (const char *c = paths->pdata[i]; *c; c++)
			if ((unsigned char)*c < 0x20 || *c == 0x7f) {
				g_ptr_array_remove_index(paths, i);
				break;
			}
	if (paths->len == 0) {
		g_ptr_array_unref(paths);
		return;
	}

	VteTerminal *term = VTE_TERMINAL(st->terminal);
	GString *text = g_string_new(NULL);
	if (fg == FG_LLM) {
		const FhiLlmTool *tool = fhi_llm_detect(foreground_pid(st));
		char *cwd = fhi_llm_cwd(foreground_pid(st));   /* the assistant's own folder, where @ paths start */
		for (guint i = 0; tool && i < paths->len; i++) {
			char *one = fhi_llm_format_path(tool, paths->pdata[i], g_file_test(paths->pdata[i], G_FILE_TEST_IS_DIR), cwd);
			if (one) g_string_append(text, one);   /* each ends with a space */
			g_free(one);
		}
		g_free(cwd);
		if (text->len > 0) vte_terminal_paste_text(term, text->str);
	} else if (fg == FG_SHELL) {
		g_string_append_c(text, ' ');
		for (guint i = 0; i < paths->len; i++) {
			char *quoted = g_shell_quote(paths->pdata[i]);
			g_string_append_printf(text, "%s ", quoted);   /* trailing space for the next word */
			g_free(quoted);
		}
		type_into_terminal(st, text->str);
	} else if (fg == FG_PYTHON) {
		for (guint i = 0; i < paths->len; i++) {
			char *lit = python_literal(paths->pdata[i]);
			g_string_append_printf(text, "%s%s", i ? ", " : "", lit);
			g_free(lit);
		}
		vte_terminal_paste_text(term, text->str);
	} else {   /* an editor: one path per line */
		for (guint i = 0; i < paths->len; i++)
			g_string_append_printf(text, "%s%s", i ? "\n" : "", (char *)paths->pdata[i]);
		vte_terminal_paste_text(term, text->str);
	}
	g_string_free(text, TRUE);
	g_ptr_array_unref(paths);

	/* The user will want to keep typing, so go back to the terminal */
	gtk_widget_grab_focus(st->terminal);
}

/* The marked files, or just the highlighted one (new array of new strings; may be empty) */
static GPtrArray *
chosen_paths(State *st)
{
	GPtrArray *paths = marked_paths(st);
	if (paths->len == 0) {
		/* "selected item" is owned by the selection model: do not unref it */
		GFileInfo *info = gtk_single_selection_get_selected_item(st->selection);
		char *path = info ? row_path(info) : NULL;
		if (path) g_ptr_array_add(paths, path);
	}
	return paths;
}

static void
paste_selected_path(State *st)
{
	if (foreground_kind(st, NULL) == FG_OTHER) return;
	paste_paths(st, chosen_paths(st));
	marks_clear(st);   /* done with them: no need to unmark by hand */
}


/* What the typed command previewed belongs to another tab / pane: forget it */
static void
preview_reset(State *st)
{
	g_free(st->last_buffer);
	st->last_buffer = NULL;
	if (st->preview_idle == 0) st->preview_idle = g_idle_add(preview_idle_cb, st);
}

/* tmux is no longer in front (detached, closed, another tab) */
static void
tmux_forget(State *st, gboolean back_to_shell_dir)
{
	if (st->tmux_client == 0 && st->tmux_tty == NULL) return;
	st->tmux_client = 0;
	st->tmux_pane_pid = 0;
	st->tmux_fhi = FALSE;
	g_clear_pointer(&st->tmux_tty, g_free);
	g_clear_pointer(&st->tmux_path, g_free);
	/* the terminal's own idea of the folder (from the shell's last prompt) is right again */
	const char *uri = back_to_shell_dir ? vte_terminal_get_current_directory_uri(VTE_TERMINAL(st->terminal)) : NULL;
	if (uri) {
		GFile *file = g_file_new_for_uri(uri);
		sidebar_set_dir(st, file);
		g_object_unref(file);
	}
}

/*
 * The answer of the tmux server: which pane has focus, its folder, and its terminal (so the
 * program in it can be looked up). Moving between panes (prefix + arrow...) lands here
 * within half a second and the file list follows.
 */
static void
on_tmux_pane(pid_t client, const FhiTmuxPane *pane, gpointer user_data)
{
	State *st = user_data;
	if (client != vte_fg_pid(st)) return;   /* tmux was left or the tab changed meanwhile */
	if (pane == NULL) {                     /* cannot ask (no tmux program?): act like plain tmux client */
		tmux_forget(st, FALSE);
		return;
	}

	gboolean new_pane = pane->pane_pid != st->tmux_pane_pid || g_strcmp0(pane->tty, st->tmux_tty) != 0;
	gboolean new_path = new_pane || g_strcmp0(pane->path, st->tmux_path) != 0;
	st->tmux_client = client;
	st->tmux_pane_pid = pane->pane_pid;
	if (new_pane) {
		g_free(st->tmux_tty);
		st->tmux_tty = g_strdup(pane->tty);
		st->tmux_fhi = fhi_tmux_pane_is_fhi(pane->pane_pid);
		g_hash_table_remove_all(st->llm_act);   /* the lit files were another pane's */
		preview_reset(st);
	}
	if (new_path) {
		g_free(st->tmux_path);
		st->tmux_path = g_strdup(pane->path);
		GFile *file = g_file_new_for_path(pane->path);
		sidebar_set_dir(st, file);
		g_object_unref(file);
		tab_set_title(st, st->terminal, pane->path);
	}
}

/* Remember that `key` (relative to the list's folder) was touched by the assistant */
static void
llm_mark(State *st, const char *key, gboolean created)
{
	LlmAct *act = g_hash_table_lookup(st->llm_act, key);
	if (act == NULL) {
		act = g_new0(LlmAct, 1);
		g_hash_table_insert(st->llm_act, g_strdup(key), act);
	}
	act->time = g_get_monotonic_time();
	act->created = act->created || created;   /* a file made and then edited is still "new" */
}

/* The watcher found files the assistant created or edited (runs on the main loop) */
static void
on_llm_changes(const char *root, GPtrArray *changes, gpointer user_data)
{
	State *st = user_data;
	char *dir = list_dir_path(st);
	gboolean rescan = FALSE;

	for (guint i = 0; dir && i < changes->len; i++) {
		const FhiLlmChange *c = changes->pdata[i];
		char *abs = g_build_filename(root, c->path, NULL);
		gsize dl = strlen(dir);
		if (strncmp(abs, dir, dl) == 0 && abs[dl] == '/' && abs[dl + 1] != '\0') {
			char *key = g_strdup(abs + dl + 1);
			if (!c->removed) llm_mark(st, key, c->created);
			/* every folder above it lights up too, so a change deep inside is visible */
			char *slash;
			gboolean first = TRUE;
			while ((slash = strrchr(key, '/')) != NULL) {
				*slash = '\0';
				if (first) {   /* an opened folder lists its files once: read it again */
					char *folder = g_build_filename(dir, key, NULL);
					if (g_hash_table_contains(st->expanded, folder)) rescan = TRUE;
					g_free(folder);
					first = FALSE;
				}
				if (!c->removed) llm_mark(st, key, FALSE);
			}
			g_free(key);
		}
		g_free(abs);
	}
	g_free(dir);
	g_ptr_array_unref(changes);

	if (rescan) peek_rescan(st);
	refresh_all_rows(st);
}

/* Start / stop / poll the watcher for the assistant in front of the terminal; fade old highlights */
static void
llm_update(State *st, pid_t pid, gboolean shell_in_front)
{
	const FhiLlmTool *tool = (pid > 0 && !shell_in_front) ? fhi_llm_detect(pid) : NULL;

	if (tool == NULL || pid != st->llm_pid) {
		if (st->llm_watch) {
			fhi_llm_watch_free(st->llm_watch);
			st->llm_watch = NULL;
		}
		st->llm = NULL;
		st->llm_pid = 0;
	}
	if (tool && st->llm == NULL) {
		st->llm = tool;
		st->llm_pid = pid;
		char *cwd = fhi_llm_cwd(pid);
		if (cwd) st->llm_watch = fhi_llm_watch_new(cwd, on_llm_changes, st);
		g_free(cwd);
		char *text = g_strdup_printf("\uf544 %s", tool->title);
		gtk_label_set_text(GTK_LABEL(st->llm_label), text);
		g_free(text);
		char *tip = g_strdup_printf("%s is running. Files it creates or edits light up in the list.\n"
		                            "Shift+Enter pastes the highlighted file%s.",
		                            tool->title, tool->mention ? " as an @mention" : "'s path");
		gtk_widget_set_tooltip_text(st->llm_label, tip);
		g_free(tip);
	}
	gtk_widget_set_visible(st->llm_label, st->llm != NULL);

	if (st->llm_watch) fhi_llm_watch_poll(st->llm_watch);
	if (st->llm_watch && (st->llm_tick++ % 2 == 0)) {   /* every second */
		/* Polling fallback for the top level: normally GTK's folder monitor shows new files by
		 * itself, but if it misses something, compare with the disk and reload (cheap). */
		if (st->resync_timer == 0) resync_directory(st);
	}

	/* highlights fade after a while */
	if (g_hash_table_size(st->llm_act) > 0) {
		gint64 limit = g_get_monotonic_time() - (gint64)LLM_LIT_SECONDS * G_USEC_PER_SEC;
		gboolean faded = FALSE;
		GHashTableIter it;
		gpointer value;
		g_hash_table_iter_init(&it, st->llm_act);
		while (g_hash_table_iter_next(&it, NULL, &value))
			if (((LlmAct *)value)->time < limit) {
				g_hash_table_iter_remove(&it);
				faded = TRUE;
			}
		if (faded) refresh_all_rows(st);
	}
}

/*
 * Every half second: is a shell other than zsh, or an ssh session, running in the
 * terminal? Nothing tells us when the foreground program changes, so we look. Then the
 * file list is dimmed, because its preview and cd features would not work (they are
 * about THIS machine), and a message or the ssh session card is shown over it.
 */
static gboolean
check_shell_support(gpointer user_data)
{
	State *st = user_data;
	if (st->notebook == NULL) return G_SOURCE_REMOVE;   /* the window was closed */

	/* tmux in front? Ask the server which pane has focus (answer arrives in on_tmux_pane) */
	pid_t outer = vte_fg_pid(st);
	if (outer > 0 && fhi_tmux_is_client(outer)) {
		if (st->tmux_client != 0 && st->tmux_client != outer) tmux_forget(st, FALSE);   /* another tmux */
		fhi_tmux_query(outer, on_tmux_pane, st);
	} else {
		tmux_forget(st, TRUE);
	}

	pid_t pid = foreground_pid(st);
	char *comm = foreground_comm(st);
	/* a script that is an app (see apps.c) is no shell anyone types in */
	gboolean app = g_object_get_data(G_OBJECT(st->terminal), "fhi-app") != NULL;
	const char *bad = (comm && !app && is_unsupported_shell(comm)) ? comm : NULL;

	if (g_strcmp0(bad, st->unsupported_shell) != 0) {
		g_free(st->unsupported_shell);
		st->unsupported_shell = g_strdup(bad);
		if (bad) {
			char *text = g_strdup_printf("%s is not supported", bad);
			gtk_label_set_text(GTK_LABEL(st->unsupported_label), text);
			g_free(text);
		}
		gtk_widget_set_visible(st->unsupported_label, bad != NULL);
	}

	/* ssh: start / stop watching it */
	if (comm && pid > 0 && strcmp(comm, "ssh") == 0) {
		if (st->ssh && fhi_ssh_pid(st->ssh) != pid) {   /* a new ssh replaced the old one */
			fhi_ssh_free(st->ssh);
			st->ssh = NULL;
		}
		if (st->ssh == NULL) st->ssh = fhi_ssh_new(pid);
	} else if (st->ssh) {
		fhi_ssh_free(st->ssh);
		st->ssh = NULL;
	}
	fhi_ssh_card_update(st->ssh_card, st->ssh);
	llm_update(st, pid, pid == effective_shell_pid(st) || st->ssh != NULL);

	gboolean dim = bad != NULL || st->ssh != NULL;
	gtk_widget_set_sensitive(st->left_panel, !dim);
	if (dim) gtk_widget_add_css_class(st->left_panel, "fhi-dim");
	else gtk_widget_remove_css_class(st->left_panel, "fhi-dim");

	g_free(comm);
	return G_SOURCE_CONTINUE;
}

/* ======================================================================== */
/* Tabs                                                                       */
/*                                                                            */
/* Every tab is a VteTerminal (a page of st->notebook) with its own shell. The  */
/* file list, the preview and everything else follow the tab in front, which   */
/* is st->terminal.                                                           */
/* ======================================================================== */

/* Start zsh in `terminal`, with FHI's startup files (see zsh/.zshrc) */
static void
spawn_shell(State *st, GtkWidget *terminal, const char *cwd, char **run)
{
	char *zsh[] = { "zsh", NULL };
	char **command = run ? run : zsh;

	/*
	 * Make zsh load OUR startup files (see zsh/.zshrc), which in turn load the
	 * user's own ones and add the hook that reports the working directory.
	 *   - FHI_USER_ZDOTDIR: where the user's files live (their ZDOTDIR if they
	 *     set one, otherwise their home directory)
	 *   - FHI_ZDOTDIR / ZDOTDIR: our folder (the path is baked in by CMake)
	 */
	char **envp = g_get_environ();
	const char *user_zdotdir = g_environ_getenv(envp, "FHI_USER_ZDOTDIR");   /* set already when FHI runs inside FHI */
	char *own = NULL;
	if (user_zdotdir == NULL) {
		own = g_strdup(g_environ_getenv(envp, "ZDOTDIR"));
		if (!own) own = g_strdup(g_get_home_dir());
		user_zdotdir = own;
	}
	envp = g_environ_setenv(envp, "FHI_USER_ZDOTDIR", user_zdotdir, TRUE);
	envp = g_environ_setenv(envp, "FHI_ZDOTDIR", FHI_ZSH_DIR, TRUE);
	if (run == NULL) envp = g_environ_setenv(envp, "ZDOTDIR", FHI_ZSH_DIR, TRUE);
	g_free(own);
	/* zsh/.zshrc greets with "please select the file" */
	if (st->picker) envp = g_environ_setenv(envp, "FHI_PICK", st->picker->save ? "save" :
	    st->picker->directory ? (st->picker->multiple ? "folders" : "folder") : st->picker->multiple ? "files" : "file", TRUE);
	else envp = g_environ_unsetenv(envp, "FHI_PICK");
	/* these were for our own window, not for programs started in it */
	envp = g_environ_unsetenv(envp, "XDG_ACTIVATION_TOKEN");
	envp = g_environ_unsetenv(envp, "DESKTOP_STARTUP_ID");

	vte_terminal_spawn_async(VTE_TERMINAL(terminal),
	    VTE_PTY_DEFAULT,
	    cwd,          /* working directory  */
	    command,      /* command */
	    envp,         /* environment */
	    G_SPAWN_SEARCH_PATH, /* spawn flags: look up zsh in PATH */
	    NULL, NULL, NULL, /* child setup, data, destroy */
	    -1,           /* timeout */
	    NULL,         /* cancellable */
	    child_ready,  /* callback */
	    st);          /* user_data */
	g_strfreev(envp); /* VTE made its own copy */
}

static void apply_terminal_theme_one(State *st, VteTerminal *term);
static void apply_terminal_font(State *st, VteTerminal *term);

/* The tab bar only shows when there is more than one tab */
static void
tabs_update_bar(State *st)
{
	gtk_notebook_set_show_tabs(GTK_NOTEBOOK(st->notebook), gtk_notebook_get_n_pages(GTK_NOTEBOOK(st->notebook)) > 1);
}

static void menu_set_open(State *st, gboolean open);
static void show_folder_path(State *st, const char *dir);

static void
on_link_opened(GObject *source, GAsyncResult *res, gpointer user_data)
{
	State *st = user_data;
	GError *error = NULL;
	if (g_app_info_launch_default_for_uri_finish(res, &error)) return;
	if (st->notebook) show_status(st, error->message);
	g_error_free(error);
}

/* Ctrl+click on a link in the terminal */
static void
on_link(const char *uri, gpointer user_data)
{
	State *st = user_data;
	if (g_ascii_strncasecmp(uri, "file:", 5) == 0) {
		char *host = NULL;
		char *path = g_filename_from_uri(uri, &host, NULL);
		gboolean here = path && (host == NULL || *host == '\0' || g_ascii_strcasecmp(host, "localhost") == 0 ||
		                         g_ascii_strcasecmp(host, g_get_host_name()) == 0);
		gboolean there = here && g_file_test(path, G_FILE_TEST_EXISTS);
		gboolean dir = there && g_file_test(path, G_FILE_TEST_IS_DIR);
		if (path && !here) show_status(st, "That file is on another computer");
		else if (!there) show_status(st, "That file does not exist");
		else if (dir && !st->picker) show_folder_path(st, path);
		g_free(path);
		g_free(host);
		if (!there || dir) return;
	}
	GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gtk_widget_get_display(st->window));
	g_app_info_launch_default_for_uri_async(uri, G_APP_LAUNCH_CONTEXT(ctx), NULL, on_link_opened, st);
	g_object_unref(ctx);
}

/* A new tab, starting in `cwd` (NULL = home). `select`: bring it to the front.
 * `run`: a command instead of zsh, normally NULL. */
static GtkWidget *
tab_new(State *st, const char *cwd, gboolean select, char **run)
{
	GtkNotebook *nb = GTK_NOTEBOOK(st->notebook);
	GtkWidget *terminal = vte_terminal_new();
	gtk_widget_set_hexpand(terminal, TRUE);
	gtk_widget_set_vexpand(terminal, TRUE);
	g_signal_connect(terminal, "child-exited", G_CALLBACK(child_exited), st);
	g_signal_connect(terminal, "current-directory-uri-changed", G_CALLBACK(on_cwd_changed), st);
	/* The command being typed arrives through the terminal title (see zsh/.zshrc) */
	g_signal_connect(terminal, "window-title-changed", G_CALLBACK(on_title_changed), st);
	fhi_links_attach(VTE_TERMINAL(terminal), on_link, st);

	if (cwd == NULL) cwd = g_get_home_dir();
	GtkWidget *label = gtk_label_new(NULL);
	gtk_label_set_max_width_chars(GTK_LABEL(label), 18);
	gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
	if (st->terminal == NULL) st->terminal = terminal;   /* the very first tab */
	int num = gtk_notebook_append_page(nb, terminal, label);
	gtk_notebook_set_tab_reorderable(nb, terminal, TRUE);
	tab_set_title(st, terminal, cwd);
	tabs_update_bar(st);

	apply_terminal_theme_one(st, VTE_TERMINAL(terminal));
	apply_terminal_font(st, VTE_TERMINAL(terminal));
	/* what the list shows until the shell reports its folder */
	g_object_set_data_full(G_OBJECT(terminal), "fhi-start-dir", g_strdup(cwd), g_free);
	if (run) g_object_set_data(G_OBJECT(terminal), "fhi-command", GINT_TO_POINTER(1));
	spawn_shell(st, terminal, cwd, run);
	if (select) {
		gtk_notebook_set_current_page(nb, num);
		gtk_widget_grab_focus(terminal);
	}
	return terminal;
}

/* A tab with one of the apps of apps.c in it (an editor, a script...) */
static void
app_tab_title(State *st, GtkWidget *terminal, const char *title)
{
	g_object_set_data(G_OBJECT(terminal), "fhi-app", GINT_TO_POINTER(1));
	char *valid = g_utf8_make_valid(title, -1);
	gtk_notebook_set_tab_label_text(GTK_NOTEBOOK(st->notebook), terminal, valid);
	g_free(valid);
}

/* `FHI --run <app> <files>` was started somewhere: a text file was double-clicked, say */
static void
on_run_call(const char *app, const char *const *uris, const char *token, gpointer user_data)
{
	State *st = user_data;
	FhiAppRun *run = fhi_app_run_new(app, uris);
	menu_set_open(st, FALSE);
	app_tab_title(st, tab_new(st, run->cwd, TRUE, run->argv), run->title);
	fhi_app_run_free(run);
	if (token[0]) gtk_window_set_startup_id(GTK_WINDOW(st->window), token);   /* Wayland: may we come to the front? */
	gtk_window_present(GTK_WINDOW(st->window));
}

/* The tab in front changed (clicked, Ctrl+PageUp/Down, one was closed): everything follows it */
static void
on_tab_switched(GtkNotebook *nb, GtkWidget *page, guint num, gpointer user_data)
{
	State *st = user_data;
	if (st->dir_list == NULL || page == st->terminal) return;

	gboolean list_focused = list_has_focus(st);
	st->terminal = page;
	st->shell_pid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(page), "fhi-shell-pid"));
	tmux_forget(st, FALSE);   /* the new tab may be in tmux too: the next check finds out */
	g_hash_table_remove_all(st->llm_act);

	const char *uri = vte_terminal_get_current_directory_uri(VTE_TERMINAL(page));
	if (uri) {
		GFile *file = g_file_new_for_uri(uri);
		sidebar_set_dir(st, file);
		g_object_unref(file);
	} else {
		const char *start = g_object_get_data(G_OBJECT(page), "fhi-start-dir");
		GFile *file = g_file_new_for_path(start ? start : g_get_home_dir());
		sidebar_set_dir(st, file);
		g_object_unref(file);
	}
	preview_reset(st);
	check_shell_support(st);   /* ssh / llm / unsupported-shell state of this tab, right away */
	refresh_all_rows(st);
	if (!list_focused) gtk_widget_grab_focus(page);
}

/* Switch tabs, wrapping around: step is +1 or -1 */
static void
tab_step(State *st, int step)
{
	GtkNotebook *nb = GTK_NOTEBOOK(st->notebook);
	int n = gtk_notebook_get_n_pages(nb);
	if (n < 2) return;
	gtk_notebook_set_current_page(nb, (gtk_notebook_get_current_page(nb) + step + n) % n);
}

typedef struct { State *st; GtkWidget *terminal; } CloseJob;

static gboolean
tab_close_cb(gpointer data)
{
	CloseJob *job = data;
	State *st = job->st;
	GtkNotebook *nb = st->notebook ? GTK_NOTEBOOK(st->notebook) : NULL;
	/* closing the window ends every shell: then there is no notebook left to take tabs out of */
	int num = nb ? gtk_notebook_page_num(nb, job->terminal) : -1;
	if (num >= 0) {
		if (gtk_notebook_get_n_pages(nb) <= 1) {
			gtk_window_destroy(GTK_WINDOW(st->window));   /* the last tab: leave */
		} else {
			/* move to a neighbour first, so st->terminal never points at a dead widget */
			if (job->terminal == st->terminal) gtk_notebook_set_current_page(nb, num > 0 ? num - 1 : 1);
			gtk_notebook_remove_page(nb, gtk_notebook_page_num(nb, job->terminal));
			tabs_update_bar(st);
		}
	}
	g_object_unref(job->terminal);
	g_free(job);
	return G_SOURCE_REMOVE;
}

/* Closing from inside the terminal's own signal is asking for trouble: do it a moment later */
static void
tab_close_later(State *st, GtkWidget *terminal)
{
	CloseJob *job = g_new(CloseJob, 1);
	job->st = st;
	job->terminal = g_object_ref(terminal);
	g_idle_add(tab_close_cb, job);
}

/* Ctrl+Shift+W: end the shell of the tab in front (the tab closes by itself when it is gone) */
static void
tab_close_current(State *st)
{
	if (gtk_notebook_get_n_pages(GTK_NOTEBOOK(st->notebook)) < 2 || st->shell_pid <= 0) return;
	kill(st->shell_pid, SIGHUP);
}

static void
on_new_tab_clicked(GtkButton *button, gpointer user_data)
{
	State *st = user_data;
	char *dir = list_dir_path(st);
	tab_new(st, dir, TRUE, NULL);
	g_free(dir);
}

static void menu_set_open(State *st, gboolean open);
static void filter_end(State *st, gboolean clear);

/* ======================================================================== */
/* File manager                                                               */
/*                                                                            */
/* Showing folders and files for other programs (see filecalls.c), and copy,   */
/* move, rename, trash, undo in the list (the work itself is in fileops.c).    */
/* ======================================================================== */

static gboolean
status_hide(gpointer user_data)
{
	State *st = user_data;
	st->status_timer = 0;
	gtk_widget_set_visible(st->status_label, FALSE);
	return G_SOURCE_REMOVE;
}

/* A line under the file list that goes away by itself */
static void
show_status(State *st, const char *text)
{
	gtk_label_set_text(GTK_LABEL(st->status_label), text);
	gtk_widget_set_visible(st->status_label, TRUE);
	if (st->status_timer) g_source_remove(st->status_timer);
	st->status_timer = g_timeout_add_seconds(6, status_hide, st);
}

/* ---- "show this file": highlight it once the list has loaded ---- */

static void
pick_forget(State *st)
{
	if (st->pick_names == NULL) return;
	g_clear_pointer(&st->pick_names, g_hash_table_unref);
	g_clear_pointer(&st->pick_dir, g_free);
	gtk_filter_changed(st->hidden_filter, GTK_FILTER_CHANGE_DIFFERENT);   /* hidden files it showed */
}

/* The same folder, whatever links lead to it? */
static gboolean
same_dir(const char *a, const char *b)
{
	struct stat sa, sb;
	return a && b && stat(a, &sa) == 0 && stat(b, &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

static gboolean
pick_apply(gpointer user_data)
{
	State *st = user_data;
	if (st->pick_names == NULL || st->pick_applied || gtk_directory_list_is_loading(st->dir_list))
		return G_SOURCE_REMOVE;
	char *dir = list_dir_path(st);
	gboolean here = same_dir(dir, st->pick_dir);
	g_free(dir);
	if (!here) {   /* not there yet, or gone somewhere else since */
		if (g_get_monotonic_time() > st->pick_until) pick_forget(st);
		return G_SOURCE_REMOVE;
	}

	gboolean several = g_hash_table_size(st->pick_names) > 1 && marks_allowed(st);
	guint first = GTK_INVALID_LIST_POSITION;
	guint n = g_list_model_get_n_items(G_LIST_MODEL(st->selection));
	for (guint i = 0; i < n; i++) {
		GFileInfo *info = g_list_model_get_item(G_LIST_MODEL(st->selection), i);
		char *path = row_depth(info) == 0 ? row_path(info) : NULL;   /* NULL for a ghost */
		if (path && g_hash_table_contains(st->pick_names, g_file_info_get_name(info))) {
			if (first == GTK_INVALID_LIST_POSITION) first = i;
			if (several && can_mark(st, path)) g_hash_table_add(st->marked, g_strdup(path));
		}
		g_free(path);
		g_object_unref(info);
	}
	if (first != GTK_INVALID_LIST_POSITION) {
		st->pick_applied = TRUE;
		select_row(st, first);
		if (several) marks_changed(st);
	}
	return G_SOURCE_REMOVE;
}

/* The row can only be scrolled to once the list has a size (a new window has none at first) */
static gboolean
pick_scroll(gpointer user_data)
{
	State *st = user_data;
	pick_apply(st);
	if (st->pick_names && st->pick_applied) select_row(st, gtk_single_selection_get_selected(st->selection));
	return G_SOURCE_REMOVE;
}

static void
on_dir_loading(GObject *list, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	if (!gtk_directory_list_is_loading(GTK_DIRECTORY_LIST(list)) && st->preview_idle == 0)
		st->preview_idle = g_idle_add(preview_idle_cb, st);   /* group_update() waits for the end */
	if (st->pick_names == NULL) return;
	if (gtk_directory_list_is_loading(GTK_DIRECTORY_LIST(list))) {
		/* reloading (zsh's first prompt does that): the highlight is lost, so set it again.
		 * Later than that it is the user going somewhere, and none of our business. */
		if (g_get_monotonic_time() < st->pick_until) st->pick_applied = FALSE;
	} else {
		g_idle_add(pick_apply, st);   /* not now: the models are in the middle of changing */
	}
}

/* Highlight the files of `show` in its folder, which the list shows or is about to */
static void
pick_files(State *st, const FhiShow *show)
{
	pick_forget(st);
	if (show->names->len == 0) return;
	st->pick_dir = g_strdup(show->dir);
	st->pick_names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (guint i = 0; i < show->names->len; i++) {
		g_hash_table_add(st->pick_names, g_strdup(show->names->pdata[i]));
		if (g_hash_table_contains(st->system_names, show->names->pdata[i])) st->group_open = TRUE;
	}
	st->pick_until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
	st->pick_applied = FALSE;
	gtk_filter_changed(st->hidden_filter, GTK_FILTER_CHANGE_DIFFERENT);
	gtk_widget_grab_focus(st->list_view);
	g_idle_add(pick_apply, st);
	g_timeout_add(400, pick_scroll, st);
}

/* Show a folder in a tab: the one that is there already, or a new one */
static void
show_folder(State *st, const FhiShow *show)
{
	menu_set_open(st, FALSE);
	GtkNotebook *nb = GTK_NOTEBOOK(st->notebook);
	int found = -1;
	for (int i = 0; i < gtk_notebook_get_n_pages(nb) && found < 0; i++) {
		GtkWidget *page = gtk_notebook_get_nth_page(nb, i);
		if (g_object_get_data(G_OBJECT(page), "fhi-command")) continue;
		/* the tab in front may show something else than its shell's folder (tmux, ssh) */
		if (page == st->terminal && (tmux_mode(st) || !gtk_widget_get_sensitive(st->left_panel))) continue;
		const char *uri = vte_terminal_get_current_directory_uri(VTE_TERMINAL(page));
		char *path = uri ? g_filename_from_uri(uri, NULL, NULL)
		                 : g_strdup(g_object_get_data(G_OBJECT(page), "fhi-start-dir"));
		if (same_dir(path, show->dir)) found = i;
		g_free(path);
	}
	if (found >= 0) gtk_notebook_set_current_page(nb, found);
	else tab_new(st, show->dir, TRUE, NULL);
	if (show->names->len > 0) filter_end(st, TRUE);   /* a filter could hide the file */
	pick_files(st, show);
}

static void
show_folder_path(State *st, const char *dir)
{
	FhiShow show = { (char *)dir, g_ptr_array_new(), NULL };
	show_folder(st, &show);
	g_ptr_array_unref(show.names);
}

/* ---- network shares, phones, drives ---- */

typedef struct { State *st; GFile *file; } RemoteJob;

static void
on_remote_mounted(GObject *source, GAsyncResult *res, gpointer user_data)
{
	RemoteJob *job = user_data;
	GError *error = NULL;
	g_file_mount_enclosing_volume_finish(G_FILE(source), res, &error);
	if (error && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED)) {
		if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED)) show_status(job->st, error->message);
	} else {
		char *path = g_file_get_path(job->file);
		char *dir = NULL;
		if (path && g_file_test(path, G_FILE_TEST_IS_DIR)) dir = g_strdup(path);
		else if (path) dir = g_path_get_dirname(path);
		if (dir) show_folder_path(job->st, dir);
		else show_status(job->st, "Connected, but it has no folder here (is gvfs-fuse installed?)");
		g_free(dir);
		g_free(path);
	}
	g_clear_error(&error);
	g_object_unref(job->file);
	g_free(job);
}

/* Connect to a share or phone (asks for a password if needed), then show it */
static void
show_remote(State *st, GFile *file)
{
	RemoteJob *job = g_new0(RemoteJob, 1);
	job->st = st;
	job->file = g_object_ref(file);
	char *uri = g_file_get_uri(file);
	char *text = g_strdup_printf("Connecting to %s…", uri);
	show_status(st, text);
	g_free(text);
	g_free(uri);
	GMountOperation *ask = gtk_mount_operation_new(GTK_WINDOW(st->window));
	g_file_mount_enclosing_volume(file, G_MOUNT_MOUNT_NONE, ask, NULL, on_remote_mounted, job);
	g_object_unref(ask);
}

/* `FHI <folder>` was started, or a browser's "Show in folder" (filecalls.c) */
static void
on_open_call(const char *const *uris, gboolean select, const char *token, gpointer user_data)
{
	State *st = user_data;
	GPtrArray *shows = fhi_calls_group(uris, select);
	for (guint i = 0; i < shows->len; i++) {
		FhiShow *s = shows->pdata[i];
		if (s->dir) show_folder(st, s);
		else show_remote(st, s->remote);
	}
	g_ptr_array_unref(shows);
	if (token[0]) gtk_window_set_startup_id(GTK_WINDOW(st->window), token);   /* Wayland: may we come to the front? */
	gtk_window_present(GTK_WINDOW(st->window));
}

static void
on_window_active(GObject *window, GParamSpec *pspec, gpointer user_data)
{
	if (gtk_window_is_active(GTK_WINDOW(window))) fhi_calls_claim();
}

/* ---- operations and undo ---- */

typedef struct {
	FhiOpKind kind;      /* what was done */
	GPtrArray *items;    /* FhiOpItem */
} Undo;

static void
undo_free(gpointer p)
{
	Undo *u = p;
	g_ptr_array_unref(u->items);
	g_free(u);
}

#define UNDO_MAX 50

static void
undo_push(State *st, FhiOpKind kind, GPtrArray *items /* taken */)
{
	Undo *u = g_new0(Undo, 1);
	u->kind = kind;
	u->items = items;
	g_ptr_array_add(st->undo, u);
	if (st->undo->len > UNDO_MAX) g_ptr_array_remove_index(st->undo, 0);
}

enum { OP_NORMAL, OP_IS_UNDO, OP_RESTORE };

static void
on_op_done(FhiOp *op, gpointer user_data)
{
	State *st = user_data;
	guint n = op->done->len;
	static const char *const what[] = { "Copied", "Moved", "Trashed", "Deleted" };
	const char *word = op->tag == OP_IS_UNDO ? "Undone:" : op->tag == OP_RESTORE ? "Restored" : what[op->kind];
	GString *text = g_string_new(NULL);
	if (n > 0) g_string_append_printf(text, "%s %u item%s. ", word, n, n == 1 ? "" : "s");
	if (op->failed > 0) g_string_append_printf(text, "%u failed: %s", op->failed, op->error);

	if (n > 0 && op->tag == OP_NORMAL && op->kind != FHI_OP_DELETE) {
		undo_push(st, op->kind, g_steal_pointer(&op->done));
		if (op->failed == 0) g_string_append(text, "Ctrl+Z undoes it.");
	}
	show_status(st, g_strstrip(text->str));
	g_string_free(text, TRUE);
	if (st->resync_timer == 0) st->resync_timer = g_timeout_add(300, resync_directory, st);
	if (st->preview_idle == 0) st->preview_idle = g_idle_add(preview_idle_cb, st);
	peek_rescan(st);   /* opened folders are not watched */
}

/* Start `op`, or drop it if there is nothing to do */
static void
op_start(State *st, FhiOp *op, int tag)
{
	if (op->todo->len == 0) {
		fhi_op_free(op);
		return;
	}
	op->tag = tag;
	if (op->todo->len > 1 || op->kind == FHI_OP_COPY) show_status(st, "Working…");
	fhi_op_run(op, on_op_done, st);
}

static void
undo_last(State *st)
{
	if (st->undo->len == 0) {
		show_status(st, "Nothing to undo");
		return;
	}
	Undo *u = g_ptr_array_steal_index(st->undo, st->undo->len - 1);
	/* a copy is undone by trashing the copies; everything else by moving back */
	FhiOp *op = fhi_op_new(u->kind == FHI_OP_COPY ? FHI_OP_TRASH : FHI_OP_MOVE, NULL);
	for (guint i = u->items->len; i-- > 0; ) {
		FhiOpItem *it = u->items->pdata[i];
		if (it->to == NULL) continue;   /* trashed, but we could not find out where to */
		if (u->kind == FHI_OP_COPY) fhi_op_add(op, it->to, NULL);
		else fhi_op_add(op, it->to, it->from);
	}
	undo_free(u);
	op_start(st, op, OP_IS_UNDO);
}

/* Copy or move `files` (GFile*) into folder `dest`. Files that are in it already are left alone
 * unless `same_too` (pasting a copy next to the original). `move_near`: copy files that are on
 * another drive, like every file manager does when dragging. */
static void
transfer(State *st, GSList *files, const char *dest, gboolean move, gboolean same_too, gboolean move_near)
{
	GFile *dir = g_file_new_for_path(dest);
	FhiOp *op[2] = { fhi_op_new(FHI_OP_COPY, dir), fhi_op_new(FHI_OP_MOVE, dir) };
	struct stat sd, sf;
	gboolean dest_ok = stat(dest, &sd) == 0;
	for (GSList *l = files; l; l = l->next) {
		GFile *f = l->data;
		GFile *parent = g_file_get_parent(f);
		char *parent_path = parent ? g_file_get_path(parent) : NULL;
		gboolean same = same_dir(parent_path, dest);
		g_free(parent_path);
		g_clear_object(&parent);
		if ((same && (move || !same_too)) || g_file_equal(f, dir)) continue;
		char *path = g_file_get_path(f);
		gboolean mv = move;
		if (mv && move_near) mv = path && dest_ok && lstat(path, &sf) == 0 && sf.st_dev == sd.st_dev;
		if (mv && !g_file_is_native(f)) mv = FALSE;   /* a picture from a web page */
		fhi_op_add(op[mv], f, NULL);
		g_free(path);
	}
	for (int i = 0; i < 2; i++) op_start(st, op[i], OP_NORMAL);
	g_object_unref(dir);
}

static gboolean
list_is_trash(State *st)
{
	char *dir = list_dir_path(st);
	gboolean yes = fhi_trash_is_dir(dir);
	g_free(dir);
	return yes;
}

/* A yes/no question; `func` gets called with `data` if the answer is yes */
typedef struct { State *st; GCallback func; gpointer data; GDestroyNotify free_data; } Ask;

static void
on_ask_answer(GtkDialog *dialog, int response, gpointer user_data)
{
	Ask *ask = user_data;
	if (response == GTK_RESPONSE_YES) ((void (*)(State *, gpointer))ask->func)(ask->st, ask->data);
	else if (ask->free_data) ask->free_data(ask->data);
	g_free(ask);
	gtk_window_destroy(GTK_WINDOW(dialog));
}

G_GNUC_BEGIN_IGNORE_DEPRECATIONS   /* GtkMessageDialog: its replacement needs GTK 4.10 */
static void
ask_first(State *st, const char *question, const char *yes, GCallback func, gpointer data, GDestroyNotify free_data)
{
	Ask *ask = g_new0(Ask, 1);
	ask->st = st;
	ask->func = func;
	ask->data = data;
	ask->free_data = free_data;
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(st->window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
	    GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", question);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "This can't be undone.");
	gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
	gtk_dialog_add_button(GTK_DIALOG(d), yes, GTK_RESPONSE_YES);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
	g_signal_connect(d, "response", G_CALLBACK(on_ask_answer), ask);
	gtk_window_present(GTK_WINDOW(d));
}
G_GNUC_END_IGNORE_DEPRECATIONS

static FhiOp *
op_for_paths(FhiOpKind kind, GPtrArray *paths)
{
	FhiOp *op = fhi_op_new(kind, NULL);
	for (guint i = 0; i < paths->len; i++) {
		GFile *f = g_file_new_for_path(paths->pdata[i]);
		fhi_op_add(op, f, NULL);
		g_object_unref(f);
	}
	return op;
}

static void
delete_for_good(State *st, gpointer paths)
{
	op_start(st, op_for_paths(FHI_OP_DELETE, paths), OP_NORMAL);
	g_ptr_array_unref(paths);
	marks_clear(st);
}

/* Delete: to the trash; files that are in the trash already: for good, after asking */
static void
trash_paths(State *st, GPtrArray *paths /* taken */)
{
	if (paths->len == 0) {
		g_ptr_array_unref(paths);
	} else if (list_is_trash(st)) {
		char *q = g_strdup_printf("Delete %u item%s for good?", paths->len, paths->len == 1 ? "" : "s");
		ask_first(st, q, "Delete", G_CALLBACK(delete_for_good), paths, (GDestroyNotify)g_ptr_array_unref);
		g_free(q);
	} else {
		op_start(st, op_for_paths(FHI_OP_TRASH, paths), OP_NORMAL);
		g_ptr_array_unref(paths);
		marks_clear(st);
	}
}

/* Back to where they were before they were trashed */
static void
restore_paths(State *st, GPtrArray *paths)
{
	FhiOp *op = fhi_op_new(FHI_OP_MOVE, NULL);
	for (guint i = 0; i < paths->len; i++) {
		char *origin = fhi_trash_origin(paths->pdata[i]);
		if (origin == NULL) continue;
		char *parent = g_path_get_dirname(origin);
		g_mkdir_with_parents(parent, 0755);   /* its folder may be gone */
		GFile *from = g_file_new_for_path(paths->pdata[i]);
		GFile *to = g_file_new_for_path(origin);
		fhi_op_add(op, from, to);
		g_object_unref(from);
		g_object_unref(to);
		g_free(parent);
		g_free(origin);
	}
	op_start(st, op, OP_RESTORE);
	marks_clear(st);
}

static void
empty_trash(State *st, gpointer dir)
{
	op_start(st, fhi_trash_empty_op(dir), OP_NORMAL);
	g_free(dir);
}

/* ---- clipboard ---- */

/* The way file managers tell each other "cut" from "copy": this type, and a first line saying which */
#define CUT_MIME "x-special/gnome-copied-files"

static void
clipboard_put(State *st, GPtrArray *paths, gboolean cut)
{
	if (paths->len == 0) return;
	GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
	GString *text = g_string_new(cut ? "cut" : "copy");
	for (guint i = 0; i < paths->len; i++) {
		GFile *f = g_file_new_for_path(paths->pdata[i]);
		char *uri = g_file_get_uri(f);
		g_string_append_printf(text, "\n%s", uri);
		g_free(uri);
		g_ptr_array_add(files, f);
	}
	GdkFileList *list = gdk_file_list_new_from_array((GFile **)files->pdata, files->len);
	GBytes *bytes = g_string_free_to_bytes(text);
	GdkContentProvider *both[2] = {
		gdk_content_provider_new_for_bytes(CUT_MIME, bytes),
		gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, list),
	};
	GdkContentProvider *all = gdk_content_provider_new_union(both, 2);   /* takes both */
	gdk_clipboard_set_content(gtk_widget_get_clipboard(st->window), all);
	g_object_unref(all);
	g_bytes_unref(bytes);
	g_boxed_free(GDK_TYPE_FILE_LIST, list);
	g_ptr_array_unref(files);

	char *msg = g_strdup_printf("%s %u item%s", cut ? "Cut" : "Copied", paths->len, paths->len == 1 ? "" : "s");
	show_status(st, msg);
	g_free(msg);
	marks_clear(st);
}

typedef struct { State *st; char *dest; } PasteJob;

static void
paste_job_free(PasteJob *job)
{
	g_free(job->dest);
	g_free(job);
}

/* Save a picture (from a browser or a screenshot) as a new file */
static void
save_picture(State *st, GdkTexture *texture, const char *dest)
{
	char *path = g_build_filename(dest, "Picture.png", NULL);
	for (int n = 2; g_file_test(path, G_FILE_TEST_EXISTS); n++) {
		char *name = g_strdup_printf("Picture (%d).png", n);
		g_free(path);
		path = g_build_filename(dest, name, NULL);
		g_free(name);
	}
	if (!gdk_texture_save_to_png(texture, path)) show_status(st, "The picture could not be saved");
	g_free(path);
}

static void
on_paste_value(GObject *clipboard, GAsyncResult *res, gpointer user_data)
{
	PasteJob *job = user_data;
	const GValue *v = gdk_clipboard_read_value_finish(GDK_CLIPBOARD(clipboard), res, NULL);
	if (v && G_VALUE_HOLDS(v, GDK_TYPE_FILE_LIST)) {
		GSList *files = gdk_file_list_get_files(g_value_get_boxed(v));
		transfer(job->st, files, job->dest, FALSE, TRUE, FALSE);
		g_slist_free(files);
	} else if (v && G_VALUE_HOLDS(v, GDK_TYPE_TEXTURE)) {
		save_picture(job->st, g_value_get_object(v), job->dest);
	}
	paste_job_free(job);
}

static void
on_paste_spliced(GObject *out, GAsyncResult *res, gpointer user_data)
{
	PasteJob *job = user_data;
	if (g_output_stream_splice_finish(G_OUTPUT_STREAM(out), res, NULL) >= 0) {
		GBytes *bytes = g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(out));
		char *text = g_strndup(g_bytes_get_data(bytes, NULL), g_bytes_get_size(bytes));
		char **lines = g_strsplit(text, "\n", -1);
		gboolean cut = g_strcmp0(lines[0], "cut") == 0;
		GSList *files = NULL;
		for (guint i = 1; lines[0] && lines[i]; i++) {
			g_strchomp(lines[i]);
			if (lines[i][0]) files = g_slist_prepend(files, g_file_new_for_uri(lines[i]));
		}
		files = g_slist_reverse(files);
		transfer(job->st, files, job->dest, cut, TRUE, FALSE);
		if (cut) gdk_clipboard_set_content(gtk_widget_get_clipboard(job->st->window), NULL);   /* pasting twice makes no sense */
		g_slist_free_full(files, g_object_unref);
		g_strfreev(lines);
		g_free(text);
		g_bytes_unref(bytes);
	}
	g_object_unref(out);
	paste_job_free(job);
}

static void
on_paste_stream(GObject *clipboard, GAsyncResult *res, gpointer user_data)
{
	GInputStream *in = gdk_clipboard_read_finish(GDK_CLIPBOARD(clipboard), res, NULL, NULL);
	if (in == NULL) {
		paste_job_free(user_data);
		return;
	}
	GOutputStream *out = g_memory_output_stream_new_resizable();
	g_output_stream_splice_async(out, in, G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET,
	    G_PRIORITY_DEFAULT, NULL, on_paste_spliced, user_data);
	g_object_unref(in);
}

static void
clipboard_paste(State *st)
{
	char *dest = list_dir_path(st);
	if (dest == NULL) return;
	PasteJob *job = g_new0(PasteJob, 1);
	job->st = st;
	job->dest = dest;
	GdkClipboard *cb = gtk_widget_get_clipboard(st->window);
	GdkContentFormats *has = gdk_clipboard_get_formats(cb);
	if (gdk_content_formats_contain_mime_type(has, CUT_MIME)) {
		static const char *mimes[] = { CUT_MIME, NULL };
		gdk_clipboard_read_async(cb, mimes, G_PRIORITY_DEFAULT, NULL, on_paste_stream, job);
	} else if (gdk_content_formats_contain_gtype(has, GDK_TYPE_FILE_LIST) ||
	           gdk_content_formats_contain_mime_type(has, "text/uri-list")) {
		gdk_clipboard_read_value_async(cb, GDK_TYPE_FILE_LIST, G_PRIORITY_DEFAULT, NULL, on_paste_value, job);
	} else if (gdk_content_formats_contain_mime_type(has, "image/png")) {
		gdk_clipboard_read_value_async(cb, GDK_TYPE_TEXTURE, G_PRIORITY_DEFAULT, NULL, on_paste_value, job);
	} else {
		show_status(st, "There are no files to paste");
		paste_job_free(job);
	}
}

/* ---- rename, new folder ---- */

typedef struct { State *st; GtkWidget *window, *entry; char *path; gboolean new_folder; } NameJob;

static void
on_name_ok(GtkWidget *w, gpointer user_data)
{
	NameJob *job = user_data;
	State *st = job->st;
	const char *name = gtk_editable_get_text(GTK_EDITABLE(job->entry));
	GError *error = NULL;
	if (name[0] == '\0' || strchr(name, '/') || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
		show_status(st, "That is not a possible name");
		return;
	}
	char *dir = job->new_folder ? g_strdup(job->path) : g_path_get_dirname(job->path);
	char *to_path = g_build_filename(dir, name, NULL);
	GFile *from = g_file_new_for_path(job->path), *to = g_file_new_for_path(to_path);
	if (job->new_folder) {
		g_file_make_directory(to, NULL, &error);
	} else if (strcmp(job->path, to_path) != 0 && g_file_move(from, to, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, &error)) {
		GPtrArray *items = fhi_op_items_new();
		fhi_op_items_add(items, from, to);
		undo_push(st, FHI_OP_MOVE, items);
	}
	if (error) {
		show_status(st, error->message);
		g_clear_error(&error);
	} else {
		FhiShow show = { dir, g_ptr_array_new(), NULL };   /* keep it highlighted */
		g_ptr_array_add(show.names, (char *)name);
		char *list = list_dir_path(st);
		if (same_dir(list, dir)) pick_files(st, &show);
		g_free(list);
		g_ptr_array_unref(show.names);
		peek_rescan(st);
	}
	g_object_unref(from);
	g_object_unref(to);
	g_free(to_path);
	g_free(dir);
	gtk_window_destroy(GTK_WINDOW(job->window));   /* frees job */
}

static void
name_job_free(gpointer p, GClosure *closure)
{
	NameJob *job = p;
	g_free(job->path);
	g_free(job);
}

static gboolean
on_name_key(GtkEventControllerKey *keys, guint keyval, guint code, GdkModifierType mods, gpointer window)
{
	if (keyval != GDK_KEY_Escape) return FALSE;
	gtk_window_destroy(GTK_WINDOW(window));
	return TRUE;
}

/* Ask for a name: to rename `path`, or for a new folder in `path` */
static void
ask_name(State *st, const char *path, gboolean new_folder)
{
	NameJob *job = g_new0(NameJob, 1);
	job->st = st;
	job->path = g_strdup(path);
	job->new_folder = new_folder;
	job->window = gtk_window_new();
	gtk_window_set_title(GTK_WINDOW(job->window), new_folder ? "New folder" : "Rename");
	gtk_window_set_transient_for(GTK_WINDOW(job->window), GTK_WINDOW(st->window));
	gtk_window_set_modal(GTK_WINDOW(job->window), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(job->window), FALSE);
	job->entry = gtk_entry_new();
	gtk_editable_set_width_chars(GTK_EDITABLE(job->entry), 36);
	char *base = new_folder ? g_strdup("New folder") : g_path_get_basename(path);
	gtk_editable_set_text(GTK_EDITABLE(job->entry), base);
	GtkWidget *ok = gtk_button_new_with_label(new_folder ? "Create" : "Rename");
	gtk_widget_add_css_class(ok, "suggested-action");
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 12);
	gtk_widget_set_margin_top(box, 12);
	gtk_widget_set_margin_bottom(box, 12);
	gtk_box_append(GTK_BOX(box), job->entry);
	gtk_box_append(GTK_BOX(box), ok);
	gtk_window_set_child(GTK_WINDOW(job->window), box);

	GtkEventController *keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_name_key), job->window);
	gtk_widget_add_controller(job->window, keys);
	g_signal_connect(ok, "clicked", G_CALLBACK(on_name_ok), job);
	g_signal_connect_data(job->entry, "activate", G_CALLBACK(on_name_ok), job, name_job_free, 0);
	gtk_window_present(GTK_WINDOW(job->window));
	gtk_widget_grab_focus(job->entry);
	/* select the name without its extension, which one rarely wants to change */
	char *dot = strrchr(base, '.');
	if (!new_folder && dot && dot != base && !g_file_test(path, G_FILE_TEST_IS_DIR))
		gtk_editable_select_region(GTK_EDITABLE(job->entry), 0, (int)g_utf8_strlen(base, dot - base));
	g_free(base);
}

static void
new_folder(State *st)
{
	char *dir = list_dir_path(st);
	if (dir) ask_name(st, dir, TRUE);
	g_free(dir);
}

/* F2: the highlighted file */
static void
rename_selected(State *st)
{
	GFileInfo *info = gtk_single_selection_get_selected_item(st->selection);   /* not ours */
	char *path = info ? row_path(info) : NULL;
	if (path) ask_name(st, path, FALSE);
	g_free(path);
}

/* The file manager keys in the list. TRUE: handled */
static gboolean
files_key(State *st, guint keyval, GdkModifierType mods)
{
	GPtrArray *paths;
	switch (gdk_keyval_to_lower(keyval)) {
	case GDK_KEY_c:
	case GDK_KEY_x:
		if (mods != GDK_CONTROL_MASK) return FALSE;
		paths = chosen_paths(st);
		clipboard_put(st, paths, gdk_keyval_to_lower(keyval) == GDK_KEY_x);
		g_ptr_array_unref(paths);
		return TRUE;
	case GDK_KEY_v:
		if (mods != GDK_CONTROL_MASK) return FALSE;
		clipboard_paste(st);
		return TRUE;
	case GDK_KEY_z:
		if (mods != GDK_CONTROL_MASK) return FALSE;
		undo_last(st);
		return TRUE;
	case GDK_KEY_n:
		if (mods != (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) return FALSE;
		new_folder(st);
		return TRUE;
	case GDK_KEY_F2:
		if (mods != 0) return FALSE;
		rename_selected(st);
		return TRUE;
	case GDK_KEY_Delete:
	case GDK_KEY_KP_Delete:
		if (mods != 0) return FALSE;
		trash_paths(st, chosen_paths(st));
		return TRUE;
	}
	return FALSE;
}

/* ---- files dropped on FHI ---- */

/* The row (its box, see setup_item) at x, y of `widget`; NULL if there is none */
static GtkWidget *
row_at(State *st, GtkWidget *widget, double x, double y)
{
	GtkWidget *w = gtk_widget_pick(widget, x, y, GTK_PICK_DEFAULT);
	for (; w != NULL && w != widget; w = gtk_widget_get_parent(w)) {
		if (g_hash_table_contains(st->bound_rows, w)) return w;
		GtkWidget *child = gtk_widget_get_first_child(w);   /* the space around the box */
		if (child && w != st->list_view && g_hash_table_contains(st->bound_rows, child)) return child;
	}
	return NULL;
}

/* Path of the folder a row stands for (borrowed), NULL if it is not a folder */
static const char *
row_folder(GtkWidget *box)
{
	const char *path = box ? g_object_get_data(G_OBJECT(box), "fhi-path") : NULL;
	return path && g_file_test(path, G_FILE_TEST_IS_DIR) ? path : NULL;
}

/* The mouse over the list: preview the file under it */
static void
on_list_motion(GtkEventControllerMotion *motion, double x, double y, gpointer user_data)
{
	State *st = user_data;
	if (x == st->thumb_x && y == st->thumb_y) return;   /* the rows moved under it, not the mouse */
	st->thumb_x = x;
	st->thumb_y = y;
	st->thumb_mouse = TRUE;
	GtkWidget *box = row_at(st, gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(motion)), x, y);
	const char *path = box ? g_object_get_data(G_OBJECT(box), "fhi-path") : NULL;
	/* asked only once per file */
	if (path && g_strcmp0(path, st->thumb_want) != 0 && fhi_thumb_possible(path)) thumb_request(st, path);
}

static void
on_list_leave(GtkEventControllerMotion *motion, gpointer user_data)
{
	State *st = user_data;
	st->thumb_mouse = FALSE;
	thumb_request_selected(st);   /* back to the highlighted one */
}

static void
drop_row_set(State *st, GtkWidget *box)
{
	if (st->drop_row == box) return;
	/* rows are reused: the old one may be gone, but then it is not in bound_rows either */
	if (st->drop_row && g_hash_table_contains(st->bound_rows, st->drop_row))
		gtk_widget_remove_css_class(st->drop_row, "fhi-drop");
	st->drop_row = box;
	if (box) gtk_widget_add_css_class(box, "fhi-drop");
}

/* Move if the other side allows it and Ctrl is not held, else copy */
static gboolean
drop_wants_move(GtkDropTarget *target)
{
	GdkDrop *drop = gtk_drop_target_get_current_drop(target);
	if (drop == NULL || !(gdk_drop_get_actions(drop) & GDK_ACTION_MOVE)) return FALSE;
	return !(gdk_device_get_modifier_state(gdk_drop_get_device(drop)) & GDK_CONTROL_MASK);
}

static GdkDragAction
on_list_drop_motion(GtkDropTarget *target, double x, double y, gpointer user_data)
{
	State *st = user_data;
	GtkWidget *box = row_at(st, gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(target)), x, y);
	drop_row_set(st, row_folder(box) ? box : NULL);
	return drop_wants_move(target) ? GDK_ACTION_MOVE : GDK_ACTION_COPY;
}

static void
on_list_drop_leave(GtkDropTarget *target, gpointer user_data)
{
	drop_row_set(user_data, NULL);
}

/* On a folder in the list: into it. Anywhere else: into the folder the list shows. */
static gboolean
on_list_drop(GtkDropTarget *target, const GValue *value, double x, double y, gpointer user_data)
{
	State *st = user_data;
	GtkWidget *box = row_at(st, gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(target)), x, y);
	char *dest = g_strdup(row_folder(box));
	if (dest == NULL) dest = list_dir_path(st);
	drop_row_set(st, NULL);
	if (dest == NULL) return FALSE;
	if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
		GSList *files = gdk_file_list_get_files(g_value_get_boxed(value));
		transfer(st, files, dest, drop_wants_move(target), FALSE, TRUE);
		g_slist_free(files);
	} else if (G_VALUE_HOLDS(value, GDK_TYPE_TEXTURE))
		save_picture(st, g_value_get_object(value), dest);
	g_free(dest);
	return TRUE;
}

/* On the terminal: type the paths, like Shift+Enter does */
static gboolean
on_terminal_drop(GtkDropTarget *target, const GValue *value, double x, double y, gpointer user_data)
{
	if (!G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) return FALSE;
	GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
	GSList *files = gdk_file_list_get_files(g_value_get_boxed(value));
	for (GSList *l = files; l; l = l->next) {
		char *path = g_file_get_path(l->data);
		if (path) g_ptr_array_add(paths, path);
	}
	g_slist_free(files);
	paste_paths(user_data, paths);
	return TRUE;
}

static GtkEventController *
files_drop_target(State *st, GCallback on_drop, gboolean list)
{
	GtkDropTarget *t = gtk_drop_target_new(G_TYPE_INVALID, list ? GDK_ACTION_COPY | GDK_ACTION_MOVE : GDK_ACTION_COPY);
	GType types[] = { GDK_TYPE_FILE_LIST, GDK_TYPE_TEXTURE };   /* a file if there is one, else the picture itself */
	gtk_drop_target_set_gtypes(t, types, list ? 2 : 1);
	g_signal_connect(t, "drop", on_drop, st);
	if (list) {
		g_signal_connect(t, "enter", G_CALLBACK(on_list_drop_motion), st);
		g_signal_connect(t, "motion", G_CALLBACK(on_list_drop_motion), st);
		g_signal_connect(t, "leave", G_CALLBACK(on_list_drop_leave), st);
	}
	return GTK_EVENT_CONTROLLER(t);
}

/* ---- right-click menu ---- */

typedef enum { DO_OPEN, DO_PICK, DO_OPEN_WITH, DO_TAB, DO_CUT, DO_COPY, DO_PASTE, DO_RENAME, DO_NEW_FOLDER,
               DO_TRASH, DO_RESTORE, DO_EMPTY } MenuAction;

typedef struct { State *st; GtkWidget *popover; GPtrArray *paths; } FileMenu;

G_GNUC_BEGIN_IGNORE_DEPRECATIONS   /* GtkAppChooserDialog has no replacement */
static void
on_app_chosen(GtkDialog *dialog, int response, gpointer file)
{
	GAppInfo *app = response == GTK_RESPONSE_OK ? gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(dialog)) : NULL;
	if (app) {
		GList one = { file, NULL, NULL };
		GError *error = NULL;
		if (!g_app_info_launch(app, &one, NULL, &error)) {
			g_printerr("could not start %s: %s\n", g_app_info_get_name(app), error->message);
			g_clear_error(&error);
		}
		g_object_unref(app);
	}
	g_object_unref(file);
	gtk_window_destroy(GTK_WINDOW(dialog));
}

static void
open_with(State *st, const char *path)
{
	GFile *f = g_file_new_for_path(path);
	GtkWidget *d = gtk_app_chooser_dialog_new(GTK_WINDOW(st->window), GTK_DIALOG_MODAL, f);
	g_signal_connect(d, "response", G_CALLBACK(on_app_chosen), f);   /* f is freed there */
	gtk_window_present(GTK_WINDOW(d));
}
G_GNUC_END_IGNORE_DEPRECATIONS

static void
on_file_menu_item(GtkButton *button, gpointer user_data)
{
	FileMenu *m = user_data;
	State *st = m->st;
	MenuAction what = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "what"));
	GPtrArray *paths = g_ptr_array_ref(m->paths);
	const char *first = paths->len ? paths->pdata[0] : NULL;
	gtk_popover_popdown(GTK_POPOVER(m->popover));

	char *dir = list_dir_path(st);
	switch (what) {
	case DO_OPEN:
		on_row_activated(GTK_LIST_VIEW(st->list_view), gtk_single_selection_get_selected(st->selection), st);
		break;
	case DO_PICK:
		on_row_activated(NULL, gtk_single_selection_get_selected(st->selection), st);
		break;
	case DO_OPEN_WITH:
		open_with(st, first);
		break;
	case DO_TAB:
		tab_new(st, first, TRUE, NULL);
		break;
	case DO_CUT:
	case DO_COPY:
		clipboard_put(st, paths, what == DO_CUT);
		break;
	case DO_PASTE:
		clipboard_paste(st);
		break;
	case DO_RENAME:
		ask_name(st, first, FALSE);
		break;
	case DO_NEW_FOLDER:
		new_folder(st);
		break;
	case DO_TRASH:
		trash_paths(st, g_ptr_array_ref(paths));
		break;
	case DO_RESTORE:
		restore_paths(st, paths);
		break;
	case DO_EMPTY:
		ask_first(st, "Empty the trash?", "Empty", G_CALLBACK(empty_trash), g_strdup(dir), g_free);
		break;
	}
	g_free(dir);
	g_ptr_array_unref(paths);
}

static void
file_menu_item(FileMenu *m, GtkWidget *box, const char *text, MenuAction what)
{
	GtkWidget *label = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	GtkWidget *button = gtk_button_new();
	gtk_button_set_child(GTK_BUTTON(button), label);
	gtk_button_set_has_frame(GTK_BUTTON(button), FALSE);
	g_object_set_data(G_OBJECT(button), "what", GINT_TO_POINTER(what));
	g_signal_connect(button, "clicked", G_CALLBACK(on_file_menu_item), m);
	gtk_box_append(GTK_BOX(box), button);
}

static gboolean
file_menu_free(gpointer p)
{
	FileMenu *m = p;
	gtk_widget_unparent(m->popover);
	g_ptr_array_unref(m->paths);
	g_free(m);
	return G_SOURCE_REMOVE;
}

static void
on_file_menu_closed(GtkPopover *popover, gpointer user_data)
{
	g_idle_add(file_menu_free, user_data);   /* not from inside its own signal */
}

static void
on_list_right_click(GtkGestureClick *gesture, int n_press, double x, double y, gpointer user_data)
{
	State *st = user_data;
	GtkWidget *scroller = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
	GtkWidget *box = row_at(st, scroller, x, y);
	const char *path = box ? g_object_get_data(G_OBJECT(box), "fhi-path") : NULL;
	FileMenu *m = g_new0(FileMenu, 1);
	m->st = st;
	gtk_widget_grab_focus(st->list_view);

	if (path) {
		/* highlight the row; a marked one stands for all marked files */
		GFileInfo *info = g_object_get_data(G_OBJECT(box), "fhi-info");
		guint n = g_list_model_get_n_items(G_LIST_MODEL(st->selection));
		for (guint i = 0; i < n; i++) {
			gpointer it = g_list_model_get_item(G_LIST_MODEL(st->selection), i);
			g_object_unref(it);   /* the model keeps it alive */
			if (it == info) {
				select_row(st, i);
				break;
			}
		}
		if (g_hash_table_contains(st->marked, path)) {
			m->paths = marked_paths(st);
		} else {
			m->paths = g_ptr_array_new_with_free_func(g_free);
			g_ptr_array_add(m->paths, g_strdup(path));
		}
	} else {
		m->paths = g_ptr_array_new_with_free_func(g_free);
	}

	GtkWidget *items = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gboolean one = m->paths->len == 1, trash = list_is_trash(st);
	gboolean folder = one && g_file_test(m->paths->pdata[0], G_FILE_TEST_IS_DIR);
	gboolean folders = m->paths->len > 0 && g_file_test(m->paths->pdata[0], G_FILE_TEST_IS_DIR);
	if (st->picker && m->paths->len > 0 && folders == st->picker->directory) file_menu_item(m, items, "Select", DO_PICK);
	if (one && (folder || !st->picker)) file_menu_item(m, items, "Open", DO_OPEN);
	if (folder) file_menu_item(m, items, "Open in new tab", DO_TAB);
	if (one && !folder) file_menu_item(m, items, "Open with…", DO_OPEN_WITH);
	if (m->paths->len > 0) {
		if (trash) file_menu_item(m, items, "Restore", DO_RESTORE);
		file_menu_item(m, items, "Cut", DO_CUT);
		file_menu_item(m, items, "Copy", DO_COPY);
	}
	if (!trash) file_menu_item(m, items, "Paste", DO_PASTE);
	if (one && !trash) file_menu_item(m, items, "Rename…", DO_RENAME);
	if (m->paths->len == 0 && !trash) file_menu_item(m, items, "New folder…", DO_NEW_FOLDER);
	if (m->paths->len > 0) file_menu_item(m, items, trash ? "Delete for good…" : "Move to trash", DO_TRASH);
	if (trash) file_menu_item(m, items, "Empty trash…", DO_EMPTY);

	/* hangs on the panel's box: a list view does not place pop-ups of its own */
	m->popover = gtk_popover_new();
	gtk_popover_set_child(GTK_POPOVER(m->popover), items);
	gtk_popover_set_has_arrow(GTK_POPOVER(m->popover), FALSE);
	gtk_popover_set_position(GTK_POPOVER(m->popover), GTK_POS_BOTTOM);
	gtk_widget_set_halign(m->popover, GTK_ALIGN_START);
	gtk_widget_set_parent(m->popover, st->left_panel);
	double px, py;
	gtk_widget_translate_coordinates(scroller, st->left_panel, x, y, &px, &py);
	gtk_popover_set_pointing_to(GTK_POPOVER(m->popover), &(GdkRectangle){ (int)px, (int)py, 1, 1 });
	g_signal_connect(m->popover, "closed", G_CALLBACK(on_file_menu_closed), m);
	gtk_popover_popup(GTK_POPOVER(m->popover));
}

/* ---- Places: the page of the menu with folders, drives, phones and shares ---- */

static void places_refresh(State *st);

static void
on_place(GtkButton *button, gpointer user_data)
{
	State *st = user_data;
	const char *path = g_object_get_data(G_OBJECT(button), "path");
	menu_set_open(st, FALSE);
	if (!g_file_test(path, G_FILE_TEST_IS_DIR)) {
		show_status(st, "That folder doesn't exist");
	} else if (shell_is_foreground(st)) {
		char *quoted = shell_quote_typed(path);
		char *text = g_strdup_printf("cd -- %s\r", quoted);
		run_in_shell(st, text);
		g_free(text);
		g_free(quoted);
	} else {
		show_folder_path(st, path);   /* vim or so is in this tab */
	}
}

static void
show_mount(State *st, GMount *mount)
{
	GFile *root = g_mount_get_default_location(mount);
	char *path = g_file_get_path(root);
	if (path) show_folder_path(st, path);
	else show_status(st, "It has no folder here (is gvfs-fuse installed?)");
	g_free(path);
	g_object_unref(root);
}

static void
on_mount_clicked(GtkButton *button, gpointer user_data)
{
	show_mount(user_data, g_object_get_data(G_OBJECT(button), "mount"));
}

static void
on_volume_mounted(GObject *volume, GAsyncResult *res, gpointer user_data)
{
	State *st = user_data;
	GError *error = NULL;
	if (!g_volume_mount_finish(G_VOLUME(volume), res, &error)) {
		if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED)) show_status(st, error->message);
		g_clear_error(&error);
		return;
	}
	GMount *mount = g_volume_get_mount(G_VOLUME(volume));
	if (mount) show_mount(st, mount);
	g_clear_object(&mount);
}

static void
on_volume_clicked(GtkButton *button, gpointer user_data)
{
	State *st = user_data;
	GVolume *volume = g_object_get_data(G_OBJECT(button), "volume");
	show_status(st, "Mounting…");
	GMountOperation *ask = gtk_mount_operation_new(GTK_WINDOW(st->window));
	g_volume_mount(volume, G_MOUNT_MOUNT_NONE, ask, NULL, on_volume_mounted, st);
	g_object_unref(ask);
}

static void
on_ejected(GObject *mount, GAsyncResult *res, gpointer user_data)
{
	State *st = user_data;
	GError *error = NULL;
	if (g_mount_can_eject(G_MOUNT(mount))) g_mount_eject_with_operation_finish(G_MOUNT(mount), res, &error);
	else g_mount_unmount_with_operation_finish(G_MOUNT(mount), res, &error);
	if (error && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED)) show_status(st, error->message);
	else if (error == NULL) show_status(st, "It can be unplugged now");
	g_clear_error(&error);
}

static void
on_eject_clicked(GtkButton *button, gpointer user_data)
{
	State *st = user_data;
	GMount *mount = g_object_get_data(G_OBJECT(button), "mount");
	GMountOperation *ask = gtk_mount_operation_new(GTK_WINDOW(st->window));
	if (g_mount_can_eject(mount)) g_mount_eject_with_operation(mount, G_MOUNT_UNMOUNT_NONE, ask, NULL, on_ejected, st);
	else g_mount_unmount_with_operation(mount, G_MOUNT_UNMOUNT_NONE, ask, NULL, on_ejected, st);
	g_object_unref(ask);
}

/* A second, smaller line in the button of a row */
static void
place_note(GtkWidget *button, const char *text)
{
	GtkWidget *box = gtk_widget_get_first_child(button);
	GtkWidget *label = gtk_widget_get_last_child(box);
	if (label == gtk_widget_get_first_child(box)) {   /* only the name so far */
		label = gtk_label_new(NULL);
		gtk_label_set_xalign(GTK_LABEL(label), 0);
		gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
		gtk_widget_add_css_class(label, "fhi-placenote");
		gtk_box_append(GTK_BOX(box), label);
	}
	gtk_label_set_text(GTK_LABEL(label), text);
}

static void
on_place_space(GObject *file, GAsyncResult *res, gpointer user_data)
{
	GtkWidget *button = user_data;   /* may be off the page by now, but we hold a reference */
	GFileInfo *fi = g_file_query_filesystem_info_finish(G_FILE(file), res, NULL);
	GtkWidget *box = gtk_widget_get_first_child(button);   /* NULL: the window was closed */
	guint64 size = fi ? g_file_info_get_attribute_uint64(fi, "filesystem::size") : 0;
	if (box && size > 0 && g_file_info_has_attribute(fi, "filesystem::free")) {
		char *left = g_format_size(g_file_info_get_attribute_uint64(fi, "filesystem::free"));
		char *total = g_format_size(size);
		char *text = g_strdup_printf("%s free of %s", left, total);
		place_note(button, text);
		g_free(text);
		g_free(total);
		g_free(left);
	}
	g_clear_object(&fi);
	g_object_unref(button);
}

/* Show how much space the drive has that `file` is on. Asked in the background: a share may take long. */
static void
place_space(GtkWidget *button, GFile *file)
{
	g_file_query_filesystem_info_async(file, "filesystem::size,filesystem::free", G_PRIORITY_DEFAULT, NULL,
	                                   on_place_space, g_object_ref(button));
}

/* The same for a drive that is not mounted: only its size is known */
static void
place_unmounted(GtkWidget *button, GVolume *volume)
{
	char *device = g_volume_get_identifier(volume, G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE);   /* /dev/sdb1; NULL for a phone */
	char *base = device ? g_path_get_basename(device) : NULL;
	char *path = base ? g_build_filename("/sys/class/block", base, "size", NULL) : NULL;
	char *sectors = NULL;
	guint64 size = 0;
	if (path && g_file_get_contents(path, &sectors, NULL, NULL))
		size = g_ascii_strtoull(sectors, NULL, 10) * 512;   /* always 512, whatever the drive uses */
	char *total = size ? g_format_size(size) : NULL;
	char *text = total ? g_strdup_printf("%s, not mounted", total) : g_strdup("Not mounted");
	place_note(button, text);
	g_free(text);
	g_free(total);
	g_free(sectors);
	g_free(path);
	g_free(base);
	g_free(device);
}

/* A row of the page: returns its button. `mount`: gets an eject button too. */
static GtkWidget *
place_row(State *st, const char *text, GMount *mount)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	GtkWidget *label = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
	GtkWidget *button = gtk_button_new();
	GtkWidget *lines = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(lines), label);
	gtk_button_set_child(GTK_BUTTON(button), lines);
	gtk_button_set_has_frame(GTK_BUTTON(button), FALSE);
	gtk_widget_set_hexpand(button, TRUE);
	gtk_box_append(GTK_BOX(row), button);
	if (mount && (g_mount_can_eject(mount) || g_mount_can_unmount(mount))) {
		GtkWidget *eject = gtk_button_new_from_icon_name("media-eject-symbolic");
		gtk_button_set_has_frame(GTK_BUTTON(eject), FALSE);
		gtk_widget_set_tooltip_text(eject, "Eject");
		g_object_set_data_full(G_OBJECT(eject), "mount", g_object_ref(mount), g_object_unref);
		g_signal_connect(eject, "clicked", G_CALLBACK(on_eject_clicked), st);
		gtk_box_append(GTK_BOX(row), eject);
	}
	gtk_box_append(GTK_BOX(st->places_box), row);
	return button;
}

static GtkWidget *
place_folder(State *st, const char *text, const char *path)
{
	GtkWidget *b = place_row(st, text, NULL);
	g_object_set_data_full(G_OBJECT(b), "path", g_strdup(path), g_free);
	g_signal_connect(b, "clicked", G_CALLBACK(on_place), st);
	return b;
}

static void
place_mount(State *st, GMount *mount)
{
	char *name = g_mount_get_name(mount);
	GtkWidget *b = place_row(st, name, mount);
	g_object_set_data_full(G_OBJECT(b), "mount", g_object_ref(mount), g_object_unref);
	g_signal_connect(b, "clicked", G_CALLBACK(on_mount_clicked), st);
	GFile *root = g_mount_get_default_location(mount);
	place_space(b, root);
	g_object_unref(root);
	g_free(name);
}

static void
places_refresh(State *st)
{
	if (st->volumes == NULL) {   /* asking for the drives takes a moment, so not at startup */
		st->volumes = g_volume_monitor_get();
		static const char *const changes[] = { "mount-added", "mount-removed", "volume-added", "volume-removed" };
		for (guint i = 0; i < G_N_ELEMENTS(changes); i++)
			g_signal_connect_swapped(st->volumes, changes[i], G_CALLBACK(places_refresh), st);
	}
	GtkWidget *old;
	while ((old = gtk_widget_get_first_child(st->places_box)) != NULL) gtk_box_remove(GTK_BOX(st->places_box), old);

	place_folder(st, "Home", g_get_home_dir());
	static const GUserDirectory dirs[] = { G_USER_DIRECTORY_DESKTOP, G_USER_DIRECTORY_DOCUMENTS, G_USER_DIRECTORY_DOWNLOAD,
	                                       G_USER_DIRECTORY_MUSIC, G_USER_DIRECTORY_PICTURES, G_USER_DIRECTORY_VIDEOS };
	for (guint i = 0; i < G_N_ELEMENTS(dirs); i++) {
		const char *path = g_get_user_special_dir(dirs[i]);
		if (path == NULL || strcmp(path, g_get_home_dir()) == 0 || !g_file_test(path, G_FILE_TEST_IS_DIR)) continue;
		char *name = g_path_get_basename(path);
		place_folder(st, name, path);
		g_free(name);
	}
	char *trash = g_build_filename(g_get_user_data_dir(), "Trash", "files", NULL);
	if (g_file_test(trash, G_FILE_TEST_IS_DIR)) place_folder(st, "Trash", trash);   /* made by the first thing trashed */
	g_free(trash);

	gtk_box_append(GTK_BOX(st->places_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	/* the system itself: the whole tree, and where it starts from */
	struct stat root, boot;
	GFile *f = g_file_new_for_path("/");
	place_space(place_folder(st, "System (/)", "/"), f);
	g_object_unref(f);
	if (stat("/", &root) == 0 && stat("/boot", &boot) == 0 && S_ISDIR(boot.st_mode)) {
		GtkWidget *b = place_folder(st, "Boot (/boot)", "/boot");
		if (boot.st_dev != root.st_dev) {   /* a partition of its own */
			f = g_file_new_for_path("/boot");
			place_space(b, f);
			g_object_unref(f);
		}
	}
	gtk_box_append(GTK_BOX(st->places_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	GList *volumes = g_volume_monitor_get_volumes(st->volumes);
	for (GList *l = volumes; l; l = l->next) {
		GMount *mount = g_volume_get_mount(l->data);
		if (mount) {
			place_mount(st, mount);
			g_object_unref(mount);
		} else if (g_volume_can_mount(l->data)) {   /* plugged in, not mounted yet */
			char *name = g_volume_get_name(l->data);
			GtkWidget *b = place_row(st, name, NULL);
			g_object_set_data_full(G_OBJECT(b), "volume", g_object_ref(l->data), g_object_unref);
			place_unmounted(b, l->data);
			g_signal_connect(b, "clicked", G_CALLBACK(on_volume_clicked), st);
			g_free(name);
		}
	}
	g_list_free_full(volumes, g_object_unref);
	GList *mounts = g_volume_monitor_get_mounts(st->volumes);   /* network shares */
	for (GList *l = mounts; l; l = l->next) {
		GVolume *volume = g_mount_get_volume(l->data);
		if (volume == NULL && !g_mount_is_shadowed(l->data)) place_mount(st, l->data);
		g_clear_object(&volume);
	}
	g_list_free_full(mounts, g_object_unref);
}

static void
on_server_entered(GtkEntry *entry, gpointer user_data)
{
	State *st = user_data;
	const char *text = gtk_editable_get_text(GTK_EDITABLE(entry));
	if (strstr(text, "://") == NULL) return;
	GFile *f = g_file_new_for_uri(text);
	menu_set_open(st, FALSE);
	char *path = g_file_get_path(f);   /* connected already? */
	if (path && g_file_test(path, G_FILE_TEST_IS_DIR)) show_folder_path(st, path);
	else show_remote(st, f);
	g_free(path);
	g_object_unref(f);
}


static void sort_cycle(State *st, int step);
static void sort_toggle_reverse(State *st);
static void filter_begin(State *st, const char *chars);
static void filter_end(State *st, gboolean clear);

/*
 * Keyboard shortcuts for the whole window. Connected in activate() to a
 * GtkEventControllerKey in the CAPTURE phase. Normally a key press travels
 * from the focused widget; in the capture phase the window sees it FIRST, so
 * the terminal never gets a chance to swallow Shift+Left for itself.
 *
 * Return TRUE  = "I handled this key, stop here".
 * Return FALSE = "not mine, carry on as normal".
 */
static gboolean
on_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode,
               GdkModifierType modifiers, gpointer user_data)
{
	State *st = user_data;

	/* Keep only the "real" modifiers (Shift, Ctrl, Alt...) and ignore things
	 * like NumLock. */
	modifiers &= gtk_accelerator_get_default_mod_mask();

	/* Tab in the file list opens the hamburger menu (in the terminal it stays
	 * a normal Tab, for completion). */
	if (modifiers == 0 && keyval == GDK_KEY_Tab) {
		GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(st->window));
		if (focus != NULL && (focus == st->list_view ||
		                      gtk_widget_is_ancestor(focus, st->list_view))) {
			menu_set_open(st, TRUE);
			return TRUE;
		}
		return FALSE;
	}

	/* Esc closes the menu */
	if (modifiers == 0 && keyval == GDK_KEY_Escape && gtk_widget_get_visible(st->menu_layer)) {
		menu_set_open(st, FALSE);
		return TRUE;
	}

	GtkWidget *cur = gtk_window_get_focus(GTK_WINDOW(st->window));
	gboolean in_list = cur && (cur == st->list_view || gtk_widget_is_ancestor(cur, st->list_view));
	gboolean in_filter = cur && (cur == st->filter_entry || gtk_widget_is_ancestor(cur, st->filter_entry));

	if (in_list) st->thumb_mouse = FALSE;

	/* Esc in the filter box, or in the list while a filter is showing: clear it and hide the box */
	if (modifiers == 0 && keyval == GDK_KEY_Escape &&
	    (in_filter || (in_list && gtk_widget_get_visible(st->filter_bar)))) {
		filter_end(st, TRUE);
		return TRUE;
	}
	/* Backspace in the file list = "cd ..". While a filter is showing it edits the
	 * filter instead, like any other typing in the list. */
	if (in_list && keyval == GDK_KEY_BackSpace && modifiers == 0) {
		if (gtk_widget_get_visible(st->filter_bar)) {
			filter_begin(st, NULL);
			GtkEditable *e = GTK_EDITABLE(st->filter_entry);
			glong len = g_utf8_strlen(gtk_editable_get_text(e), -1);
			if (len > 0) gtk_editable_delete_text(e, len - 1, -1);
		} else if (shell_is_foreground(st)) {
			run_in_shell(st, "cd -- ..\r");
		}
		return TRUE;
	}
	/* Space marks the highlighted file, Ctrl+A marks everything shown, Esc clears the marks */
	if (in_list && modifiers == 0 && keyval == GDK_KEY_space) {
		if (marks_allowed(st)) toggle_mark_selected(st);
		else if (!st->picker->save)
			show_status(st, st->picker->directory ? "Only one folder can be selected: press Enter on it"
			                                      : "Only one file can be selected: press Enter on it");
		return TRUE;
	}
	if (in_list && modifiers == GDK_CONTROL_MASK && (keyval == GDK_KEY_a || keyval == GDK_KEY_A)) {
		if (marks_allowed(st)) mark_all_visible(st);
		return TRUE;
	}
	if (in_list && modifiers == 0 && keyval == GDK_KEY_Escape && g_hash_table_size(st->marked) > 0) {
		marks_clear(st);
		return TRUE;
	}
	/* FHI --pick: the button under the list, the next --filter, out of the name box of --save */
	if (st->picker && in_list && modifiers == GDK_CONTROL_MASK && (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter)) {
		picker_button(st);
		return TRUE;
	}
	if (st->picker && in_list && modifiers == GDK_CONTROL_MASK && (keyval == GDK_KEY_f || keyval == GDK_KEY_F)) {
		picker_filter_next(st);
		return TRUE;
	}
	if (st->picker_entry && cur && modifiers == 0 && keyval == GDK_KEY_Escape && gtk_widget_is_ancestor(cur, st->picker_entry)) {
		gtk_widget_grab_focus(st->list_view);
		return TRUE;
	}
	/* Enter: the highlighted row, which is what you see, whatever row GTK thinks has the focus */
	if (in_list && modifiers == 0 && (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter)) {
		guint pos = gtk_single_selection_get_selected(st->selection);
		if (pos != GTK_INVALID_LIST_POSITION) on_row_activated(NULL, pos, st);
		return TRUE;
	}
	/* Files: copy, cut, paste, trash, undo, rename, new folder */
	if (in_list && files_key(st, keyval, modifiers)) return TRUE;
	/* Right / Left in the file list: open / close a folder in place ("peek") */
	if (in_list && modifiers == 0 && (keyval == GDK_KEY_Right || keyval == GDK_KEY_Left)) {
		peek_key(st, keyval == GDK_KEY_Right);
		return TRUE;
	}
	if (in_list && keyval == GDK_KEY_r && modifiers == GDK_CONTROL_MASK) {
		sort_toggle_reverse(st);
		return TRUE;
	}
	/* Typing a letter, digit or symbol in the file list starts the filter. (Shift is
	 * allowed for capitals and for symbols like "?" and "{".) Space is left alone. */
	if (in_list && (modifiers == 0 || modifiers == GDK_SHIFT_MASK)) {
		gunichar ch = gdk_keyval_to_unicode(keyval);
		if (ch != 0 && ch != ' ' && g_unichar_isprint(ch)) {
			char utf8[8] = { 0 };
			g_unichar_to_utf8(ch, utf8);
			filter_begin(st, utf8);
			return TRUE;
		}
	}
	/* Tabs: Ctrl+Shift+T new, Ctrl+Shift+W close, Ctrl+PageUp/PageDown or Ctrl+(Shift+)Tab switch */
	if (modifiers == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && (keyval == GDK_KEY_t || keyval == GDK_KEY_T)) {
		on_new_tab_clicked(NULL, st);
		return TRUE;
	}
	if (modifiers == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && (keyval == GDK_KEY_w || keyval == GDK_KEY_W)) {
		tab_close_current(st);
		return TRUE;
	}
	if ((modifiers == GDK_CONTROL_MASK && (keyval == GDK_KEY_Page_Down || keyval == GDK_KEY_Tab)) ||
	    (modifiers == GDK_CONTROL_MASK && keyval == GDK_KEY_Page_Up) ||
	    (modifiers == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && keyval == GDK_KEY_ISO_Left_Tab)) {
		tab_step(st, (keyval == GDK_KEY_Page_Up || keyval == GDK_KEY_ISO_Left_Tab) ? -1 : +1);
		return TRUE;
	}
	/* Ctrl+Shift+C / V: copy and paste (plain Ctrl+C must stay SIGINT for the terminal) */
	if (modifiers == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
		switch (keyval) {
		case GDK_KEY_v:
		case GDK_KEY_V:
			paste_from_clipboard(st);
			return TRUE;
		case GDK_KEY_c:
		case GDK_KEY_C:
			copy_from_terminal(st);
			return TRUE;
		}
	}
	/* The rest are Shift+key shortcuts */
	if (modifiers != GDK_SHIFT_MASK) return FALSE;

	switch (keyval) {
	case GDK_KEY_Left:  /* Shift+Left: go to the file list */
		gtk_widget_grab_focus(st->list_view);
		return TRUE;
	case GDK_KEY_Right: /* Shift+Right: go to the terminal */
		gtk_widget_grab_focus(st->terminal);
		return TRUE;
	case GDK_KEY_Up:    /* Shift+Up / Down: change the sort mode, only in the file list */
	case GDK_KEY_Down:
		if (!in_list) return FALSE;
		sort_cycle(st, keyval == GDK_KEY_Up ? +1 : -1);
		return TRUE;
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter: {
		/* Only when the file list has the focus; in the terminal, Shift+Enter
		 * keeps behaving normally. The focused widget is a row INSIDE the list. */
		GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(st->window));
		if (focus != NULL && (focus == st->list_view ||
		                      gtk_widget_is_ancestor(focus, st->list_view))) {
			paste_selected_path(st);
			return TRUE;
		}
		return FALSE;
	}
	default:
		return FALSE;
	}
}

/* ======================================================================== */
/* Hamburger menu: settings, theme, cheat sheet, file info                    */
/* ======================================================================== */

static void
settings_defaults(Settings *c)
{
	fhi_theme_init(&c->theme);
	c->hidden_mode = HIDDEN_GROUP;
	c->info_type = c->info_size = c->info_created = c->info_accessed = TRUE;
	c->thumbs = TRUE;
	c->info_wrap = FALSE;
	c->info_font = 9;
	c->sort_mode = SORT_NAME;
	c->sort_reverse = FALSE;
	c->folders_first = TRUE;
}

static char *
settings_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "fhi", "settings.ini", NULL);
}

static void
kf_get_bool(GKeyFile *kf, const char *key, gboolean *out)
{
	if (g_key_file_has_key(kf, "fhi", key, NULL))
		*out = g_key_file_get_boolean(kf, "fhi", key, NULL);
}

static void
load_settings(State *st)
{
	Settings *c = &st->cfg;
	GKeyFile *kf = g_key_file_new();
	char *path = settings_path();
	if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
		if (g_key_file_has_key(kf, "fhi", "info_font", NULL))
			c->info_font = CLAMP(g_key_file_get_integer(kf, "fhi", "info_font", NULL), 6, 32);
		/* The theme: colors, scheme ("system" / "light" / "dark", or the 0 / 1 / 2 older versions
		 * wrote), corners, opacity. */
		fhi_theme_load_group(&c->theme, kf, "fhi");
		/* Older versions always wrote the terminal colors and a switch for whether to use them */
		if (g_key_file_has_key(kf, "fhi", "custom_term", NULL) &&
		    !g_key_file_get_boolean(kf, "fhi", "custom_term", NULL))
			c->theme.set[TC_TERM_BG] = c->theme.set[TC_TERM_FG] = FALSE;
		g_free(st->theme_id);
		st->theme_id = g_key_file_get_string(kf, "fhi", "theme", NULL);
		if (st->theme_id && !*st->theme_id) g_clear_pointer(&st->theme_id, g_free);
		g_free(c->term_font);
		c->term_font = g_key_file_get_string(kf, "fhi", "term_font", NULL);
		if (c->term_font && !*c->term_font) g_clear_pointer(&c->term_font, g_free);
		gboolean show = TRUE;   /* all there was up to 0.1.9 */
		kf_get_bool(kf, "show_hidden", &show);
		if (g_key_file_has_key(kf, "fhi", "show_hidden", NULL)) c->hidden_mode = show ? HIDDEN_SHOW : HIDDEN_HIDE;
		char *hidden = g_key_file_get_string(kf, "fhi", "hidden_files", NULL);
		for (int i = 0; hidden && i < HIDDEN_COUNT; i++)
			if (strcmp(hidden, hidden_id[i]) == 0) c->hidden_mode = i;
		g_free(hidden);
		kf_get_bool(kf, "info_type", &c->info_type);
		kf_get_bool(kf, "info_size", &c->info_size);
		kf_get_bool(kf, "info_created", &c->info_created);
		kf_get_bool(kf, "info_accessed", &c->info_accessed);
		kf_get_bool(kf, "thumbs", &c->thumbs);
		kf_get_bool(kf, "info_wrap", &c->info_wrap);
		kf_get_bool(kf, "sort_reverse", &c->sort_reverse);
		kf_get_bool(kf, "folders_first", &c->folders_first);
		if (g_key_file_has_key(kf, "fhi", "sort_mode", NULL))
			c->sort_mode = CLAMP(g_key_file_get_integer(kf, "fhi", "sort_mode", NULL), 0, SORT_COUNT - 1);
	}
	g_free(path);
	g_key_file_unref(kf);
}

static void
save_settings(State *st)
{
	Settings *c = &st->cfg;
	GKeyFile *kf = g_key_file_new();
	g_key_file_set_integer(kf, "fhi", "info_font", c->info_font);
	fhi_theme_save_group(&c->theme, kf, "fhi");
	if (st->theme_id) g_key_file_set_string(kf, "fhi", "theme", st->theme_id);
	if (c->term_font) g_key_file_set_string(kf, "fhi", "term_font", c->term_font);
	g_key_file_set_string(kf, "fhi", "hidden_files", hidden_id[c->hidden_mode]);
	g_key_file_set_boolean(kf, "fhi", "info_type", c->info_type);
	g_key_file_set_boolean(kf, "fhi", "info_size", c->info_size);
	g_key_file_set_boolean(kf, "fhi", "info_created", c->info_created);
	g_key_file_set_boolean(kf, "fhi", "info_accessed", c->info_accessed);
	g_key_file_set_boolean(kf, "fhi", "thumbs", c->thumbs);
	g_key_file_set_boolean(kf, "fhi", "info_wrap", c->info_wrap);
	g_key_file_set_boolean(kf, "fhi", "sort_reverse", c->sort_reverse);
	g_key_file_set_boolean(kf, "fhi", "folders_first", c->folders_first);
	g_key_file_set_integer(kf, "fhi", "sort_mode", c->sort_mode);

	char *path = settings_path();
	char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_key_file_save_to_file(kf, path, NULL);
	g_free(dir);
	g_free(path);
	g_key_file_unref(kf);
}

/* ---- file info bar ------------------------------------------------------ */

/* Work out what a file is from its first bytes, ignoring the file name. */
static char *
sniff_type(const guchar *b, gsize n)
{
	static const struct { const char *magic; gsize len; const char *name; } table[] = {
		{ "\x89PNG\r\n\x1a\n", 8, "PNG image" },
		{ "\xff\xd8\xff", 3, "JPEG image" },
		{ "GIF87a", 6, "GIF image" },
		{ "GIF89a", 6, "GIF image" },
		{ "II*\0", 4, "TIFF image" },
		{ "MM\0*", 4, "TIFF image" },
		{ "\0\0\1\0", 4, "ICO icon" },
		{ "%PDF-", 5, "PDF document" },
		{ "PK\3\4", 4, "ZIP archive" },
		{ "\x1f\x8b", 2, "gzip archive" },
		{ "BZh", 3, "bzip2 archive" },
		{ "\xfd" "7zXZ\0", 6, "xz archive" },
		{ "7z\xbc\xaf\x27\x1c", 6, "7-Zip archive" },
		{ "Rar!\x1a\7", 6, "RAR archive" },
		{ "\x7f" "ELF", 4, "ELF executable" },
		{ "SQLite format 3\0", 16, "SQLite database" },
		{ "OggS", 4, "Ogg media" },
		{ "fLaC", 4, "FLAC audio" },
		{ "ID3", 3, "MP3 audio" },
		{ "\x1a\x45\xdf\xa3", 4, "Matroska/WebM video" },
		{ "wOFF", 4, "WOFF font" },
		{ "wOF2", 4, "WOFF2 font" },
	};
	for (guint i = 0; i < G_N_ELEMENTS(table); i++)
		if (n >= table[i].len && memcmp(b, table[i].magic, table[i].len) == 0)
			return g_strdup(table[i].name);

	if (n >= 12 && memcmp(b, "RIFF", 4) == 0) {
		if (memcmp(b + 8, "WEBP", 4) == 0) return g_strdup("WebP image");
		if (memcmp(b + 8, "WAVE", 4) == 0) return g_strdup("WAV audio");
		if (memcmp(b + 8, "AVI ", 4) == 0) return g_strdup("AVI video");
	}
	if (n >= 12 && memcmp(b + 4, "ftyp", 4) == 0) return g_strdup("MP4/MOV video");
	if (n >= 2 && b[0] == '#' && b[1] == '!') return g_strdup("Script");

	/* Let the shared-mime-info database have a go, then fall back to text/binary */
	gboolean uncertain = FALSE;
	char *mime = g_content_type_guess(NULL, b, n, &uncertain);
	if (!uncertain && mime && !g_content_type_is_unknown(mime)) {
		char *desc = g_content_type_get_description(mime);
		g_free(mime);
		if (desc) return desc;
		return g_strdup("Known file");
	}
	g_free(mime);

	gboolean text = n > 0 && memchr(b, 0, n) == NULL;
	if (text) {
		/* a cut-off multi-byte character at the end is fine, so only check the start */
		const char *end;
		g_utf8_validate((const char *)b, n, &end);
		if ((gsize)((const guchar *)end - b) + 4 < n) text = FALSE;
	}
	return g_strdup(text ? "Text file" : "Binary data");
}

static char *
describe_type(GFile *file, GFileInfo *fi)
{
	switch (g_file_info_get_file_type(fi)) {
	case G_FILE_TYPE_DIRECTORY: return g_strdup("Folder");
	case G_FILE_TYPE_REGULAR: break;
	default: return g_strdup("Special file");   /* pipe, socket, device: never read these */
	}

	guchar buf[512];
	gsize n = 0;
	char *path = g_file_get_path(file);
	FILE *f = path ? fopen(path, "rb") : NULL;
	if (f) { n = fread(buf, 1, sizeof buf, f); fclose(f); }
	g_free(path);

	if (!f) return g_strdup("Unreadable");
	if (n == 0) return g_strdup("Empty file");
	return sniff_type(buf, n);
}

static void
add_field(GString *out, const char *label, const char *value)
{
	if (out->len) g_string_append(out, "   ·   ");
	g_string_append_printf(out, "%s: %s", label, value);
}

static char *
format_time(GDateTime *dt)
{
	if (dt == NULL) return g_strdup("n/a");
	GDateTime *local = g_date_time_to_local(dt);
	char *text = g_date_time_format(local, "%Y-%m-%d %H:%M");
	g_date_time_unref(local);
	return text;
}

static void update_info(State *st);

/* ---- folder size: summed in a thread so a big folder never freezes the list ---- */

typedef struct {
	State *st;
	char *path;
	GCancellable *cancel;
	guint64 bytes, files;
} DirSizeJob;

static void
dirsize_walk(DirSizeJob *job, const char *path)
{
	if (g_cancellable_is_cancelled(job->cancel)) return;
	DIR *d = opendir(path);
	if (d == NULL) return;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (g_cancellable_is_cancelled(job->cancel)) break;
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
		char *child = g_build_filename(path, e->d_name, NULL);
		struct stat sb;
		if (lstat(child, &sb) == 0) {   /* lstat: symlinks count as themselves, never followed */
			if (S_ISDIR(sb.st_mode)) {
				dirsize_walk(job, child);
			} else {
				job->bytes += (guint64)sb.st_size;
				job->files++;
			}
		}
		g_free(child);
	}
	closedir(d);
}

static void
dirsize_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	dirsize_walk(data, ((DirSizeJob *)data)->path);
	g_task_return_boolean(task, TRUE);
}

static void
dirsize_done(GObject *source, GAsyncResult *res, gpointer data)
{
	DirSizeJob *job = data;
	State *st = job->st;
	if (!g_cancellable_is_cancelled(job->cancel)) {
		g_free(st->dirsize_path);
		st->dirsize_path = job->path;
		job->path = NULL;
		st->dirsize_bytes = job->bytes;
		st->dirsize_files = job->files;
		g_clear_object(&st->dirsize_cancel);
		update_info(st);
	}
	g_object_unref(job->cancel);
	g_free(job->path);
	g_free(job);
}

/* Text for the Size field of a folder; starts the calculation when it is not known yet. */
static char *
dirsize_text(State *st, const char *path)
{
	if (st->dirsize_path && strcmp(st->dirsize_path, path) == 0) {
		char *sz = g_format_size(st->dirsize_bytes);
		char *t = g_strdup_printf("%s (%" G_GUINT64_FORMAT " file%s)", sz, st->dirsize_files,
		    st->dirsize_files == 1 ? "" : "s");
		g_free(sz);
		return t;
	}
	if (st->dirsize_cancel) {
		g_cancellable_cancel(st->dirsize_cancel);
		g_clear_object(&st->dirsize_cancel);
	}
	DirSizeJob *job = g_new0(DirSizeJob, 1);
	job->st = st;
	job->path = g_strdup(path);
	job->cancel = g_cancellable_new();
	st->dirsize_cancel = g_object_ref(job->cancel);
	GTask *task = g_task_new(NULL, job->cancel, dirsize_done, job);
	g_task_set_task_data(task, job, NULL);
	g_task_run_in_thread(task, dirsize_thread);
	g_object_unref(task);
	return g_strdup("calculating…");
}

static void
update_info(State *st)
{
	if (st->info_label == NULL) return;
	Settings *c = &st->cfg;
	GtkLabel *label = GTK_LABEL(st->info_label);
	gboolean any = c->info_type || c->info_size || c->info_created || c->info_accessed;

	gtk_label_set_wrap(label, c->info_wrap);
	gtk_label_set_ellipsize(label, c->info_wrap ? PANGO_ELLIPSIZE_NONE : PANGO_ELLIPSIZE_END);
	gtk_widget_set_visible(st->info_label, any);
	if (!any) return;

	GString *out = g_string_new(NULL);
	GFileInfo *sel = st->selection ? gtk_single_selection_get_selected_item(st->selection) : NULL;
	GFile *file = sel ? G_FILE(g_file_info_get_attribute_object(sel, "standard::file")) : NULL;

	if (sel && sel == st->group_row) {
		g_string_assign(out, "Always in your home folder. → or Enter opens this");
	} else if (sel && g_file_info_has_attribute(sel, "fhi::archive")) {
		char *name = g_path_get_basename(g_file_info_get_attribute_string(sel, "fhi::archive"));
		g_string_printf(out, "In %s", name);
		g_free(name);
	} else if (file == NULL) {
		g_string_assign(out, "No file selected");
	} else if (g_file_info_get_attribute_boolean(sel, "fhi::ghost")) {
		g_string_assign(out, "Does not exist yet");
	} else {
		GFileInfo *fi = g_file_query_info(file,
		    "standard::type,standard::size,time::created,time::access",
		    G_FILE_QUERY_INFO_NONE, NULL, NULL);
		if (fi == NULL) {
			g_string_assign(out, "Unavailable");
		} else {
			char *v;
			if (c->info_type) {
				v = describe_type(file, fi);
				add_field(out, "Type", v);
				g_free(v);
			}
			if (c->info_size) {
				if (g_file_info_get_file_type(fi) == G_FILE_TYPE_DIRECTORY) {
					char *p = g_file_get_path(file);
					v = p ? dirsize_text(st, p) : g_strdup("n/a");
					g_free(p);
				} else
					v = g_format_size(g_file_info_get_size(fi));
				add_field(out, "Size", v);
				g_free(v);
			}
			if (c->info_created) {
				GDateTime *dt = g_file_info_get_creation_date_time(fi);
				v = format_time(dt);
				add_field(out, "Created", v);
				g_free(v);
				if (dt) g_date_time_unref(dt);
			}
			if (c->info_accessed) {
				GDateTime *dt = g_file_info_get_access_date_time(fi);
				v = format_time(dt);
				add_field(out, "Accessed", v);
				g_free(v);
				if (dt) g_date_time_unref(dt);
			}
			g_object_unref(fi);
		}
	}
	gtk_label_set_text(label, out->str);
	gtk_widget_set_tooltip_text(st->info_label, out->str);   /* full text when cut off */
	g_string_free(out, TRUE);
}

static void
on_selection_changed(GObject *selection, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	g_clear_pointer(&st->dirsize_path, g_free);   /* the folder may have changed since: measure again */
	update_info(user_data);
	thumb_request_selected(st);
}

static gboolean
hidden_filter_func(gpointer item, gpointer user_data)
{
	State *st = user_data;
	const char *name = g_file_info_get_name(G_FILE_INFO(item));
	if (name == NULL || item == st->group_row) return TRUE;
	if (st->pick_names && g_hash_table_contains(st->pick_names, name)) return TRUE;   /* another program asked for it */
	if (st->cfg.hidden_mode == HIDDEN_HIDE) {   /* what is in an opened hidden folder goes with it */
		GFileInfo *chain[PEEK_MAX_DEPTH];
		for (int i = 0, n = row_chain(st, item, chain); i < n; i++)
			if (g_file_info_get_name(chain[i])[0] == '.') return FALSE;
	}
	if (!st->group_open && under_system_group(st, item)) return FALSE;
	if (!picker_filter_shows(st, G_FILE_INFO(item))) return FALSE;
	return fhi_filter_matches(st->filter, name);
}

/* ---- applying settings -------------------------------------------------- */

static char *
rgb_css(const GdkRGBA *c)
{
	GdkRGBA o = *c;
	o.alpha = 1.0;
	return gdk_rgba_to_string(&o);
}

/* ---- colors: everything the theme decides ----------------------------- */

static gboolean
display_composited(void)
{
	return gdk_display_is_composited(gdk_display_get_default());
}

/*
 * The terminal's colors. With nothing set this is exactly what FHI always did: VTE's
 * own defaults. Transparency is the only thing that needs an explicit background, because
 * the alpha lives in it.
 */
static void
apply_terminal_theme_one(State *st, VteTerminal *term)
{
	const FhiTheme *t = &st->cfg.theme;

	vte_terminal_set_default_colors(term);   /* also resets palette, cursor */

	GdkRGBA bg;
	const GdkRGBA *bgp = NULL, *fgp = t->set[TC_TERM_FG] ? &t->col[TC_TERM_FG] : NULL;
	if (t->set[TC_TERM_BG]) { bg = t->col[TC_TERM_BG]; bgp = &bg; }
	if (fhi_theme_is_transparent(t, display_composited())) {
		if (bgp == NULL) {   /* keep VTE's own background, only make it see-through */
			vte_terminal_get_color_background_for_draw(term, &bg);
			bgp = &bg;
		}
		bg.alpha = t->opacity / 100.0;
	}

	if (t->has_palette)
		vte_terminal_set_colors(term, fgp, bgp, t->palette, FHI_PALETTE_SIZE);
	else if (fgp)
		vte_terminal_set_color_foreground(term, fgp);
	/* Set on its own as well: this is the call that carries the alpha for sure */
	if (bgp) vte_terminal_set_color_background(term, bgp);
	if (t->set[TC_CURSOR]) vte_terminal_set_color_cursor(term, &t->col[TC_CURSOR]);
}

static void
apply_terminal_theme(State *st)
{
	if (st->notebook == NULL) return;
	GtkNotebook *nb = GTK_NOTEBOOK(st->notebook);
	for (int i = 0; i < gtk_notebook_get_n_pages(nb); i++)
		apply_terminal_theme_one(st, VTE_TERMINAL(gtk_notebook_get_nth_page(nb, i)));
}

/* terminal font: the user's own choice if there is one, else plain Monospace.
 * Either way the bundled Nerd Font is the last family, so icons in prompts
 * (starship, powerlevel10k, eza, ...) show even without a patched font. */
static void
apply_terminal_font(State *st, VteTerminal *term)
{
	const Settings *c = &st->cfg;
	PangoFontDescription *fd = pango_font_description_from_string(c->term_font ? c->term_font : "Monospace 10");
	char *families = g_strdup_printf("%s, " FHI_ICON_FONT, pango_font_description_get_family(fd));
	pango_font_description_set_family(fd, families);
	vte_terminal_set_font(term, fd);
	pango_font_description_free(fd);
	g_free(families);
}

/* Light / dark, the style sheet (FHI's own rules, then the theme's) and the terminal colors */
static void
apply_theme(State *st)
{
	Settings *c = &st->cfg;
	FhiTheme *t = &c->theme;

	g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
	             fhi_theme_is_dark(t, st->system_dark), NULL);

	/* style sheet: row highlight colors + info bar font */
	char *col[5];
	for (int i = 0; i < 5; i++) col[i] = rgb_css(&t->col[TC_TOUCH + i]);
	char *css = g_strdup_printf(
	    ".fhi-row    { padding: 2px 6px; border-radius: 4px; }"
	    ".fhi-touch  { background: alpha(%s, 0.30); }"
	    ".fhi-create { background: alpha(%s, 0.40); }"
	    ".fhi-dest   { background: alpha(%s, 0.40); }"
	    ".fhi-remove { background: alpha(%s, 0.40); }"
	    ".fhi-overwrite { background: alpha(%s, 0.45); }"
	    ".fhi-warn   { font-size: 9pt; font-weight: bold; padding: 4px 8px; background: alpha(%s, 0.30); }"
	    ".fhi-sed    { font-family: monospace; font-size: 8pt; padding: 4px 8px; }"
	    ".fhi-llm-new { background: alpha(%s, 0.55); }"
	    ".fhi-llm-mod { background: alpha(%s, 0.45); }"
	    ".fhi-marked { box-shadow: inset 4px 0 0 currentColor; background-image: linear-gradient(alpha(currentColor, 0.14), alpha(currentColor, 0.14)); }"
	    ".fhi-placenote { font-size: 8pt; opacity: 0.7; }"
	    ".fhi-marked label, .fhi-marked inscription { font-weight: bold; }"
	    ".fhi-status { font-size: 8pt; padding: 4px 8px; }"
	    ".fhi-drop { outline: 2px solid @theme_selected_bg_color; outline-offset: -2px; }"
	    ".fhi-marklabel { font-size: 8pt; font-weight: bold; padding: 4px 8px; }"
	    ".fhi-inarchive label { opacity: 0.7; }"
	    ".fhi-ghost label { font-style: italic; }"
	    ".fhi-icon   { font-family: '" FHI_ICON_FONT "'; min-width: 1.4em; }"
	    ".fhi-info   { font-size: %dpt; padding: 4px 8px; opacity: 0.85; }"
	    ".fhi-key    { font-family: monospace; padding: 0 6px; border-radius: 4px;"
	    "              border: 1px solid alpha(currentColor, 0.35);"
	    "              background: alpha(currentColor, 0.08); }"
	    ".fhi-menu   { background-color: @theme_bg_color; padding: 8px 10px;"
	    "              border-right: 1px solid alpha(currentColor, 0.25);"
	    "              box-shadow: 4px 0 14px alpha(black, 0.35); }"
	    ".fhi-top    { padding: 4px; }"
	    ".fhi-unsupported { background: alpha(@theme_bg_color, 0.95); font-weight: bold; padding: 8px 12px; border-radius: 6px; }"
	    ".fhi-dim    { opacity: 0.35; }"
	    ".fhi-sshcard { background: alpha(@theme_bg_color, 0.985); padding: 12px 16px; border-radius: 8px;"
	    "               border: 1px solid alpha(currentColor, 0.25); box-shadow: 0 4px 16px alpha(black, 0.35); }"
	    ".fhi-sshnarrow { padding: 8px 10px; }"
	    ".fhi-sshtitle { font-weight: bold; font-size: 12pt; }"
	    ".fhi-square, .fhi-square > border, .fhi-square scrolledwindow { border-radius: 0; }"
	    ".fhi-sort   { font-size: 8pt; opacity: 0.5; padding: 4px 8px; }"
	    ".fhi-swatch { min-width: 14px; min-height: 14px; border-radius: 3px; }",
	    col[0], col[1], col[2], col[3], col[4], col[4], col[1], col[0], c->info_font);
	gboolean composited = display_composited();
	char *themecss = fhi_theme_css(t, composited);   /* after ours: same rule, last one wins */
	char *all = g_strconcat(css, themecss, NULL);
	gtk_css_provider_load_from_data(st->css, all, -1);
	g_free(all);
	g_free(themecss);
	g_free(css);
	for (int i = 0; i < 5; i++) g_free(col[i]);

	/* The class is only there while the window really is see-through */
	if (fhi_theme_is_transparent(t, composited)) gtk_widget_add_css_class(st->window, "fhi-transparent");
	else gtk_widget_remove_css_class(st->window, "fhi-transparent");

	apply_terminal_theme(st);
}

/* A slider moved many times a second: apply at once, write the file once it settles */
static gboolean
save_later(gpointer user_data)
{
	State *st = user_data;
	st->save_timer = 0;
	save_settings(st);
	return G_SOURCE_REMOVE;
}

static void
queue_save(State *st)
{
	if (st->save_timer) g_source_remove(st->save_timer);
	st->save_timer = g_timeout_add(400, save_later, st);
}

/* Push every setting to the UI. `save` is FALSE only for the first call at startup. */
static void
apply_all(State *st, gboolean save)
{
	Settings *c = &st->cfg;
	apply_theme(st);
	GtkNotebook *nb = GTK_NOTEBOOK(st->notebook);
	for (int i = 0; i < gtk_notebook_get_n_pages(nb); i++)
		apply_terminal_font(st, VTE_TERMINAL(gtk_notebook_get_nth_page(nb, i)));

	group_update(st);
	gtk_filter_changed(st->hidden_filter, GTK_FILTER_CHANGE_DIFFERENT);
	if (st->sorter) gtk_sorter_changed(st->sorter, GTK_SORTER_CHANGE_DIFFERENT);
	if (st->sort_label) {
		/* Faint hint, and only when the sort is not the plain default */
		gboolean plain = c->sort_mode == SORT_NAME && !c->sort_reverse;
		char *text = g_strdup_printf("%s %s", sort_name[c->sort_mode], c->sort_reverse ? "↑" : "↓");
		char *tip = g_strdup_printf("Sorted by %s, %s%s\nShift+↑/↓ changes the mode, Ctrl+R reverses",
		    sort_name[c->sort_mode], sort_dir_text[c->sort_mode][c->sort_reverse],
		    c->folders_first ? ", folders first" : "");
		gtk_label_set_text(GTK_LABEL(st->sort_label), text);
		gtk_widget_set_tooltip_text(st->sort_label, tip);
		gtk_widget_set_visible(st->sort_label, !plain);
		g_free(text);
		g_free(tip);
	}
	update_info(st);
	thumb_request_selected(st);
	if (save) save_settings(st);
}

/* ---- widgets ------------------------------------------------------------ */

static void
on_flag_changed(GObject *w, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	gboolean *flag = g_object_get_data(w, "flag");
	gboolean value;
	g_object_get(w, "active", &value, NULL);
	*flag = value;
	apply_all(st, TRUE);
}

static GtkWidget *
switch_row(State *st, const char *text, gboolean *flag)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *label = gtk_label_new(text);
	GtkWidget *sw = gtk_switch_new();
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_set_hexpand(label, TRUE);
	gtk_switch_set_active(GTK_SWITCH(sw), *flag);
	gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
	g_object_set_data(G_OBJECT(sw), "flag", flag);
	g_signal_connect(sw, "notify::active", G_CALLBACK(on_flag_changed), st);
	gtk_box_append(GTK_BOX(row), label);
	gtk_box_append(GTK_BOX(row), sw);
	return row;
}

static GtkWidget *
check_row(State *st, const char *text, gboolean *flag)
{
	GtkWidget *cb = gtk_check_button_new_with_label(text);
	gtk_check_button_set_active(GTK_CHECK_BUTTON(cb), *flag);
	g_object_set_data(G_OBJECT(cb), "flag", flag);
	g_signal_connect(cb, "notify::active", G_CALLBACK(on_flag_changed), st);
	return cb;
}

static void
on_nav(GtkButton *button, gpointer stack)
{
	gtk_stack_set_visible_child_name(GTK_STACK(stack), g_object_get_data(G_OBJECT(button), "page"));
}

/* "Theme  ›" style button that switches the menu to another page */
static GtkWidget *
nav_button(GtkWidget *stack, const char *text, const char *page, gboolean arrow)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *label = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_set_hexpand(label, TRUE);
	gtk_box_append(GTK_BOX(row), label);
	if (arrow) gtk_box_append(GTK_BOX(row), gtk_image_new_from_icon_name("go-next-symbolic"));

	GtkWidget *button = gtk_button_new();
	gtk_button_set_child(GTK_BUTTON(button), row);
	gtk_button_set_has_frame(GTK_BUTTON(button), FALSE);
	g_object_set_data(G_OBJECT(button), "page", (gpointer)page);
	g_signal_connect(button, "clicked", G_CALLBACK(on_nav), stack);
	return button;
}

/* A page of the menu with a "‹ Title" back button at the top */
static GtkWidget *
sub_page(GtkWidget *stack, const char *title)
{
	GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	GtkWidget *back = gtk_button_new();
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *label = gtk_label_new(title);
	gtk_widget_add_css_class(label, "heading");
	gtk_box_append(GTK_BOX(row), gtk_image_new_from_icon_name("go-previous-symbolic"));
	gtk_box_append(GTK_BOX(row), label);
	gtk_button_set_child(GTK_BUTTON(back), row);
	gtk_button_set_has_frame(GTK_BUTTON(back), FALSE);
	gtk_widget_set_halign(back, GTK_ALIGN_START);
	g_object_set_data(G_OBJECT(back), "page", (gpointer)"main");
	g_signal_connect(back, "clicked", G_CALLBACK(on_nav), stack);
	gtk_box_append(GTK_BOX(page), back);
	gtk_box_append(GTK_BOX(page), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	return page;
}

/* ---- the theme page: keeping the widgets and the settings in step ------- */

/* What an unset ("follow the system") color button shows: roughly the system's color */
static void
fallback_color(State *st, int idx, GdkRGBA *out)
{
	static const char *const light[] = { "#f6f5f4", "#2e3436", "#ffffff", "#3584e4", "#ffffff", "#2e3436", "#2e3436" };
	static const char *const dark[]  = { "#242424", "#ffffff", "#1e1e1e", "#3584e4", "#1e1e1e", "#d0d0d0", "#d0d0d0" };
	gboolean is_dark = fhi_theme_is_dark(&st->cfg.theme, st->system_dark);
	gdk_rgba_parse(out, idx < TC_TOUCH ? (is_dark ? dark : light)[idx] : "#808080");
}

/* The numbers next to the two sliders (the sliders themselves show no value: it would sit on the knob) */
static void
theme_sync_labels(State *st)
{
	const FhiTheme *t = &st->cfg.theme;
	char *r = t->radius >= 0 ? g_strdup_printf("Corners  %d px", t->radius) : g_strdup("Corners  (system)");
	char *o = g_strdup_printf("Opacity  %d%%", t->opacity);
	gtk_label_set_text(GTK_LABEL(st->radius_label), r);
	gtk_label_set_text(GTK_LABEL(st->opacity_label), o);
	g_free(r);
	g_free(o);
}

/* Make every widget of the page show the current settings. Their signals are ignored meanwhile. */
static void
theme_sync_widgets(State *st)
{
	const FhiTheme *t = &st->cfg.theme;
	st->syncing = TRUE;

	gtk_drop_down_set_selected(GTK_DROP_DOWN(st->scheme_dd), CLAMP(t->scheme, 0, 2));
	for (int i = 0; i < TC_COUNT; i++) {
		GdkRGBA c = t->col[i];
		if (!t->set[i]) fallback_color(st, i, &c);
		gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(st->opt_btn[i]), &c);
		gtk_widget_set_opacity(st->opt_btn[i], t->set[i] ? 1.0 : 0.4);   /* faded = the system's */
		if (st->opt_clear[i]) gtk_widget_set_sensitive(st->opt_clear[i], t->set[i]);
	}

	gtk_switch_set_active(GTK_SWITCH(st->pal_switch), t->has_palette);
	gtk_widget_set_visible(st->pal_box, t->has_palette);
	GdkRGBA def[FHI_PALETTE_SIZE];
	fhi_theme_default_palette(def);
	for (int i = 0; i < FHI_PALETTE_SIZE; i++)
		gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(st->pal_btn[i]), t->has_palette ? &t->palette[i] : &def[i]);

	gtk_range_set_value(GTK_RANGE(st->radius_scale), t->radius >= 0 ? t->radius : 6);
	gtk_widget_set_opacity(st->radius_scale, t->radius >= 0 ? 1.0 : 0.4);
	gtk_widget_set_sensitive(st->radius_clear, t->radius >= 0);
	gtk_range_set_value(GTK_RANGE(st->opacity_scale), t->opacity);
	theme_sync_labels(st);

	guint sel = 0;
	for (guint i = 0; st->themes && i < st->themes->len; i++)
		if (st->theme_id && strcmp(((FhiThemeInfo *)st->themes->pdata[i])->id, st->theme_id) == 0) sel = i + 1;
	gtk_drop_down_set_selected(GTK_DROP_DOWN(st->theme_dd), sel);

	st->syncing = FALSE;
}

static void
on_opt_color_set(GtkColorButton *button, gpointer user_data)
{
	State *st = user_data;
	if (st->syncing) return;
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "idx"));
	gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(button), &st->cfg.theme.col[i]);
	st->cfg.theme.col[i].alpha = 1.0;
	st->cfg.theme.set[i] = TRUE;
	theme_sync_widgets(st);
	apply_all(st, TRUE);
}

static void
on_opt_clear(GtkButton *button, gpointer user_data)
{
	State *st = user_data;
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "idx"));
	st->cfg.theme.set[i] = FALSE;
	theme_sync_widgets(st);
	apply_all(st, TRUE);
}

/* label, color button and (for colors that can follow the system) a button that unsets it */
static GtkWidget *
theme_color_row(State *st, int idx)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *label = gtk_label_new(fhi_theme_color_label(idx));
	GtkWidget *button = gtk_color_button_new();
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_set_hexpand(label, TRUE);
	g_object_set_data(G_OBJECT(button), "idx", GINT_TO_POINTER(idx));
	g_signal_connect(button, "color-set", G_CALLBACK(on_opt_color_set), st);
	gtk_box_append(GTK_BOX(row), label);
	gtk_box_append(GTK_BOX(row), button);
	st->opt_btn[idx] = button;
	if (idx < TC_TOUCH) {
		GtkWidget *clear = gtk_button_new_from_icon_name("edit-clear-symbolic");
		gtk_widget_set_tooltip_text(clear, "Follow the system");
		gtk_button_set_has_frame(GTK_BUTTON(clear), FALSE);
		g_object_set_data(G_OBJECT(clear), "idx", GINT_TO_POINTER(idx));
		g_signal_connect(clear, "clicked", G_CALLBACK(on_opt_clear), st);
		gtk_box_append(GTK_BOX(row), clear);
		st->opt_clear[idx] = clear;
	}
	return row;
}

static void
on_scheme_changed(GObject *dd, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	if (st->syncing) return;
	st->cfg.theme.scheme = gtk_drop_down_get_selected(GTK_DROP_DOWN(dd));
	theme_sync_widgets(st);   /* the faded "system" colors depend on light / dark */
	apply_all(st, TRUE);
}

static void
on_pal_switch(GObject *sw, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	if (st->syncing) return;
	FhiTheme *t = &st->cfg.theme;
	t->has_palette = gtk_switch_get_active(GTK_SWITCH(sw));
	if (t->has_palette) fhi_theme_default_palette(t->palette);
	theme_sync_widgets(st);
	apply_all(st, TRUE);
}

static void
on_pal_color_set(GtkColorButton *button, gpointer user_data)
{
	State *st = user_data;
	if (st->syncing) return;
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "idx"));
	gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(button), &st->cfg.theme.palette[i]);
	st->cfg.theme.palette[i].alpha = 1.0;
	apply_all(st, TRUE);
}

static void
on_radius_changed(GtkRange *range, gpointer user_data)
{
	State *st = user_data;
	if (st->syncing) return;
	st->cfg.theme.radius = (int)gtk_range_get_value(range);
	gtk_widget_set_opacity(st->radius_scale, 1.0);
	gtk_widget_set_sensitive(st->radius_clear, TRUE);
	theme_sync_labels(st);
	apply_theme(st);
	queue_save(st);
}

static void
on_radius_clear(GtkButton *button, gpointer user_data)
{
	State *st = user_data;
	st->cfg.theme.radius = -1;
	theme_sync_widgets(st);
	apply_all(st, TRUE);
}

static void
on_opacity_changed(GtkRange *range, gpointer user_data)
{
	State *st = user_data;
	if (st->syncing) return;
	st->cfg.theme.opacity = (int)gtk_range_get_value(range);
	theme_sync_labels(st);
	apply_theme(st);   /* at 100 this takes the very same path as before the feature existed */
	queue_save(st);
}

static gboolean
only_monospace(const PangoFontFamily *family, const PangoFontFace *face, gpointer data)
{
	return pango_font_family_is_monospace((PangoFontFamily *)family);
}

static void
on_term_font_set(GtkFontButton *button, gpointer user_data)
{
	State *st = user_data;
	g_free(st->cfg.term_font);
	st->cfg.term_font = g_strdup(gtk_font_chooser_get_font(GTK_FONT_CHOOSER(button)));
	apply_all(st, TRUE);
}

static void
on_term_font_default(GtkButton *button, gpointer user_data)
{
	State *st = user_data;
	g_clear_pointer(&st->cfg.term_font, g_free);
	gtk_font_chooser_set_font(GTK_FONT_CHOOSER(st->font_btn), "Monospace 10");
	apply_all(st, TRUE);
}

/* Rebuild the theme list: "Default" first, then every theme file found */
static void
theme_list_refresh(State *st)
{
	if (st->themes) g_ptr_array_unref(st->themes);
	st->themes = fhi_theme_list(FHI_THEME_DIR);
	GPtrArray *names = g_ptr_array_new();
	g_ptr_array_add(names, (gpointer)"Default (system)");
	for (guint i = 0; i < st->themes->len; i++) {
		const FhiThemeInfo *info = st->themes->pdata[i];
		g_ptr_array_add(names, info->user ? g_strdup_printf("%s  (yours)", info->name) : g_strdup(info->name));
	}
	g_ptr_array_add(names, NULL);
	gboolean was = st->syncing;
	st->syncing = TRUE;
	gtk_string_list_splice(st->theme_names, 0, g_list_model_get_n_items(G_LIST_MODEL(st->theme_names)),
	                       (const char *const *)names->pdata);
	st->syncing = was;
	for (guint i = 1; i + 1 < names->len; i++) g_free(names->pdata[i]);
	g_ptr_array_free(names, TRUE);
}

static void
on_theme_selected(GObject *dd, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	if (st->syncing) return;
	guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(dd));
	FhiTheme loaded;
	fhi_theme_init(&loaded);
	char *id = NULL;
	if (sel > 0 && st->themes && sel - 1 < st->themes->len) {
		const FhiThemeInfo *info = st->themes->pdata[sel - 1];
		if (!fhi_theme_load_file(&loaded, info)) { fhi_theme_clear(&loaded); return; }
		id = g_strdup(info->id);
	}
	/* How see-through the window is belongs to the screen, not to a look: keep it unless the theme insists */
	if (loaded.opacity == 100) loaded.opacity = st->cfg.theme.opacity;
	fhi_theme_copy(&st->cfg.theme, &loaded);
	fhi_theme_clear(&loaded);
	g_free(st->theme_id);
	st->theme_id = id;
	theme_sync_widgets(st);
	apply_all(st, TRUE);
}

static void
on_save_theme(GtkWidget *w, gpointer user_data)
{
	State *st = user_data;
	const char *name = gtk_editable_get_text(GTK_EDITABLE(st->theme_entry));
	char *id = fhi_theme_save_as(&st->cfg.theme, name);
	if (id == NULL) return;   /* empty name, or the folder is not writable */
	g_free(st->cfg.theme.name);
	st->cfg.theme.name = g_strstrip(g_strdup(name));
	g_free(st->theme_id);
	st->theme_id = id;
	theme_list_refresh(st);
	theme_sync_widgets(st);
	gtk_editable_set_text(GTK_EDITABLE(st->theme_entry), "");
	save_settings(st);
}

static void
open_with_default_app(const char *path)
{
	GFile *f = g_file_new_for_path(path);
	char *uri = g_file_get_uri(f);
	GError *error = NULL;
	if (!g_app_info_launch_default_for_uri(uri, NULL, &error)) {
		g_printerr("could not open %s: %s\n", path, error->message);
		g_clear_error(&error);
	}
	g_free(uri);
	g_object_unref(f);
}

static void
on_open_themes_dir(GtkButton *button, gpointer user_data)
{
	char *dir = fhi_theme_user_dir();
	g_mkdir_with_parents(dir, 0755);
	open_with_default_app(dir);
	g_free(dir);
}

static char *
user_css_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "fhi", "user.css", NULL);
}

static const char user_css_template[] =
	"/* FHI user style sheet: plain GTK4 CSS. It is loaded LAST, so it beats the theme and\n"
	" * everything else, and it reloads the moment you save it. Mistakes are printed in the\n"
	" * terminal FHI was started from.\n"
	" *\n"
	" * Named colors (redefine one and every widget that uses it follows):\n"
	" *   @theme_bg_color  @theme_fg_color  @theme_base_color  @theme_text_color\n"
	" *   @theme_selected_bg_color  @theme_selected_fg_color\n"
	" *\n"
	" * FHI's own classes:\n"
	" *   .fhi-row       a row of the file list      .fhi-icon     its file icon\n"
	" *   .fhi-touch .fhi-create .fhi-dest .fhi-overwrite .fhi-remove   command preview highlights\n"
	" *   .fhi-info      the info bar under the list .fhi-sort     the sort hint\n"
	" *   .fhi-menu      the menu panel              .fhi-key      keys in the cheat sheet\n"
	" *   .fhi-sshcard   the SSH session card        .fhi-unsupported  the \"bash is not supported\" note\n"
	" *\n"
	" * Examples (remove the comment marks to try them):\n"
	" *\n"
	" * .fhi-row { padding: 6px 10px; }\n"
	" * .fhi-info { font-family: monospace; }\n"
	" * listview row:selected { background: alpha(@theme_selected_bg_color, 0.5); }\n"
	" * headerbar { min-height: 28px; }\n"
	" */\n";

static void
on_open_user_css(GtkButton *button, gpointer user_data)
{
	char *path = user_css_path();
	if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
		char *dir = g_path_get_dirname(path);
		g_mkdir_with_parents(dir, 0700);
		g_file_set_contents(path, user_css_template, -1, NULL);
		g_free(dir);
	}
	open_with_default_app(path);
	g_free(path);
}

static void
on_reset_theme(GtkButton *button, gpointer user_data)
{
	State *st = user_data;
	int opacity = st->cfg.theme.opacity;
	fhi_theme_clear(&st->cfg.theme);
	fhi_theme_init(&st->cfg.theme);
	st->cfg.theme.opacity = opacity;   /* see on_theme_selected */
	g_clear_pointer(&st->theme_id, g_free);
	theme_sync_widgets(st);
	on_term_font_default(NULL, st);    /* applies and saves */
}

static void
section_label(GtkWidget *page, const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_add_css_class(l, "dim-label");
	gtk_widget_set_margin_top(l, 6);
	gtk_box_append(GTK_BOX(page), l);
}

static GtkWidget *
hint_label(const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 34);
	gtk_widget_add_css_class(l, "dim-label");
	return l;
}

/* label on the left, `widget` filling the rest */
static GtkWidget *
labeled(const char *text, GtkWidget *widget)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *label = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_set_hexpand(label, TRUE);
	gtk_box_append(GTK_BOX(row), label);
	gtk_box_append(GTK_BOX(row), widget);
	return row;
}

static GtkWidget *
slider(double min, double max)
{
	GtkWidget *sc = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, 1);
	gtk_scale_set_draw_value(GTK_SCALE(sc), FALSE);
	gtk_widget_set_hexpand(sc, TRUE);
	gtk_widget_set_size_request(sc, 110, -1);
	return sc;
}

static GtkWidget *
build_theme_page(State *st, GtkWidget *stack)
{
	GtkWidget *page = sub_page(stack, "Theme");

	/* --- which theme --- */
	st->theme_names = gtk_string_list_new(NULL);
	st->theme_dd = gtk_drop_down_new(G_LIST_MODEL(st->theme_names), NULL);
	gtk_widget_set_size_request(st->theme_dd, 150, -1);
	theme_list_refresh(st);
	gtk_box_append(GTK_BOX(page), labeled("Theme", st->theme_dd));

	const char *const schemes[] = { "System", "Light", "Dark", NULL };
	st->scheme_dd = gtk_drop_down_new_from_strings(schemes);
	gtk_box_append(GTK_BOX(page), labeled("Color scheme", st->scheme_dd));

	GtkWidget *save_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	st->theme_entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(st->theme_entry), "Save these colors as…");
	gtk_widget_set_hexpand(st->theme_entry, TRUE);
	gtk_editable_set_width_chars(GTK_EDITABLE(st->theme_entry), 1);
	GtkWidget *save_btn = gtk_button_new_with_label("Save");
	g_signal_connect(save_btn, "clicked", G_CALLBACK(on_save_theme), st);
	g_signal_connect(st->theme_entry, "activate", G_CALLBACK(on_save_theme), st);
	gtk_box_append(GTK_BOX(save_row), st->theme_entry);
	gtk_box_append(GTK_BOX(save_row), save_btn);
	gtk_box_append(GTK_BOX(page), save_row);

	GtkWidget *files = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *open_dir = gtk_button_new_with_label("Themes folder");
	GtkWidget *open_css = gtk_button_new_with_label("Edit user.css");
	gtk_widget_set_hexpand(open_dir, TRUE);
	gtk_widget_set_hexpand(open_css, TRUE);
	gtk_widget_set_tooltip_text(open_dir, "Drop theme .ini files here (see the examples that came with FHI)");
	gtk_widget_set_tooltip_text(open_css, "Your own CSS, applied on top of everything and reloaded when you save it");
	g_signal_connect(open_dir, "clicked", G_CALLBACK(on_open_themes_dir), st);
	g_signal_connect(open_css, "clicked", G_CALLBACK(on_open_user_css), st);
	gtk_box_append(GTK_BOX(files), open_dir);
	gtk_box_append(GTK_BOX(files), open_css);
	gtk_box_append(GTK_BOX(page), files);
	gtk_box_append(GTK_BOX(page), hint_label("Faded colors follow your system theme. Click one to set it, "
	                                         "or the eraser to hand it back."));

	/* --- interface --- */
	section_label(page, "Interface");
	for (int i = TC_WINDOW_BG; i <= TC_ACCENT; i++) gtk_box_append(GTK_BOX(page), theme_color_row(st, i));

	GtkWidget *rrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	st->radius_scale = slider(0, 24);
	g_signal_connect(st->radius_scale, "value-changed", G_CALLBACK(on_radius_changed), st);
	st->radius_clear = gtk_button_new_from_icon_name("edit-clear-symbolic");
	gtk_widget_set_tooltip_text(st->radius_clear, "Follow the system");
	gtk_button_set_has_frame(GTK_BUTTON(st->radius_clear), FALSE);
	g_signal_connect(st->radius_clear, "clicked", G_CALLBACK(on_radius_clear), st);
	st->radius_label = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(st->radius_label), 0);
	gtk_widget_set_size_request(st->radius_label, 120, -1);
	gtk_box_append(GTK_BOX(rrow), st->radius_label);
	gtk_box_append(GTK_BOX(rrow), st->radius_scale);
	gtk_box_append(GTK_BOX(rrow), st->radius_clear);
	gtk_box_append(GTK_BOX(page), rrow);

	st->opacity_scale = slider(20, 100);
	g_signal_connect(st->opacity_scale, "value-changed", G_CALLBACK(on_opacity_changed), st);
	GtkWidget *orow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	st->opacity_label = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(st->opacity_label), 0);
	gtk_widget_set_size_request(st->opacity_label, 120, -1);
	gtk_box_append(GTK_BOX(orow), st->opacity_label);
	gtk_box_append(GTK_BOX(orow), st->opacity_scale);
	gtk_box_append(GTK_BOX(page), orow);
	gtk_box_append(GTK_BOX(page), hint_label(display_composited()
	    ? "100 is solid and costs nothing. Below that the window blends with what is behind it."
	    : "Your screen has no compositor, so the window cannot be see-through here."));

	/* --- terminal --- */
	section_label(page, "Terminal");
	for (int i = TC_TERM_BG; i <= TC_CURSOR; i++) gtk_box_append(GTK_BOX(page), theme_color_row(st, i));
	st->pal_switch = gtk_switch_new();
	gtk_widget_set_valign(st->pal_switch, GTK_ALIGN_CENTER);
	g_signal_connect(st->pal_switch, "notify::active", G_CALLBACK(on_pal_switch), st);
	gtk_box_append(GTK_BOX(page), labeled("Custom ANSI colors", st->pal_switch));
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 4);
	for (int i = 0; i < FHI_PALETTE_SIZE; i++) {
		st->pal_btn[i] = gtk_color_button_new();
		g_object_set_data(G_OBJECT(st->pal_btn[i]), "idx", GINT_TO_POINTER(i));
		g_signal_connect(st->pal_btn[i], "color-set", G_CALLBACK(on_pal_color_set), st);
		gtk_grid_attach(GTK_GRID(grid), st->pal_btn[i], i % 8, i / 8, 1, 1);
	}
	st->pal_box = grid;
	gtk_box_append(GTK_BOX(page), grid);

	GtkWidget *fl = gtk_label_new("Terminal font");
	gtk_label_set_xalign(GTK_LABEL(fl), 0);
	gtk_widget_add_css_class(fl, "dim-label");
	gtk_widget_set_margin_top(fl, 6);
	gtk_box_append(GTK_BOX(page), fl);
	GtkWidget *frow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	st->font_btn = gtk_font_button_new_with_font(st->cfg.term_font ? st->cfg.term_font : "Monospace 10");
	gtk_font_chooser_set_filter_func(GTK_FONT_CHOOSER(st->font_btn), only_monospace, NULL, NULL);
	gtk_widget_set_hexpand(st->font_btn, TRUE);
	g_signal_connect(st->font_btn, "font-set", G_CALLBACK(on_term_font_set), st);
	GtkWidget *fdef = gtk_button_new_with_label("Default");
	g_signal_connect(fdef, "clicked", G_CALLBACK(on_term_font_default), st);
	gtk_box_append(GTK_BOX(frow), st->font_btn);
	gtk_box_append(GTK_BOX(frow), fdef);
	gtk_box_append(GTK_BOX(page), frow);
	gtk_box_append(GTK_BOX(page), hint_label("Nerd Font icons always work as a fallback."));

	/* --- command preview --- */
	section_label(page, "Command preview highlights");
	for (int i = TC_TOUCH; i <= TC_OVERWRITE; i++) gtk_box_append(GTK_BOX(page), theme_color_row(st, i));

	GtkWidget *reset = gtk_button_new_with_label("Reset to defaults");
	gtk_widget_set_margin_top(reset, 6);
	g_signal_connect(reset, "clicked", G_CALLBACK(on_reset_theme), st);
	gtk_box_append(GTK_BOX(page), reset);

	/* connect the two drop-downs last: filling them in must not look like the user choosing */
	st->syncing = TRUE;
	theme_sync_widgets(st);
	st->syncing = FALSE;
	g_signal_connect(st->theme_dd, "notify::selected", G_CALLBACK(on_theme_selected), st);
	g_signal_connect(st->scheme_dd, "notify::selected", G_CALLBACK(on_scheme_changed), st);
	return page;
}

static void
cheat_row(GtkWidget *grid, int row, const char *keys, const char *what)
{
	GtkWidget *k = gtk_label_new(keys);
	GtkWidget *w = gtk_label_new(what);
	gtk_widget_add_css_class(k, "fhi-key");
	gtk_widget_set_halign(k, GTK_ALIGN_START);
	gtk_widget_set_valign(k, GTK_ALIGN_START);
	gtk_label_set_xalign(GTK_LABEL(w), 0);
	gtk_label_set_wrap(GTK_LABEL(w), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(w), 28);
	gtk_grid_attach(GTK_GRID(grid), k, 0, row, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), w, 1, row, 1, 1);
}

static GtkWidget *
build_cheat_page(State *st, GtkWidget *stack)
{
	GtkWidget *page = sub_page(stack, "Cheat sheet");
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 12);

	static const char *const cheats[][2] = {
		{ "Shift + ←", "Move to the file list" },
		{ "Shift + →", "Move to the terminal" },
		{ "↑  ↓", "Move through the files (file list)" },
		{ "Enter", "Open the file, or cd into the folder; your typed command is kept. With an editor (vim, nano, micro, ...) in front, a text file is opened there instead (file list)" },
		{ "↑  ↓ or the mouse", "On an image or video: shows a small preview of it (file list; can be turned off under File info bar)" },
		{ "→ / ←", "Open / close the highlighted folder or archive in place (file list)" },
		{ "System files", "The files that are always in your home folder, as one row: → or Enter opens it, ← closes it. Hidden files in this menu turns it on or off" },
		{ "Enter on an archive", "Types the command that extracts it; add the destination and press Enter" },
		{ "Backspace", "Go up one folder (cd ..) (file list)" },
		{ "Space", "Mark / unmark the file (file list). Shift + Enter then pastes all marked files, and dragging one drags them all. Ctrl + A marks everything shown, Esc clears the marks (they also clear after a paste or drop)" },
		{ "Shift + Enter", "Paste the file's path into the terminal: quoted for the shell, plain in text editors, a string in python, @file for AI assistants (file list)" },
		{ "Ctrl + Shift + C / V", "Copy the terminal selection / paste into the terminal" },
		{ "Ctrl + click", "Open a link in the terminal" },
		{ "Ctrl + Shift + T / W", "New tab / close the tab (its shell ends)" },
		{ "Ctrl + PageUp / PageDown", "Previous / next tab (also Ctrl + Tab)" },
		{ "Double click", "Same as Enter" },
		{ "Drag a file", "Drop it into a browser, Discord, a file manager... On a folder in the list it is moved (hold Ctrl to copy); other programs' files can be dropped on the list or the terminal too" },
		{ "Ctrl + C / X / V", "Copy / cut / paste files, also to and from other programs (file list)" },
		{ "Delete", "Move to the trash; in the trash: delete for good (file list)" },
		{ "Ctrl + Z", "Undo the last move, copy, rename or trash (file list)" },
		{ "F2", "Rename (file list)" },
		{ "Ctrl + Shift + N", "New folder (file list)" },
		{ "Right click", "Menu with all of these (file list)" },
		{ "Shift + ↑ / ↓", "Next / previous sort mode (file list)" },
		{ "Ctrl + R", "Reverse the sort order (file list)" },
		{ "Just type", "Filter the list with shell patterns: *.png  {a,b}*  !*.o  (file list)" },
		{ "Enter / Esc", "In the filter: keep it and go back to the list / clear it and close it" },
		{ "Tab", "Open this menu (file list)" },
		{ "Esc", "Close this menu" },
	};
	for (guint i = 0; i < G_N_ELEMENTS(cheats); i++) cheat_row(grid, i, cheats[i][0], cheats[i][1]);
	gtk_box_append(GTK_BOX(page), grid);

	GtkWidget *hl = gtk_label_new("Highlight colors while typing");
	gtk_label_set_xalign(GTK_LABEL(hl), 0);
	gtk_widget_add_css_class(hl, "dim-label");
	gtk_box_append(GTK_BOX(page), hl);
	const char *const classes[] = { "fhi-touch", "fhi-create", "fhi-dest", "fhi-overwrite", "fhi-remove" };
	const char *const meaning[] = { "mentioned / modified", "will be created",
	                                "destination of mv / cp / ln", "will be overwritten", "will be deleted" };
	for (guint i = 0; i < G_N_ELEMENTS(classes); i++) {
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *swatch = gtk_label_new(NULL);
		gtk_widget_add_css_class(swatch, "fhi-swatch");
		gtk_widget_add_css_class(swatch, classes[i]);
		gtk_widget_set_valign(swatch, GTK_ALIGN_CENTER);
		GtkWidget *l = gtk_label_new(meaning[i]);
		gtk_box_append(GTK_BOX(row), swatch);
		gtk_box_append(GTK_BOX(row), l);
		gtk_box_append(GTK_BOX(page), row);
	}
	return page;
}

static void
on_font_changed(GtkSpinButton *spin, gpointer user_data)
{
	State *st = user_data;
	st->cfg.info_font = gtk_spin_button_get_value_as_int(spin);
	apply_all(st, TRUE);
}

static GtkWidget *
build_info_page(State *st, GtkWidget *stack)
{
	GtkWidget *page = sub_page(stack, "File info bar");
	GtkWidget *l = gtk_label_new("Show for the selected file");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_add_css_class(l, "dim-label");
	gtk_box_append(GTK_BOX(page), l);
	gtk_box_append(GTK_BOX(page), check_row(st, "Type (detected from the file header)", &st->cfg.info_type));
	gtk_box_append(GTK_BOX(page), check_row(st, "Size", &st->cfg.info_size));
	gtk_box_append(GTK_BOX(page), check_row(st, "Date created", &st->cfg.info_created));
	gtk_box_append(GTK_BOX(page), check_row(st, "Last accessed", &st->cfg.info_accessed));
	gtk_box_append(GTK_BOX(page), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	gtk_box_append(GTK_BOX(page), switch_row(st, "Preview images and videos", &st->cfg.thumbs));
	gtk_box_append(GTK_BOX(page), switch_row(st, "Wrap long info (off = cut off)", &st->cfg.info_wrap));

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *label = gtk_label_new("Font size (pt)");
	GtkWidget *spin = gtk_spin_button_new_with_range(6, 32, 1);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_set_hexpand(label, TRUE);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), st->cfg.info_font);
	g_signal_connect(spin, "value-changed", G_CALLBACK(on_font_changed), st);
	gtk_box_append(GTK_BOX(row), label);
	gtk_box_append(GTK_BOX(row), spin);
	gtk_box_append(GTK_BOX(page), row);
	return page;
}

static void
on_sort_changed(GObject *dd, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	st->cfg.sort_mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(dd));
	apply_all(st, TRUE);
}

/* Keyboard / button: go to the next (+1) or previous (-1) sort mode */
static void
sort_cycle(State *st, int step)
{
	int mode = (st->cfg.sort_mode + step + SORT_COUNT) % SORT_COUNT;
	gtk_drop_down_set_selected(GTK_DROP_DOWN(st->sort_dd), mode);   /* fires on_sort_changed */
}

static void
sort_toggle_reverse(State *st)
{
	gtk_switch_set_active(GTK_SWITCH(st->reverse_switch), !st->cfg.sort_reverse);
}

static GtkWidget *
build_sort_page(State *st, GtkWidget *stack)
{
	GtkWidget *page = sub_page(stack, "Sorting");

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *label = gtk_label_new("Sort by");
	st->sort_dd = gtk_drop_down_new_from_strings(sort_name);
	gtk_drop_down_set_selected(GTK_DROP_DOWN(st->sort_dd), st->cfg.sort_mode);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_widget_set_hexpand(label, TRUE);
	g_signal_connect(st->sort_dd, "notify::selected", G_CALLBACK(on_sort_changed), st);
	gtk_box_append(GTK_BOX(row), label);
	gtk_box_append(GTK_BOX(row), st->sort_dd);
	gtk_box_append(GTK_BOX(page), row);

	GtkWidget *rev = switch_row(st, "Reverse order", &st->cfg.sort_reverse);
	st->reverse_switch = gtk_widget_get_last_child(rev);
	gtk_box_append(GTK_BOX(page), rev);
	gtk_box_append(GTK_BOX(page), switch_row(st, "Folders first", &st->cfg.folders_first));

	GtkWidget *hint = gtk_label_new("Size and dates start with the largest / newest.\n"
	                                "In the file list: Shift+↑ / Shift+↓ change the mode, Ctrl+R reverses.");
	gtk_label_set_xalign(GTK_LABEL(hint), 0);
	gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(hint), 34);
	gtk_widget_add_css_class(hint, "dim-label");
	gtk_box_append(GTK_BOX(page), hint);
	return page;
}

/* The filter box changed: rebuild the filter from what was typed */
static void
on_filter_changed(GtkEditable *entry, gpointer user_data)
{
	State *st = user_data;
	fhi_filter_free(st->filter);
	const char *text = gtk_editable_get_text(entry);
	st->filter = *text ? fhi_filter_new(text) : NULL;
	group_update(st);
	gtk_filter_changed(st->hidden_filter, GTK_FILTER_CHANGE_DIFFERENT);
	update_info(st);

	/* Nothing left to filter by (backspaced to empty, or cleared): hide the box.
	 * Only move focus if the box had it, e.g. not when Esc already did. */
	if (*text == '\0' && gtk_widget_get_visible(st->filter_bar)) {
		GtkWidget *cur = gtk_window_get_focus(GTK_WINDOW(st->window));
		gboolean had_focus = cur && (cur == st->filter_entry || gtk_widget_is_ancestor(cur, st->filter_entry));
		gtk_widget_set_visible(st->filter_bar, FALSE);
		if (had_focus) gtk_widget_grab_focus(st->list_view);
	}
}

/* Show the filter box (it is hidden until you type) and put `chars` in it */
static void
filter_begin(State *st, const char *chars)
{
	gtk_widget_set_visible(st->filter_bar, TRUE);
	gtk_widget_grab_focus(st->filter_entry);
	gtk_editable_set_position(GTK_EDITABLE(st->filter_entry), -1);   /* grab_focus selects all: undo that */
	if (chars) {
		int pos = -1;
		gtk_editable_insert_text(GTK_EDITABLE(st->filter_entry), chars, -1, &pos);
		gtk_editable_set_position(GTK_EDITABLE(st->filter_entry), -1);
	}
}

/* Back to the list. `clear`: also drop the filter and hide the box. */
static void
filter_end(State *st, gboolean clear)
{
	if (clear) {
		gtk_editable_set_text(GTK_EDITABLE(st->filter_entry), "");   /* fires on_filter_changed */
		gtk_widget_set_visible(st->filter_bar, FALSE);
	}
	gtk_widget_grab_focus(st->list_view);
}

/* Enter in the filter box: keep the filter and go back to the list (an empty one just closes) */
static void
on_filter_activate(GtkWidget *entry, gpointer user_data)
{
	State *st = user_data;
	filter_end(st, *gtk_editable_get_text(GTK_EDITABLE(entry)) == '\0');
}

/* Remember whether the list or the terminal had focus, to give it back on close */
static void
on_focus_changed(GObject *window, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(window));
	if (focus == NULL) return;
	if (focus == st->list_view || gtk_widget_is_ancestor(focus, st->list_view))
		st->last_pane = st->list_view;
	else if (focus == st->terminal || gtk_widget_is_ancestor(focus, st->terminal))
		st->last_pane = st->terminal;
}

/* Show or hide the menu panel. It lives INSIDE the window (an overlay), so it
 * can never spill out of it the way a popup window can. */
static void
menu_set_open(State *st, gboolean open)
{
	if (gtk_widget_get_visible(st->menu_layer) == open) return;
	gtk_widget_set_visible(st->menu_layer, open);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(st->menu_button), open);   /* keep the button in sync */
	if (open) {
		gtk_stack_set_transition_type(GTK_STACK(st->menu_stack), GTK_STACK_TRANSITION_TYPE_NONE);
		gtk_stack_set_visible_child_name(GTK_STACK(st->menu_stack), "main");
		gtk_stack_set_transition_type(GTK_STACK(st->menu_stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
		gtk_widget_grab_focus(st->menu_first);
	} else {
		gtk_widget_grab_focus(st->last_pane ? st->last_pane : st->terminal);
	}
}

static void
on_menu_button_toggled(GtkToggleButton *button, gpointer user_data)
{
	menu_set_open(user_data, gtk_toggle_button_get_active(button));
}

/* A click on the part of the window next to the panel closes it */
static void
on_scrim_pressed(GtkGestureClick *gesture, int n_press, double x, double y, gpointer user_data)
{
	menu_set_open(user_data, FALSE);
}

/* The title bar button. build_menu_layer() makes the panel it opens. */
static GtkWidget *
build_menu_button(State *st)
{
	GtkWidget *button = gtk_toggle_button_new();
	gtk_button_set_icon_name(GTK_BUTTON(button), "open-menu-symbolic");
	gtk_widget_set_focus_on_click(button, FALSE);   /* keep focus where it was */
	g_signal_connect(button, "toggled", G_CALLBACK(on_menu_button_toggled), st);
	st->menu_button = button;
	return button;
}

/* The Places page; its contents come from places_refresh() */
static GtkWidget *
build_places_page(State *st, GtkWidget *stack)
{
	GtkWidget *page = sub_page(stack, "Places");
	st->places_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_box_append(GTK_BOX(page), st->places_box);
	gtk_box_append(GTK_BOX(page), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	st->server_entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(st->server_entry), "smb://server/share  or  sftp://host");
	g_signal_connect(st->server_entry, "activate", G_CALLBACK(on_server_entered), st);
	gtk_box_append(GTK_BOX(page), st->server_entry);
	return page;
}

static void
on_hidden_changed(GObject *dd, GParamSpec *pspec, gpointer user_data)
{
	State *st = user_data;
	st->cfg.hidden_mode = CLAMP((int)gtk_drop_down_get_selected(GTK_DROP_DOWN(dd)), 0, HIDDEN_COUNT - 1);
	apply_all(st, TRUE);
}

static GtkWidget *
build_menu_layer(State *st)
{
	GtkWidget *stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
	gtk_stack_set_vhomogeneous(GTK_STACK(stack), FALSE);
	st->menu_stack = stack;

	GtkWidget *main_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	GtkWidget *first = nav_button(stack, "Places", "places", TRUE);
	st->menu_first = first;
	g_signal_connect_swapped(first, "clicked", G_CALLBACK(places_refresh), st);
	gtk_box_append(GTK_BOX(main_page), first);
	gtk_box_append(GTK_BOX(main_page), nav_button(stack, "Theme", "theme", TRUE));
	gtk_box_append(GTK_BOX(main_page), nav_button(stack, "Cheat sheet", "cheat", TRUE));
	gtk_box_append(GTK_BOX(main_page), nav_button(stack, "Sorting", "sort", TRUE));
	gtk_box_append(GTK_BOX(main_page), nav_button(stack, "File info bar", "info", TRUE));
	gtk_box_append(GTK_BOX(main_page), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	GtkWidget *hidden = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *hidden_label = gtk_label_new("Hidden files");
	gtk_label_set_xalign(GTK_LABEL(hidden_label), 0);
	gtk_widget_set_hexpand(hidden_label, TRUE);
	GtkWidget *hidden_dd = gtk_drop_down_new_from_strings(hidden_name);
	gtk_drop_down_set_selected(GTK_DROP_DOWN(hidden_dd), st->cfg.hidden_mode);
	g_signal_connect(hidden_dd, "notify::selected", G_CALLBACK(on_hidden_changed), st);
	gtk_box_append(GTK_BOX(hidden), hidden_label);
	gtk_box_append(GTK_BOX(hidden), hidden_dd);
	gtk_widget_set_margin_start(hidden, 12);
	gtk_widget_set_margin_end(hidden, 12);
	gtk_widget_set_margin_top(hidden, 4);
	gtk_widget_set_margin_bottom(hidden, 4);
	gtk_box_append(GTK_BOX(main_page), hidden);

	gtk_stack_add_named(GTK_STACK(stack), main_page, "main");
	gtk_stack_add_named(GTK_STACK(stack), build_places_page(st, stack), "places");
	gtk_stack_add_named(GTK_STACK(stack), build_theme_page(st, stack), "theme");
	gtk_stack_add_named(GTK_STACK(stack), build_cheat_page(st, stack), "cheat");
	gtk_stack_add_named(GTK_STACK(stack), build_sort_page(st, stack), "sort");
	gtk_stack_add_named(GTK_STACK(stack), build_info_page(st, stack), "info");

	/* The panel is as tall as the window; a tall page scrolls instead of spilling out */
	GtkWidget *scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), stack);
	gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroller), TRUE);
	gtk_widget_set_size_request(scroller, 300, -1);
	gtk_widget_add_css_class(scroller, "fhi-menu");

	/* transparent area to the right of the panel: clicking it closes the menu */
	GtkWidget *scrim = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_hexpand(scrim, TRUE);
	GtkGesture *click = gtk_gesture_click_new();
	g_signal_connect(click, "pressed", G_CALLBACK(on_scrim_pressed), st);
	gtk_widget_add_controller(scrim, GTK_EVENT_CONTROLLER(click));

	GtkWidget *layer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_append(GTK_BOX(layer), scroller);
	gtk_box_append(GTK_BOX(layer), scrim);
	gtk_widget_set_visible(layer, FALSE);
	st->menu_layer = layer;
	return layer;
}

/* ---- ~/.config/fhi/user.css: the user's own CSS, last word on everything ---- */
static void user_css_setup(State *st);

static void
on_user_css_error(GtkCssProvider *provider, GtkCssSection *section, GError *error, gpointer user_data)
{
	const GtkCssLocation *at = gtk_css_section_get_start_location(section);
	g_printerr("fhi: user.css line %u: %s\n", (unsigned)at->lines + 1, error->message);
}

static void
user_css_load(State *st)
{
	char *path = user_css_path();
	if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) gtk_css_provider_load_from_path(st->user_css, path);
	else gtk_css_provider_load_from_data(st->user_css, "", 0);
	g_free(path);
}

static void
on_user_css_changed(GFileMonitor *mon, GFile *file, GFile *other, GFileMonitorEvent ev, gpointer user_data)
{
	if (ev == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || ev == G_FILE_MONITOR_EVENT_CREATED ||
	    ev == G_FILE_MONITOR_EVENT_DELETED || ev == G_FILE_MONITOR_EVENT_MOVED_IN ||
	    ev == G_FILE_MONITOR_EVENT_RENAMED || ev == G_FILE_MONITOR_EVENT_MOVED_OUT)
		user_css_load(user_data);
}

static void
user_css_setup(State *st)
{
	st->user_css = gtk_css_provider_new();
	g_signal_connect(st->user_css, "parsing-error", G_CALLBACK(on_user_css_error), NULL);
	gtk_style_context_add_provider_for_display(gdk_display_get_default(),
	    GTK_STYLE_PROVIDER(st->user_css), GTK_STYLE_PROVIDER_PRIORITY_USER);
	user_css_load(st);

	char *path = user_css_path();
	GFile *f = g_file_new_for_path(path);
	st->user_css_mon = g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);   /* NULL if it cannot: no live reload, nothing else lost */
	if (st->user_css_mon) g_signal_connect(st->user_css_mon, "changed", G_CALLBACK(on_user_css_changed), st);
	g_object_unref(f);
	g_free(path);
}

static void
activate(GtkApplication *app, gpointer user_data)
{
	FhiArgs *args = user_data;
	GtkWidget *window = gtk_application_window_new(app);

	/* One State shared by all callbacks. (Never freed: it lives as long as the
	 * program, and the OS cleans up when we exit.) */
	State *st = g_new0(State, 1);
	st->window = window;
	if (args->pick) st->picker = args;
	st->notebook = gtk_notebook_new();   /* the tabs; see tab_new() */
	g_object_add_weak_pointer(G_OBJECT(st->notebook), (gpointer *)&st->notebook);   /* NULL once the window is gone */
	st->notes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	st->sed_notes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	st->roles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	st->llm_act = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	st->marked = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	st->thumb_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, thumb_free);
	st->bound_rows = g_hash_table_new(g_direct_hash, g_direct_equal);
	st->archives = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, archive_free);
	st->archives_busy = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	st->archive_cancel = g_cancellable_new();
	st->ghosts = g_list_store_new(G_TYPE_FILE_INFO);
	st->peeks = g_list_store_new(G_TYPE_FILE_INFO);
	group_init(st);
	st->expanded = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	st->peek_info = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);

	/* Settings, then the style sheet that depends on them (see apply_all) */
	settings_defaults(&st->cfg);
	load_settings(st);
	g_object_get(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
	             &st->system_dark, NULL);
	st->css = gtk_css_provider_new();
	gtk_style_context_add_provider_for_display(gdk_display_get_default(),
	    GTK_STYLE_PROVIDER(st->css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	user_css_setup(st);
	GtkWidget *pane = gtk_paned_new (GTK_ORIENTATION_HORIZONTAL);
	GtkWidget *frame1 = gtk_frame_new (NULL);
	GtkWidget *frame2 = gtk_frame_new (NULL);

	gtk_widget_set_size_request (pane, 200, -1);

	gtk_paned_set_start_child (GTK_PANED (pane), frame1);
	gtk_paned_set_resize_start_child (GTK_PANED (pane), TRUE);
	gtk_paned_set_shrink_start_child (GTK_PANED (pane), FALSE);
	gtk_widget_set_size_request (frame1, 100, 300);

	gtk_paned_set_end_child (GTK_PANED (pane), frame2);
	gtk_paned_set_resize_end_child (GTK_PANED (pane), TRUE);
	gtk_paned_set_shrink_end_child (GTK_PANED (pane), FALSE);
	gtk_widget_set_size_request (frame2, 400, 300);

	
	gtk_window_set_title(GTK_WINDOW(window), !args->pick ? "FHI-Terminal" :
	                     args->title && *args->title ? args->title : args->save ? "Save a file" :
	                     args->directory ? (args->multiple ? "Select folders" : "Select a folder") : args->multiple ? "Select files" : "Select a file");

	/* Window icon: icons/fhi.png is found as an "unthemed" icon in that folder */
	gtk_icon_theme_add_search_path(gtk_icon_theme_get_for_display(gdk_display_get_default()), FHI_ICON_DIR);
	gtk_window_set_icon_name(GTK_WINDOW(window), "fhi");

	/* File list of the folder we were asked to show, or the home directory */
	GPtrArray *shows = fhi_calls_group((const char *const *)args->uris, args->select);
	const FhiShow *first_show = NULL;   /* goes into the first tab */
	for (guint i = 0; i < shows->len && first_show == NULL; i++)
		if (((FhiShow *)shows->pdata[i])->dir) first_show = shows->pdata[i];
	const char *start = first_show ? first_show->dir : g_get_home_dir();
	if (first_show == NULL && args->workdir && g_file_test(args->workdir, G_FILE_TEST_IS_DIR)) start = args->workdir;
	GFile *home = g_file_new_for_path(start);
	GtkDirectoryList *dir_list = gtk_directory_list_new(FHI_ATTRS, home);
	/* watch the folder, so files created or deleted by commands show up by themselves */
	gtk_directory_list_set_monitored(dir_list, TRUE);
	g_object_unref(home);
	st->dir_list = dir_list;

	g_signal_connect(dir_list, "notify::loading", G_CALLBACK(on_dir_loading), st);
	g_signal_connect(dir_list, "items-changed", G_CALLBACK(on_dir_items_changed), st);

	GtkSorter *sorter = GTK_SORTER(gtk_custom_sorter_new(compare_info, st, NULL));
	st->sorter = sorter;

	/* The list shows the real files AND the ghost rows, merged into one model */
	GListStore *sources = g_list_store_new(G_TYPE_OBJECT);   /* holds the models */
	g_list_store_append(sources, dir_list);
	g_list_store_append(sources, st->ghosts);
	g_list_store_append(sources, st->peeks);
	g_list_store_append(sources, st->group_store);
	GtkFlattenListModel *merged = gtk_flatten_list_model_new(G_LIST_MODEL(sources));

	/* dotfiles can be hidden from the menu; the filter is re-run by apply_all() */
	st->hidden_filter = GTK_FILTER(gtk_custom_filter_new(hidden_filter_func, st, NULL));
	GtkFilterListModel *visible = gtk_filter_list_model_new(G_LIST_MODEL(merged), st->hidden_filter);

	GtkSortListModel *sorted = gtk_sort_list_model_new(G_LIST_MODEL(visible), sorter);
	GtkSingleSelection *selection = gtk_single_selection_new(G_LIST_MODEL(sorted));
	st->selection = selection;

	GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
	g_signal_connect(factory, "setup", G_CALLBACK(setup_item), st);
	g_signal_connect(factory, "bind", G_CALLBACK(bind_item), st);
	g_signal_connect(factory, "unbind", G_CALLBACK(unbind_item), st);

	GtkWidget *list_view = gtk_list_view_new(GTK_SELECTION_MODEL(selection), factory);
	st->list_view = list_view;
	/* Enter or double click on a row */
	g_signal_connect(list_view, "activate", G_CALLBACK(on_row_activated), st);

	/* Window-wide shortcuts (Shift+Left/Right, Shift+Enter) */
	GtkEventController *keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), st);
	gtk_widget_add_controller(window, keys);

	GtkWidget *scroller = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), list_view);
	gtk_widget_set_vexpand(scroller, TRUE);

	/* Previews of images and videos */
	GtkEventController *motion = gtk_event_controller_motion_new();
	g_signal_connect(motion, "motion", G_CALLBACK(on_list_motion), st);
	g_signal_connect(motion, "leave", G_CALLBACK(on_list_leave), st);
	gtk_widget_add_controller(scroller, motion);
	g_signal_connect(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(list_view)), "notify::page-size",
	                 G_CALLBACK(on_list_resized), st);

	/* Files dropped on the list, and the right-click menu */
	gtk_widget_add_controller(scroller, files_drop_target(st, G_CALLBACK(on_list_drop), TRUE));
	GtkGesture *right = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), GDK_BUTTON_SECONDARY);
	g_signal_connect(right, "pressed", G_CALLBACK(on_list_right_click), st);
	gtk_widget_add_controller(scroller, GTK_EVENT_CONTROLLER(right));

	/* Left panel = file list on top, info bar about the selected file below it */
	st->info_label = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(st->info_label), 0);
	gtk_label_set_wrap_mode(GTK_LABEL(st->info_label), PANGO_WRAP_WORD_CHAR);
	gtk_widget_add_css_class(st->info_label, "fhi-info");
	/* Filter box: hidden until you type in the list */
	st->filter_entry = gtk_search_entry_new();
	gtk_widget_set_hexpand(st->filter_entry, TRUE);
	/* Ask for almost no width of its own: the box then fills the panel instead of
	 * widening it, and a long filter scrolls sideways inside the box. */
	gtk_editable_set_width_chars(GTK_EDITABLE(st->filter_entry), 1);
	gtk_editable_set_max_width_chars(GTK_EDITABLE(st->filter_entry), 1);
	gtk_widget_set_tooltip_text(st->filter_entry,
	    "Shell patterns: *.png  report?  {a,b}*  !*.o\nEnter keeps the filter, Esc clears it");
	g_signal_connect(st->filter_entry, "changed", G_CALLBACK(on_filter_changed), st);
	g_signal_connect(st->filter_entry, "activate", G_CALLBACK(on_filter_activate), st);
	st->filter_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(st->filter_bar, "fhi-top");
	gtk_box_append(GTK_BOX(st->filter_bar), st->filter_entry);
	gtk_widget_set_visible(st->filter_bar, FALSE);

	/* Bottom row: file info, and a faint sort hint on the right */
	gtk_widget_set_hexpand(st->info_label, TRUE);
	st->sort_label = gtk_label_new(NULL);
	gtk_widget_add_css_class(st->sort_label, "fhi-sort");
	gtk_widget_set_visible(st->sort_label, FALSE);
	st->llm_label = gtk_label_new(NULL);   /* "Claude Code" while an assistant runs */
	gtk_widget_add_css_class(st->llm_label, "fhi-sort");
	gtk_widget_set_visible(st->llm_label, FALSE);
	st->mark_label = gtk_label_new(NULL);   /* "3 selected" while files are marked */
	gtk_widget_add_css_class(st->mark_label, "fhi-marklabel");
	gtk_widget_set_tooltip_text(st->mark_label, "Space marks files, Shift+Enter pastes them all, dragging one drags them all.\nEsc clears the marks.");
	if (st->picker) gtk_widget_set_tooltip_text(st->mark_label, "Space marks files, Enter on a file selects all the marked ones.\nEsc clears the marks.");
	gtk_widget_set_visible(st->mark_label, FALSE);
	GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_append(GTK_BOX(bottom), st->info_label);
	gtk_box_append(GTK_BOX(bottom), st->mark_label);
	gtk_box_append(GTK_BOX(bottom), st->llm_label);
	gtk_box_append(GTK_BOX(bottom), st->sort_label);

	GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_append(GTK_BOX(left), scroller);
	gtk_box_append(GTK_BOX(left), st->filter_bar);
	GtkWidget *picker_bar = picker_bar_new(st);
	if (picker_bar) gtk_box_append(GTK_BOX(left), picker_bar);
	gtk_box_append(GTK_BOX(left), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
	st->status_label = gtk_label_new(NULL);   /* "Moved 2 files to the trash" */
	gtk_label_set_xalign(GTK_LABEL(st->status_label), 0);
	gtk_label_set_wrap(GTK_LABEL(st->status_label), TRUE);
	gtk_label_set_wrap_mode(GTK_LABEL(st->status_label), PANGO_WRAP_WORD_CHAR);
	gtk_widget_add_css_class(st->status_label, "fhi-status");
	gtk_widget_set_visible(st->status_label, FALSE);
	st->sed_label = gtk_label_new(NULL);   /* what a typed sed changes */
	gtk_label_set_xalign(GTK_LABEL(st->sed_label), 0);
	gtk_label_set_ellipsize(GTK_LABEL(st->sed_label), PANGO_ELLIPSIZE_END);
	gtk_widget_add_css_class(st->sed_label, "fhi-sed");
	gtk_widget_set_visible(st->sed_label, FALSE);
	gtk_box_append(GTK_BOX(left), st->sed_label);
	st->warn_label = gtk_label_new(NULL);   /* "Overwrites a.txt" */
	gtk_label_set_xalign(GTK_LABEL(st->warn_label), 0);
	gtk_label_set_wrap(GTK_LABEL(st->warn_label), TRUE);
	gtk_label_set_wrap_mode(GTK_LABEL(st->warn_label), PANGO_WRAP_WORD_CHAR);
	gtk_widget_add_css_class(st->warn_label, "fhi-warn");
	gtk_widget_set_visible(st->warn_label, FALSE);
	gtk_box_append(GTK_BOX(left), st->warn_label);
	gtk_box_append(GTK_BOX(left), st->status_label);
	gtk_box_append(GTK_BOX(left), bottom);
	g_signal_connect(selection, "notify::selected-item", G_CALLBACK(on_selection_changed), st);

	/* Hamburger button in the title bar */
	GtkWidget *header = gtk_header_bar_new();
	gtk_header_bar_pack_start(GTK_HEADER_BAR(header), build_menu_button(st));
	gtk_window_set_titlebar(GTK_WINDOW(window), header);
	g_signal_connect(window, "notify::focus-widget", G_CALLBACK(on_focus_changed), st);

	GtkWidget *overlay = gtk_overlay_new();
	gtk_overlay_set_child(GTK_OVERLAY(overlay), pane);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), build_menu_layer(st));
	gtk_window_set_child(GTK_WINDOW(window), overlay);
	/* The panel sits in an overlay so a message can float over it when it is dimmed */
	st->left_panel = left;
	gtk_widget_add_css_class(left, "fhi-leftpanel");   /* the one layer that carries the panel's transparency */
	st->unsupported_label = gtk_label_new(NULL);
	gtk_widget_add_css_class(st->unsupported_label, "fhi-unsupported");
	gtk_widget_set_halign(st->unsupported_label, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(st->unsupported_label, GTK_ALIGN_CENTER);
	gtk_widget_set_can_target(st->unsupported_label, FALSE);
	gtk_widget_set_visible(st->unsupported_label, FALSE);
	GtkWidget *left_overlay = gtk_overlay_new();
	gtk_overlay_set_child(GTK_OVERLAY(left_overlay), left);
	gtk_overlay_add_overlay(GTK_OVERLAY(left_overlay), st->unsupported_label);
	st->ssh_card = fhi_ssh_card_new();
	gtk_overlay_add_overlay(GTK_OVERLAY(left_overlay), st->ssh_card);
	g_timeout_add(500, check_shell_support, st);
	gtk_widget_add_css_class(frame1, "fhi-square");   /* no rounded corners on the two panels */
	gtk_widget_add_css_class(frame2, "fhi-square");
	gtk_frame_set_child(GTK_FRAME(frame1), left_overlay);
	/* Tabs: the first one now (it starts the shell), then the "+" button and the switch signal */
	GtkNotebook *nb = GTK_NOTEBOOK(st->notebook);
	gtk_notebook_set_scrollable(nb, TRUE);
	gtk_notebook_set_show_border(nb, FALSE);
	GtkWidget *first_tab = tab_new(st, start, FALSE, args->command);
	if (args->run_app) app_tab_title(st, first_tab, args->title);
	gtk_widget_add_controller(st->notebook, files_drop_target(st, G_CALLBACK(on_terminal_drop), FALSE));
	GtkWidget *plus = gtk_button_new_from_icon_name("list-add-symbolic");
	gtk_button_set_has_frame(GTK_BUTTON(plus), FALSE);
	gtk_widget_set_tooltip_text(plus, "New tab (Ctrl+Shift+T)");
	g_signal_connect(plus, "clicked", G_CALLBACK(on_new_tab_clicked), st);
	gtk_notebook_set_action_widget(nb, plus, GTK_PACK_END);
	g_signal_connect(nb, "switch-page", G_CALLBACK(on_tab_switched), st);
	gtk_frame_set_child(GTK_FRAME(frame2), st->notebook);
	apply_all(st, FALSE);
	gtk_window_present(GTK_WINDOW(window));
	gtk_window_set_default_size (GTK_WINDOW(window), 800, 600);

	/* The first folder is in the first tab; any others get their own */
	st->undo = g_ptr_array_new_with_free_func(undo_free);
	for (guint i = 0; i < shows->len; i++) {
		FhiShow *s = shows->pdata[i];
		if (s == first_show) pick_files(st, s);
		else if (s->dir) tab_new(st, s->dir, FALSE, NULL);
		else show_remote(st, s->remote);
	}
	g_ptr_array_unref(shows);
	if (st->picker_entry) {   /* the name without its extension is selected, ready to type another */
		gtk_widget_grab_focus(st->picker_entry);
		const char *dot = strrchr(args->save, '.');
		gtk_editable_select_region(GTK_EDITABLE(st->picker_entry), 0,
		    dot && dot != args->save ? (int)g_utf8_strlen(args->save, dot - args->save) : -1);
	} else if (st->picker) {
		gtk_widget_grab_focus(st->list_view);   /* that is where the file gets selected */
	}

	if (args->run_app) gtk_widget_grab_focus(st->terminal);

	/* From now on, `FHI <folder>` and "Show in folder" come to this window. `FHI -e` is a
	 * one-off for a program, not a place to open folders, and so is `FHI --pick`. */
	if ((args->command == NULL || args->run_app) && !args->pick) {
		fhi_calls_listen(on_open_call, on_run_call, st);
		g_signal_connect(window, "notify::is-active", G_CALLBACK(on_window_active), NULL);
	}
}

int
main(int argc, char *argv[])
{
	FhiArgs args;
	int status;
	if (!fhi_args_parse(argc, argv, &args, &status)) return status;
	if (args.service) return fhi_calls_serve();
	if (args.app_verb) return fhi_apps_main(&args);
	if (args.run_app) {   /* a terminal program that the desktop opens files with, see apps.c */
		FhiAppRun *run = fhi_app_run_new(args.run_app, (const char *const *)args.uris);
		if (run->where == FHI_APP_BACKGROUND) {
			if (chdir(run->cwd) == 0) execv(run->argv[0], run->argv);
			g_printerr("FHI: could not start %s\n", run->argv[0]);
			return 1;
		}
		if (run->where == FHI_APP_TAB && fhi_calls_hand_over(&args)) return 0;
		args.command = run->argv;   /* no window yet (or a new one is wanted): here it is */
		args.workdir = run->cwd;
		args.title = run->title;
		g_clear_pointer(&args.uris, g_strfreev);
		args.uris = g_new0(char *, 1);
	}
	/* A folder to show: let the open window do it, if there is one */
	if (args.uris[0] && !args.new_window && !args.pick && !args.command && !args.workdir && fhi_calls_hand_over(&args)) return 0;

	/* --pick: whoever started us reads stdout, until it is closed. Keep it for the answer alone, out of
	 * reach of programs that are started from here ("Open with…"); the rest goes to stderr. */
	int answer = -1;
	if (args.pick) {
		answer = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
		dup2(STDERR_FILENO, STDOUT_FILENO);
	}

	fhi_icon_font_register(FHI_FONT_DIR "/SymbolsNerdFont-Regular.ttf");
	GtkApplication *app = gtk_application_new("dev.forcedev.myterm", G_APPLICATION_NON_UNIQUE);
	/* NON_UNIQUE: every launch is its own process. With the default, starting FHI
	 * while another one runs only opens a window inside the OLD process, so a
	 * freshly built version would silently never start. */
	g_signal_connect(app, "activate", G_CALLBACK(activate), &args);
	status = g_application_run(G_APPLICATION(app), 1, argv);   /* we have read the arguments ourselves */
	g_object_unref(app);
	if (args.pick) {
		for (guint i = 0; args.picked && i < args.picked->len; i++) dprintf(answer, "%s%c", (char *)args.picked->pdata[i], args.print0 ? '\0' : '\n');
		if (answer >= 0) close(answer);
		if (args.picked == NULL && status == 0) status = 1;   /* closed without selecting anything */
	}
	fhi_ops_wait();   /* the window may be closed while files are still being copied */
	return status;
}
