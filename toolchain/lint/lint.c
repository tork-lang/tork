/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork lint (docs/toolchain/lint.md): runs the lint rules of
** tkt_lint.c with the settings of .torkrc files.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_lib.h"
#include "tork_testing.h"
#include "tork_math.h"
#include "../cli/cli.h"
#include "tkt_tools.h"
#include "../check/check.h"

enum { OFF, WARNING, ERROR };

/* Sorted names. */
typedef struct Names {
    char **p;
    int n, cap;
    int failed;
} Names;

static void addname(Names *s, const char *name)
{
    if (s->n == s->cap) {
        int cap = s->cap ? s->cap * 2 : 64;
        char **p = (char **)realloc(s->p, (size_t)cap * sizeof *p);
        if (p == NULL) { s->failed = 1; return; }
        s->p = p;
        s->cap = cap;
    }
    s->p[s->n] = (char *)malloc(strlen(name) + 1);
    if (s->p[s->n])
        strcpy(s->p[s->n++], name);
    else s->failed = 1;
}

static int cmpname(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int hasname(const Names *s, const char *name)
{
    return s->n > 0 && bsearch(&name, s->p, (size_t)s->n, sizeof *s->p, cmpname) != NULL;
}

static void freenames(Names *s)
{
    int i;
    for (i = 0; i < s->n; i++)
        free(s->p[i]);
    free(s->p);
    s->p = NULL;
    s->n = s->cap = 0;
    s->failed = 0;
}

/* The standard library's globals (and loadString, which tork adds), and
   Testing's environment. */
static Names builtins, testing;

static int isbasename(const char *path, const char *base)
{
    size_t pl = strlen(path), bl = strlen(base);
    return pl >= bl && strcmp(path + pl - bl, base) == 0 && (pl == bl || path[pl - bl - 1] == '/');
}

static void tablekeys(tk_State *L, int idx, Names *out)
{
    tk_pushnil(L);
    while (tk_next(L, idx)) {
        if (tk_type(L, -2) == TK_TSTRING)
            addname(out, tk_tostring(L, -2));
        tk_pop(L, 1);
    }
    if (out->n > 1)
        qsort(out->p, (size_t)out->n, sizeof *out->p, cmpname);
}

static int loadknown(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    if (L == NULL)
        return 0;
    tk_openlibs(L);
    tk_pushvalue(L, TK_GLOBALSINDEX);
    addname(&builtins, "loadString");
    addname(&builtins, "require");
    tablekeys(L, tk_gettop(L), &builtins);
    tk_settop(L, 0);
    tork_open_math(L);
    tork_open_testing(L);
    tkL_findmodule(L, "Testing");
    tk_getfield(L, -1, "environment");
    if (tk_pcall(L, 0, 1, TK_NOHANDLER) != TK_OK) {
        tk_close(L); freenames(&builtins); freenames(&testing);
        return 0;
    }
    tablekeys(L, tk_gettop(L), &testing);
    tk_close(L);
    if (builtins.failed || testing.failed) {
        freenames(&builtins); freenames(&testing);
        return 0;
    }
    return 1;
}

typedef struct File {
    const char *path;
    Names extra;                /* .torkrc globals */
    int testfile;
    int manifest;               /* Package.tork, run with Package (docs/toolchain/packages.md) */
    int level[TKT_NRULES];
    int errors, warnings;
    /* lint_text's caller */
    tkt_Report each;
    void *ud;
} File;

static int known(void *ud, const char *name)
{
    const File *f = (const File *)ud;
    if (hasname(&builtins, name))
        return 2;
    if (hasname(&f->extra, name) || (f->testfile && hasname(&testing, name)))
        return 1;
    if (f->manifest && strcmp(name, "Package") == 0)
        return 1;
    return 0;
}

static void output(void *ud, const char *s, size_t len)
{
    (void)ud;
    fwrite(s, 1, len, stdout);
}

static void report(void *ud, const tkt_Diagnostic *d)
{
    File *f = (File *)ud;
    if (f->each)
        f->each(f->ud, d);
    else
        tkt_renderdiagnostic(d, d->line, d->col, NULL, cli_color(), output, NULL);
    if (d->severity == TKT_ERROR)
        f->errors++;
    else
        f->warnings++;
}

static int setlevel(File *f, const char *dir, const Json *rules)
{
    const Json *r;
    if (rules->type != JSON_OBJECT)
        goto bad;
    for (r = rules->child; r; r = r->next) {
        int level, rule, i;
        if (r->type != JSON_STRING || r->len != strlen(r->str) || r->keylen != strlen(r->key))
            goto bad;
        if (strcmp(r->str, "off") == 0)
            level = OFF;
        else if (strcmp(r->str, "warning") == 0)
            level = WARNING;
        else if (strcmp(r->str, "error") == 0)
            level = ERROR;
        else
            goto bad;
        if (strcmp(r->key, "*") == 0) {
            for (i = 0; i < TKT_NRULES; i++)
                f->level[i] = level;
        } else if ((rule = tkt_rule(r->key)) >= 0) {
            const Json *other;
            for (other = rules->child; other != r; other = other->next)
                if (tkt_rule(other->key) == rule && strcmp(other->str, r->str) != 0) {
                    cli_rcerror("%s/.torkrc: conflicting lint name/code settings for %s",
                            dir, tkt_rulename(rule));
                    return 0;
                }
            f->level[rule] = level;
        } else {
            cli_rcerror("%s/.torkrc: unknown lint rule \"%s\"", dir, r->key);
            return 0;
        }
    }
    return 1;
bad:
    cli_rcerror("%s/.torkrc: \"lint\" maps rule names to \"off\", \"warning\" or \"error\"", dir);
    return 0;
}

/* Rules (root .torkrc first, the nearest last) and globals of a file. */
static int settings(File *f)
{
    char dirs[CLI_MAXRC][CLI_MAXPATH];
    int i, n = cli_rcdirs(f->path, dirs, CLI_MAXRC);
    const char *p;
    for (i = 0; i < TKT_NRULES; i++) {
        const tkt_DiagnosticRule *r = tkt_lintrule(i);
        f->level[i] = r && r->severity == TKT_OFF ? OFF : WARNING; /* docs/toolchain/lint.md */
    }
    for (i = n - 1; i >= 0; i--) {
        int bad;
        const Json *rc = cli_rc(dirs[i], &bad), *v, *g;
        if (bad) {
            cli_rcerror("%s/.torkrc: not a JSON object", dirs[i]);
            return 0;
        }
        if ((v = json_get(rc, "lint")) != NULL && !setlevel(f, dirs[i], v))
            return 0;
        if ((v = json_get(rc, "globals")) != NULL) {
            if (v->type != JSON_ARRAY) {
                cli_rcerror("%s/.torkrc: \"globals\" is an array of names", dirs[i]);
                return 0;
            }
            for (g = v->child; g; g = g->next)
                if (g->type == JSON_STRING)
                    addname(&f->extra, g->str);
        }
    }
    if (f->extra.n > 1)
        qsort(f->extra.p, (size_t)f->extra.n, sizeof *f->extra.p, cmpname);
    /* Files that tork test runs: Testing's names are globals there. */
    for (p = f->path; *p; p++)
        if ((p == f->path || p[-1] == '/') &&
            (strncmp(p, "Tests/", 6) == 0 || strncmp(p, "tests/", 6) == 0 || strncmp(p, "Benchmarks/", 11) == 0 ||
             strncmp(p, "benchmarks/", 11) == 0))
            f->testfile = 1;
    f->manifest = isbasename(f->path, "Package.tork");
    return !f->extra.failed;
}

/* 0 clean or warnings only, 1 an error. */
static int lintfile(const char *path)
{
    File f;
    tkt_Lint opt;
    char err[300], *chunk;
    size_t len;
    char *src;
    int i, ok;
    memset(&f, 0, sizeof f);
    f.path = path;
    if (!settings(&f)) {
        freenames(&f.extra);
        return 1;
    }
    src = cli_readfile(path, &len);
    if (src == NULL) {
        fprintf(stderr, "tork lint: cannot read %s\n", path);
        freenames(&f.extra);
        return 1;
    }
    memset(&opt, 0, sizeof opt);
    for (i = 0; i < TKT_NRULES; i++) {
        opt.on[i] = f.level[i] != OFF;
        opt.severity[i] = (unsigned char)f.level[i];
    }
    opt.known = known;
    opt.used = f.manifest ? "package" : NULL;
    opt.diagnostic = report;
    opt.ud = &f;
    chunk = (char *)malloc(strlen(path) + 2);
    if (chunk == NULL)
        return 1;
    chunk[0] = '@';
    strcpy(chunk + 1, path);
    ok = tkt_lint(src, len, chunk, &opt, err, sizeof err);
    if (!ok && !f.errors) {
        printf("%s:%s\n", path, err);
        f.errors++;
    }
    free(chunk);
    free(src);
    freenames(&f.extra);
    return f.errors > 0;
}

int lint_text(tkt_Checker *K, const char *path, const char *src, size_t len,
              tkt_Report each,
              void *ud)
{
    File f;
    tkt_Lint opt;
    char err[300], *chunk;
    int i, ok, selected = 0;
    static int loaded;
    memset(&f, 0, sizeof f);
    f.path = path;
    f.each = each;
    f.ud = ud;
    if (!settings(&f)) {
        freenames(&f.extra);
        return 0;
    }
    for (i = 0; i < TKT_NRULES; i++) selected |= f.level[i] != OFF;
    if (!selected && K) { freenames(&f.extra); return 1; }
    if (!loaded) {
        if (!loadknown()) { freenames(&f.extra); return 0; }
        loaded = 1;
    }
    memset(&opt, 0, sizeof opt);
    for (i = 0; i < TKT_NRULES; i++) {
        opt.on[i] = f.level[i] != OFF;
        opt.severity[i] = (unsigned char)f.level[i];
    }
    opt.known = known;
    opt.used = f.manifest ? "package" : NULL;
    opt.diagnostic = report;
    opt.ud = &f;
    chunk = (char *)malloc(strlen(path) + 2);
    if (chunk == NULL) {
        freenames(&f.extra);
        return 0;
    }
    chunk[0] = '@';
    strcpy(chunk + 1, path);
    /* A syntax error is the checker's to report. */
    if (K)
        ok = tkt_lintchecked(K, chunk, &opt, err, sizeof err);
    else
        ok = tkt_lint(src, len, chunk, &opt, err, sizeof err);
    free(chunk);
    freenames(&f.extra);
    return ok;
}

/* ---- tork lint --fix (docs/toolchain/lint.md#fixes). ---- */

typedef struct Fix {
    char *title;
    unsigned line, col;
    uint16_t code;
    tkt_Edit *edits;
    uint32_t n;
    int taken;
} Fix;

typedef struct Fixes {
    Fix *p;
    int n, cap, failed;
} Fixes;

/* Keeps a copy of each safe fix. */
static void collect(void *ud, const tkt_Diagnostic *d)
{
    Fixes *fx = (Fixes *)ud;
    Fix *f;
    uint32_t i;
    if (!d->fixsafe || d->nedits == 0 || !d->fixtitle)
        return;
    if (fx->n == fx->cap) {
        int cap = fx->cap ? fx->cap * 2 : 16;
        Fix *p = (Fix *)realloc(fx->p, (size_t)cap * sizeof *p);
        if (p == NULL) {
            fx->failed = 1;
            return;
        }
        fx->p = p;
        fx->cap = cap;
    }
    f = &fx->p[fx->n];
    memset(f, 0, sizeof *f);
    f->title = (char *)malloc(strlen(d->fixtitle) + 1);
    f->edits = (tkt_Edit *)calloc(d->nedits, sizeof *f->edits);
    if (f->title == NULL || f->edits == NULL) {
        free(f->title);
        free(f->edits);
        fx->failed = 1;
        return;
    }
    strcpy(f->title, d->fixtitle);
    for (i = 0; i < d->nedits; i++) {
        char *text = (char *)malloc(strlen(d->edits[i].text) + 1);
        if (text == NULL) {
            fx->failed = 1;
            break;
        }
        strcpy(text, d->edits[i].text);
        f->edits[i] = d->edits[i];
        f->edits[i].text = text;
        f->n++;
    }
    f->line = d->line;
    f->col = d->col;
    f->code = d->id;
    fx->n++;
}

static int overlaps(const Fixes *fx, const Fix *f)
{
    int i;
    uint32_t a, b;
    for (i = 0; i < fx->n; i++) {
        if (!fx->p[i].taken)
            continue;
        for (a = 0; a < f->n; a++)
            for (b = 0; b < fx->p[i].n; b++) {
                const tkt_Edit *x = &f->edits[a], *y = &fx->p[i].edits[b];
                if (x->start < y->end && y->start < x->end)
                    return 1;
                if (x->start == y->start)
                    return 1; /* two insertions at one place */
            }
    }
    return 0;
}

static int bystart(const void *a, const void *b)
{
    const tkt_Edit *x = *(const tkt_Edit *const *)a, *y = *(const tkt_Edit *const *)b;
    return x->start < y->start ? -1 : x->start > y->start;
}

static void tobuf(void *ud, const char *s, size_t n)
{
    Buf *b = (Buf *)ud;
    buf_add(b, s, n);
}

static void ignore(void *ud, const tkt_Diagnostic *d)
{
    (void)ud;
    (void)d;
}

static void freefixes(Fixes *fx)
{
    int i, k;
    for (i = 0; i < fx->n; i++) {
        for (k = 0; k < (int)fx->p[i].n; k++)
            free((void *)fx->p[i].edits[k].text);
        free(fx->p[i].edits);
        free(fx->p[i].title);
    }
    free(fx->p);
    memset(fx, 0, sizeof *fx);
}

/* tork lint --fix's choice for a file checked in K (docs/toolchain/lint.md#fixes):
   the safe fixes of its checker errors, then of its lint findings, each taken
   unless it overlaps one taken before, applied to src and formatted with the
   .torkrc settings into *out. *out stays empty when no fix is taken, and a
   definition file has none. 0 on failure, with a message on stderr. */
static int fixtext(tkt_Checker *K, const char *path, const char *src, size_t len, Fixes *fx, Buf *out)
{
    char *chunk, err[300];
    int i, k, nedits = 0, ok = 1;
    const tkt_Edit **all;
    Buf fixed = {0};
    tkt_Format opt;
    if (cli_endswith(path, "types.tork"))
        return 1;
    if (!fmt_settings(path, &opt))
        return 0;
    chunk = (char *)malloc(strlen(path) + 2);
    if (chunk == NULL) {
        fprintf(stderr, "tork lint: not enough memory\n");
        return 0;
    }
    chunk[0] = '@';
    strcpy(chunk + 1, path);
    if (tkt_diagnostics(K, chunk, collect, fx))
        lint_text(K, path, src, len, collect, fx);
    free(chunk);
    for (i = 0; i < fx->n; i++) {
        fx->p[i].taken = !overlaps(fx, &fx->p[i]);
        if (fx->p[i].taken)
            nedits += (int)fx->p[i].n;
    }
    all = (const tkt_Edit **)malloc((size_t)(nedits ? nedits : 1) * sizeof *all);
    if (all == NULL || fx->failed) {
        fprintf(stderr, "tork lint: not enough memory\n");
        ok = 0;
    } else if (nedits > 0) {
        size_t at = 0;
        nedits = 0;
        for (i = 0; i < fx->n; i++)
            for (k = 0; fx->p[i].taken && k < (int)fx->p[i].n; k++)
                all[nedits++] = &fx->p[i].edits[k];
        qsort(all, (size_t)nedits, sizeof *all, bystart);
        for (k = 0; k < nedits; k++) {
            buf_add(&fixed, src + at, all[k]->start - at);
            buf_add(&fixed, all[k]->text, strlen(all[k]->text));
            at = all[k]->end;
        }
        buf_add(&fixed, src + at, len - at);
        if (!tkt_format(fixed.p ? fixed.p : "", fixed.n, &opt, tobuf, out, err, sizeof err)) {
            fprintf(stderr, "tork lint: %s: the fixed file does not parse (%s); nothing written\n", path, err);
            buf_free(out);
            ok = 0;
        }
    }
    free(all);
    free(fixed.p);
    return ok;
}

int lint_fixall(tkt_Checker *K, const char *path, const char *src, size_t len, Buf *out)
{
    Fixes fx;
    int ok;
    memset(&fx, 0, sizeof fx);
    ok = fixtext(K, path, src, len, &fx, out);
    freefixes(&fx);
    return ok;
}

/* Applies a file's safe fixes; 1 when the file failed. */
static int fixfile(const char *path)
{
    Fixes fx;
    tkt_Checker *K;
    char *src, *chunk;
    size_t len;
    int i, failed = 0;
    Buf formatted = {0};
    tkt_Format opt;
    memset(&fx, 0, sizeof fx);
    src = cli_readfile(path, &len);
    if (src == NULL) {
        fprintf(stderr, "tork lint: cannot read %s\n", path);
        return 1;
    }
    if (!fmt_settings(path, &opt)) {
        free(src);
        return 1;
    }
    chunk = (char *)malloc(strlen(path) + 2);
    K = check_session(ignore, NULL);
    if (chunk == NULL || K == NULL) {
        free(chunk);
        free(src);
        if (K)
            tkt_checkerfree(K);
        fprintf(stderr, "tork lint: not enough memory\n");
        return 1;
    }
    chunk[0] = '@';
    strcpy(chunk + 1, path);
    /* A definition file has no safe fixes; a file that does not check is left alone. */
    if (!isbasename(path, "types.tork") && tkt_check(K, src, len, chunk) >= 0 &&
        !fixtext(K, path, src, len, &fx, &formatted))
        failed = 1;
    if (!failed && formatted.n > 0 && (formatted.n != len || memcmp(formatted.p, src, len) != 0)) {
        if (!cli_writefile_atomic(path, formatted.p, formatted.n)) {
            fprintf(stderr, "tork lint: cannot write %s\n", path);
            failed = 1;
        } else {
            for (i = 0; i < fx.n; i++)
                if (fx.p[i].taken)
                    printf("%s:%u:%u: %s fixed: %s\n", path, fx.p[i].line, fx.p[i].col,
                           tkt_diagnosticrule(fx.p[i].code)->code, fx.p[i].title);
        }
    }
    freefixes(&fx);
    free(formatted.p);
    free(chunk);
    free(src);
    tkt_checkerfree(K);
    return failed;
}

int cmd_lint(int argc, char **argv)
{
    char **files;
    int i, n = 0, failed = 0, fix = 0;
    if (argc > 0 && strcmp(argv[0], "--fix") == 0) {
        fix = 1;
        argc--;
        argv++;
    }
    for (i = 0; i < argc; i++)
        if (argv[i][0] == '-') {
            fprintf(stderr, "usage: tork lint [--fix] [paths...]\n");
            return 2;
        }
    files = cli_sourcefiles(argv, argc, &n);
    if (files == NULL)
        return 1;
    if (!loadknown()) { cli_freelist(files, n); fprintf(stderr, "tork lint: not enough memory\n"); return 1; }
    for (i = 0; i < n; i++) {
        if (fix && fixfile(files[i]))
            failed = 1;
        failed |= lintfile(files[i]);
    }
    cli_freelist(files, n);
    freenames(&builtins);
    freenames(&testing);
    fflush(stdout);
    return failed;
}
