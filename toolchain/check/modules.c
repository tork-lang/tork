/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Host modules' types (docs/toolchain/packages.md#types-of-host-modules): a
** file's package is the nearest folder above it with a Package.tork; its
** manifest and its path dependencies' list each module's files.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_lib.h"
#include "../cli/cli.h"
#include "check.h"

int tkt_defmodule(const char *name, tkt_ModuleSrc *out);

#define MAXMODS 1024
#define MAXFILES 16
#define MAXDEPTH 32

typedef struct HostModule {
    char *name;                    /* "Name", or "Namespace.Name" for a namespace's module */
    int nfiles;
    char *chunk;                   /* .source(path): the file's chunk name, "@" and its real path */
    char *origin;                  /* a definition: "@" and its real path, where its imports resolve */
    char **subs;                   /* a namespace: its modules' names */
    int nsubs;
    char *paths[MAXFILES];
    char *texts[MAXFILES];
    const char *names[MAXFILES];   /* for messages: the path in its package */
} HostModule;

/* A package and the modules it and its dependencies declare. */
typedef struct Root {
    struct Root *next;
    char dir[CLI_MAXPATH];
    int nmods, capmods;
    HostModule *mods;
    char error[CLI_MAXPATH + 200];   /* "" when every manifest was read */
    char **read;                     /* the package folders read, each once */
    int nread;
} Root;

static Root *roots;

static void freeroot(Root *r)
{
    int i, j;
    for (i = 0; i < r->nmods; i++) {
        free(r->mods[i].name);
        free(r->mods[i].chunk);
        free(r->mods[i].origin);
        for (j = 0; j < r->mods[i].nsubs; j++)
            free(r->mods[i].subs[j]);
        free(r->mods[i].subs);
        for (j = 0; j < r->mods[i].nfiles; j++) {
            free(r->mods[i].paths[j]);
            free(r->mods[i].texts[j]);
        }
    }
    free(r->mods);
    for (i = 0; i < r->nread; i++)
        free(r->read[i]);
    free(r->read);
    free(r);
}

/* Package(name:products:dependencies:targets:types:): keeps its arguments. */
static int package(tk_State *L)
{
    tk_settop(L, 5);
    tk_createtable(L, 5, 0);
    tk_insert(L, 1);
    tk_rawseti(L, 1, 5);
    tk_rawseti(L, 1, 4);
    tk_rawseti(L, 1, 3);
    tk_rawseti(L, 1, 2);
    tk_rawseti(L, 1, 1);
    tk_setfield(L, TK_REGISTRYINDEX, "Package");
    return 0;
}

static int bad(Root *r, const char *manifest, const char *why, const char *what)
{
    if (r->error[0] == '\0')
        snprintf(r->error, sizeof r->error, "%.2000s: %.128s%s%.2000s", manifest, why, what ? " " : "", what ? what : "");
    return 0;
}

static int join(const char *dir, const char *path, char *out, size_t cap)
{
    int n = path[0] == '/' ? snprintf(out, cap, "%s", path) : snprintf(out, cap, "%s/%s", dir, path);
    return n > 0 && (size_t)n < cap;
}

static int readpackage(Root *r, const char *dir, char stack[][CLI_MAXPATH], int depth);

/* A `.source(path)` value at the top of L, a case value table: its path, or NULL. */
static const char *sourcepath(tk_State *L)
{
    const char *kind, *path;
    size_t klen = 0, plen = 0;
    if (tk_type(L, -1) != TK_TTABLE)
        return NULL;
    tk_rawgeti(L, -1, 1);
    kind = tk_type(L, -1) == TK_TSTRING ? tk_tolstring(L, -1, &klen) : NULL;
    tk_rawgeti(L, -2, 2);
    path = tk_type(L, -1) == TK_TSTRING ? tk_tolstring(L, -1, &plen) : NULL;
    tk_pop(L, 2);
    if (kind == NULL || klen != 6 || memcmp(kind, "source", 6) != 0 ||
        path == NULL || plen == 0 || memchr(path, '\0', plen) != NULL)
        return NULL;
    return path;
}

