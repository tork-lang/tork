/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Packages (docs/toolchain/packages.md, docs/toolchain/build.md): the manifest,
** its targets and products, bundles, `tork build` and `tork new`.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_compile.h"
#include "../cli/cli.h"
#include "../check/check.h"
#include "../aot/aot.h"
#include "../aot/aot_backend.h"
#include "../target/target.h"
#include "symmap.h"

#define MAXT 64      /* targets, and products */
#define MAXD 32      /* dependencies of a target, targets of a product */
#define NAMELEN 128

typedef struct Target {
    char name[NAMELEN];
    int kind;                       /* 'x' executable, 'l' library, 't' test */
    int mode;                       /* 0 = default (.aot), 'a' = .aot, 'h' = .hybrid */
    int ndeps;
    char deps[MAXD][NAMELEN];
} Target;

typedef struct Product {
    char name[NAMELEN];
    int kind;                       /* 'x' or 'l' */
    int n;
    char targets[MAXD][NAMELEN];
} Product;

typedef struct Pkg {
    char name[NAMELEN];
    int nt, np;
    Target t[MAXT];
    Product p[MAXT];
} Pkg;

static Pkg *pkg;

static int fail(const char *fmt, const char *a, const char *b)
{
    fprintf(stderr, "Package.tork: ");
    fprintf(stderr, fmt, a, b);
    fprintf(stderr, "\n");
    return 0;
}

int pkg_here(void)
{
    return cli_isfile("Package.tork");
}

/* ---- The manifest (docs/toolchain/packages.md). ---- */

/* Package(name:products:dependencies:targets:types:): keeps its arguments;
   the tools read dependencies' types (check/modules.c). */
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

/* Copies the string at t[i] into out (up to cap - 1 bytes, no embedded NUL). */
static int strfield(tk_State *L, int t, int i, char *out, size_t cap)
{
    size_t len = 0;
    const char *s;
    tk_rawgeti(L, t, i);
    s = tk_type(L, -1) == TK_TSTRING ? tk_tolstring(L, -1, &len) : NULL;
    if (s == NULL || len == 0 || len >= cap || memchr(s, '\0', len) != NULL) {
        tk_pop(L, 1);
        return 0;
    }
    memcpy(out, s, len + 1);
    tk_pop(L, 1);
    return 1;
}

/* Copies a validated single-segment package/target/product name at t[i] into out. */
static int field(tk_State *L, int t, int i, char *out)
{
    if (!strfield(L, t, i, out, NAMELEN) || !cli_validname(out, strlen(out)))
        return 0;
    return 1;
}

/* The strings of the list t[i] (absent is empty), into names. */
static int names(tk_State *L, int t, int i, char names[][NAMELEN], int *n)
{
    int j, len;
    *n = 0;
    tk_rawgeti(L, t, i);
    if (tk_isnil(L, -1)) {
        tk_pop(L, 1);
        return 1;
    }
    if (!tk_istable(L, -1) || (len = (int)tk_objlen(L, -1)) > MAXD) {
        tk_pop(L, 1);
        return 0;
    }
    for (j = 1; j <= len; j++)
        if (!field(L, tk_gettop(L), j, names[(*n)++])) {
            tk_pop(L, 1);
            return 0;
        }
    tk_pop(L, 1);
    return 1;
}

static Target *findtarget(const char *name)
{
    int i;
    for (i = 0; i < pkg->nt; i++)
        if (strcmp(pkg->t[i].name, name) == 0)
            return &pkg->t[i];
    return NULL;
}

/* A dependency cycle through t: state 1 while visiting, 2 when done. */
static int cyclic(Target *t, char *state)
{
    int i, k;
    if (t == NULL)
        return 0;
    k = (int)(t - pkg->t);
    if (state[k] == 1)
        return 1;
    if (state[k] == 2)
        return 0;
    state[k] = 1;
    for (i = 0; i < t->ndeps; i++)
        if (cyclic(findtarget(t->deps[i]), state))
            return 1;
    state[k] = 2;
    return 0;
}

static const char *targetdir(const Target *t, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s", t->kind == 't' ? "Tests" : "Sources", t->name);
    return out;
}

static int readmanifest(tk_State *L)
{
    char kind[NAMELEN], dir[CLI_MAXPATH];
    int i, n, list;
    size_t len = 0;
    char *src = cli_readfile("Package.tork", &len);
    if (src == NULL)
        return fail("cannot read the manifest%s%s", "", "");
    if (tk_loadstring(L, "@Package.tork", src, len, TK_GLOBALSINDEX) != TK_OK ||
        tk_pcall(L, 0, 0, TK_NOHANDLER) != TK_OK) {
        free(src);
        cli_printerror(L);
        return 0;
    }
    free(src);
    if (tk_getfield(L, TK_REGISTRYINDEX, "Package") != TK_TTABLE)
        return fail("the manifest does not call Package(name: ...)%s%s", "", "");
    list = tk_gettop(L);
    if (!field(L, list, 1, pkg->name))
        return fail("the package name must be a valid single-segment name%s%s", "", "");
    /* Dependencies: packages by path (docs/toolchain/packages.md#dependencies). */
    tk_rawgeti(L, list, 3);
    if (!tk_isnil(L, -1) && !tk_istable(L, -1))
        return fail("the dependencies must be a list%s%s", "", "");
    n = tk_istable(L, -1) ? (int)tk_objlen(L, -1) : 0;
    for (i = 1; i <= n; i++) {
        tk_rawgeti(L, -1, i);
        if (!tk_istable(L, -1) || !field(L, tk_gettop(L), 1, kind) || strcmp(kind, "package") != 0 ||
            !strfield(L, tk_gettop(L), 2, dir, sizeof dir))
            return fail("a dependency is not a case value such as .package(path: \"../uikit\")%s%s", "", "");
        {
            size_t l = strlen(dir);
            if (l + sizeof "/Package.tork" > sizeof dir)
                return fail("dependency path is too long%s%s", "", "");
            snprintf(dir + l, sizeof dir - l, "/Package.tork");
        }
        if (!cli_isfile(dir))
            return fail("dependency %s has no manifest%s", dir, "");
        tk_pop(L, 1);
    }
    tk_pop(L, 1);
    /* Targets; a package of types alone has none. */
    tk_rawgeti(L, list, 4);
    if (!tk_isnil(L, -1) && !tk_istable(L, -1))
        return fail("the targets must be a list%s%s", "", "");
    n = tk_istable(L, -1) ? (int)tk_objlen(L, -1) : 0;
    for (i = 1; i <= n && pkg->nt < MAXT; i++) {
        Target *t = &pkg->t[pkg->nt];
        tk_rawgeti(L, -1, i);
        if (!tk_istable(L, -1) || !field(L, tk_gettop(L), 1, kind) || !field(L, tk_gettop(L), 2, t->name))
            return fail("a target is not a case value such as .library(name: \"X\")%s%s", "", "");
        t->kind = strcmp(kind, "executable") == 0 ? 'x' : strcmp(kind, "library") == 0 ? 'l'
                : strcmp(kind, "test") == 0 ? 't' : 0;
        if (t->kind == 0)
            return fail("unknown target kind .%s (target %s)", kind, t->name);
        {
            int top = tk_gettop(L);
            int mode_slot = 4;
            t->mode = 0;
            t->ndeps = 0;
            tk_rawgeti(L, top, 3);
            if (tk_type(L, -1) == TK_TSTRING) {
                /* dependencies: omitted, slot 3 is mode: .aot | .hybrid */
                tk_pop(L, 1);
                mode_slot = 3;
            } else {
                tk_pop(L, 1);
                if (!names(L, top, 3, t->deps, &t->ndeps))
                    return fail("the dependencies of target %s must be a list of names%s", t->name, "");
            }
            tk_rawgeti(L, top, mode_slot);
            if (!tk_isnil(L, -1)) {
                char mstr[NAMELEN];
                tk_pop(L, 1);
                if (!strfield(L, top, mode_slot, mstr, sizeof mstr))
                    return fail("target %s mode must be .aot or .hybrid%s", t->name, "");
                if (strcmp(mstr, "aot") == 0)
                    t->mode = 'a';
                else if (strcmp(mstr, "hybrid") == 0)
                    t->mode = 'h';
                else
                    return fail("unknown target mode .%s (target %s; expected .aot or .hybrid)", mstr, t->name);
            } else {
                tk_pop(L, 1);
            }
        }
        if (findtarget(t->name) != NULL)
            return fail("two targets are named %s%s", t->name, "");
        pkg->nt++;
        tk_pop(L, 1);
        if (!cli_isdir(targetdir(t, dir, sizeof dir)))
            return fail("target %s has no folder %s", t->name, dir);
        if (t->kind == 'x') {
            size_t l = strlen(dir);
            snprintf(dir + l, sizeof dir - l, "/main.tork");
            if (!cli_isfile(dir))
                return fail("executable target %s has no %s", t->name, dir);
        }
    }
    tk_pop(L, 1);
    for (i = 0; i < pkg->nt; i++) {
        int j;
        for (j = 0; j < pkg->t[i].ndeps; j++) {
            Target *d = findtarget(pkg->t[i].deps[j]);
            if (d == NULL)
                return fail("target %s depends on %s, which is not a target", pkg->t[i].name, pkg->t[i].deps[j]);
            if (d->kind != 'l')
                return fail("target %s depends on %s, which is not a library", pkg->t[i].name, d->name);
        }
    }
    for (i = 0; i < pkg->nt; i++) {
        char state[MAXT] = {0};
        if (cyclic(&pkg->t[i], state))
            return fail("target %s is in a dependency cycle%s", pkg->t[i].name, "");
    }
    /* Products. */
    tk_rawgeti(L, list, 2);
    if (!tk_isnil(L, -1) && !tk_istable(L, -1))
        return fail("the products must be a list%s%s", "", "");
    n = tk_istable(L, -1) ? (int)tk_objlen(L, -1) : 0;
    for (i = 1; i <= n && pkg->np < MAXT; i++) {
        Product *p = &pkg->p[pkg->np++];
        int j;
        tk_rawgeti(L, -1, i);
        if (!tk_istable(L, -1) || !field(L, tk_gettop(L), 1, kind) || !field(L, tk_gettop(L), 2, p->name) ||
            !names(L, tk_gettop(L), 3, p->targets, &p->n) || p->n == 0)
            return fail("a product is not a case value such as .executable(name: \"x\", targets: [\"x\"])%s%s",
                        "", "");
        p->kind = strcmp(kind, "executable") == 0 ? 'x' : strcmp(kind, "library") == 0 ? 'l' : 0;
        if (p->kind == 0)
            return fail("unknown product kind .%s (product %s)", kind, p->name);
        if (p->kind == 'x' && p->n != 1)
            return fail("executable product %s must name one target%s", p->name, "");
        for (j = 0; j < p->n; j++) {
            Target *t = findtarget(p->targets[j]);
            if (t == NULL)
                return fail("product %s names %s, which is not a target", p->name, p->targets[j]);
            if ((p->kind == 'x') != (t->kind == 'x') || t->kind == 't')
                return fail("product %s cannot be made from target %s", p->name, t->name);
        }
        tk_pop(L, 1);
    }
    return 1;
}

