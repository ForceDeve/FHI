/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#ifndef FHI_PREVIEW_H
#define FHI_PREVIEW_H

#include <glib.h>

/*
 * What is going to happen to a file if the user presses Enter.
 * The numbers matter: when one file is mentioned several times, the HIGHER
 * role wins (so `rm a; touch a` shows `a` as FHI_ROLE_REMOVE).
 */
typedef enum {
	FHI_ROLE_NONE = 0,
	FHI_ROLE_TOUCH,   /* just mentioned / read / modified   (yellow) */
	FHI_ROLE_CREATE,  /* will be created or written         (green)  */
	FHI_ROLE_DEST,    /* destination of a mv / cp / ln      (blue)   */
	FHI_ROLE_OVERWRITE, /* what is in it now will be lost     (orange) */
	FHI_ROLE_REMOVE   /* will be deleted                    (red)    */
} FhiRole;

typedef struct {
	char *name;       /* a name inside the current directory, no slashes */
	FhiRole role;
	gboolean exists;  /* FALSE: the file is not there yet ("ghost")      */
} FhiHit;

/*
 * What the typed line says about git. `git commit` and `git push` do not name the
 * files they affect, so the caller has to ask git (see gitinfo.c).
 */
typedef struct {
	gboolean commit;      /* a `git commit` is being typed                           */
	gboolean commit_all;  /* ... with -a / --all (also commits unstaged changes)     */
	gboolean has_paths;   /* ... with file names (`git commit a.c`): those are used  */
	gboolean push;        /* a `git push` is being typed                             */
	gboolean discard;     /* throws away changes: of the mentioned files             */
	gboolean discard_all; /* ... of all files (`git reset --hard`, `git restore .`)  */
} FhiGitAction;

/* A file that gets another name or place */
typedef struct {
	char *from;       /* absolute path */
	char *to;         /* to show: "b.txt", "docs/" */
} FhiRename;

/* A `sed` command, taken apart so that its effect can be previewed (see sedinfo.c) */
typedef struct {
	char **args;      /* options and scripts for sed, only harmless ones */
	char **files;     /* absolute paths */
	char *cwd;        /* where it would run */
	gboolean in_place;
} FhiSedJob;

typedef struct {
	GPtrArray *hits;        /* FhiHit*, sorted by name */
	FhiGitAction git;
	GPtrArray *overwrites;  /* char*: files that will be replaced, as paths to show */
	GPtrArray *empties;     /* char*: files read by the same command that empties them (`sort a > a`) */
	GPtrArray *renames;     /* FhiRename* */
	FhiSedJob *sed;         /* NULL = no sed */
} FhiPreview;

/*
 * Reads the command line `buffer` (exactly what the user has typed so far)
 * and works out what it does to the files of the directory `cwd`.
 *
 *   cwd       absolute path of the directory the shell is in
 *   existing  NULL-terminated array with the names of the files in `cwd`
 *
 * Nothing is ever executed or expanded by a real shell: this only READS text
 * (and looks whether a file that would be written is there).
 */
FhiPreview *fhi_preview_new(const char *buffer, const char *cwd, const char *const *existing);
void fhi_preview_free(FhiPreview *p);
void fhi_sed_job_free(FhiSedJob *job);

/*
 * A file-list filter typed like shell words:
 *   *.png   report?   [a-c]*   file{1,2}.txt   "two words"   !*.o
 * Several words match if ANY of them does; a word starting with ! excludes.
 * A word without wildcards matches anywhere in the name ("png" finds a.png).
 * Matching ignores upper/lower case. An empty spec matches everything.
 */
typedef struct FhiFilter FhiFilter;
FhiFilter *fhi_filter_new(const char *spec);
gboolean   fhi_filter_matches(const FhiFilter *filter, const char *name);
void       fhi_filter_free(FhiFilter *filter);

#endif
