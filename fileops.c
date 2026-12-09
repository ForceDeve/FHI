/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "fileops.h"
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

/* ---- the operation as a thing --------------------------------------------- */

static void
item_free(gpointer p)
{
	FhiOpItem *it = p;
	g_clear_object(&it->from);
	g_clear_object(&it->to);
	g_free(it);
}

GPtrArray *
fhi_op_items_new(void)
{
	return g_ptr_array_new_with_free_func(item_free);
}

void
fhi_op_items_add(GPtrArray *items, GFile *from, GFile *to)
{
	FhiOpItem *it = g_new0(FhiOpItem, 1);
	it->from = from ? g_object_ref(from) : NULL;
	it->to = to ? g_object_ref(to) : NULL;
	g_ptr_array_add(items, it);
}

FhiOp *
fhi_op_new(FhiOpKind kind, GFile *dest)
{
	FhiOp *op = g_new0(FhiOp, 1);
	op->kind = kind;
	op->dest = dest ? g_object_ref(dest) : NULL;
	op->todo = fhi_op_items_new();
	op->done = fhi_op_items_new();
	return op;
}

void
fhi_op_add(FhiOp *op, GFile *from, GFile *to)
{
	fhi_op_items_add(op->todo, from, to);
}

void
fhi_op_free(FhiOp *op)
{
	g_clear_object(&op->dest);
	g_ptr_array_unref(op->todo);
	if (op->done) g_ptr_array_unref(op->done);   /* NULL: the callback took it */
	g_free(op->error);
	g_free(op);
}

/* ---- trash ---------------------------------------------------------------- */
/*
 * The freedesktop.org trash: <trash>/files/NAME is the file and <trash>/info/NAME.trashinfo says
 * where it came from. <trash> is ~/.local/share/Trash, or .Trash-<uid> at the top of another drive.
 */

gboolean
fhi_trash_is_dir(const char *dir)
{
	if (dir == NULL) return FALSE;
	char *base = g_path_get_basename(dir);
	char *top = g_path_get_dirname(dir);
	char *top_base = g_path_get_basename(top);
	char *above = g_path_get_dirname(top);
	char *above_base = g_path_get_basename(above);
	char *info = g_build_filename(top, "info", NULL);
	gboolean yes = strcmp(base, "files") == 0 && g_file_test(info, G_FILE_TEST_IS_DIR) &&
	    (strcmp(top_base, "Trash") == 0 || g_str_has_prefix(top_base, ".Trash-") || strcmp(above_base, ".Trash") == 0);
	g_free(base);
	g_free(top);
	g_free(top_base);
	g_free(above);
	g_free(above_base);
	g_free(info);
	return yes;
}

/* "<trash>/info/NAME.trashinfo" for "<trash>/files/NAME"; NULL if `path` is not in a trash */
static char *
info_file_of(const char *path)
{
	char *dir = g_path_get_dirname(path);
	char *out = NULL;
	if (fhi_trash_is_dir(dir)) {
		char *trash = g_path_get_dirname(dir);
		char *base = g_path_get_basename(path);
		char *name = g_strconcat(base, ".trashinfo", NULL);
		out = g_build_filename(trash, "info", name, NULL);
		g_free(name);
		g_free(base);
		g_free(trash);
	}
	g_free(dir);
	return out;
}

/* The original path a .trashinfo file records */
static char *
read_origin(const char *info_file)
{
	GKeyFile *kf = g_key_file_new();
	char *out = NULL;
	if (g_key_file_load_from_file(kf, info_file, G_KEY_FILE_NONE, NULL)) {
		char *raw = g_key_file_get_value(kf, "Trash Info", "Path", NULL);
		char *path = raw ? g_uri_unescape_string(raw, NULL) : NULL;
		if (path && path[0] == '/') {
			out = g_strdup(path);
		} else if (path) {   /* relative to the top of the drive the trash is on */
			char *info = g_path_get_dirname(info_file);
			char *trash = g_path_get_dirname(info);
			char *top = g_path_get_dirname(trash);
			char *top_base = g_path_get_basename(top);
			if (strcmp(top_base, ".Trash") == 0) {   /* <top>/.Trash/<uid> */
				char *up = g_path_get_dirname(top);
				g_free(top);
				top = up;
			}
			out = g_build_filename(top, path, NULL);
			g_free(top_base);
			g_free(top);
			g_free(trash);
			g_free(info);
		}
		g_free(path);
		g_free(raw);
	}
	g_key_file_unref(kf);
	return out;
}

