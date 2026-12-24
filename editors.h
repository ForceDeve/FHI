/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/*
 * Text editors that run in the terminal: recognising them, and making them open another file.
 *
 * What FHI knows about an editor is in editors.ini (and the user's ~/.config/fhi/editors.ini),
 * not in here. Editors nobody told FHI about are recognised too, see fhi_editor_detect().
 */
#ifndef FHI_EDITORS_H
#define FHI_EDITORS_H

#include <glib.h>
#include <sys/types.h>

typedef struct {
	char *name;    /* "micro" */
	char *open;    /* the keys that open a file in it (see editors.ini), NULL = can't */
	char *quote;   /* how a file name is written there */
} FhiEditor;

/* Is process `pid` an editor editors.ini knows? NULL = no. Free with fhi_editor_free(). */
FhiEditor *fhi_editor_known(pid_t pid);

/*
 * The same, but looking further: programs it was started through (sudo, git, crontab...), the
 * editors this system knows ($EDITOR, installed apps, Debian's alternatives), and anything that
 * was started with a text file and is not known to be something else.
 */
FhiEditor *fhi_editor_detect(pid_t pid);
void fhi_editor_free(FhiEditor *ed);

/* Does a program in this terminal read single keys, like every full-screen editor does? (A shell
 * command, or a graphical editor started from the terminal, leaves the terminal as it was.) */
gboolean fhi_editor_tty_is_raw(int fd);

/* The keys that open `path`, in pieces that must not be sent at once (char*). NULL = can't. */
GPtrArray *fhi_editor_keys(const FhiEditor *ed, const char *path);

#endif