/* Reads the manifest once, in a state with the standard library only and
   no require (docs/toolchain/packages.md). */
static int load(void)
{
    static int status = -1;
    ManifestGuard guard;
    tk_State *L;
    if (status >= 0)
        return status;
    pkg = (Pkg *)calloc(1, sizeof *pkg);
    L = cli_manifeststate(package, &guard);
    if (pkg == NULL || L == NULL) {
        fprintf(stderr, "tork: not enough memory\n");
        exit(1);
    }
    status = readmanifest(L);
    tk_close(L);
    return status;
}

int pkg_isproduct(const char *name)
{
    int i;
    if (!load())
        return 0;
    for (i = 0; i < pkg->np; i++)
        if (strcmp(pkg->p[i].name, name) == 0)
            return 1;
    return 0;
}

/* ---- Bundles (docs/toolchain/build.md). ---- */

/* Every .tork file under dir, in name order, appended to files. With top,
   only the folder's own files. */
static void tokfiles_d(const char *dir, int top, char ***files, int *n, int *cap, int depth)
{
    int i, m;
    char **names;
    if (depth > 64)
        return;
    names = cli_listdir(dir, &m);
    for (i = 0; names && i < m; i++) {
        char path[CLI_MAXPATH];
        if (snprintf(path, sizeof path, "%s/%s", dir, names[i]) >= (int)sizeof path)
            continue;
        if (cli_isdir(path)) {
            if (!top && names[i][0] != '.')
                tokfiles_d(path, 0, files, n, cap, depth + 1);
        } else if (cli_endswith(names[i], ".tork")) {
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
    }
    if (names)
        cli_freelist(names, m);
}

static void tokfiles(const char *dir, int top, char ***files, int *n, int *cap)
{
    tokfiles_d(dir, top, files, n, cap, 0);
}

typedef struct BuildOpt {
    int carray, level, strip;
    int has_profile, encrypt;
    int mangle;              /* 0: off, 1: safe, 2: strict */
    uint64_t profile_seed;
    const char *symmap_path;
    const char *profile_out;
    const char *keep_symbols;
} BuildOpt;

/* ---- Stripped bundle path map (docs/toolchain/build.md). ---- */

typedef struct StripFile {
    char *orig;    /* "Sources/GreetCore/greeting.tork" */
    char *mod;     /* "Sources/GreetCore/greeting" */
    char id[32];   /* "m0" */
} StripFile;

typedef struct StripLib {
    char *orig;
    char id[32];
    int keep;
} StripLib;

typedef struct StripAlias {
    char *key;     /* lowercase alias name */
    char *path;    /* package-relative path */
} StripAlias;

typedef struct StripMap {
    StripFile *files;
    int nfiles, capfiles;
    StripLib *libs;
    int nlibs, caplibs;
    StripAlias *aliases;
    int naliases, capaliases;
    const char *curdir;
    int ok;
} StripMap;

static void stripmap_free(StripMap *sm)
{
    int i;
    for (i = 0; i < sm->nfiles; i++) {
        free(sm->files[i].orig);
        free(sm->files[i].mod);
    }
    free(sm->files);
    for (i = 0; i < sm->nlibs; i++)
        free(sm->libs[i].orig);
    free(sm->libs);
    for (i = 0; i < sm->naliases; i++) {
        free(sm->aliases[i].key);
        free(sm->aliases[i].path);
    }
    free(sm->aliases);
}

static const char *stripmap_addfile(StripMap *sm, const char *path)
{
    int i;
    size_t l;
    StripFile *f;
    for (i = 0; i < sm->nfiles; i++)
        if (strcmp(sm->files[i].orig, path) == 0)
            return sm->files[i].id;
    if (sm->nfiles == sm->capfiles) {
        sm->capfiles = sm->capfiles ? sm->capfiles * 2 : 16;
        sm->files = (StripFile *)realloc(sm->files, (size_t)sm->capfiles * sizeof *sm->files);
        if (sm->files == NULL)
            exit(1);
    }
    f = &sm->files[sm->nfiles];
    l = strlen(path);
    f->orig = (char *)malloc(l + 1);
    f->mod = (char *)malloc(l + 1);
    if (!f->orig || !f->mod)
        exit(1);
    memcpy(f->orig, path, l + 1);
    if (l >= 5 && memcmp(path + l - 5, ".tork", 5) == 0) {
        memcpy(f->mod, path, l - 5);
        f->mod[l - 5] = 0;
    } else {
        memcpy(f->mod, path, l + 1);
    }
    snprintf(f->id, sizeof f->id, "m%d", sm->nfiles);
    sm->nfiles++;
    return f->id;
}

static const char *stripmap_addlib(StripMap *sm, const char *name, int keep)
{
    int i;
    StripLib *lb;
    for (i = 0; i < sm->nlibs; i++)
        if (strcmp(sm->libs[i].orig, name) == 0) {
            if (keep) {
                sm->libs[i].keep = 1;
                snprintf(sm->libs[i].id, sizeof sm->libs[i].id, "%s", name);
            }
            return sm->libs[i].id;
        }
    if (sm->nlibs == sm->caplibs) {
        sm->caplibs = sm->caplibs ? sm->caplibs * 2 : 8;
        sm->libs = (StripLib *)realloc(sm->libs, (size_t)sm->caplibs * sizeof *sm->libs);
        if (sm->libs == NULL)
            exit(1);
    }
    lb = &sm->libs[sm->nlibs];
    lb->orig = (char *)malloc(strlen(name) + 1);
    if (!lb->orig)
        exit(1);
    strcpy(lb->orig, name);
    lb->keep = keep;
    if (keep)
        snprintf(lb->id, sizeof lb->id, "%s", name);
    else
        snprintf(lb->id, sizeof lb->id, "l%d", sm->nlibs);
    sm->nlibs++;
    return lb->id;
}

static void stripmap_alias(void *ud, const char *name, const char *value)
{
    StripMap *sm = (StripMap *)ud;
    char path[CLI_MAXPATH];
    const char *v = value;
    size_t i, l;
    StripAlias *al;
    while (strncmp(v, "./", 2) == 0)
        v += 2;
    snprintf(path, sizeof path, "%s", v);
    if (path[0] == '/' || strncmp(path, "..", 2) == 0 || strstr(path, "/..") != NULL) {
        fprintf(stderr, ".torkrc: alias %s leaves the package (%s)\n", name, value);
        sm->ok = 0;
        return;
    }
    if (strcmp(path, ".") == 0)
        path[0] = 0;
    if (sm->naliases == sm->capaliases) {
        sm->capaliases = sm->capaliases ? sm->capaliases * 2 : 8;
        sm->aliases = (StripAlias *)realloc(sm->aliases, (size_t)sm->capaliases * sizeof *sm->aliases);
        if (!sm->aliases)
            exit(1);
    }
    al = &sm->aliases[sm->naliases++];
    l = strlen(name);
    al->key = (char *)malloc(l + 1);
    al->path = (char *)malloc(strlen(path) + 1);
    if (!al->key || !al->path)
        exit(1);
    for (i = 0; i < l; i++)
        al->key[i] = (char)(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]);
    al->key[l] = 0;
    strcpy(al->path, path);
}