char *
fhi_trash_origin(const char *path)
{
	char *info = path ? info_file_of(path) : NULL;
	char *out = info ? read_origin(info) : NULL;
	g_free(info);
	return out;
}

/* The newest file in trash folder `trash` that came from `orig` */
static char *
find_in_trash(const char *trash, const char *orig)
{
	char *info_dir = g_build_filename(trash, "info", NULL);
	GDir *d = g_dir_open(info_dir, 0, NULL);
	char *best = NULL;
	gint64 best_time = 0;
	const char *name;
	while (d && (name = g_dir_read_name(d)) != NULL) {
		if (!g_str_has_suffix(name, ".trashinfo")) continue;
		char *info_file = g_build_filename(info_dir, name, NULL);
		char *from = read_origin(info_file);
		struct stat sb;
		if (g_strcmp0(from, orig) == 0 && stat(info_file, &sb) == 0) {
			gint64 t = (gint64)sb.st_mtim.tv_sec * 1000000000 + sb.st_mtim.tv_nsec;
			if (best == NULL || t > best_time) {
				char *base = g_strndup(name, strlen(name) - strlen(".trashinfo"));
				g_free(best);
				best = g_build_filename(trash, "files", base, NULL);
				best_time = t;
				g_free(base);
			}
		}
		g_free(from);
		g_free(info_file);
	}
	if (d) g_dir_close(d);
	g_free(info_dir);
	return best;
}

/* Where g_file_trash() just put `orig` */
static char *
find_trashed(const char *orig)
{
	char *home = g_build_filename(g_get_user_data_dir(), "Trash", NULL);
	char *found = find_in_trash(home, orig);
	g_free(home);
	if (found) return found;

	/* another drive: go up to its top folder */
	char *top = g_path_get_dirname(orig);
	struct stat here, up;
	while (strcmp(top, "/") != 0 && stat(top, &here) == 0) {
		char *parent = g_path_get_dirname(top);
		gboolean same = stat(parent, &up) == 0 && up.st_dev == here.st_dev;
		if (!same) {
			g_free(parent);
			break;
		}
		g_free(top);
		top = parent;
	}
	char *own = g_strdup_printf("%s/.Trash-%u", top, (unsigned)getuid());
	found = find_in_trash(own, orig);
	if (found == NULL) {
		char *shared = g_strdup_printf("%s/.Trash/%u", top, (unsigned)getuid());
		found = find_in_trash(shared, orig);
		g_free(shared);
	}
	g_free(own);
	g_free(top);
	return found;
}

FhiOp *
fhi_trash_empty_op(const char *dir)
{
	FhiOp *op = fhi_op_new(FHI_OP_DELETE, NULL);
	if (!fhi_trash_is_dir(dir)) return op;   /* never delete anything that is not a trash */
	GDir *d = g_dir_open(dir, 0, NULL);
	const char *name;
	while (d && (name = g_dir_read_name(d)) != NULL) {
		char *p = g_build_filename(dir, name, NULL);
		GFile *f = g_file_new_for_path(p);
		fhi_op_add(op, f, NULL);   /* delete_one() takes its .trashinfo along */
		g_object_unref(f);
		g_free(p);
	}
	if (d) g_dir_close(d);
	return op;
}

/* `path` left the trash (restored or deleted): its .trashinfo goes too. `info` from info_file_of(). */
static void
forget_info(char *info)
{
	if (info) g_unlink(info);
	g_free(info);
}

/* ---- the work, in a thread -------------------------------------------------- */

#define NOFOLLOW G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS

static gboolean
is_real_dir(GFile *f)   /* a link to a folder is not one */
{
	return g_file_query_file_type(f, NOFOLLOW, NULL) == G_FILE_TYPE_DIRECTORY;
}

static gboolean
exists(GFile *f)   /* also true for a dangling link */
{
	return g_file_query_file_type(f, NOFOLLOW, NULL) != G_FILE_TYPE_UNKNOWN;
}

/* Run `func` on every entry of folder `dir` until one fails */
static gboolean
for_each_child(GFile *dir, gboolean (*func)(GFile *child, gpointer data, GError **error), gpointer data, GError **error)
{
	GFileEnumerator *en = g_file_enumerate_children(dir, "standard::name", NOFOLLOW, NULL, error);
	if (en == NULL) return FALSE;
	gboolean ok = TRUE;
	for (;;) {
		GFile *child = NULL;
		if (!g_file_enumerator_iterate(en, NULL, &child, NULL, error)) {
			ok = FALSE;
			break;
		}
		if (child == NULL) break;
		if (!func(child, data, error)) {
			ok = FALSE;
			break;
		}
	}
	g_object_unref(en);
	return ok;
}

static gboolean
delete_tree(GFile *f, gpointer unused, GError **error)
{
	if (is_real_dir(f) && !for_each_child(f, delete_tree, NULL, error)) return FALSE;
	return g_file_delete(f, NULL, error);
}

static gboolean copy_tree(GFile *from, GFile *to, GError **error);

static gboolean
copy_child(GFile *child, gpointer data, GError **error)
{
	char *name = g_file_get_basename(child);
	GFile *to = g_file_get_child(data, name);
	gboolean ok = copy_tree(child, to, error);
	g_object_unref(to);
	g_free(name);
	return ok;
}

static gboolean
copy_tree(GFile *from, GFile *to, GError **error)
{
	if (!is_real_dir(from))
		return g_file_copy(from, to, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, error);
	if (!g_file_make_directory(to, NULL, error)) return FALSE;
	if (!for_each_child(from, copy_child, to, error)) return FALSE;
	g_file_copy_attributes(from, to, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL);   /* last: it may be read-only */
	return TRUE;
}

/* Copy all of `from` or leave nothing behind */
static gboolean
copy_one(GFile *from, GFile *to, GError **error)
{
	if (exists(to)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS, "There already is a file with that name");
		return FALSE;
	}
	if (copy_tree(from, to, error)) return TRUE;
	delete_tree(to, NULL, NULL);   /* `to` did not exist before, so this is only our half of a copy */
	return FALSE;
}

static gboolean
move_one(GFile *from, GFile *to, GError **error)
{
	char *path = g_file_get_path(from);
	char *info = path ? info_file_of(path) : NULL;   /* moving out of the trash = restoring */
	g_free(path);

	GError *e = NULL;
	gboolean ok = !exists(to) && g_file_move(from, to, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_NO_FALLBACK_FOR_MOVE,
	                                         NULL, NULL, NULL, &e);
	if (!ok && e && (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE) ||
	                 g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))) {
		/* another drive: copy, and only when all of it is there delete the original */
		g_clear_error(&e);
		ok = copy_one(from, to, &e) && delete_tree(from, NULL, &e);
	} else if (!ok && e == NULL) {
		e = g_error_new(G_IO_ERROR, G_IO_ERROR_EXISTS, "There already is a file with that name");
	}
	if (e) g_propagate_error(error, e);
	if (ok) forget_info(info);
	else g_free(info);
	return ok;
}

static gboolean
delete_one(GFile *f, GError **error)
{
	char *path = g_file_get_path(f);
	char *info = path ? info_file_of(path) : NULL;
	g_free(path);
	gboolean ok = delete_tree(f, NULL, error);
	if (ok) forget_info(info);
	else g_free(info);
	return ok;
}

