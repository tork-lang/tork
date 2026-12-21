/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork test and tork bench (docs/toolchain/test.md): each file runs in a
** state of its own with the Testing names as globals, and Testing runs its
** tests and benchmarks.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_lib.h"
#include "cli.h"

typedef struct Totals {
    int files, failedfiles;
    double passed, failed, skipped;
} Totals;

/* Every .tork file a path names: the file, or the files under a folder. */
static void collect_d(const char *path, char ***files, int *n, int *cap, int depth)
{
    if (depth > 64)
        return;
    if (cli_isdir(path)) {
        int i, m;
        char **names = cli_listdir(path, &m);
        for (i = 0; names && i < m; i++) {
            char sub[CLI_MAXPATH];
            if (snprintf(sub, sizeof sub, "%s/%s", path, names[i]) >= (int)sizeof sub)
                continue;
            if (cli_isdir(sub) || cli_endswith(names[i], ".tork"))
                collect_d(sub, files, n, cap, depth + 1);
        }
        if (names)
            cli_freelist(names, m);
        return;
    }
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *files = (char **)realloc(*files, (size_t)*cap * sizeof **files);
        if (*files == NULL)
            exit(1);
    }
    (*files)[*n] = (char *)malloc(strlen(path) + 1);
    if ((*files)[*n] == NULL)
        exit(1);
    strcpy((*files)[(*n)++], path);
}

static void collect(const char *path, char ***files, int *n, int *cap)
{
    collect_d(path, files, n, cap, 0);
}

/* The files of the command's paths, or of the package when there are
   none. */
static char **files(int npaths, char **paths, int tests, int *n)
{
    char **out = NULL;
    int i, cap = 0;
    *n = 0;
    if (npaths == 0)
        return pkg_here() ? pkg_testfiles(tests, n) : NULL;
    for (i = 0; i < npaths; i++)
        collect(paths[i], &out, n, &cap);
    return out;
}

/* Whether a file runs in package mode: inside a package's tests or
   benchmarks, where it can import the package's library targets. */
static const char *inpackage(const char *file)
{
    while (strncmp(file, "./", 2) == 0)
        file += 2;
    if (pkg_here() && (strncmp(file, "Tests/", 6) == 0 || strncmp(file, "Benchmarks/", 11) == 0))
        return file;
    return NULL;
}

static double number(tk_State *L, int t, const char *k)
{
    double v;
    tk_getfield(L, t, k);
    v = tk_tonumber(L, -1);
    tk_pop(L, 1);
    return v;
}

#define RESULTS "tork.testresults"

/* --json (docs/toolchain/test.md): events on standard output, one JSON
   object per line, for the file being run. */
static const char *jsonfile;

static void jsonstr(Buf *b, const char *k, const char *v)
{
    buf_add(b, ",\"", 2);
    buf_add(b, k, strlen(k));
    buf_add(b, "\":", 2);
    json_quote(b, v, strlen(v));
}

static void jsonnum(Buf *b, const char *k, double v, int isint)
{
    char n[64];
    snprintf(n, sizeof n, isint ? ",\"%s\":%.0f" : ",\"%s\":%.9g", k, v);
    buf_add(b, n, strlen(n));
}

/* Starts an event: {"event":name,"file":file */
static void jsonstart(Buf *b, const char *name)
{
    buf_add(b, "{\"event\":", 9);
    json_quote(b, name, strlen(name));
    if (jsonfile)
        jsonstr(b, "file", jsonfile);
}

static void jsonend(Buf *b)
{
    buf_add(b, "}\n", 2);
    fwrite(b->p, 1, b->n, stdout);
    fflush(stdout);
    buf_free(b);
}

/* A field of the table at idx, as a JSON member when it is a string or a
   number. */
static void jsonfield(tk_State *L, Buf *b, int idx, const char *k)
{
    tk_getfield(L, idx, k);
    if (tk_type(L, -1) == TK_TSTRING)
        jsonstr(b, k, tk_tostring(L, -1));
    else if (tk_type(L, -1) == TK_TNUMBER)
        jsonnum(b, k, tk_tonumber(L, -1), strcmp(k, "line") == 0);
    tk_pop(L, 1);
}

/* Testing.run's options.report: a test event. */
static int report(tk_State *L)
{
    Buf b = {0};
    jsonstart(&b, "test");
    jsonfield(L, &b, 1, "line");
    jsonfield(L, &b, 1, "name");
    jsonfield(L, &b, 1, "status");
    jsonfield(L, &b, 1, "seconds");
    jsonfield(L, &b, 1, "message");
    jsonend(&b);
    return 0;
}

/* The program's print, to standard error while standard output has the
   events. */
