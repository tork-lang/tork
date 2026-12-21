/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork fmt (docs/toolchain/fmt.md): formats files in place,
** checks them, or formats standard input.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../cli/cli.h"
#include "tkt_tools.h"

static void tobuf(void *ud, const char *s, size_t len)
{
    buf_add((Buf *)ud, s, len);
}

/* The format settings of the nearest .torkrc with a "format" key; 0 when
   one is malformed. */
int fmt_settings(const char *path, tkt_Format *opt)
{
    char dirs[CLI_MAXRC][CLI_MAXPATH];
    int i, n = cli_rcdirs(path, dirs, CLI_MAXRC);
    opt->indent = 4;
    opt->tabs = 0;
    for (i = 0; i < n; i++) {
        int bad;
        const Json *rc = cli_rc(dirs[i], &bad), *f, *v;
        if (bad) {
            cli_rcerror("%s/.torkrc: not a JSON object", dirs[i]);
            return 0;
        }
        if ((f = json_get(rc, "format")) == NULL)
            continue;
        if (f->type != JSON_OBJECT)
            goto bad;
        for (v = f->child; v; v = v->next) {
            if (strcmp(v->key, "indent") == 0 && v->type == JSON_NUMBER && v->num >= 0 && v->num <= 16 &&
                v->num == (int)v->num)
                opt->indent = (int)v->num;
            else if (strcmp(v->key, "tabs") == 0 && v->type == JSON_BOOL)
                opt->tabs = (int)v->num;
            else
                goto bad;
        }
        return 1;
    bad:
        cli_rcerror("%s/.torkrc: \"format\" takes \"indent\" (0 to 16) and \"tabs\" (true or false)",
                dirs[i]);
        return 0;
    }
    return 1;
}

/* Formats one file: 0 unchanged, 1 changed (or would change), -1 failed. */
static int fmtfile(const char *path, int check)
{
    tkt_Format opt;
    char err[300];
    size_t len;
    char *src = cli_readfile(path, &len);
    Buf out = {0};
    int changed;
    if (src == NULL) {
        fprintf(stderr, "tork fmt: cannot read %s\n", path);
        return -1;
    }
    if (!fmt_settings(path, &opt)) {
        free(src);
        return -1;
    }
    if (!tkt_format(src, len, &opt, tobuf, &out, err, sizeof err)) {
        fprintf(stderr, "%s:%s\n", path, err);
        free(src);
        buf_free(&out);
        return -1;
    }
    changed = out.n != len || memcmp(out.p, src, len) != 0;
    free(src);
    if (changed && check) {
        printf("%s\n", path);
    } else if (changed && !cli_writefile_atomic(path, out.p, out.n)) {
        fprintf(stderr, "tork fmt: cannot write %s\n", path);
        changed = -1;
    }
    buf_free(&out);
    return changed;
}

static int fmtstdin(void)
{
    Buf in = {0}, out = {0};
    tkt_Format opt;
    char chunk[65536], err[300];
    size_t n;
    int ok;
    while ((n = fread(chunk, 1, sizeof chunk, stdin)) > 0)
        buf_add(&in, chunk, n);
    if (!fmt_settings(".", &opt)) {
        buf_free(&in);
        return 1;
    }
    ok = tkt_format(in.p ? in.p : "", in.n, &opt, tobuf, &out, err, sizeof err);
    if (ok)
        fwrite(out.p, 1, out.n, stdout);
    else
        fprintf(stderr, "<stdin>:%s\n", err);
    buf_free(&in);
    buf_free(&out);
    return ok ? 0 : 1;
}

int cmd_fmt(int argc, char **argv)
{
    char **paths, **files;
    int i, n = 0, npaths = 0, check = 0, failed = 0, unformatted = 0;
    paths = (char **)malloc((size_t)(argc + 1) * sizeof *paths);
    if (paths == NULL)
        return 1;
    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) {
            check = 1;
        } else if (strcmp(argv[i], "-") == 0) {
            free(paths);
            return fmtstdin();
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: tork fmt [paths...] [--check] | tork fmt -\n");
            free(paths);
            return 2;
        } else {
            paths[npaths++] = argv[i];
        }
    }
    files = cli_sourcefiles(paths, npaths, &n);
    free(paths);
    if (files == NULL)
        return 1;
    for (i = 0; i < n; i++) {
        int r = fmtfile(files[i], check);
        if (r < 0)
            failed = 1;
        else if (r > 0)
            unformatted = 1;
    }
    cli_freelist(files, n);
    return failed || (check && unformatted) ? 1 : 0;
}
