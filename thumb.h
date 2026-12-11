/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/* Small previews of images and videos, made in a thread. */
#ifndef FHI_THUMB_H
#define FHI_THUMB_H

#include <gtk/gtk.h>

#define FHI_THUMB_SIZE 256   /* pixels; the longest side of a preview is at most this */

/* Does this look like an image or a video, going by the name? */
gboolean fhi_thumb_possible(const char *name);

/* `texture` (borrowed) is NULL if no preview could be made. Not called when cancelled. */
typedef void (*FhiThumbFunc)(const char *path, GdkTexture *texture, gpointer data);

/* Take the preview from the desktop's thumbnail cache, or make one (videos: with ffmpeg or
 * ffmpegthumbnailer, if there is one). `func` is called from the main loop. */
void fhi_thumb_load(const char *path, GCancellable *cancel, FhiThumbFunc func, gpointer data);

#endif