static int normrel(char *path)
{
    char out[CLI_MAXPATH];
    size_t o = 0;
    const char *p = path;
    while (*p) {
        const char *s;
        size_t l;
        while (*p == '/')
            p++;
        if (!*p)
            break;
        s = p;
        while (*p && *p != '/')
            p++;
        l = (size_t)(p - s);
        if (l == 1 && s[0] == '.')
            continue;
        if (l == 2 && s[0] == '.' && s[1] == '.') {
            if (o == 0)
                return 0;
            while (o > 0 && out[o - 1] != '/')
                o--;
            if (o > 0)
                o--;
            continue;
        }
        if (o + l + 2 > sizeof out)
            return 0;
        if (o)
            out[o++] = '/';
        memcpy(out + o, s, l);
        o += l;
    }
    out[o] = 0;
    memcpy(path, out, o + 1);
    return 1;
}

static const char *stripmap_findmod(const StripMap *sm, const char *mod)
{
    int i;
    char init[CLI_MAXPATH];
    for (i = 0; i < sm->nfiles; i++)
        if (strcmp(sm->files[i].mod, mod) == 0)
            return sm->files[i].id;
    if (snprintf(init, sizeof init, "%s%sinit", mod, mod[0] ? "/" : "") >= (int)sizeof init)
        return NULL;
    for (i = 0; i < sm->nfiles; i++)
        if (strcmp(sm->files[i].mod, init) == 0)
            return sm->files[i].id;
    return NULL;
}

static const char *stripmap_resolve(void *ud, const char *raw)
{
    StripMap *sm = (StripMap *)ud;
    char target[CLI_MAXPATH];
    int i;
    if (strncmp(raw, "./", 2) == 0 || strncmp(raw, "../", 3) == 0) {
        if (snprintf(target, sizeof target, "%s%s%s", sm->curdir ? sm->curdir : "",
                     (sm->curdir && sm->curdir[0]) ? "/" : "", raw) >= (int)sizeof target)
            return NULL;
        if (normrel(target))
            return stripmap_findmod(sm, target);
        return NULL;
    }
    if (raw[0] == '@') {
        const char *e = strchr(raw, '/');
        size_t nl = e ? (size_t)(e - raw - 1) : strlen(raw + 1), j;
        char key[NAMELEN];
        if (nl < sizeof key) {
            for (j = 0; j < nl; j++)
                key[j] = (char)(raw[1 + j] >= 'A' && raw[1 + j] <= 'Z' ? raw[1 + j] + 32 : raw[1 + j]);
            key[nl] = 0;
            for (i = 0; i < sm->naliases; i++) {
                if (strcmp(sm->aliases[i].key, key) == 0) {
                    if (snprintf(target, sizeof target, "%s%s", sm->aliases[i].path, e ? e : "") >= (int)sizeof target)
                        return NULL;
                    if (normrel(target))
                        return stripmap_findmod(sm, target);
                    return NULL;
                }
            }
        }
        return NULL;
    }
    for (i = 0; i < sm->nlibs; i++)
        if (strcmp(sm->libs[i].orig, raw) == 0)
            return sm->libs[i].keep ? NULL : sm->libs[i].id;
    return NULL;
}

typedef struct MangledFile {
    char *path;
    char *chunk;
    char *src;
    size_t len;
} MangledFile;

typedef struct MangledSet {
    MangledFile *files;
    int n;
    SymMap *sym;
} MangledSet;

static void mangled_free(MangledSet *ms)
{
    int i;
    for (i = 0; i < ms->n; i++) {
        free(ms->files[i].path);
        free(ms->files[i].chunk);
        free(ms->files[i].src);
    }
    free(ms->files);
    ms->files = NULL;
    ms->n = 0;
}

static char **read_keep_file(const char *path, int *out_n)
{
    size_t len = 0;
    char *text, *p, *end;
    char **list = NULL;
    int n = 0, cap = 0;
    *out_n = 0;
    if (path == NULL)
        return NULL;
    text = cli_readfile(path, &len);
    if (text == NULL) {
        fprintf(stderr, "tork: cannot read keep-symbols file %s\n", path);
        *out_n = -1;
        return NULL;
    }
    p = text;
    end = text + len;
    while (p < end) {
        char *nl = (char *)memchr(p, '\n', (size_t)(end - p));
        char *le = nl ? nl : end;
        char *hash = (char *)memchr(p, '#', (size_t)(le - p));
        char *s = p, *e = hash ? hash : le;
        while (s < e && (*s == ' ' || *s == '\t' || *s == '\r'))
            s++;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
            e--;
        if (e > s) {
            if (n + 1 >= cap) {
                cap = cap ? cap * 2 : 16;
                list = (char **)realloc(list, (size_t)cap * sizeof(char *));
                if (!list)
                    exit(1);
            }
            list[n] = (char *)malloc((size_t)(e - s) + 1);
            if (!list[n])
                exit(1);
            memcpy(list[n], s, (size_t)(e - s));
            list[n][e - s] = 0;
            n++;
        }
        p = nl ? nl + 1 : end;
    }
    free(text);
    if (list)
        list[n] = NULL;
    *out_n = n;
    return list;
}

static void on_mangled_file(void *ud, const char *chunkname, const char *src, size_t len)
{
    MangledSet *ms = (MangledSet *)ud;
    int i;
    for (i = 0; i < ms->n; i++) {
        if (strcmp(ms->files[i].chunk, chunkname) == 0) {
            free(ms->files[i].src);
            ms->files[i].src = (char *)malloc(len + 1);
            if (!ms->files[i].src)
                exit(1);
            memcpy(ms->files[i].src, src, len);
            ms->files[i].src[len] = 0;
            ms->files[i].len = len;
            return;
        }
    }
}

static void on_mangled_sym(void *ud, const char *mangled, const char *orig)
{
    MangledSet *ms = (MangledSet *)ud;
    if (ms->sym && ms->sym->active)
        symmap_add_symbol(ms->sym, mangled, orig);
}

typedef struct MangleLib {
    char *name;
    int nfiles;
    char **srcs;
    char **names;
    char *single_chunk;
} MangleLib;

typedef struct MangleHost {
    MangleLib *libs;
    int nlibs;
} MangleHost;

static void mangle_host_free(MangleHost *mh)
{
    int i, j;
    for (i = 0; i < mh->nlibs; i++) {
        free(mh->libs[i].name);
        free(mh->libs[i].single_chunk);
        for (j = 0; j < mh->libs[i].nfiles; j++) {
            free(mh->libs[i].srcs[j]);
            free(mh->libs[i].names[j]);
        }
        free(mh->libs[i].srcs);
        free(mh->libs[i].names);
    }
    free(mh->libs);
}

static int mangle_host_load(void *ud, const char *from, const char *path,
                            char **src, size_t *len, char **chunkname)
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
    if (resolved == -2)
        return TKT_LOAD_DYNAMIC;
    if (resolved != 1)
        return 0;
    if (src) {
        *src = cli_readfile(file, len);
        if (*src == NULL)
            return 0;
    }
    *chunkname = (char *)malloc(strlen(file) + 2);
    if (*chunkname == NULL) {
        if (src) { free(*src); *src = NULL; }
        return 0;
    }
    (*chunkname)[0] = '@';
    strcpy(*chunkname + 1, file);
    return 1;
}