static char *copystr(const char *s)
{
    char *c = (char *)malloc(strlen(s) + 1);
    if (c != NULL)
        strcpy(c, s);
    return c;
}

/* A new module named name, or NULL after reporting why. */
static HostModule *addmodule(Root *r, const char *manifest, const char *name)
{
    tkt_ModuleSrc ms;
    HostModule *m;
    int i;
    if (tkt_defmodule(name, &ms))
        return bad(r, manifest, "types: a battery's name cannot be declared:", name), (HostModule *)NULL;
    for (i = 0; i < r->nmods; i++)
        if (strcmp(r->mods[i].name, name) == 0)
            return bad(r, manifest, "types: two packages declare the module", name), (HostModule *)NULL;
    if (r->nmods == MAXMODS)
        return bad(r, manifest, "types: too many modules", NULL), (HostModule *)NULL;
    if (r->nmods == r->capmods) {
        int cap = r->capmods ? r->capmods * 2 : 16;
        HostModule *grown = (HostModule *)realloc(r->mods, (size_t)cap * sizeof *grown);
        if (grown == NULL)
            return bad(r, manifest, "not enough memory", NULL), (HostModule *)NULL;
        r->mods = grown;
        r->capmods = cap;
    }
    m = &r->mods[r->nmods];
    memset(m, 0, sizeof *m);
    if ((m->name = copystr(name)) == NULL)
        return bad(r, manifest, "not enough memory", NULL), (HostModule *)NULL;
    r->nmods++;
    return m;
}

/* The module named name from the value at the top of L: its files or
   .source(path) (docs/toolchain/packages.md#types-of-host-modules). */
static int readmodule(Root *r, tk_State *L, const char *dir, const char *manifest, const char *name)
{
    const char *source = sourcepath(L);
    HostModule *m;
    int n = 0, j;
    if (source == NULL && (tk_type(L, -1) != TK_TTABLE || (n = (int)tk_objlen(L, -1)) == 0 || n > MAXFILES))
        return bad(r, manifest, "types: each module names a non-empty list of files or .source(path)", name);
    if ((m = addmodule(r, manifest, name)) == NULL)
        return 0;
    if (source) {
        /* A module from Tork source (docs/toolchain/packages.md#types-of-host-modules). */
        char path[CLI_MAXPATH], real[CLI_MAXPATH];
        size_t len;
        if (source[0] == '/' || !join(dir, source, path, sizeof path))
            return bad(r, manifest, "types: path must stay within its package:", source);
        if (!cli_realpath(path, real, sizeof real))
            return bad(r, manifest, "types: cannot read", path);
        if (!cli_pathwithin(dir, real))
            return bad(r, manifest, "types: path must stay within its package:", source);
        if ((m->texts[0] = cli_readfile(real, &len)) == NULL)
            return bad(r, manifest, "types: cannot read", path);
        m->paths[0] = copystr(real);
        m->chunk = (char *)malloc(strlen(real) + 2);
        if (m->paths[0] == NULL || m->chunk == NULL) {
            free(m->texts[0]);
            free(m->paths[0]);
            free(m->chunk);
            m->texts[0] = m->paths[0] = m->chunk = NULL;
            return bad(r, manifest, "not enough memory", NULL);
        }
        m->chunk[0] = '@';
        strcpy(m->chunk + 1, real);
        m->names[0] = strrchr(m->paths[0], '/') ? strrchr(m->paths[0], '/') + 1 : m->paths[0];
        m->nfiles = 1;
        return 1;
    }
    for (j = 1; j <= n; j++) {
        char path[CLI_MAXPATH], real[CLI_MAXPATH];
        size_t len, flen = 0;
        const char *file;
        tk_rawgeti(L, -1, j);
        file = tk_type(L, -1) == TK_TSTRING ? tk_tolstring(L, -1, &flen) : NULL;
        if (file == NULL || flen == 0 || memchr(file, '\0', flen) != NULL ||
            file[0] == '/' || !join(dir, file, path, sizeof path)) {
            tk_pop(L, 1);
            return bad(r, manifest, "types: a module's files are paths, relative to its package:", name);
        }
        if (!cli_realpath(path, real, sizeof real)) {
            tk_pop(L, 1);
            return bad(r, manifest, "types: cannot read", path);
        }
        if (!cli_pathwithin(dir, real)) {
            tk_pop(L, 1);
            return bad(r, manifest, "types: path must stay within its package:", file);
        }
        m->texts[m->nfiles] = cli_readfile(real, &len);
        m->paths[m->nfiles] = copystr(real);
        if (m->texts[m->nfiles] == NULL || m->paths[m->nfiles] == NULL) {
            free(m->texts[m->nfiles]);
            free(m->paths[m->nfiles]);
            m->texts[m->nfiles] = m->paths[m->nfiles] = NULL;
            tk_pop(L, 1);
            return bad(r, manifest, "types: cannot read", path);
        }
        m->names[m->nfiles] = strrchr(m->paths[m->nfiles], '/') ? strrchr(m->paths[m->nfiles], '/') + 1
                                                                 : m->paths[m->nfiles];
        m->nfiles++;
        tk_pop(L, 1);
    }
    {
        /* Its definition's imports resolve from its own package. */
        char real[CLI_MAXPATH];
        if (!cli_realpath(m->paths[0], real, sizeof real) || (m->origin = (char *)malloc(strlen(real) + 2)) == NULL)
            return bad(r, manifest, "types: cannot read", m->paths[0]);
        m->origin[0] = '@';
        strcpy(m->origin + 1, real);
    }
    return 1;
}