/* A name in `dest` that is free: "photo.png", "photo (2).png", ... */
static GFile *
free_name(GFile *from, GFile *dest)
{
	char *name = g_file_get_basename(from);
	if (!g_file_is_native(from)) {   /* a picture from a web page: ".../cat.png?size=2" */
		char *q = strchr(name, '?');
		if (q && q != name) *q = '\0';
	}
	GFile *to = g_file_get_child(dest, name);
	const char *dot = is_real_dir(from) ? NULL : strrchr(name, '.');
	if (dot == name) dot = NULL;
	int stem = dot ? (int)(dot - name) : (int)strlen(name);
	for (int n = 2; exists(to); n++) {
		char *other = g_strdup_printf("%.*s (%d)%s", stem, name, n, dot ? dot : "");
		g_object_unref(to);
		to = g_file_get_child(dest, other);
		g_free(other);
	}
	g_free(name);
	return to;
}

/* Is folder `dest` the folder `from`, or somewhere inside it? */
static gboolean
inside_itself(GFile *from, GFile *dest)
{
	char *a = g_file_get_path(from), *b = g_file_get_path(dest);
	char *ra = a ? realpath(a, NULL) : NULL, *rb = b ? realpath(b, NULL) : NULL;
	gboolean yes = FALSE;
	if (ra && rb && is_real_dir(from)) {
		gsize n = strlen(ra);
		yes = strncmp(ra, rb, n) == 0 && (rb[n] == '\0' || rb[n] == '/');
	}
	free(ra);
	free(rb);
	g_free(a);
	g_free(b);
	return yes;
}

static void
run_item(FhiOp *op, FhiOpItem *it)
{
	GError *error = NULL;
	GFile *to = NULL;
	gboolean ok = FALSE;
	switch (op->kind) {
	case FHI_OP_COPY:
	case FHI_OP_MOVE:
		if (it->to == NULL && inside_itself(it->from, op->dest)) {
			g_set_error(&error, G_IO_ERROR, G_IO_ERROR_FAILED, "A folder can't go inside itself");
			break;
		}
		to = it->to ? g_object_ref(it->to) : free_name(it->from, op->dest);
		ok = op->kind == FHI_OP_COPY ? copy_one(it->from, to, &error) : move_one(it->from, to, &error);
		break;
	case FHI_OP_TRASH:
		ok = g_file_trash(it->from, NULL, &error);
		if (ok) {
			char *path = g_file_get_path(it->from);
			char *trashed = path ? find_trashed(path) : NULL;
			if (trashed) to = g_file_new_for_path(trashed);
			g_free(trashed);
			g_free(path);
		}
		break;
	case FHI_OP_DELETE:
		ok = delete_one(it->from, &error);
		break;
	}
	if (ok) {
		fhi_op_items_add(op->done, it->from, to);
	} else {
		op->failed++;
		if (op->error == NULL) {
			char *name = g_file_get_basename(it->from);
			op->error = g_strdup_printf("%s: %s", name, error ? error->message : "failed");
			g_free(name);
		}
	}
	g_clear_error(&error);
	g_clear_object(&to);
}

static GMutex lock;
static GCond all_done;
static int running;

static void
op_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	FhiOp *op = data;
	for (guint i = 0; i < op->todo->len; i++) run_item(op, op->todo->pdata[i]);
	g_task_return_boolean(task, TRUE);
	g_mutex_lock(&lock);
	if (--running == 0) g_cond_broadcast(&all_done);
	g_mutex_unlock(&lock);
}

static void
op_finished(GObject *source, GAsyncResult *res, gpointer data)
{
	FhiOp *op = data;
	op->callback(op, op->data);
	fhi_op_free(op);
}

void
fhi_op_run(FhiOp *op, FhiOpDone callback, gpointer data)
{
	op->callback = callback;
	op->data = data;
	g_mutex_lock(&lock);
	running++;
	g_mutex_unlock(&lock);
	GTask *task = g_task_new(NULL, NULL, op_finished, op);
	g_task_set_task_data(task, op, NULL);
	g_task_run_in_thread(task, op_thread);
	g_object_unref(task);
}

void
fhi_ops_wait(void)
{
	g_mutex_lock(&lock);
	while (running > 0) g_cond_wait(&all_done, &lock);
	g_mutex_unlock(&lock);
}