static int mangle_host_module(void *ud, const char *from, const char *name, tkt_ModuleSrc *out)
{
    MangleHost *mh = (MangleHost *)ud;
    const char *error = NULL;
    int i;
    for (i = 0; i < mh->nlibs; i++) {
        if (strcmp(mh->libs[i].name, name) == 0 && mh->libs[i].nfiles > 0) {
            if (mh->libs[i].nfiles == 1 && mh->libs[i].single_chunk) {
                out->source = mh->libs[i].srcs[0];
                out->sourcechunk = mh->libs[i].single_chunk;
            } else {
                out->files = (const char *const *)mh->libs[i].srcs;
                out->names = (const char *const *)mh->libs[i].names;
                out->nfiles = mh->libs[i].nfiles;
            }
            return 1;
        }
    }
    return check_module(from, name, out, &error);
}

static int run_mangle(MangledSet *ms, const char *const *paths, int npaths,
                      const char *const *entry_paths, int nentry, int keep_exports,
                      const BuildOpt *bopt, SymMap *sym)
{
    tkt_Checker *K = NULL;
    tkt_CheckHost host;
    MangleHost mh;
    tkt_MangleOpt mopt;
    const char **chunks = NULL, **echunks = NULL;
    char **keep = NULL;
    int nkeep = 0, i, ok = 0;
    char err[512];
    memset(ms, 0, sizeof *ms);
    memset(&mh, 0, sizeof mh);
    ms->sym = sym;
    if (bopt->keep_symbols) {
        keep = read_keep_file(bopt->keep_symbols, &nkeep);
        if (nkeep < 0)
            return 0;
    }
    /* Register all library targets of the current package for cross-target type resolution. */
    if (pkg != NULL) {
        mh.libs = (MangleLib *)calloc((size_t)pkg->nt + 1, sizeof(MangleLib));
        if (!mh.libs)
            exit(1);
        for (i = 0; i < pkg->nt; i++) {
            Target *t = &pkg->t[i];
            char dir[CLI_MAXPATH];
            char **lfiles = NULL;
            int nl = 0, lcap = 0, j;
            MangleLib *ml;
            if (t->kind != 'l')
                continue;
            tokfiles(targetdir(t, dir, sizeof dir), 1, &lfiles, &nl, &lcap);
            if (nl == 0) {
                cli_freelist(lfiles, nl);
                continue;
            }
            ml = &mh.libs[mh.nlibs++];
            ml->name = (char *)malloc(strlen(t->name) + 1);
            ml->srcs = (char **)calloc((size_t)nl, sizeof(char *));
            ml->names = (char **)calloc((size_t)nl, sizeof(char *));
            if (!ml->name || !ml->srcs || !ml->names)
                exit(1);
            strcpy(ml->name, t->name);
            for (j = 0; j < nl; j++) {
                size_t flen = 0;
                char *fsrc = cli_readfile(lfiles[j], &flen);
                if (!fsrc) {
                    cli_freelist(lfiles, nl);
                    goto done;
                }
                ml->srcs[ml->nfiles] = fsrc;
                ml->names[ml->nfiles] = (char *)malloc(strlen(lfiles[j]) + 1);
                if (!ml->names[ml->nfiles])
                    exit(1);
                strcpy(ml->names[ml->nfiles], lfiles[j]);
                ml->nfiles++;
            }
            if (ml->nfiles == 1) {
                char real[CLI_MAXPATH], ch[CLI_MAXPATH + 2];
                if (cli_realpath(lfiles[0], real, sizeof real))
                    snprintf(ch, sizeof ch, "@%s", real);
                else
                    snprintf(ch, sizeof ch, "@%s", lfiles[0]);
                ml->single_chunk = (char *)malloc(strlen(ch) + 1);
                if (!ml->single_chunk)
                    exit(1);
                strcpy(ml->single_chunk, ch);
            }
            cli_freelist(lfiles, nl);
        }
    }
    ms->files = (MangledFile *)calloc((size_t)npaths, sizeof(MangledFile));
    chunks = (const char **)calloc((size_t)npaths, sizeof(const char *));
    if (nentry > 0)
        echunks = (const char **)calloc((size_t)nentry + 1, sizeof(const char *));
    if (!ms->files || !chunks || (nentry > 0 && !echunks))
        exit(1);
    memset(&host, 0, sizeof host);
    host.load = mangle_host_load;
    host.module = mangle_host_module;
    host.environment = check_environment;
    host.ud = &mh;
    host.record = 1;
    K = tkt_checker(&host);
    if (K == NULL) {
        fprintf(stderr, "tork: out of memory starting checker for --mangle\n");
        goto done;
    }
    for (i = 0; i < npaths; i++) {
        char real[CLI_MAXPATH], chunk[CLI_MAXPATH + 2];
        size_t len = 0;
        char *src = cli_readfile(paths[i], &len);
        if (src == NULL) {
            fprintf(stderr, "tork: cannot read %s\n", paths[i]);
            goto done;
        }
        if (cli_realpath(paths[i], real, sizeof real))
            snprintf(chunk, sizeof chunk, "@%s", real);
        else
            snprintf(chunk, sizeof chunk, "@%s", paths[i]);
        ms->files[i].path = (char *)malloc(strlen(paths[i]) + 1);
        ms->files[i].chunk = (char *)malloc(strlen(chunk) + 1);
        if (!ms->files[i].path || !ms->files[i].chunk)
            exit(1);
        strcpy(ms->files[i].path, paths[i]);
        strcpy(ms->files[i].chunk, chunk);
        chunks[i] = ms->files[i].chunk;
        ms->n++;
        if (tkt_check(K, src, len, chunk) < 0) {
            fprintf(stderr, "tork: checker failed on %s: %s\n", paths[i],
                    tkt_operationmessage(tkt_operationerror(K)));
            free(src);
            goto done;
        }
        free(src);
    }
    for (i = 0; i < nentry; i++) {
        char real[CLI_MAXPATH], chunk[CLI_MAXPATH + 2];
        if (cli_realpath(entry_paths[i], real, sizeof real))
            snprintf(chunk, sizeof chunk, "@%s", real);
        else
            snprintf(chunk, sizeof chunk, "@%s", entry_paths[i]);
        echunks[i] = (char *)malloc(strlen(chunk) + 1);
        if (!echunks[i])
            exit(1);
        strcpy((char *)echunks[i], chunk);
    }
    if (echunks)
        echunks[nentry] = NULL;
    memset(&mopt, 0, sizeof mopt);
    mopt.strict = (bopt->mangle == 2);
    mopt.seed = bopt->has_profile ? bopt->profile_seed : 0;
    mopt.keep = (const char *const *)keep;
    mopt.keep_exports = keep_exports;
    mopt.entry_chunks = echunks;
    err[0] = 0;
    if (!tkt_mangle(K, chunks, npaths, &mopt, on_mangled_file, on_mangled_sym, ms, err, sizeof err)) {
        fprintf(stderr, "tork build: %s\n", err[0] ? err : "mangling failed");
        goto done;
    }
    ok = 1;
done:
    if (K)
        tkt_checkerfree(K);
    mangle_host_free(&mh);
    if (echunks) {
        for (i = 0; i < nentry; i++)
            free((char *)echunks[i]);
        free(echunks);
    }
    free(chunks);
    if (keep) {
        for (i = 0; i < nkeep; i++)
            free(keep[i]);
        free(keep);
    }
    if (!ok)
        mangled_free(ms);
    return ok;
}

static const MangledFile *mangled_find(const MangledSet *ms, const char *path)
{
    int i;
    if (ms == NULL)
        return NULL;
    for (i = 0; i < ms->n; i++)
        if (strcmp(ms->files[i].path, path) == 0 && ms->files[i].src != NULL)
            return &ms->files[i];
    return NULL;
}

