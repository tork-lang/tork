/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Unified diffs of existing files: exact context, no fuzz, no file
   creation, deletion, rename, mode or binary changes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "patch.h"

typedef struct Cursor { const char *p, *end; unsigned long line; } Cursor;

static int next(Cursor *c, const char **s, size_t *n, int *eol)
{
    const char *nl;
    if (c->p >= c->end) return 0;
    nl = memchr(c->p, '\n', (size_t)(c->end - c->p));
    *s = c->p;
    *n = nl ? (size_t)(nl - c->p) : (size_t)(c->end - c->p);
    *eol = nl != NULL;
    c->p = nl ? nl + 1 : c->end;
    c->line++;
    return 1;
}

static int starts(const char *s, size_t n, const char *prefix)
{
    size_t k = strlen(prefix);
    return n >= k && memcmp(s, prefix, k) == 0;
}

static int fail(char *err, size_t cap, unsigned long line, const char *msg)
{
    snprintf(err, cap, "patch line %lu: %s", line, msg);
    return 0;
}

/* The path of a ---/+++ header: up to a tab, without its a/ or b/ prefix. */
static char *headerpath(const char *s, size_t n, const char *prefix)
{
    const char *tab = memchr(s, '\t', n);
    size_t k = tab ? (size_t)(tab - s) : n;
    char *path;
    while (k && s[k - 1] == '\r') k--;
    if (k >= 2 && memcmp(s, prefix, 2) == 0) { s += 2; k -= 2; }
    path = (char *)malloc(k + 1);
    if (!path) return NULL;
    memcpy(path, s, k);
    path[k] = 0;
    return path;
}

static unsigned long number(const char **s, const char *end, int *ok)
{
    unsigned long v = 0;
    int digits = 0;
    while (*s < end && **s >= '0' && **s <= '9' && digits < 10) { v = v * 10 + (unsigned long)(**s - '0'); (*s)++; digits++; }
    *ok = digits > 0 && !(*s < end && **s >= '0' && **s <= '9');
    return v;
}

/* @@ -a[,b] +c[,d] @@ */
static int hunkheader(const char *s, size_t n, PatchHunk *h)
{
    const char *p = s + 4, *end = s + n;
    int ok;
    if (!starts(s, n, "@@ -")) return 0;
    h->oldstart = number(&p, end, &ok); if (!ok) return 0;
    h->oldcount = 1;
    if (p < end && *p == ',') { p++; h->oldcount = number(&p, end, &ok); if (!ok) return 0; }
    if (end - p < 2 || p[0] != ' ' || p[1] != '+') return 0;
    p += 2;
    h->newstart = number(&p, end, &ok); if (!ok) return 0;
    h->newcount = 1;
    if (p < end && *p == ',') { p++; h->newcount = number(&p, end, &ok); if (!ok) return 0; }
    return end - p >= 3 && memcmp(p, " @@", 3) == 0;
}

static void *grow(void *p, size_t n, size_t size)
{
    /* Doubling capacity: n is the current count; grow at powers of two. */
    if (n && (n & (n - 1))) return p;
    return realloc(p, (n ? n * 2 : 1) * size);
}

int patch_parse(const char *text, size_t len, Patch *out, char *err, size_t cap)
{
    Cursor c;
    const char *s;
    size_t n;
    int eol;
    PatchFile *f = NULL;
    memset(out, 0, sizeof *out);
    c.p = text; c.end = text + len; c.line = 0;
    if (memchr(text, 0, len)) return fail(err, cap, 1, "binary content is not supported");
    while (next(&c, &s, &n, &eol)) {
        static const char *const unsupported[] = {
            "new file mode", "deleted file mode", "rename from", "rename to", "copy from", "copy to",
            "old mode", "new mode", "similarity index", "dissimilarity index", "Binary files", "GIT binary patch"
        };
        size_t i;
        for (i = 0; i < sizeof unsupported / sizeof *unsupported; i++)
            if (starts(s, n, unsupported[i]))
                return fail(err, cap, c.line, "file creation, deletion, rename, mode and binary changes are not supported");
        if (starts(s, n, "--- ")) {
            char *old = headerpath(s + 4, n - 4, "a/"), *new;
            unsigned long at = c.line;
            void *p;
            if (!old) return fail(err, cap, c.line, "out of memory");
            if (!next(&c, &s, &n, &eol) || !starts(s, n, "+++ ")) { free(old); return fail(err, cap, at, "expected +++ after ---"); }
            new = headerpath(s + 4, n - 4, "b/");
            if (!new) { free(old); return fail(err, cap, c.line, "out of memory"); }
            if (strcmp(old, "/dev/null") == 0 || strcmp(new, "/dev/null") == 0 || strcmp(old, new) != 0 || !*new) {
                free(old); free(new);
                return fail(err, cap, at, "only replacements in one existing file per header are supported");
            }
            free(old);
            for (i = 0; i < out->nfiles; i++)
                if (strcmp(out->files[i].path, new) == 0) { free(new); return fail(err, cap, at, "a file appears twice in the patch"); }
            p = grow(out->files, out->nfiles, sizeof *out->files);
            if (!p) { free(new); return fail(err, cap, at, "out of memory"); }
            out->files = (PatchFile *)p;
            f = &out->files[out->nfiles++];
            memset(f, 0, sizeof *f);
            f->path = new;
            continue;
        }
        if (starts(s, n, "@@ ")) {
            PatchHunk *h;
            unsigned long seenold = 0, seennew = 0, at = c.line;
            void *p;
            if (!f) return fail(err, cap, c.line, "hunk before a file header");
            p = grow(f->hunks, f->nhunks, sizeof *f->hunks);
            if (!p) return fail(err, cap, c.line, "out of memory");
            f->hunks = (PatchHunk *)p;
            h = &f->hunks[f->nhunks++];
            memset(h, 0, sizeof *h);
            if (!hunkheader(s, n, h)) return fail(err, cap, c.line, "malformed hunk header");
            if (f->nhunks > 1) {
                const PatchHunk *prev = &f->hunks[f->nhunks - 2];
                if (h->oldstart < prev->oldstart + prev->oldcount + (prev->oldcount == 0))
                    return fail(err, cap, c.line, "hunks overlap or are out of order");
            }
            while ((seenold < h->oldcount || seennew < h->newcount)) {
                PatchLine *line;
                if (!next(&c, &s, &n, &eol)) return fail(err, cap, at, "hunk ends early");
                if (n && s[0] == '\\') return fail(err, cap, c.line, "misplaced no-newline marker");
                if (!n || (s[0] != ' ' && s[0] != '-' && s[0] != '+')) {
                    if (!n && eol) { s = " "; n = 1; } /* an empty context line */
                    else return fail(err, cap, c.line, "unexpected line inside a hunk");
                }
                p = grow(h->lines, h->nlines, sizeof *h->lines);
                if (!p) return fail(err, cap, c.line, "out of memory");
                h->lines = (PatchLine *)p;
                line = &h->lines[h->nlines++];
                line->kind = s[0];
                line->text = s + 1;
                line->len = n - 1;
                line->eol = 1;
                if (s[0] != '+') seenold++;
                if (s[0] != '-') seennew++;
                if (seenold > h->oldcount || seennew > h->newcount) return fail(err, cap, c.line, "hunk longer than its header");
                /* A following marker removes this line's newline. */
                if (c.p < c.end && *c.p == '\\') {
                    if (!next(&c, &s, &n, &eol)) break;
                    line->eol = 0;
                }
            }
            continue;
        }
        if (f && f->nhunks && !starts(s, n, "diff ") && !starts(s, n, "index ") && n)
            return fail(err, cap, c.line, "unexpected line after a hunk");
    }
    if (!out->nfiles) return fail(err, cap, c.line, "no file changes");
    for (n = 0; n < out->nfiles; n++)
        if (!out->files[n].nhunks) return fail(err, cap, c.line, "a file header has no hunks");
    return 1;
}

