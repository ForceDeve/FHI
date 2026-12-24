/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/*
 * Terminal programs and scripts as apps of the desktop ("open text files with micro").
 *
 * An app is a small file, in FHI's apps folder or in ~/.config/fhi/apps (see apps/text-editor.ini),
 * so adding one or replacing its program never needs a new FHI. The desktop only ever sees
 * `FHI --run <app> <files>`; which program that starts is looked up in the file each time.
 */
#ifndef FHI_APPS_H
#define FHI_APPS_H

#include "filecalls.h"

typedef enum { FHI_APP_TAB, FHI_APP_WINDOW, FHI_APP_BACKGROUND } FhiAppWhere;

/* What to start */
typedef struct {
	char **argv;
	char *cwd;
	char *title;
	FhiAppWhere where;
} FhiAppRun;

/* App `id` with these files. If that does not work, it is something that says why. */
FhiAppRun *fhi_app_run_new(const char *id, const char *const *uris);
void fhi_app_run_free(FhiAppRun *run);

/* `FHI --apps` and --app-...: returns the exit status */
int fhi_apps_main(const FhiArgs *args);

#endif
