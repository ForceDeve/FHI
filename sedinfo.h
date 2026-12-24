/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/*
 * What would a `sed` command change? The command is run for real, in a thread, but only as
 * `sed --sandbox` (which cannot write files or start programs) and without -i, and what
 * comes out is compared with the file. Nothing is ever written.
 */
#ifndef FHI_SEDINFO_H
#define FHI_SEDINFO_H

#include "preview.h"
#include <gio/gio.h>

typedef struct {
	char *path;
	int removed, added;     /* lines; both 0: nothing changes */
	int line;               /* the first line that changes, from 1 */
	char *before, *after;   /* what it says now and then (NULL: there is no such line) */
} FhiSedFile;

/* `files`: FhiSedFile*, only valid during the call. Files that could not be previewed are left out. */
typedef void (*FhiSedFunc)(GPtrArray *files, gpointer user_data);

/* `func` is called on the main loop, unless `cancel` was cancelled before that. `job` is taken. */
void fhi_sed_run(FhiSedJob *job, GCancellable *cancel, FhiSedFunc func, gpointer user_data);

#endif