static int append(char **buf, size_t *len, size_t *capacity, const char *s, size_t n)
{
    if (*len + n + 1 > *capacity) {
        size_t cap = *capacity ? *capacity : 64;
        char *p;
        while (cap < *len + n + 1) cap *= 2;
        p = (char *)realloc(*buf, cap);
        if (!p) return 0;
        *buf = p;
        *capacity = cap;
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = 0;
    return 1;
}

int patch_edits(const PatchFile *f, const char *src, size_t len, PatchEdit **edits, size_t *count, char *err, size_t cap)
{
    size_t i, j, pos = 0;
    unsigned long line = 1;
    *edits = (PatchEdit *)calloc(f->nhunks ? f->nhunks : 1, sizeof **edits);
    *count = 0;
    if (!*edits) { snprintf(err, cap, "out of memory"); return 0; }
    for (i = 0; i < f->nhunks; i++) {
        const PatchHunk *h = &f->hunks[i];
        unsigned long first = h->oldcount ? h->oldstart : h->oldstart + 1;
        char *old = NULL, *new = NULL;
        size_t oldlen = 0, newlen = 0, oldcap = 0, newcap = 0;
        int ok = 1;
        if (first == 0) first = 1;
        while (line < first) {
            const char *nl = pos < len ? memchr(src + pos, '\n', len - pos) : NULL;
            if (!nl) { snprintf(err, cap, "%s: hunk %lu starts past the end of the file", f->path, (unsigned long)i + 1); return 0; }
            pos = (size_t)(nl - src) + 1;
            line++;
        }
        for (j = 0; j < h->nlines && ok; j++) {
            const PatchLine *l = &h->lines[j];
            if (l->kind != '+') ok = append(&old, &oldlen, &oldcap, l->text, l->len) && (!l->eol || append(&old, &oldlen, &oldcap, "\n", 1));
            if (ok && l->kind != '-') ok = append(&new, &newlen, &newcap, l->text, l->len) && (!l->eol || append(&new, &newlen, &newcap, "\n", 1));
        }
        if (!ok) { free(old); free(new); snprintf(err, cap, "out of memory"); return 0; }
        if (pos + oldlen > len || (oldlen && memcmp(src + pos, old, oldlen) != 0)) {
            free(old); free(new);
            snprintf(err, cap, "%s: hunk %lu does not match the file at line %lu; check the file and regenerate the patch",
                     f->path, (unsigned long)i + 1, first);
            return 0;
        }
        (*edits)[*count].start = pos;
        (*edits)[*count].end = pos + oldlen;
        (*edits)[*count].text = new ? new : (char *)calloc(1, 1);
        (*edits)[*count].len = newlen;
        (*count)++;
        free(old);
        if (!(*edits)[*count - 1].text) { snprintf(err, cap, "out of memory"); return 0; }
        /* The next hunk starts after the replaced lines. */
        for (j = 0; j < oldlen; j++) if (src[pos + j] == '\n') line++;
        pos += oldlen;
    }
    return 1;
}

void patch_free(Patch *p)
{
    size_t i, j;
    for (i = 0; i < p->nfiles; i++) {
        for (j = 0; j < p->files[i].nhunks; j++) free(p->files[i].hunks[j].lines);
        free(p->files[i].hunks);
        free(p->files[i].path);
    }
    free(p->files);
    memset(p, 0, sizeof *p);
}
