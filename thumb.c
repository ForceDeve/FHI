/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "thumb.h"
#include <string.h>
#include <sys/stat.h>

#define MAX_PIXELS  (100 * 1000 * 1000)     /* bigger pictures would take too much memory to open */
#define MAX_REMOTE  (10 * 1024 * 1024)      /* bytes to fetch from a network share or phone for this */
#define VIDEO_SECONDS 10                    /* how long making a video's preview may take */

typedef struct {
	char *path;
	FhiThumbFunc func;
	gpointer data;
} Job;

static gboolean
is_kind(const char *name, const char *kind)
{
	char *type = g_content_type_guess(name, NULL, 0, NULL);
	char *mime = type ? g_content_type_get_mime_type(type) : NULL;
	gboolean yes = mime && g_str_has_prefix(mime, kind);
	g_free(mime);
	g_free(type);
	return yes;
}

gboolean
fhi_thumb_possible(const char *name)
{
	return is_kind(name, "image/") || is_kind(name, "video/");
}

/* The thumbnail other programs (file managers) made for this version of the file, if any.
 * https://specifications.freedesktop.org/thumbnail-spec/ */
static GdkPixbuf *
from_cache(const char *path, gint64 mtime)
{
	char *uri = g_filename_to_uri(path, NULL, NULL);
	if (uri == NULL) return NULL;
	char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
	char *base = g_strconcat(md5, ".png", NULL);
	static const char *const sizes[] = { "large", "normal" };
	GdkPixbuf *pix = NULL;
	for (guint i = 0; i < G_N_ELEMENTS(sizes) && pix == NULL; i++) {
		char *file = g_build_filename(g_get_user_cache_dir(), "thumbnails", sizes[i], base, NULL);
		if (g_file_test(file, G_FILE_TEST_IS_REGULAR)) pix = gdk_pixbuf_new_from_file(file, NULL);
		g_free(file);
		const char *made = pix ? gdk_pixbuf_get_option(pix, "tEXt::Thumb::MTime") : NULL;
		if (pix && (made == NULL || g_ascii_strtoll(made, NULL, 10) != mtime)) g_clear_object(&pix);   /* outdated */
	}
	g_free(base);
	g_free(md5);
	g_free(uri);
	return pix;
}

static GdkPixbuf *
from_image(const char *path)
{
	int w = 0, h = 0;
	if (gdk_pixbuf_get_file_info(path, &w, &h) == NULL) return NULL;
	if ((gint64)w * h > MAX_PIXELS) return NULL;
	GdkPixbuf *pix = w > 0 && w <= FHI_THUMB_SIZE && h <= FHI_THUMB_SIZE   /* never enlarge */
	    ? gdk_pixbuf_new_from_file(path, NULL)
	    : gdk_pixbuf_new_from_file_at_scale(path, FHI_THUMB_SIZE, FHI_THUMB_SIZE, TRUE, NULL);
	if (pix) {   /* photos taken with the phone held sideways */
		GdkPixbuf *turned = gdk_pixbuf_apply_embedded_orientation(pix);
		g_object_unref(pix);
		pix = turned;
	}
	return pix;
}

/* Run a program that prints a picture */
static GdkPixbuf *
from_program(const char *const *argv, GCancellable *cancel)
{
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	if (p == NULL) return NULL;
	GBytes *out = NULL;
	GdkPixbuf *pix = NULL;
	if (!g_subprocess_communicate(p, NULL, cancel, &out, NULL, NULL)) {
		g_subprocess_force_exit(p);   /* cancelled */
	} else if (out && g_bytes_get_size(out) > 0) {
		GInputStream *in = g_memory_input_stream_new_from_bytes(out);
		pix = gdk_pixbuf_new_from_stream_at_scale(in, FHI_THUMB_SIZE, FHI_THUMB_SIZE, TRUE, NULL, NULL);
		g_object_unref(in);
	}
	if (out) g_bytes_unref(out);
	g_object_unref(p);
	return pix;
}

static GdkPixbuf *
from_video(const char *path, GCancellable *cancel)
{
	GdkPixbuf *pix = NULL;
	char seconds[8];
	g_snprintf(seconds, sizeof seconds, "%d", VIDEO_SECONDS);
	char *input = g_strconcat("file:", path, NULL);   /* so that no name is taken for a URL */
	char *limit = g_find_program_in_path("timeout");
	char *ffmpeg = limit ? g_find_program_in_path("ffmpeg") : NULL;
	char *other = limit ? g_find_program_in_path("ffmpegthumbnailer") : NULL;
	/* a second in, where it is not black any more; a shorter one: its very start */
	static const char *const at[] = { "1", "0" };
	for (guint i = 0; i < G_N_ELEMENTS(at) && ffmpeg && pix == NULL && !g_cancellable_is_cancelled(cancel); i++) {
		/* the whitelist: a "video" may be a playlist, which must not make us fetch things */
		const char *argv[] = { limit, seconds, ffmpeg, "-nostdin", "-v", "error", "-protocol_whitelist", "file,pipe",
		                       "-ss", at[i], "-i", input, "-frames:v", "1", "-vf", "scale=256:256:force_original_aspect_ratio=decrease",
		                       "-f", "image2pipe", "-c:v", "png", "pipe:1", NULL };
		pix = from_program(argv, cancel);
	}
	if (ffmpeg == NULL && other) {
		const char *argv[] = { limit, seconds, other, "-i", path, "-o", "-", "-c", "png", "-s", "256", NULL };
		pix = from_program(argv, cancel);
	}
	g_free(other);
	g_free(ffmpeg);
	g_free(limit);
	g_free(input);
	return pix;
}

static void
thumb_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
	Job *job = data;
	GdkPixbuf *pix = NULL;
	struct stat sb;
	/* regular files only: reading a pipe would wait forever */
	if (!g_cancellable_is_cancelled(cancel) && stat(job->path, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_size > 0) {
		pix = from_cache(job->path, sb.st_mtime);
		GFile *f = g_file_new_for_path(job->path);
		gboolean cheap = g_file_is_native(f) || sb.st_size <= MAX_REMOTE;
		g_object_unref(f);
		if (pix == NULL && cheap) {
			if (is_kind(job->path, "video/")) pix = from_video(job->path, cancel);
			else pix = from_image(job->path);
		}
	}
	GdkTexture *texture = pix ? gdk_texture_new_for_pixbuf(pix) : NULL;
	g_clear_object(&pix);
	g_task_return_pointer(task, texture, g_object_unref);
}

static void
thumb_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
	Job *job = user_data;
	gboolean cancelled = g_cancellable_is_cancelled(g_task_get_cancellable(G_TASK(res)));
	GdkTexture *texture = g_task_propagate_pointer(G_TASK(res), NULL);
	if (!cancelled) job->func(job->path, texture, job->data);
	g_clear_object(&texture);
	g_free(job->path);
	g_free(job);
}

void
fhi_thumb_load(const char *path, GCancellable *cancel, FhiThumbFunc func, gpointer data)
{
	Job *job = g_new0(Job, 1);
	job->path = g_strdup(path);
	job->func = func;
	job->data = data;
	GTask *task = g_task_new(NULL, cancel, thumb_done, job);
	g_task_set_task_data(task, job, NULL);
	g_task_run_in_thread(task, thumb_thread);
	g_object_unref(task);
}