static int addfile_ex(Buf *b, const char *path, const char *modid, const BuildOpt *bopt,
                      StripMap *sm, const MangledSet *ms, SymMap *sym, int *count)
{
    size_t len, size;
    char chunk[CLI_MAXPATH + 1], dir[CLI_MAXPATH], *bc;
    const MangledFile *mf = mangled_find(ms, path);
    char *owned_src = NULL;
    const char *src;
    tkc_Options opt;
    const char *slash;
    if (mf) {
        src = mf->src;
        len = mf->len;
    } else {
        owned_src = cli_readfile(path, &len);
        if (owned_src == NULL) {
            fprintf(stderr, "tork: cannot read %s\n", path);
            return 0;
        }
        src = owned_src;
    }
    memset(&opt, 0, sizeof opt);
    opt.optimize = bopt ? bopt->level : 1;
    opt.debuginfo = 1;
    opt.check_contracts = cli_checkcontracts;
    if (sm) {
        slash = strrchr(path, '/');
        if (slash && (size_t)(slash - path) < sizeof dir) {
            memcpy(dir, path, (size_t)(slash - path));
            dir[slash - path] = 0;
        } else {
            dir[0] = 0;
        }
        sm->curdir = dir;
        opt.importpath = stripmap_resolve;
        opt.importpathud = sm;
    }
    snprintf(chunk, sizeof chunk, "@%s", path);
    if (bopt && bopt->strip) {
        if (sym && sym->active) {
            size_t dsize = 0;
            char *dbc;
            opt.strip = 0;
            dbc = tkc_compile(src, len, chunk, &opt, &dsize);
            if (dbc == NULL || dsize == 0 || dbc[0] == 0) {
                fprintf(stderr, "%.*s\n", dbc && dsize > 1 ? (int)dsize - 1 : 19,
                        dbc && dsize > 1 ? dbc + 1 : "not enough memory");
                tkc_free(dbc);
                free(owned_src);
                return 0;
            }
            symmap_add_module(sym, modid ? modid : path, path);
            symmap_add_chunk(sym, modid ? modid : path, dbc, dsize);
            tkc_free(dbc);
        }
        opt.strip = 1;
    }
    bc = tkc_compile(src, len, chunk, &opt, &size);
    free(owned_src);
    if (bc == NULL || size == 0 || bc[0] == 0) {
        fprintf(stderr, "%.*s\n", bc && size > 1 ? (int)size - 1 : 19, bc && size > 1 ? bc + 1 : "not enough memory");
        tkc_free(bc);
        return 0;
    }
    if (bopt && bopt->strip && modid) {
        buf_add(b, "F", 1);
        buf_str(b, modid);
    } else {
        buf_add(b, "f", 1);
        buf_str(b, path);
    }
    buf_u32(b, size);
    buf_add(b, bc, size);
    tkc_free(bc);
    (*count)++;
    return 1;
}

static void addtarget(Target *t, char *in)
{
    int i;
    if (in[t - pkg->t])
        return;
    in[t - pkg->t] = 1;
    for (i = 0; i < t->ndeps; i++)
        addtarget(findtarget(t->deps[i]), in);
}

typedef struct Aliases {
    Buf *b;
    int *count, ok;
} Aliases;

/* An alias of the root .torkrc, as a path from the package root. */
static void alias(void *ud, const char *name, const char *value)
{
    Aliases *a = (Aliases *)ud;
    char path[CLI_MAXPATH];
    const char *v = value;
    while (strncmp(v, "./", 2) == 0)
        v += 2;
    snprintf(path, sizeof path, "%s", v);
    if (path[0] == '/' || strncmp(path, "..", 2) == 0 || strstr(path, "/..") != NULL) {
        fprintf(stderr, ".torkrc: alias %s leaves the package (%s)\n", name, value);
        a->ok = 0;
        return;
    }
    if (strcmp(path, ".") == 0)
        path[0] = 0;
    buf_add(a->b, "a", 1);
    buf_str(a->b, name);
    buf_str(a->b, path);
    (*a->count)++;
}

static int pkg_bundle_ex(const char *name, const char *testfile, const BuildOpt *bopt,
                         SymMap *sym, Buf *out, char *product, size_t cap)
{
    Product *p = NULL;
    char in[MAXT] = {0}, dir[CLI_MAXPATH];
    int i, j, count = 0;
    int strip = bopt && bopt->strip && testfile == NULL;
    int mangle = bopt && bopt->mangle && testfile == NULL;
    Buf body = {0};
    Aliases al;
    StripMap sm;
    MangledSet ms;
    memset(&sm, 0, sizeof sm);
    memset(&ms, 0, sizeof ms);
    sm.ok = 1;
    if (!load())
        return 0;
    if (testfile == NULL) {
        for (i = 0; i < pkg->np; i++) {
            if (name ? strcmp(pkg->p[i].name, name) == 0 : pkg->p[i].kind == 'x') {
                if (p != NULL && name == NULL) {
                    fprintf(stderr, "tork: the package has several executable products; name one\n");
                    return 0;
                }
                p = &pkg->p[i];
            }
        }
        if (p == NULL) {
            if (name)
                fprintf(stderr, "tork: the package has no product named %s\n", name);
            else
                fprintf(stderr, "tork: the package has no executable product\n");
            return 0;
        }
        snprintf(product, cap, "%s", p->name);
        for (i = 0; i < p->n; i++)
            addtarget(findtarget(p->targets[i]), in);
    } else {
        for (i = 0; i < pkg->nt; i++)
            in[i] = 1;
        snprintf(product, cap, "%s", pkg->name);
    }
    /* When stripping, pre-collect every file, library and alias to assign opaque IDs. */
    if (strip) {
        for (i = 0; i < pkg->nt; i++) {
            Target *t = &pkg->t[i];
            char **files = NULL;
            int n = 0, fcap = 0;
            if (!in[i])
                continue;
            tokfiles(targetdir(t, dir, sizeof dir), 0, &files, &n, &fcap);
            for (j = 0; j < n; j++)
                stripmap_addfile(&sm, files[j]);
            cli_freelist(files, n);
            if (t->kind == 'l') {
                int keep = (p->kind == 'l' && strcmp(t->name, p->targets[0]) == 0);
                stripmap_addlib(&sm, t->name, keep);
            }
        }
        cli_rcaliases(".", stripmap_alias, &sm);
        if (!sm.ok) {
            stripmap_free(&sm);
            return 0;
        }
    }
    /* When mangling, run whole-program checker + rewrite across all product files. */
    if (mangle) {
        char **allfiles = NULL, **entryfiles = NULL;
        int nall = 0, capall = 0, nentry = 0, capentry = 0, ok;
        for (i = 0; i < pkg->nt; i++) {
            Target *t = &pkg->t[i];
            if (!in[i])
                continue;
            tokfiles(targetdir(t, dir, sizeof dir), 0, &allfiles, &nall, &capall);
            if (p->kind == 'l' && strcmp(t->name, p->targets[0]) == 0)
                tokfiles(dir, 1, &entryfiles, &nentry, &capentry);
        }
        ok = run_mangle(&ms, (const char *const *)allfiles, nall,
                        (const char *const *)entryfiles, nentry, p->kind == 'l', bopt, sym);
        cli_freelist(allfiles, nall);
        cli_freelist(entryfiles, nentry);
        if (!ok) {
            stripmap_free(&sm);
            return 0;
        }
    }
    /* The entry first. */
    buf_add(&body, "e", 1);
    if (testfile) {
        buf_add(&body, "f", 1);
        buf_str(&body, testfile);
    } else if (p->kind == 'x') {
        snprintf(dir, sizeof dir, "Sources/%s/main.tork", p->targets[0]);
        if (strip) {
            buf_add(&body, "F", 1);
            buf_str(&body, stripmap_addfile(&sm, dir));
        } else {
            buf_add(&body, "f", 1);
            buf_str(&body, dir);
        }
    } else {
        buf_add(&body, "l", 1);
        buf_str(&body, p->targets[0]);
    }
    count++;
    for (i = 0; i < pkg->nt; i++) {
        Target *t = &pkg->t[i];
        char **files = NULL;
        int n = 0, fcap = 0, ok = 1;
        if (!in[i])
            continue;
        tokfiles(targetdir(t, dir, sizeof dir), 0, &files, &n, &fcap);
        for (j = 0; j < n && ok; j++) {
            const char *modid = strip ? stripmap_addfile(&sm, files[j]) : NULL;
            ok = addfile_ex(&body, files[j], modid, bopt, strip ? &sm : NULL, mangle ? &ms : NULL, sym, &count);
        }
        cli_freelist(files, n);
        if (!ok) {
            buf_free(&body);
            stripmap_free(&sm);
            mangled_free(&ms);
            return 0;
        }
        if (t->kind == 'l') {
            files = NULL;
            n = fcap = 0;
            tokfiles(dir, 1, &files, &n, &fcap);
            if (strip) {
                const char *libid = stripmap_addlib(&sm, t->name, 0);
                if (sym && sym->active)
                    symmap_add_module(sym, libid, t->name);
                buf_add(&body, "L", 1);
                buf_str(&body, libid);
                buf_u32(&body, (size_t)n);
                for (j = 0; j < n; j++)
                    buf_str(&body, stripmap_addfile(&sm, files[j]));
            } else {
                buf_add(&body, "l", 1);
                buf_str(&body, t->name);
                buf_u32(&body, (size_t)n);
                for (j = 0; j < n; j++)
                    buf_str(&body, files[j]);
            }
            cli_freelist(files, n);
            count++;
        }
    }
    if (testfile && strncmp(testfile, "Benchmarks/", 11) == 0 &&
        !addfile_ex(&body, testfile, NULL, bopt, NULL, NULL, sym, &count)) {
        buf_free(&body);
        stripmap_free(&sm);
        mangled_free(&ms);
        return 0;
    }
    if (!strip) {
        al.b = &body;
        al.count = &count;
        al.ok = 1;
        cli_rcaliases(".", alias, &al);
        if (!al.ok) {
            buf_free(&body);
            stripmap_free(&sm);
            mangled_free(&ms);
            return 0;
        }
    }
    stripmap_free(&sm);
    mangled_free(&ms);
    buf_add(out, "TKBN\1", 5);
    buf_u32(out, (size_t)count);
    buf_add(out, body.p, body.n);
    buf_free(&body);
    return 1;
}