static int printerr(tk_State *L)
{
    int i, n = tk_gettop(L);
    for (i = 1; i <= n; i++) {
        size_t len;
        const char *s = tkL_tolstring(L, i, &len);
        if (i > 1)
            fputc('\t', stderr);
        fwrite(s, 1, len, stderr);
        tk_pop(L, 1);
    }
    fputc('\n', stderr);
    return 0;
}

/* The error on top: printed, or an error event with --json. */
static void failed(tk_State *L)
{
    Buf b = {0};
    const char *msg;
    if (jsonfile == NULL) {
        cli_printerror(L);
        return;
    }
    msg = tk_tostring(L, -1);
    jsonstart(&b, "error");
    jsonstr(&b, "message", msg ? msg : "(error object is not a string)");
    jsonend(&b);
}

/* The task body that runs the tests: run(filter, options), then
   finished(results). */
static const char RUNNER[] = "let (run, filter, options, finished) = ...\nfinished(run(filter, options))\n";

static int finished(tk_State *L)
{
    tk_settop(L, 1);
    tk_setfield(L, TK_REGISTRYINDEX, RESULTS);
    return 0;
}

/* Loads a test file with Testing's names as its globals and runs its
   declarations; 0 when it does not load or run (the error is reported). */
static int declare(tk_State *L, const char *file)
{
    const char *rel = inpackage(file);
    int status, env;
    if (rel != NULL) {
        Buf b = {0};
        char product[256];
        if (!pkg_bundle(NULL, rel, &b, product, sizeof product))
            return 0;
        status = tkL_loadbundle(L, b.p, b.n);
        buf_free(&b);
    } else {
        status = cli_loadfile(L, file, 0);
    }
    if (status != TK_OK) {
        failed(L);
        return 0;
    }
    if (jsonfile) {
        tk_pushcfunction(L, printerr, "print");
        tk_setglobal(L, "print");
    }
    /* The Testing names, as globals of the file's own state. */
    tkL_findmodule(L, "Testing");
    tk_getfield(L, -1, "environment");
    tk_call(L, 0, 1);
    env = tk_gettop(L);
    tk_pushnil(L);
    while (tk_next(L, env))
        tk_setglobal(L, tk_tostring(L, -2));
    tk_settop(L, env - 2);
    if (tk_pcall(L, 0, 0, TK_NOHANDLER) != TK_OK) {
        failed(L);
        return 0;
    }
    return 1;
}

/* Runs one file and leaves Testing.run's results on top; 0 when the file
   does not load or run (the error is reported). */
static int runone(tk_State *L, const char *file, const char *filter, int quiet)
{
    if (!declare(L, file))
        return 0;
    /* Testing.run(filter, options) runs in a task, with the scheduler
       driven until it ends, so test bodies may suspend (docs/batteries/testing.md). */
    tk_getglobal(L, "Task");
    tk_getfield(L, -1, "spawn");
    tk_remove(L, -2);
    if (cli_loadsource(L, "=tork test", RUNNER, sizeof RUNNER - 1) != TK_OK) {
        cli_printerror(L);
        return 0;
    }
    tkL_findmodule(L, "Testing");
    tk_getfield(L, -1, "run");
    tk_remove(L, -2);
    if (filter)
        tk_pushstring(L, filter);
    else
        tk_pushnil(L);
    tk_createtable(L, 0, 2);
    tk_pushboolean(L, quiet || jsonfile != NULL);
    tk_setfield(L, -2, "quiet");
    if (jsonfile) {
        tk_pushcfunction(L, report, "report");
        tk_setfield(L, -2, "report");
    }
    tk_pushcfunction(L, finished, "finished");
    if (tk_pcall(L, 5, 0, TK_NOHANDLER) != TK_OK) {
        failed(L);
        return 0;
    }
    cli_runtasks(L);
    if (tk_getfield(L, TK_REGISTRYINDEX, RESULTS) == TK_TNIL) {
        tk_pop(L, 1);
        tk_pushfstring(L, "%s: the tests did not finish (a task waits for nothing that can happen)", file);
        if (jsonfile)
            failed(L);
        else
            fprintf(stderr, "%s\n", tk_tostring(L, -1));
        tk_pop(L, 1);
        return 0;
    }
    return 1;
}

