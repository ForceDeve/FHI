/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#ifndef FHI_GITINFO_H
#define FHI_GITINFO_H

#include <glib.h>

typedef enum {
	FHI_GIT_STAGED,      /* what `git commit` would commit                    */
	FHI_GIT_TRACKED,     /* what `git commit -a` would commit                 */
	FHI_GIT_UNPUSHED     /* files changed by commits that `git push` would send */
} FhiGitKind;

/*
 * The entries of directory `cwd` (names, no slashes) that contain files of the given
 * kind. A change deep inside a folder names that top-level folder. Deleted files are
 * left out. Needs the `git` program; the list is empty if `cwd` is not in a repository.
 *
 * git runs in a worker thread, never here. The result is cached for a few seconds:
 *   - cached: returned at once (free with g_ptr_array_unref()). A list that has just
 *     expired is still returned, and refreshed in the background.
 *   - not cached yet: returns NULL and `ready(user_data)` is called on the main loop
 *     when the answer is in; ask again then.
 * Call this and process the result on the main thread only.
 */
typedef void (*FhiGitReadyFunc)(gpointer user_data);
GPtrArray *fhi_git_files(const char *cwd, FhiGitKind kind, FhiGitReadyFunc ready, gpointer user_data);

/* Forget the cache: something probably changed (a command just finished) */
void fhi_git_invalidate(void);

#endif