int pkg_bundle(const char *name, const char *testfile, Buf *out, char *product, size_t cap)
{
    return pkg_bundle_ex(name, testfile, NULL, NULL, out, product, cap);
}

char **pkg_testfiles(int testfiles, int *n)
{
    char **files = NULL, dir[CLI_MAXPATH];
    int i, cap = 0;
    *n = 0;
    if (!load())
        return NULL;
    if (!testfiles) {
        tokfiles("Benchmarks", 0, &files, n, &cap);
    } else {
        for (i = 0; i < pkg->nt; i++)
            if (pkg->t[i].kind == 't')
                tokfiles(targetdir(&pkg->t[i], dir, sizeof dir), 0, &files, n, &cap);
    }
    if (files == NULL)
        files = (char **)malloc(sizeof *files);
    return files;
}

char **pkg_libraries(int *n)
{
    char **names;
    int i;
    *n = 0;
    if (!load())
        return NULL;
    names = (char **)malloc((size_t)(pkg->nt + 1) * sizeof *names);
    if (names == NULL)
        return NULL;
    for (i = 0; i < pkg->nt; i++)
        if (pkg->t[i].kind == 'l') {
            names[*n] = (char *)malloc(strlen(pkg->t[i].name) + 1);
            if (names[*n])
                strcpy(names[(*n)++], pkg->t[i].name);
        }
    return names;
}

char **pkg_libraryfiles(const char *target, int *n)
{
    char **files = NULL, dir[CLI_MAXPATH];
    int cap = 0;
    *n = 0;
    snprintf(dir, sizeof dir, "Sources/%s", target);
    tokfiles(dir, 1, &files, n, &cap);
    if (files == NULL)
        files = (char **)malloc(sizeof *files);
    return files;
}

/* ---- tork build (docs/toolchain/build.md). ---- */

/* The name with each character other than a letter or digit as '_'. */
static void cname(const char *name, char *out, size_t cap)
{
    size_t i;
    for (i = 0; name[i] && i + 1 < cap; i++) {
        char c = name[i];
        out[i] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? c : '_';
    }
    out[i] = 0;
}

static void addz(Buf *b, const char *s)
{
    buf_add(b, s, strlen(s));
}

static int writeout(const char *path, const char *name, const char *data, size_t len, int carray)
{
    if (carray) {
        Buf b = {0};
        char id[NAMELEN + 8], line[64];
        size_t i;
        int ok;
        cname(name, id, sizeof id);
        snprintf(line, sizeof line, "/* Tork bytecode: %s. */\n", "generated by tork build");
        addz(&b, line);
        addz(&b, "#include <stddef.h>\n\nconst unsigned char tork_");
        addz(&b, id);
        addz(&b, "[] = {");
        for (i = 0; i < len; i++) {
            int l = snprintf(line, sizeof line, "%s0x%02x,", i % 16 == 0 ? "\n    " : " ", (unsigned char)data[i]);
            buf_add(&b, line, (size_t)l);
        }
        addz(&b, "\n};\nconst size_t tork_");
        addz(&b, id);
        addz(&b, "_size = sizeof tork_");
        addz(&b, id);
        addz(&b, ";\n");
        ok = cli_writefile(path, b.p, b.n);
        buf_free(&b);
        if (!ok)
            fprintf(stderr, "tork: cannot write %s\n", path);
        return ok;
    }
    if (!cli_writefile(path, data, len)) {
        fprintf(stderr, "tork: cannot write %s\n", path);
        return 0;
    }
    return 1;
}

static void write_buf_cb(void *ud, const char *s, size_t len)
{
    buf_add((Buf *)ud, s, len);
}

static int parse_u64_hex(const char *s, uint64_t *out)
{
    char *ep = NULL;
    unsigned long long v;
    if (s == NULL || *s == 0)
        return 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    if (*s == 0)
        return 0;
    v = strtoull(s, &ep, 16);
    if (ep == NULL || *ep != 0)
        return 0;
    *out = (uint64_t)v;
    return 1;
}

static int write_profile_header(const tkt_Profile *prof, int encrypt, const char *path)
{
    Buf h = {0};
    int ok;
    tkt_profile_header(prof, encrypt, write_buf_cb, &h);
    ok = cli_writefile(path, h.p ? h.p : "", h.n);
    buf_free(&h);
    if (!ok)
        fprintf(stderr, "tork: cannot write profile header %s\n", path);
    return ok;
}

static int buildfile(const char *file, const char *out, const BuildOpt *fb)
{
    size_t len, size;
    char chunk[CLI_MAXPATH + 1], path[CLI_MAXPATH], profpath[CLI_MAXPATH], base[NAMELEN];
    char *bc, *hbc = NULL, *owned_src = NULL;
    const char *src;
    const char *slash = strrchr(file, '/');
    tkc_Options opt;
    SymMap sym;
    MangledSet ms;
    int ok;
    memset(&sym, 0, sizeof sym);
    memset(&ms, 0, sizeof ms);
    if (fb->symmap_path && (fb->strip || fb->mangle))
        symmap_init(&sym);
    if (fb->mangle) {
        const char *one[1];
        const MangledFile *mf;
        one[0] = file;
        if (!run_mangle(&ms, one, 1, NULL, 0, 0, fb, sym.active ? &sym : NULL)) {
            symmap_free(&sym);
            return 1;
        }
        mf = mangled_find(&ms, file);
        if (mf == NULL) {
            mangled_free(&ms);
            symmap_free(&sym);
            return 1;
        }
        src = mf->src;
        len = mf->len;
    } else {
        owned_src = cli_readfile(file, &len);
        if (owned_src == NULL) {
            fprintf(stderr, "tork: cannot read %s\n", file);
            symmap_free(&sym);
            return 1;
        }
        src = owned_src;
    }
    snprintf(base, sizeof base, "%s", slash ? slash + 1 : file);
    if (cli_endswith(base, ".tork"))
        base[strlen(base) - 5] = 0;
    snprintf(chunk, sizeof chunk, "@%s", file);
    memset(&opt, 0, sizeof opt);
    opt.optimize = fb->level;
    opt.debuginfo = 1;
    if (fb->strip && sym.active) {
        size_t dsize = 0;
        char *dbc;
        dbc = tkc_compile(src, len, chunk, &opt, &dsize);
        if (dbc == NULL || dsize == 0 || dbc[0] == 0) {
            fprintf(stderr, "%.*s\n", dbc && dsize > 1 ? (int)dsize - 1 : 19,
                    dbc && dsize > 1 ? dbc + 1 : "not enough memory");
            tkc_free(dbc);
            free(owned_src);
            mangled_free(&ms);
            symmap_free(&sym);
            return 1;
        }
        symmap_add_module(&sym, base, file);
        symmap_add_chunk(&sym, base, dbc, dsize);
        tkc_free(dbc);
    }
    opt.strip = fb->strip;
    bc = tkc_compile(src, len, chunk, &opt, &size);
    free(owned_src);
    mangled_free(&ms);
    if (bc == NULL || size == 0 || bc[0] == 0) {
        fprintf(stderr, "%.*s\n", bc && size > 1 ? (int)size - 1 : 19, bc && size > 1 ? bc + 1 : "not enough memory");
        tkc_free(bc);
        symmap_free(&sym);
        return 1;
    }
    if (out == NULL) {
        snprintf(path, sizeof path, "%s%s", base, fb->carray ? ".c" : ".tkb");
        out = path;
    }
    if (fb->has_profile) {
        tkt_Profile prof;
        size_t hsize = 0;
        tkt_profile_init(&prof, fb->profile_seed);
        hbc = tkt_profile_remap_chunk(&prof, bc, size, fb->encrypt, &hsize);
        if (hbc == NULL) {
            fprintf(stderr, "tork: failed to apply build profile\n");
            tkc_free(bc);
            symmap_free(&sym);
            return 1;
        }
        ok = writeout(out, base, hbc, hsize, fb->carray);
        free(hbc);
        if (ok) {
            const char *pp = fb->profile_out;
            if (pp == NULL) {
                snprintf(profpath, sizeof profpath, "%s_profile.h", base);
                pp = profpath;
            }
            ok = write_profile_header(&prof, fb->encrypt, pp);
        }
    } else {
        ok = writeout(out, base, bc, size, fb->carray);
    }
    if (ok && sym.active)
        ok = symmap_write(&sym, fb->symmap_path);
    symmap_free(&sym);
    tkc_free(bc);
    return ok ? 0 : 1;
}