/* --list: a test event for each declared test, without running them. */
static int listone(tk_State *L, const char *file, const char *filter)
{
    int n, i, t;
    if (!declare(L, file))
        return 0;
    tkL_findmodule(L, "Testing");
    tk_getfield(L, -1, "list");
    if (filter)
        tk_pushstring(L, filter);
    else
        tk_pushnil(L);
    if (tk_pcall(L, 1, 1, TK_NOHANDLER) != TK_OK) {
        failed(L);
        return 0;
    }
    t = tk_gettop(L);
    n = (int)tk_objlen(L, t);
    for (i = 1; i <= n; i++) {
        Buf b = {0};
        tk_rawgeti(L, t, i);
        jsonstart(&b, "test");
        jsonfield(L, &b, tk_gettop(L), "line");
        jsonfield(L, &b, tk_gettop(L), "name");
        jsonend(&b);
        tk_pop(L, 1);
    }
    return 1;
}

tk_State *cli_teststate(const char *file)
{
    return cli_newstate(1, (char **)&file, inpackage(file) == NULL);
}

int cli_testfile(tk_State *L, const char *file, const char *filter)
{
    if (!runone(L, file, filter, 0))
        return 1;
    return number(L, -1, "failed") > 0;
}

/* Splits the arguments into paths and options; json and list may be NULL
   (tork bench takes neither). */
static int options(int argc, char **argv, char **paths, int *npaths, const char **filter, int *json, int *list, int *contracts)
{
    int i;
    *npaths = 0;
    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--filter") == 0 && i + 1 < argc)
            *filter = argv[++i];
        else if (json && strcmp(argv[i], "--json") == 0)
            *json = 1;
        else if (list && strcmp(argv[i], "--list") == 0)
            *list = 1;
        else if (contracts && strcmp(argv[i], "--check-contracts") == 0)
            *contracts = 1;
        else if (argv[i][0] == '-')
            return 0;
        else
            paths[(*npaths)++] = argv[i];
    }
    return list == NULL || !*list || *json;
}

int cmd_test(int argc, char **argv)
{
    char **paths = (char **)malloc((size_t)(argc + 1) * sizeof *paths), **list;
    const char *filter = NULL;
    int i, n, npaths, json = 0, listing = 0, contracts = 0;
    Totals t = {0, 0, 0, 0, 0};
    if (paths == NULL || !options(argc, argv, paths, &npaths, &filter, &json, &listing, &contracts)) {
        fprintf(stderr, "usage: tork test [paths...] [--filter text] [--check-contracts] [--json [--list]]\n");
        return 2;
    }
    cli_checkcontracts = contracts;
    list = files(npaths, paths, 1, &n);
    free(paths);
    if (list == NULL) {
        fprintf(stderr, "tork test: no paths given and no Package.tork here\n");
        return 2;
    }
    for (i = 0; i < n; i++) {
        char *file = list[i];
        tk_State *L = cli_newstate(1, &file, inpackage(file) == NULL);
        t.files++;
        if (json)
            jsonfile = file;
        if (listing) {
            if (!listone(L, file, filter))
                t.failedfiles++;
            tk_close(L);
            continue;
        }
        if (!json) {
            printf("%s\n", file);
            fflush(stdout);
        }
        if (runone(L, file, filter, 0)) {
            int nb, j, res = tk_gettop(L);
            t.passed += number(L, -1, "passed");
            t.failed += number(L, -1, "failed");
            t.skipped += number(L, -1, "skipped");
            if (number(L, -1, "failed") > 0)
                t.failedfiles++;
            tk_getfield(L, res, "benchmarks");
            nb = json ? (int)tk_objlen(L, -1) : 0;
            for (j = 1; j <= nb; j++) {
                Buf b = {0};
                tk_rawgeti(L, -1, j);
                jsonstart(&b, "benchmark");
                jsonfield(L, &b, tk_gettop(L), "name");
                jsonfield(L, &b, tk_gettop(L), "iterations");
                jsonfield(L, &b, tk_gettop(L), "seconds");
                tk_getfield(L, -1, "bytes");
                if (tk_type(L, -1) == TK_TNUMBER)
                    jsonnum(&b, "bytes", tk_tonumber(L, -1), 1);
                else
                    buf_add(&b, ",\"bytes\":null", 13);
                tk_pop(L, 2);
                jsonend(&b);
            }
            tk_pop(L, 1);
        } else {
            t.failedfiles++;
        }
        fflush(stdout);
        tk_close(L);
    }
    cli_freelist(list, n);
    if (json) {
        Buf b = {0};
        jsonfile = NULL;
        jsonstart(&b, "summary");
        jsonnum(&b, "files", t.files, 1);
        if (!listing) {
            jsonnum(&b, "tests", t.passed + t.failed + t.skipped, 1);
            jsonnum(&b, "passed", t.passed, 1);
            jsonnum(&b, "failed", t.failed, 1);
            jsonnum(&b, "skipped", t.skipped, 1);
        }
        jsonend(&b);
        return t.failedfiles ? 1 : 0;
    }
    printf("%d files: %.0f tests, %.0f passed, %.0f failed, %.0f skipped%s\n", t.files, t.passed + t.failed + t.skipped,
           t.passed, t.failed, t.skipped, t.failedfiles ? "" : "");
    if (t.failedfiles && t.failed == 0)
        printf("%d files did not load or run\n", t.failedfiles);
    return t.failedfiles ? 1 : 0;
}

