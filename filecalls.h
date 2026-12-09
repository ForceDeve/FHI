/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/*
 * The calls other programs make to a file manager or a terminal, and how FHI answers them:
 *   FHI <folder>            xdg-open, "Open folder" in an app
 *   FHI --select <file>     "Show in folder"
 *   FHI --service           the same over D-Bus (org.freedesktop.FileManager1), used by browsers
 *   FHI -e <command>        programs that want a terminal
 */
#ifndef FHI_FILECALLS_H
#define FHI_FILECALLS_H

#include <gio/gio.h>

typedef struct {
	char **uris;            /* what to show, as absolute URIs; NULL-terminated, may be empty */
	gboolean select;        /* highlight them in their folder instead of opening them */
	gboolean new_window;    /* never hand over to a window that is already open */
	gboolean service;
	char **command;         /* -e: run this instead of zsh, NULL = none */
	char *workdir;          /* --working-directory, NULL = home */
	char *token;            /* activation token from whoever started us (lets the window take focus) */
} FhiArgs;

/* One folder to show */
typedef struct {
	char *dir;              /* NULL: not in the file system yet (see remote) */
	GPtrArray *names;       /* names in it to highlight, may be empty */
	GFile *remote;          /* a network share or phone that has to be mounted first */
} FhiShow;

/* Returns FALSE if the program should end right away, with *status. */
gboolean fhi_args_parse(int argc, char **argv, FhiArgs *out, int *status);

/* Group `uris` by folder (FhiShow*, at most a handful). Free with g_ptr_array_unref(). */
GPtrArray *fhi_calls_group(const char *const *uris, gboolean select);

/* Ask the FHI window that was used last to show `args`. FALSE: there is none, open one. */
gboolean fhi_calls_hand_over(const FhiArgs *args);

/* Let this window answer fhi_calls_hand_over() of later launches... */
typedef void (*FhiOpenFunc)(const char *const *uris, gboolean select, const char *token, gpointer data);
void fhi_calls_listen(FhiOpenFunc func, gpointer data);
/* ...and say it is the one that was used last (call when it gets focus). */
void fhi_calls_claim(void);

/* Answer org.freedesktop.FileManager1 until someone else takes it over. Returns the exit status. */
int fhi_calls_serve(void);

#endif