/* Whether a flag only affects AOT builds; with --target and --emit-c, which
   turn them on, these are all of them. */
static int aot_only_flag(const char *arg)
{
    static const char *const names[] = {"--release", "--modding", "--kind", "--cc", "--backend", "--extern-header",
                                        "--no-specialize", "--interrupts", "--shards", "--no-cache", "--keep-c"};
    size_t i, n = strcspn(arg, "=");
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strlen(names[i]) == n && strncmp(arg, names[i], n) == 0)
            return 1;
    return 0;
}

int cmd_build(int argc, char **argv)
{
    const char *file = NULL, *out = NULL, *aot_flag = NULL;
    int i, status = 0, aot = 0;
    BuildOpt fb;
    AotBuildOpt aopt;
    memset(&fb, 0, sizeof fb);
    memset(&aopt, 0, sizeof aopt);
    fb.level = 1;
    aopt.interrupts = 1;
    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--bytecode") == 0)
            continue;
        if (aot_flag == NULL && aot_only_flag(argv[i]))
            aot_flag = argv[i];
        if (strcmp(argv[i], "--aot") == 0)
            aot = 1;
        else if (strcmp(argv[i], "--emit-c") == 0 && i + 1 < argc) {
            aot = 1;
            aopt.emit_c = argv[++i];
        } else if (strcmp(argv[i], "--keep-c") == 0) {
            aopt.keep_c = 1;
        } else if (strcmp(argv[i], "--interrupts=on") == 0) {
            aopt.interrupts = 1;
        } else if (strcmp(argv[i], "--interrupts=off") == 0) {
            aopt.interrupts = 0;
        } else if (strcmp(argv[i], "--no-specialize") == 0) {
            aopt.no_specialize = 1;
        } else if (strcmp(argv[i], "--report=alloc") == 0) {
            aot = 1;
            aopt.report_alloc = 1;
        } else if (strncmp(argv[i], "--report=", 9) == 0) {
            fprintf(stderr, "tork build: invalid --report '%s' (expected alloc)\n", argv[i] + 9);
            return 2;
        } else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) {
            const char *rv = argv[++i];
            if (strcmp(rv, "alloc") != 0) {
                fprintf(stderr, "tork build: invalid --report '%s' (expected alloc)\n", rv);
                return 2;
            }
            aot = 1;
            aopt.report_alloc = 1;
        } else if (strcmp(argv[i], "--extern-header") == 0 && i + 1 < argc) {
            aopt.extern_header = argv[++i];
        } else if (strcmp(argv[i], "--emit-header") == 0 && i + 1 < argc) {
            aot = 1;
            aopt.emit_header = argv[++i];
        } else if (strncmp(argv[i], "--kind=", 7) == 0) {
            TorkBuildKind k;
            if (!tork_kind_parse(argv[i] + 7, &k)) {
                fprintf(stderr, "tork build: invalid --kind '%s' (expected exe, lib, shared, xcframework, web, or c-project)\n", argv[i] + 7);
                return 2;
            }
            aopt.kind = (int)k;
            aopt.kind_lib = (k == TORK_KIND_LIB || k == TORK_KIND_SHARED || k == TORK_KIND_XCFRAMEWORK);
        } else if (strcmp(argv[i], "--kind") == 0 && i + 1 < argc) {
            TorkBuildKind k;
            const char *ks = argv[++i];
            if (!tork_kind_parse(ks, &k)) {
                fprintf(stderr, "tork build: invalid --kind '%s' (expected exe, lib, shared, xcframework, web, or c-project)\n", ks);
                return 2;
            }
            aopt.kind = (int)k;
            aopt.kind_lib = (k == TORK_KIND_LIB || k == TORK_KIND_SHARED || k == TORK_KIND_XCFRAMEWORK);
        } else if (strncmp(argv[i], "--backend=", 10) == 0) {
            if (!argv[i][10]) {
                fprintf(stderr, "tork build: --backend requires a backend name (e.g. c)\n");
                return 2;
            }
            aopt.backend = argv[i] + 10;
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            aopt.backend = argv[++i];
        } else if (strncmp(argv[i], "--cc=", 5) == 0) {
            if (!argv[i][5]) {
                fprintf(stderr, "tork build: --cc requires a compiler name or path\n");
                return 2;
            }
            aopt.cc = argv[i] + 5;
        } else if (strcmp(argv[i], "--cc") == 0 && i + 1 < argc) {
            aopt.cc = argv[++i];
        } else if (strncmp(argv[i], "--target=", 9) == 0) {
            aot = 1;
            aopt.target = argv[i] + 9;
        } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            aot = 1;
            aopt.target = argv[++i];
        } else if (strcmp(argv[i], "--debug") == 0) {
            aopt.release = 0;
        } else if (strcmp(argv[i], "--release") == 0) {
            aopt.release = 1;
            fb.level = 2;
        } else if (strcmp(argv[i], "--modding") == 0) {
            aopt.modding = 1;
        } else if (strcmp(argv[i], "--shards=auto") == 0) {
            aopt.shards = 0;
        } else if (strncmp(argv[i], "--shards=", 9) == 0) {
            int n = atoi(argv[i] + 9);
            if (n <= 0) {
                fprintf(stderr, "tork build: invalid --shards '%s' (expected auto or positive integer)\n", argv[i] + 9);
                return 2;
            }
            aopt.shards = n;
        } else if (strcmp(argv[i], "--shards") == 0 && i + 1 < argc) {
            const char *s = argv[++i];
            if (strcmp(s, "auto") == 0) aopt.shards = 0;
            else {
                int n = atoi(s);
                if (n <= 0) {
                    fprintf(stderr, "tork build: invalid --shards '%s' (expected auto or positive integer)\n", s);
                    return 2;
                }
                aopt.shards = n;
            }
        } else if (strcmp(argv[i], "--no-cache") == 0) {
            aopt.no_cache = 1;
        } else if (strcmp(argv[i], "--c-array") == 0)
            fb.carray = 1;
        else if (strcmp(argv[i], "--strip") == 0)
            fb.strip = 1;
        else if (strcmp(argv[i], "--encrypt") == 0)
            fb.encrypt = 1;
        else if (strcmp(argv[i], "--mangle") == 0 || strcmp(argv[i], "--mangle=safe") == 0)
            fb.mangle = 1;
        else if (strcmp(argv[i], "--mangle=strict") == 0)
            fb.mangle = 2;
        else if (strcmp(argv[i], "--keep-symbols") == 0 && i + 1 < argc)
            fb.keep_symbols = argv[++i];
        else if (strcmp(argv[i], "--symbol-map") == 0 && i + 1 < argc)
            fb.symmap_path = argv[++i];
        else if (strcmp(argv[i], "--profile-out") == 0 && i + 1 < argc)
            fb.profile_out = argv[++i];
        else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            const char *arg = argv[++i];
            if (strcmp(arg, "auto") == 0) {
                uint64_t s = (uint64_t)(uintptr_t)&fb ^ ((uint64_t)(unsigned)cli_pid() << 32) ^
                             (uint64_t)(cli_monotonic(NULL) * 1e9);
                fb.profile_seed = s ? s : 1;
                fb.has_profile = 1;
            } else if (parse_u64_hex(arg, &fb.profile_seed)) {
                fb.has_profile = 1;
            } else {
                fprintf(stderr, "tork build: invalid --profile seed '%s' (expected hex or 'auto')\n", arg);
                return 2;
            }
        } else if (strcmp(argv[i], "-O") == 0 && i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '2' &&
                   argv[i + 1][1] == 0)
            fb.level = argv[++i][0] - '0';
        else if (strncmp(argv[i], "-O", 2) == 0 && argv[i][2] >= '0' && argv[i][2] <= '2' && argv[i][3] == 0)
            fb.level = argv[i][2] - '0';
        else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            out = argv[++i];
        else if (argv[i][0] != '-' && file == NULL)
            file = argv[i];
        else {
            fprintf(stderr,
                    "usage: tork build [--bytecode | --aot [--emit-c dir] [--keep-c]] [--c-array] [-O level]\n"
                    "                  [--strip] [--mangle[=safe|strict]] [--keep-symbols file] [--symbol-map file]\n"
                    "                  [--profile seed|auto] [--profile-out header] [--encrypt] [file.tork] [-o out]\n");
            return 2;
        }
    }
    if (!aot && aot_flag != NULL) {
        fprintf(stderr, "tork build: %.*s requires --aot\n", (int)strcspn(aot_flag, "="), aot_flag);
        return 2;
    }
    if (aot && aopt.backend != NULL && !aot_backend_find(aopt.backend)) {
        uint32_t bi, nb = 0;
        const AotBackend *const *all = aot_backends_all(&nb);
        fprintf(stderr, "tork build: unknown --backend '%s' (available:", aopt.backend);
        for (bi = 0; bi < nb; bi++)
            fprintf(stderr, "%s %s", bi ? "," : "", all[bi]->name);
        fprintf(stderr, ")\n");
        return 2;
    }
    if (aot) {
        if (fb.carray || fb.has_profile || fb.encrypt) {
            fprintf(stderr, "tork build: --aot cannot be combined with --c-array, --profile, or --encrypt\n");
            return 2;
        }
        aopt.optimize = fb.level;
        aopt.strip = fb.strip;
        if (file != NULL)
            return aot_build_file(file, out, &aopt);
    }
    if (fb.encrypt && !fb.has_profile) {
        fprintf(stderr, "tork build: --encrypt requires --profile <seed|auto>\n");
        return 2;
    }
    if (file != NULL)
        return buildfile(file, out, &fb);
    if (!pkg_here()) {
        fprintf(stderr, "tork build: no file given and no Package.tork here\n");
        return 2;
    }
    if (!load())
        return 1;
    if (out == NULL)
        out = ".build";
    if (aot) {
        aopt.nhybrid_targets = 0;
        if (!aopt.release) {
            for (i = 0; i < pkg->nt && aopt.nhybrid_targets < 64; i++) {
                if (pkg->t[i].mode == 'h')
                    aopt.hybrid_targets[aopt.nhybrid_targets++] = pkg->t[i].name;
            }
        }
        for (i = 0; i < pkg->np; i++) {
            Buf b = {0};
            char product[NAMELEN];
            if (!pkg_bundle_ex(pkg->p[i].name, NULL, &fb, NULL, &b, product, sizeof product)) {
                status = 1;
                continue;
            }
            if (aot_build_bundle(product, b.p, b.n, out, &aopt) != 0)
                status = 1;
            buf_free(&b);
        }
        return status;
    }
    if (!cli_mkdirs(out)) {
        fprintf(stderr, "tork: cannot create %s\n", out);
        return 1;
    }
    {
        tkt_Profile prof;
        if (fb.has_profile) {
            char profpath[CLI_MAXPATH];
            const char *pp = fb.profile_out;
            tkt_profile_init(&prof, fb.profile_seed);
            if (pp == NULL) {
                snprintf(profpath, sizeof profpath, "%s/%s_profile.h", out, pkg->name);
                pp = profpath;
            }
            if (!write_profile_header(&prof, fb.encrypt, pp))
                return 1;
        }
        for (i = 0; i < pkg->np; i++) {
            Buf b = {0};
            SymMap sym;
            char product[NAMELEN], path[CLI_MAXPATH], mappath[CLI_MAXPATH];
            const char *outbuf;
            size_t outlen;
            char *hbuf = NULL;
            memset(&sym, 0, sizeof sym);
            if (fb.symmap_path)
                symmap_init(&sym);
            if (!pkg_bundle_ex(pkg->p[i].name, NULL, &fb, sym.active ? &sym : NULL, &b, product, sizeof product)) {
                symmap_free(&sym);
                status = 1;
                continue;
            }
            outbuf = b.p;
            outlen = b.n;
            if (fb.has_profile) {
                hbuf = tkt_profile_harden_bundle(&prof, b.p, b.n, fb.encrypt, &outlen);
                if (hbuf == NULL) {
                    fprintf(stderr, "tork: failed to harden bundle %s\n", product);
                    symmap_free(&sym);
                    buf_free(&b);
                    status = 1;
                    continue;
                }
                outbuf = hbuf;
            }
            snprintf(path, sizeof path, "%s/%s%s", out, product, fb.carray ? ".c" : ".tkb");
            if (writeout(path, product, outbuf, outlen, fb.carray)) {
                printf("%s\n", path);
                if (sym.active) {
                    if (pkg->np == 1)
                        snprintf(mappath, sizeof mappath, "%s", fb.symmap_path);
                    else
                        snprintf(mappath, sizeof mappath, "%s.%s", fb.symmap_path, product);
                    if (!symmap_write(&sym, mappath))
                        status = 1;
                }
            } else {
                status = 1;
            }
            free(hbuf);
            symmap_free(&sym);
            buf_free(&b);
        }
    }
    return status;
}