/* A time per iteration in readable units, as Testing prints it. */
static void units(double s, char *out, size_t cap)
{
    if (s >= 1)
        snprintf(out, cap, "%.3f s", s);
    else if (s >= 1e-3)
        snprintf(out, cap, "%.3f ms", s * 1e3);
    else if (s >= 1e-6)
        snprintf(out, cap, "%.3f us", s * 1e6);
    else
        snprintf(out, cap, "%.1f ns", s * 1e9);
}

static void bytesunits(double b, char *out, size_t cap)
{
    if (b < 0)
        snprintf(out, cap, "-");
    else if (b >= 1024 * 1024)
        snprintf(out, cap, "%.1f MB", b / (1024 * 1024));
    else if (b >= 1024)
        snprintf(out, cap, "%.1f KB", b / 1024);
    else
        snprintf(out, cap, "%.0f B", b);
}

/* One benchmark's result; bytes is -1 when not measured. */
typedef struct Row {
    char name[200];
    double its, secs, bytes;
} Row;

typedef struct Rows {
    Row *r;
    int n, cap;
} Rows;

static Row *addrow(Rows *rows)
{
    if (rows->n == rows->cap) {
        rows->cap = rows->cap ? rows->cap * 2 : 8;
        rows->r = (Row *)realloc(rows->r, (size_t)rows->cap * sizeof *rows->r);
        if (rows->r == NULL)
            exit(1);
    }
    memset(&rows->r[rows->n], 0, sizeof rows->r[0]);
    return &rows->r[rows->n++];
}

/* Runs a file's benchmarks in this process; 0 when it fails. */
static int benchfile(const char *file, const char *filter, Rows *rows)
{
    tk_State *L = cli_newstate(1, (char **)&file, inpackage(file) == NULL);
    int ok = runone(L, file, filter, 1), j, nb, res = tk_gettop(L);
    if (ok && number(L, res, "failed") > 0) {
        fprintf(stderr, "%s: a test failed\n", file);
        ok = 0;
    }
    if (tk_istable(L, res)) {
        tk_getfield(L, res, "benchmarks");
        nb = (int)tk_objlen(L, -1);
        for (j = 1; j <= nb; j++) {
            Row *r = addrow(rows);
            tk_rawgeti(L, -1, j);
            tk_getfield(L, -1, "name");
            snprintf(r->name, sizeof r->name, "%s", tk_tostring(L, -1) ? tk_tostring(L, -1) : "?");
            tk_pop(L, 1);
            r->secs = number(L, -1, "seconds");
            r->its = number(L, -1, "iterations");
            tk_getfield(L, -1, "bytes");
            r->bytes = tk_isnumber(L, -1) ? tk_tonumber(L, -1) : -1;
            tk_pop(L, 2);
        }
    }
    tk_close(L);
    return ok;
}

int cmd_bench(int argc, char **argv)
{
    char **paths = (char **)malloc((size_t)(argc + 1) * sizeof *paths), **list;
    const char *filter = NULL;
    int i, n, npaths, status = 0;
    if (paths == NULL || !options(argc, argv, paths, &npaths, &filter, NULL, NULL, NULL)) {
        fprintf(stderr, "usage: tork bench [paths...] [--filter text]\n");
        return 2;
    }
    cli_counting = 1;
    list = files(npaths, paths, 0, &n);
    free(paths);
    if (list == NULL) {
        fprintf(stderr, "tork bench: no paths given and no Package.tork here\n");
        return 2;
    }
    printf("%-44s %10s %12s %10s\n", "benchmark", "iterations", "time", "allocated");
    for (i = 0; i < n; i++) {
        char *file = list[i], tt[32], at[32], label[512];
        Rows rows = {NULL, 0, 0};
        int j;
        if (!benchfile(file, filter, &rows))
            status = 1;
        for (j = 0; j < rows.n; j++) {
            Row *r = &rows.r[j];
            snprintf(label, sizeof label, "%.250s: %.200s", file, r->name);
            units(r->secs, tt, sizeof tt);
            bytesunits(r->bytes, at, sizeof at);
            printf("%-44s %10.0f %12s %10s\n", label, r->its, tt, at);
        }
        free(rows.r);
        fflush(stdout);
    }
    cli_freelist(list, n);
    return status;
}
