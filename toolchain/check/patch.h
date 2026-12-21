/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* tork check --verify's unified diffs of existing files (docs/toolchain/check.md#verifying-edits). */
#ifndef CHECK_PATCH_H
#define CHECK_PATCH_H

#include <stddef.h>

typedef struct PatchLine {
    char kind;                  /* ' ', '-' or '+' */
    int eol;                    /* followed by a newline in its file */
    const char *text;
    size_t len;
} PatchLine;
typedef struct PatchHunk {
    unsigned long oldstart, oldcount, newstart, newcount;
    PatchLine *lines;
    size_t nlines;
} PatchHunk;
typedef struct PatchFile {
    char *path;                 /* as written, without a/ or b/ */
    PatchHunk *hunks;
    size_t nhunks;
} PatchFile;
typedef struct Patch {
    PatchFile *files;
    size_t nfiles;
} Patch;
/* A replacement of [start, end) of a file's bytes; text is malloc'd. */
typedef struct PatchEdit {
    size_t start, end;
    char *text;
    size_t len;
} PatchEdit;

/* Parses text (kept borrowed by the result). Returns 0 with a message in
   err for an unsupported or malformed patch. */
int patch_parse(const char *text, size_t len, Patch *out, char *err, size_t cap);
/* The byte edits of f against src: context and removed lines must match at
   their stated lines exactly. Returns 0 with a message in err. */
int patch_edits(const PatchFile *f, const char *src, size_t len, PatchEdit **edits, size_t *n, char *err, size_t cap);
void patch_free(Patch *p);

#endif
