/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/* Archives: listing what is in one, and the command that extracts it. Uses the usual programs
 * (tar, unzip, 7z...), so what FHI can show is what the typed command can extract. */
#ifndef FHI_ARCHIVE_H
#define FHI_ARCHIVE_H

#include <gio/gio.h>

/* Is it something to extract (Enter)? Goes by the name. */
gboolean fhi_archive_is(const char *name);
/* Can its contents be listed (right arrow)? Also true for zip files with another job: jar, apk... */
gboolean fhi_archive_can_list(const char *name);

/*
 * The command that extracts an archive, with the destination left out. `quoted` is its file name,
 * quoted for the shell. Either it ends where the destination goes, or it starts with "mkdir -p  &&"
 * and the destination goes between the two spaces (zsh/.zshrc puts the cursor there).
 * NULL: no program for it is installed, *missing names one (static string).
 */
char *fhi_archive_command(const char *name, const char *quoted, const char **missing);

typedef struct {
	char *path;        /* in the archive, no slash at either end */
	gboolean is_dir;
} FhiMember;

/* List an archive in a thread. finish() returns FhiMember*s (g_ptr_array_unref), NULL on error. */
void fhi_archive_list(const char *path, GCancellable *cancel, GAsyncReadyCallback done, gpointer data);
GPtrArray *fhi_archive_list_finish(GAsyncResult *res, GError **error);

/* What is directly in folder `inner` ("" = the top). New FhiMember*s; `path` is just the name. */
GPtrArray *fhi_archive_children(GPtrArray *members, const char *inner);

#endif