/* A dictionary of modules at the top of L, a namespace, or 0: a list's
   entries are numbered and .source(path) is a case value. */
static int isnamespace(tk_State *L)
{
    int named = 0;
    if (tk_type(L, -1) != TK_TTABLE || tk_objlen(L, -1) != 0 || sourcepath(L) != NULL)
        return 0;
    tk_pushnil(L);
    while (tk_next(L, -2)) {
        if (tk_type(L, -2) == TK_TSTRING)
            named = 1;
        tk_pop(L, 1);
    }
    return named;
}

/* The `types:` table at idx of the manifest in dir. */
static int readtypes(Root *r, tk_State *L, int idx, const char *dir, const char *manifest)
{
    tk_pushnil(L);
    while (tk_next(L, idx)) {
        const char *name = tk_type(L, -2) == TK_TSTRING ? tk_tostring(L, -2) : NULL;
        if (name == NULL)
            return bad(r, manifest, "types: each module names a non-empty list of files or .source(path)", NULL);
        if (isnamespace(L)) {
            /* A namespace of modules (docs/language/modules.md#sub-modules). */
            int ns = tk_gettop(L), count = 0;
            HostModule *m;
            tk_pushnil(L);
            while (tk_next(L, ns))
                count++, tk_pop(L, 1);
            if ((m = addmodule(r, manifest, name)) == NULL)
                return 0;
            if ((m->subs = (char **)calloc((size_t)count, sizeof *m->subs)) == NULL)
                return bad(r, manifest, "not enough memory", NULL);
            tk_pushnil(L);
            while (tk_next(L, ns)) {
                char full[CLI_MAXPATH];
                const char *sub = tk_type(L, -2) == TK_TSTRING ? tk_tostring(L, -2) : NULL;
                if (sub == NULL || sub[0] == '\0' || strchr(sub, '.') != NULL)
                    return bad(r, manifest, "types: a namespace's modules have plain names:", name);
                if (isnamespace(L))
                    return bad(r, manifest, "types: namespaces do not nest:", name);
                if (snprintf(full, sizeof full, "%s.%s", name, sub) >= (int)sizeof full)
                    return bad(r, manifest, "types: module name too long:", name);
                if ((m->subs[m->nsubs] = copystr(sub)) == NULL)
                    return bad(r, manifest, "not enough memory", NULL);
                m->nsubs++;
                /* readmodule may grow the list: find the namespace again. */
                if (!readmodule(r, L, dir, manifest, full))
                    return 0;
                m = &r->mods[r->nmods - 1];
                while (strcmp(m->name, name) != 0)
                    m--;
                tk_pop(L, 1);
            }
        } else if (!readmodule(r, L, dir, manifest, name)) {
            return 0;
        }
        tk_pop(L, 1);
    }
    return 1;
}

