/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/* Copying, moving, trashing and deleting files, in a thread. Nothing is ever overwritten. */
#ifndef FHI_FILEOPS_H
#define FHI_FILEOPS_H

#include <gio/gio.h>

typedef enum { FHI_OP_COPY, FHI_OP_MOVE, FHI_OP_TRASH, FHI_OP_DELETE } FhiOpKind;

typedef struct {
	GFile *from;
	GFile *to;          /* where it went (in `todo`: exactly where it should go, NULL = into op->dest) */
} FhiOpItem;

typedef struct FhiOp FhiOp;
typedef void (*FhiOpDone)(FhiOp *op, gpointer data);

struct FhiOp {
	FhiOpKind kind;
	GFile *dest;        /* folder for COPY / MOVE; a taken name gets " (2)" */
	GPtrArray *todo;    /* FhiOpItem */
	GPtrArray *done;    /* FhiOpItem: what worked; for TRASH `to` is the file in the trash, if found */
	guint failed;
	char *error;        /* the first thing that went wrong, NULL = nothing */
	FhiOpDone callback;
	gpointer data;
	int tag;            /* for the caller */
};

FhiOp *fhi_op_new(FhiOpKind kind, GFile *dest);
void fhi_op_add(FhiOp *op, GFile *from, GFile *to);
GPtrArray *fhi_op_items_new(void);
void fhi_op_items_add(GPtrArray *items, GFile *from, GFile *to);
/* Starts it and owns it from here on; `callback` runs in the main loop, then `op` is freed. */
void fhi_op_run(FhiOp *op, FhiOpDone callback, gpointer data);
/* For one that was never run */
void fhi_op_free(FhiOp *op);
/* Wait until everything that was started is finished (before the program ends) */
void fhi_ops_wait(void);

/* Is `dir` the folder the files of a trash are in? */
gboolean fhi_trash_is_dir(const char *dir);
/* Where the file `path` (directly in such a folder) was before, NULL if unknown. Free it. */
char *fhi_trash_origin(const char *path);
/* An operation that empties the trash whose files folder is `dir` */
FhiOp *fhi_trash_empty_op(const char *dir);

#endif
