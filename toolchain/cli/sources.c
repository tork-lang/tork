/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The source files a tool works on (docs/toolchain/fmt.md): named files, the
** .tork files under named folders, or a package's own.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"

typedef struct List {
    char **p;
    int n, cap;
} List;

static void add(List *l, const char *path)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        char **p = (char **)realloc(l->p, (size_t)cap * sizeof *p);
        if (p == NULL) {
            fprintf(stderr, "tork: not enough memory\n");
            exit(1);
        }
        l->p = p;
        l->cap = cap;
    }
    l->p[l->n] = (char *)malloc(strlen(path) + 1);
    if (l->p[l->n] == NULL) {
        fprintf(stderr, "tork: not enough memory\n");
        exit(1);
    }
    strcpy(l->p[l->n++], path);
}

static void walk(List *l, const char *dir, int depth)
{
    int i, n;
    char **names;
    if (depth > 64)
        return;
    names = cli_listdir(dir, &n);
    if (names == NULL)
        return;
    for (i = 0; i < n; i++) {
        char path[CLI_MAXPATH];
        if (names[i][0] == '.')
            continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, names[i]) >= (int)sizeof path)
            continue;
        if (cli_isdir(path))
            walk(l, path, depth + 1);
        else if (cli_endswith(names[i], ".tork"))
            add(l, path);
    }
    cli_freelist(names, n);
}

char **cli_sourcefiles(char **paths, int npaths, int *n)
{
    List l = {0};
    int i;
    if (npaths == 0) {
        static const char *const dirs[] = {"Sources", "Tests", "Benchmarks"};
        if (!pkg_here()) {
            fprintf(stderr, "tork: no paths given and no Package.tork here\n");
            return NULL;
        }
        add(&l, "Package.tork");
        for (i = 0; i < 3; i++)
            if (cli_isdir(dirs[i]))
                walk(&l, dirs[i], 0);
    }
    for (i = 0; i < npaths; i++) {
        if (cli_isdir(paths[i])) {
            walk(&l, paths[i], 0);
        } else if (cli_isfile(paths[i])) {
            add(&l, paths[i]);
        } else {
            fprintf(stderr, "tork: cannot read %s\n", paths[i]);
            cli_freelist(l.p, l.n);
            return NULL;
        }
    }
    *n = l.n;
    if (l.p == NULL)
        l.p = (char **)malloc(sizeof *l.p);
    return l.p;
}