/* ---- tork new (docs/toolchain/packages.md). ---- */

static int put(const char *path, const char *text)
{
    if (!cli_writefile(path, text, strlen(text))) {
        fprintf(stderr, "tork: cannot write %s\n", path);
        return 0;
    }
    return 1;
}

int cmd_new(int argc, char **argv)
{
    const char *name;
    char core[NAMELEN], path[CLI_MAXPATH], text[4096];
    size_t i;
    if (argc != 1 || argv[0][0] == 0 || argv[0][0] == '-') {
        fprintf(stderr, "usage: tork new <name>\n");
        return 2;
    }
    name = argv[0];
    for (i = 0; name[i]; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') ||
            i >= 60) {
            fprintf(stderr, "tork new: a package name uses letters, digits, '_' and '-'\n");
            return 2;
        }
    }
    if (cli_isdir(name) || cli_isfile(name)) {
        fprintf(stderr, "tork new: %s already exists\n", name);
        return 1;
    }
    snprintf(core, sizeof core, "%sCore", name);
    if (core[0] >= 'a' && core[0] <= 'z')
        core[0] = (char)(core[0] - 32);
    snprintf(path, sizeof path, "%s/Sources/%s", name, name);
    if (!cli_mkdirs(path))
        return 1;
    snprintf(path, sizeof path, "%s/Sources/%s", name, core);
    if (!cli_mkdirs(path))
        return 1;
    snprintf(path, sizeof path, "%s/Tests/%sTests", name, core);
    if (!cli_mkdirs(path))
        return 1;
    snprintf(text, sizeof text,
             "let package = Package(\n"
             "    name: \"%s\",\n"
             "    products: [\n"
             "        .executable(name: \"%s\", targets: [\"%s\"]),\n"
             "        .library(name: \"%s\", targets: [\"%s\"]),\n"
             "    ],\n"
             "    dependencies: [],\n"
             "    targets: [\n"
             "        .executable(name: \"%s\", dependencies: [\"%s\"]),\n"
             "        .library(name: \"%s\"),\n"
             "        .test(name: \"%sTests\", dependencies: [\"%s\"]),\n"
             "    ]\n"
             ")\n",
             name, name, name, core, core, name, core, core, core, core);
    snprintf(path, sizeof path, "%s/Package.tork", name);
    if (!put(path, text))
        return 1;
    snprintf(path, sizeof path, "%s/.torkrc", name);
    if (!put(path, "{}\n"))
        return 1;
    snprintf(text, sizeof text,
             "import System\n"
             "import %s\n"
             "\n"
             "let args = System.CommandLine.arguments\n"
             "print(%s.greeting(args[2] ?? \"world\"))\n",
             core, core);
    snprintf(path, sizeof path, "%s/Sources/%s/main.tork", name, name);
    if (!put(path, text))
        return 1;
    snprintf(path, sizeof path, "%s/Sources/%s/greeting.tork", name, core);
    if (!put(path, "/// A greeting for name.\npublic func greeting(_ name: String) -> String {\n    return \"Hello, \\(name)!\"\n}\n"))
        return 1;
    snprintf(text, sizeof text,
             "import %s\n"
             "\n"
             "test(\"greeting\") {\n"
             "    expectEqual(%s.greeting(\"Tork\"), \"Hello, Tork!\")\n"
             "}\n",
             core, core);
    snprintf(path, sizeof path, "%s/Tests/%sTests/greeting_test.tork", name, core);
    if (!put(path, text))
        return 1;
    printf("Created package %s: tork run, tork test and tork build work in %s/\n", name, name);
    return 0;
}