/* The `dependencies:` list at idx of the manifest in dir. */
static int readdeps(Root *r, tk_State *L, int idx, const char *dir, const char *manifest,
                    char stack[][CLI_MAXPATH], int depth)
{
    int i, n = (int)tk_objlen(L, idx);
    for (i = 1; i <= n; i++) {
        char path[CLI_MAXPATH], real[CLI_MAXPATH];
        const char *kind = NULL, *rel = NULL;
        tk_rawgeti(L, idx, i);
        if (tk_type(L, -1) == TK_TTABLE) {
            size_t rlen = 0;
            tk_rawgeti(L, -1, 1);
            kind = tk_type(L, -1) == TK_TSTRING ? tk_tostring(L, -1) : NULL;
            tk_rawgeti(L, -2, 2);
            rel = tk_type(L, -1) == TK_TSTRING ? tk_tolstring(L, -1, &rlen) : NULL;
            if (rel && (rlen == 0 || memchr(rel, '\0', rlen) != NULL))
                rel = NULL;
            tk_pop(L, 2);
        }
        if (kind == NULL || strcmp(kind, "package") != 0 || rel == NULL || !join(dir, rel, path, sizeof path))
            return bad(r, manifest, "a dependency is a case value such as .package(path: \"../uikit\")", NULL);
        if (!cli_realpath(path, real, sizeof real) || !cli_isdir(real))
            return bad(r, manifest, "no dependency folder", path);
        if (!readpackage(r, real, stack, depth + 1))
            return 0;
        tk_pop(L, 1);
    }
    return 1;
}

static int readpackage(Root *r, const char *dir, char stack[][CLI_MAXPATH], int depth)
{
    char manifest[CLI_MAXPATH];
    size_t len;
    char *src;
    tk_State *L;
    int i, ok = 1, list;
    for (i = 0; i < depth; i++)
        if (strcmp(stack[i], dir) == 0)
            return bad(r, dir, "is in a cycle of package dependencies", NULL);
    /* A package that several dependencies reach is one package
       (docs/toolchain/packages.md#dependencies). */
    for (i = 0; i < r->nread; i++)
        if (strcmp(r->read[i], dir) == 0)
            return 1;
    if (depth == MAXDEPTH || !join(dir, "Package.tork", manifest, sizeof manifest))
        return bad(r, dir, "package dependencies are too deep", NULL);
    {
        char **grown = (char **)realloc(r->read, (size_t)(r->nread + 1) * sizeof *grown);
        if (grown == NULL || (grown[r->nread] = (char *)malloc(strlen(dir) + 1)) == NULL) {
            if (grown != NULL)
                r->read = grown;
            return bad(r, dir, "not enough memory", NULL);
        }
        strcpy(grown[r->nread], dir);
        r->read = grown;
        r->nread++;
    }
    snprintf(stack[depth], CLI_MAXPATH, "%s", dir);
    if ((src = cli_readfile(manifest, &len)) == NULL)
        return bad(r, manifest, "cannot read the manifest", NULL);
    {
        ManifestGuard guard;
        if ((L = cli_manifeststate(package, &guard)) == NULL) {
            free(src);
            return bad(r, manifest, "not enough memory", NULL);
        }
        if (tk_loadstring(L, "@Package.tork", src, len, TK_GLOBALSINDEX) != TK_OK ||
            tk_pcall(L, 0, 0, TK_NOHANDLER) != TK_OK) {
            ok = bad(r, manifest, tk_type(L, -1) == TK_TSTRING ? tk_tostring(L, -1) : "the manifest failed", NULL);
        } else if (tk_getfield(L, TK_REGISTRYINDEX, "Package") != TK_TTABLE) {
            ok = bad(r, manifest, "the manifest does not call Package(name: ...)", NULL);
        } else {
            list = tk_gettop(L);
            tk_rawgeti(L, list, 5);
            if (!tk_isnil(L, -1))
                ok = tk_type(L, -1) == TK_TTABLE ? readtypes(r, L, tk_gettop(L), dir, manifest)
                                                 : bad(r, manifest, "types: must map module names to files", NULL);
            tk_pop(L, 1);
            tk_rawgeti(L, list, 3);
            if (ok && !tk_isnil(L, -1))
                ok = tk_type(L, -1) == TK_TTABLE ? readdeps(r, L, tk_gettop(L), dir, manifest, stack, depth)
                                                 : bad(r, manifest, "dependencies: must be a list", NULL);
        }
        tk_close(L);
    }
    free(src);
    return ok;
}

