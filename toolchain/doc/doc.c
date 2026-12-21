/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork doc (docs/toolchain/doc.md): Markdown pages for a
** package's library targets, or one file's page on standard output.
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

/* Appends a file's part of a page; 0 after printing a syntax error. */
static int docfile(const char *path, int filecomment, int decls, Buf *out)
{
    char err[300];
    size_t len;
    char *src = cli_readfile(path, &len);
    int ok;
    if (src == NULL) {
        fprintf(stderr, "tork doc: cannot read %s\n", path);
        return 0;
    }
    ok = tkt_doc(src, len, filecomment, decls, tobuf, out, err, sizeof err);
    if (!ok)
        fprintf(stderr, "%s:%s\n", path, err);
    free(src);
    return ok;
}

static void heading(Buf *b, const char *name)
{
    buf_add(b, "# ", 2);
    buf_add(b, name, strlen(name));
    buf_add(b, "\n", 1);
}

static int onefile(const char *path)
{
    Buf b = {0}, intro = {0};
    const char *base = strrchr(path, '/');
    char name[256];
    int ok;
    base = base ? base + 1 : path;
    snprintf(name, sizeof name, "%.*s", (int)(strlen(base) - (cli_endswith(base, ".tork") ? 5 : 0)), base);
    heading(&b, name);
    if (!docfile(path, 1, 0, &intro))
        return 1;
    if (intro.n > 0) {
        buf_add(&b, "\n", 1);
        buf_add(&b, intro.p, intro.n);
    }
    buf_free(&intro);
    ok = docfile(path, 0, 1, &b);
    fwrite(b.p, 1, b.n, stdout);
    buf_free(&b);
    return ok ? 0 : 1;
}

/* The first line of a page's own comment, for the index. */
static void summary(const Buf *intro, Buf *index)
{
    size_t i = 0;
    while (i < intro->n && intro->p[i] != '\n')
        i++;
    if (i > 0) {
        buf_add(index, " — ", strlen(" — "));
        buf_add(index, intro->p, i);
    }
}

static int package(const char *dir)
{
    char **libs = NULL, path[CLI_MAXPATH];
    int nlibs = 0, i, j, failed = 0;
    Buf index = {0};
    if (!pkg_here()) {
        fprintf(stderr, "tork doc: no file given and no Package.tork here\n");
        return 2;
    }
    libs = pkg_libraries(&nlibs);
    if (libs == NULL || !cli_mkdirs(dir))
        return 1;
    buf_add(&index, "# Documentation\n\n", 17);
    for (i = 0; i < nlibs; i++) {
        Buf page = {0}, intro = {0};
        int n;
        char **files = pkg_libraryfiles(libs[i], &n);
        heading(&page, libs[i]);
        for (j = 0; j < n && !failed; j++)
            failed |= !docfile(files[j], 1, 0, &intro);
        if (intro.n > 0) {
            buf_add(&page, "\n", 1);
            buf_add(&page, intro.p, intro.n);
        }
        for (j = 0; j < n && !failed; j++)
            failed |= !docfile(files[j], 0, 1, &page);
        snprintf(path, sizeof path, "%s/%s.md", dir, libs[i]);
        if (!failed && !cli_writefile(path, page.p, page.n)) {
            fprintf(stderr, "tork doc: cannot write %s\n", path);
            failed = 1;
        }
        buf_add(&index, "- [", 3);
        buf_add(&index, libs[i], strlen(libs[i]));
        buf_add(&index, "](", 2);
        buf_add(&index, libs[i], strlen(libs[i]));
        buf_add(&index, ".md)", 4);
        summary(&intro, &index);
        buf_add(&index, "\n", 1);
        cli_freelist(files, n);
        buf_free(&page);
        buf_free(&intro);
    }
    snprintf(path, sizeof path, "%s/index.md", dir);
    if (!failed && !cli_writefile(path, index.p, index.n)) {
        fprintf(stderr, "tork doc: cannot write %s\n", path);
        failed = 1;
    }
    buf_free(&index);
    cli_freelist(libs, nlibs);
    return failed;
}

/* tork doc --module NAME FILE... [--fragment] (docs/toolchain/doc.md). */
static int modulefiles(const char *module, char **files, int n, int fragment)
{
    Buf b = {0};
    char err[300];
    int i, ok = 1;
    if (!fragment)
        heading(&b, module);
    for (i = 0; i < n && ok; i++) {
        size_t len;
        char *src = cli_readfile(files[i], &len);
        if (src == NULL) {
            fprintf(stderr, "tork doc: cannot read %s\n", files[i]);
            ok = 0;
            break;
        }
        ok = tkt_docmodule(src, len, module, fragment, tobuf, &b, err, sizeof err);
        if (!ok)
            fprintf(stderr, "%s:%s\n", files[i], err);
        free(src);
    }
    if (ok)
        fwrite(b.p, 1, b.n, stdout);
    buf_free(&b);
    return ok ? 0 : 1;
}

/* tork doc --definitions FILE [--fragment] (docs/toolchain/doc.md#definition-files). */
static int definitions(const char *path, int fragment)
{
    Buf b = {0};
    char err[300];
    size_t len;
    char *src = cli_readfile(path, &len);
    int ok;
    if (src == NULL) {
        fprintf(stderr, "tork doc: cannot read %s\n", path);
        return 1;
    }
    if (!fragment) {
        const char *base = strrchr(path, '/');
        heading(&b, base ? base + 1 : path);
    }
    ok = tkt_docdefs(src, len, fragment, tobuf, &b, err, sizeof err);
    if (!ok)
        fprintf(stderr, "%s:%s\n", path, err);
    else
        fwrite(b.p, 1, b.n, stdout);
    free(src);
    buf_free(&b);
    return ok ? 0 : 1;
}

int cmd_doc(int argc, char **argv)
{
    const char *file = NULL, *dir = ".build/doc", *defs = NULL, *module = NULL;
    char *files[64];
    int i, fragment = 0, nfiles = 0;
    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            dir = argv[++i];
        else if (strcmp(argv[i], "--definitions") == 0 && i + 1 < argc)
            defs = argv[++i];
        else if (strcmp(argv[i], "--module") == 0 && i + 1 < argc)
            module = argv[++i];
        else if (strcmp(argv[i], "--fragment") == 0)
            fragment = 1;
        else if (argv[i][0] != '-' && module && nfiles < 64)
            files[nfiles++] = argv[i];
        else if (argv[i][0] != '-' && file == NULL)
            file = argv[i];
        else
            goto usage;
    }
    if (defs)
        return definitions(defs, fragment);
    if (module)
        return nfiles > 0 ? modulefiles(module, files, nfiles, fragment) : 2;
    if (file)
        return onefile(file);
    return package(dir);
usage:
    fprintf(stderr, "usage: tork doc [-o dir] | tork doc file.tork | tork doc --definitions file.tork [--fragment]\n"
                    "       tork doc --module NAME file.tork... [--fragment]\n");
    return 2;
}
