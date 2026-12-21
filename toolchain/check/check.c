/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork check (docs/toolchain/check.md): runs the type checker of tkt_check.c on
** source files, with imports resolved as tork run resolves them and the
** embedded definitions (check/types.tork, the batteries' types.tork).
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../cli/cli.h"
#include "check.h"

/* Generated: the embedded definitions (check/gen/embeddefs.c). */
int tkt_defmodule(const char *name, tkt_ModuleSrc *out);

static int load(void *ud, const char *from, const char *path, char **src, size_t *len, char **chunkname)
{
    char dir[CLI_MAXPATH], file[CLI_MAXPATH];
    const char *f = from[0] == '@' ? from + 1 : from, *slash = strrchr(f, '/');
    int resolved;
    (void)ud;
    if (slash)
        snprintf(dir, sizeof dir, "%.*s", (int)(slash - f), f);
    else
        strcpy(dir, ".");
    resolved = cli_resolve(dir, path, file, sizeof file);
    if (resolved == -2) return TKT_LOAD_DYNAMIC;
    if (resolved != 1)
        return 0;
    if (src) {
        *src = cli_readfile(file, len);
        if (*src == NULL)
            return 0;
    }
    *chunkname = (char *)malloc(strlen(file) + 2);
    if (*chunkname == NULL) {
        if (src)
            free(*src);
        return 0;
    }
    (*chunkname)[0] = '@';
    strcpy(*chunkname + 1, file);
    return 1;
}
/* The language server's open documents. */
typedef struct CheckDocuments {
    const char *const *paths, *const *texts;
    int n;
    tkt_Report report;
    void *ud;
} CheckDocuments;

static void reportdoc(void *ud, const tkt_Diagnostic *d)
{
    CheckDocuments *docs = (CheckDocuments *)ud;
    if (docs->report) docs->report(docs->ud, d);
}

static int loaddoc(void *ud, const char *from, const char *path, char **src, size_t *len, char **chunkname)
{
    int i;
    CheckDocuments *docs = (CheckDocuments *)ud;
    int loaded = load(ud, from, path, src, len, chunkname);
    if (loaded != TKT_LOAD_SOURCE) return loaded;
    for (i = 0; src && i < docs->n; i++)
        if (strcmp(docs->paths[i], *chunkname + 1) == 0) {
            size_t n = strlen(docs->texts[i]);
            char *copy = (char *)malloc(n + 1);
            if (copy == NULL) {
                free(*src);
                *src = NULL;
                free(*chunkname);
                *chunkname = NULL;
                return 0;
            }
            memcpy(copy, docs->texts[i], n + 1);
            free(*src);
            *src = copy;
            *len = n;
            break;
        }
    return 1;
}

static int module(void *ud, const char *from, const char *name, tkt_ModuleSrc *out)
{
    const char *error;
    int found = check_module(from, name, out, &error);
    (void)ud;
    if (error != NULL)
        fprintf(stderr, "%s\n", error);
    return found;
}

/* Test and benchmark files have Testing's environment
   (docs/toolchain/check.md#modules-and-globals). */
const char *check_environment(void *ud, const char *chunkname)
{
    const char *p, *path = chunkname[0] == '@' ? chunkname + 1 : chunkname;
    (void)ud;
    for (p = path; *p; p++)
        if ((p == path || p[-1] == '/') &&
            (strncmp(p, "Tests/", 6) == 0 || strncmp(p, "tests/", 6) == 0 || strncmp(p, "Benchmarks/", 11) == 0 ||
             strncmp(p, "benchmarks/", 11) == 0))
            return "Testing";
    return NULL;
}

static void output(void *ud, const char *s, size_t len)
{
    (void)ud;
    fwrite(s, 1, len, stdout);
}

static void diagnostic(void *ud, const tkt_Diagnostic *d)
{
    (void)ud;
    tkt_renderdiagnostic(d, d->line, d->col, NULL, cli_color(), output, NULL);
}

tkt_Checker *check_session(tkt_Report rep, void *ud)
{
    tkt_CheckHost h;
    memset(&h, 0, sizeof h);
    check_clearmodules();
    h.load = load;
    h.module = module;
    h.environment = check_environment;
    h.diagnostic = rep ? rep : diagnostic;
    h.ud = ud;
    return tkt_checker(&h);
}

tkt_Checker *check_lspsession(tkt_Report rep,
                              void *ud, const char *const *paths, const char *const *texts, int n)
{
    tkt_CheckHost h;
    memset(&h, 0, sizeof h);
    CheckDocuments *docs = (CheckDocuments *)calloc(1, sizeof *docs);
    tkt_Checker *k;
    if (!docs) return NULL;
    check_clearmodules();
    docs->paths = paths;
    docs->texts = texts;
    docs->n = n;
    docs->report = rep;
    docs->ud = ud;
    h.load = loaddoc;
    h.module = module;
    h.environment = check_environment;
    h.diagnostic = reportdoc;
    h.ud = docs;
    h.freeud = free;
    h.record = 1;
    k = tkt_checker(&h);
    if (!k) free(docs);
    return k;
}