/* The package of the file chunk names: the nearest folder above it with a
   Package.tork, read once per run. NULL outside a package. */
static Root *rootof(const char *chunk)
{
    char dir[CLI_MAXPATH], real[CLI_MAXPATH], manifest[CLI_MAXPATH];
    char (*stack)[CLI_MAXPATH];
    char *slash;
    Root *r;
    const char *path = chunk[0] == '@' ? chunk + 1 : chunk;
    snprintf(dir, sizeof dir, "%s", path);
    slash = strrchr(dir, '/');
    if (slash != NULL)
        *slash = '\0';
    else
        snprintf(dir, sizeof dir, ".");
    if (!cli_realpath(dir, real, sizeof real))
        return NULL;
    for (;;) {
        if (join(real, "Package.tork", manifest, sizeof manifest) && cli_isfile(manifest))
            break;
        slash = strrchr(real, '/');
        if (slash == NULL || slash == real)
            return NULL;
        *slash = '\0';
    }
    for (r = roots; r != NULL; r = r->next)
        if (strcmp(r->dir, real) == 0)
            return r;
    r = (Root *)calloc(1, sizeof *r);
    stack = (char (*)[CLI_MAXPATH])malloc(MAXDEPTH * sizeof *stack);
    if (r == NULL || stack == NULL) {
        free(r);
        free(stack);
        return NULL;
    }
    snprintf(r->dir, sizeof r->dir, "%s", real);
    readpackage(r, real, stack, 0);
    free(stack);
    r->next = roots;
    roots = r;
    return r;
}

int check_module(const char *from, const char *name, tkt_ModuleSrc *out, const char **error)
{
    Root *r;
    int i;
    *error = NULL;
    if (name[0] == '\0' || tkt_defmodule(name, out))
        return tkt_defmodule(name, out);
    if (from == NULL || (r = rootof(from)) == NULL)
        return 0;
    if (r->error[0] != '\0') {
        *error = r->error;
        return 0;
    }
    for (i = 0; i < r->nmods; i++)
        if (strcmp(r->mods[i].name, name) == 0) {
            HostModule *m = &r->mods[i];
            if (m->subs) {
                out->modules = (const char *const *)m->subs;
                out->nmodules = m->nsubs;
                return 1;
            }
            if (m->chunk) {
                out->source = m->texts[0];
                out->sourcechunk = m->chunk;
                return 1;
            }
            out->origin = m->origin;
            out->types = m->texts[0];
            out->files = (const char *const *)(m->texts + 1);
            out->names = m->names + 1;
            out->nfiles = m->nfiles - 1;
            return 1;
        }
    return 0;
}

void check_clearmodules(void)
{
    while (roots != NULL) {
        Root *r = roots;
        roots = r->next;
        freeroot(r);
    }
}
