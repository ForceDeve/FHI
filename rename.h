/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/*
 * What will a bulk rename call a file? For the preview of `rename`, `zmv` and `mmv`.
 * Nothing is run: the rule is read, and applied to names.
 */
#ifndef FHI_RENAME_H
#define FHI_RENAME_H

#include <glib.h>

typedef struct FhiRenamer FhiRenamer;

/* All of these return NULL for a rule we cannot follow (perl code, zsh modifiers, half-typed...) */
FhiRenamer *fhi_renamer_perl(const char *rule);                       /* 's/a/b/g; y/A-Z/a-z/' */
FhiRenamer *fhi_renamer_text(const char *from, const char *to, gboolean all, gboolean last);   /* util-linux rename */
/* Wildcards. `mark`: what a group is called in `to`: '$' -> $1 (zmv), '#' -> #1 (mmv).
 * `every`: each wildcard is a group even without ( ), and wildcards in `to` stand for them (zmv -W). */
FhiRenamer *fhi_renamer_glob(const char *from, const char *to, char mark, gboolean every, gboolean wild_to);
void fhi_renamer_free(FhiRenamer *r);

/* The new name (new string), NULL if the file keeps its own */
char *fhi_renamer_apply(const FhiRenamer *r, const char *name);

#endif
