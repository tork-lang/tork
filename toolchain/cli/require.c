/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The tork command's require for files (docs/language/modules.md): the
** require-by-string rules with .torkrc aliases (docs/language/modules.md).
** Registered modules (docs/batteries/README.md) are found first for bare names.
*/
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#endif

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_lib.h"
#include "cli.h"

#define MAXPATH 4096

static int sameci(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char y = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (x != y)
            return 0;
    }
    return *a == *b;
}

/* Calls f for each alias of the .torkrc of dir; 0 when it has none. */
int cli_rcaliases(const char *dir, void (*f)(void *ud, const char *name, const char *value), void *ud)
{
    const Json *a = json_get(cli_rc(dir, NULL), "aliases"), *c;
    int found = 0;
    if (a == NULL || a->type != JSON_OBJECT)
        return 0;
    for (c = a->child; c; c = c->next)
        if (c->type == JSON_STRING) {
            f(ud, c->key, c->str);
            found = 1;
        }
    return found;
}

typedef struct Lookup {
    const char *dir, *name;
    char *out;
    size_t cap;
    int found;
} Lookup;

static void lookup(void *ud, const char *name, const char *value)
{
    Lookup *l = (Lookup *)ud;
    if (!l->found && sameci(name, l->name)) {
        int n = snprintf(l->out, l->cap, "%s/%s", l->dir, value);
        l->found = n >= 0 && (size_t)n < l->cap; /* a path cut short finds nothing */
    }
}

/* The value of alias name in the .torkrc of dir, into out; 1 when found. */
static int rcalias(const char *dir, const char *name, char *out, size_t cap)
{
    Lookup l;
    l.dir = dir;
    l.name = name;
    l.out = out;
    l.cap = cap;
    l.found = 0;
    cli_rcaliases(dir, lookup, &l);
    return l.found;
}

/* Removes "." and "x/.." components; a path keeps a leading "../". */
static void normalize(char *path)
{
    char *seg[256], *p = path, out[MAXPATH];
    int n = 0, i, abs;
    size_t o = 0;
    for (p = path; *p; p++)
        if (*p == '\\')
            *p = '/';
    p = path;
    abs = path[0] == '/';
    while (*p) {
        char *start;
        while (*p == '/')
            p++;
        if (!*p)
            break;
        start = p;
        while (*p && *p != '/')
            p++;
        if (*p)
            *p++ = 0;
        if (strcmp(start, ".") == 0)
            continue;
        if (strcmp(start, "..") == 0 && n > 0 && strcmp(seg[n - 1], "..") != 0) {
            n--;
            continue;
        }
        if (n < 256)
            seg[n++] = start;
    }
    if (abs)
        out[o++] = '/';
    for (i = 0; i < n; i++) {
        size_t l = strlen(seg[i]);
        if (o + l + 2 >= sizeof out)
            break;
        if (i)
            out[o++] = '/';
        memcpy(out + o, seg[i], l);
        o += l;
    }
    if (o == 0)
        out[o++] = '.';
    out[o] = 0;
    memcpy(path, out, o + 1);
}

static int exists(const char *path)
{
    return cli_isfile(path);
}

/* The file of require-by-string path seen from dir (docs/language/modules.md): 1
   with it in file, 0 when no file is there, -1 for an unknown alias, -2
   for a path without ./, ../ or @. */
int cli_resolve(const char *dir, const char *path, char *file, size_t cap)
{
    char target[MAXPATH], *slash;
    if (strncmp(path, "./", 2) == 0 || strncmp(path, "../", 3) == 0) {
        snprintf(target, sizeof target, "%s/%s", dir, path);
    } else if (path[0] == '@') {
        char name[256], d[MAXPATH];
        const char *e = strchr(path, '/');
        size_t nl = e ? (size_t)(e - path - 1) : strlen(path + 1);
        int found = 0;
        if (nl >= sizeof name)
            nl = sizeof name - 1;
        memcpy(name, path + 1, nl);
        name[nl] = 0;
        /* The nearest .torkrc that defines it, from the requirer up. */
        if (!cli_realpath(dir, d, sizeof d))
            snprintf(d, sizeof d, "%s", dir);
        for (;;) {
            if (rcalias(d, name, target, sizeof target)) {
                found = 1;
                break;
            }
            slash = strrchr(d, '/');
            if (slash == NULL || (slash == d && d[1] == 0))
                break;
#ifdef _WIN32
            if (slash == d + 2 && d[1] == ':' && d[3] == 0)
                break;
            slash[(slash == d || (slash == d + 2 && d[1] == ':')) ? 1 : 0] = 0;
#else
            slash[slash == d ? 1 : 0] = 0;
#endif
        }
        if (!found)
            return -1;
        if (e) {
            size_t tl = strlen(target);
            snprintf(target + tl, sizeof target - tl, "%s", e);
        }
    } else {
        return -2;
    }
    normalize(target);
    snprintf(file, cap, "%s.tork", target);
    if (!exists(file)) {
        snprintf(file, cap, "%s/init.tork", target);
        if (!exists(file))
            return 0;
    }
    return 1;
}

/* Reads and writes of a placeholder before its module finishes
   (docs/language/modules.md). */
static int cyclicget(tk_State *L)
{
    const char *k = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : "unknown";
    tkL_error(L, "Cannot access the exported field '%s' because it has a cyclic dependency on its requiring module", k);
    return 0;
}

static int cyclicset(tk_State *L)
{
    const char *k = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : "unknown";
    tkL_error(L, "Cannot set the exported field '%s' because it has a cyclic dependency on its requiring module", k);
    return 0;
}

static int requireerror(tk_State *L, const char *path, const char *msg)
{
    tkL_error(L, "error requiring module \"%s\": %s", path, msg);
    return 0;
}

/* The cache's mark for a module that returns a value and is loading. */
static const char loading = 0;

/* require(path): require-by-string. Upvalue 1 maps a module's file
   to its value, or to its state while it loads: a placeholder table for a
   module that declares public names, or the loading mark. Upvalue 2 holds
   the placeholders given to a cyclic importer; upvalue 3 those of modules
   still loading. */
static int filerequire(tk_State *L)
{
    const char *path = tkL_checkstring(L, 1);
    char dir[MAXPATH], file[MAXPATH], key[MAXPATH], *slash;
    tk_Debug ar;
    int level = 1, top, n, exportsflag;
    size_t len;
    char *src;
    tk_settop(L, 1);
    if (strncmp(path, "./", 2) != 0 && strncmp(path, "../", 3) != 0 && path[0] != '@' && tkL_findmodule(L, path))
        return 1; /* a battery or another registered module (docs/batteries/README.md) */
    while (tk_getinfo(L, level, "s", &ar) && strcmp(ar.what, "C") == 0)
        level++;
    if (!tk_getinfo(L, level, "s", &ar) || ar.source[0] != '@')
        return requireerror(L, path, "require is not supported in this context");
    snprintf(dir, sizeof dir, "%s", ar.source + 1);
#ifdef _WIN32
    for (slash = dir; *slash; slash++)
        if (*slash == '\\')
            *slash = '/';
#endif
    slash = strrchr(dir, '/');
    if (slash)
        *slash = 0;
    else
        strcpy(dir, ".");
    switch (cli_resolve(dir, path, file, sizeof file)) {
    case 1:
        break;
    case -1: {
        char name[256];
        const char *e = strchr(path, '/');
        size_t nl = e ? (size_t)(e - path - 1) : strlen(path + 1);
        if (nl >= sizeof name)
            nl = sizeof name - 1;
        memcpy(name, path + 1, nl);
        name[nl] = 0;
        tk_pushfstring(L, "@%s is not a valid alias", name);
        return requireerror(L, path, tk_tostring(L, -1));
    }
    case -2:
        return requireerror(L, path, "require path must start with a valid prefix: ./, ../, or @");
    default:
        return requireerror(L, path, "no module present at resolved path");
    }
    /* The cache, by the file's real path: a value, or a module still
       loading. */
    if (!cli_realpath(file, key, sizeof key))
        snprintf(key, sizeof key, "%s", file);
    tk_getfield(L, tk_upvalueindex(1), key);
    if (tk_type(L, -1) == TK_TLIGHTUSERDATA && tk_tolightuserdata(L, -1, NULL) == (void *)&loading)
        return requireerror(L, path, "cyclic require of a module that returns a value");
    if (tk_type(L, -1) != TK_TNIL) {
        tk_pushvalue(L, -1);
        tk_rawget(L, tk_upvalueindex(3));
        if (tk_toboolean(L, -1)) {
            /* A placeholder: this importer is in a cycle. */
            tk_pop(L, 1);
            tk_pushvalue(L, -1);
            tk_pushboolean(L, 1);
            tk_rawset(L, tk_upvalueindex(2));
            return 1;
        }
        tk_pop(L, 1);
        return 1;
    }
    tk_pop(L, 1);
    src = cli_readfile(file, &len);
    if (src == NULL)
        return requireerror(L, path, "could not read the module's file");
    {
        char chunk[MAXPATH + 1];
        int st;
        snprintf(chunk, sizeof chunk, "@%s", file);
        st = cli_loadsource(L, chunk, src, len);
        free(src);
        if (st != TK_OK)
            tk_error(L);
    }
    exportsflag = tk_usesexport(L, -1);
    if (exportsflag) {
        /* A locked placeholder for importers in a cycle. */
        tk_createtable(L, 0, 0);
        tk_createtable(L, 0, 2);
        tk_pushcfunction(L, cyclicget, "CyclicDependencyIndexError");
        tk_setfield(L, -2, "__index");
        tk_pushcfunction(L, cyclicset, "CyclicDependencyNewIndexError");
        tk_setfield(L, -2, "__newindex");
        tk_setmetatable(L, -2);
        tk_pushvalue(L, -1);
        tk_pushboolean(L, 1);
        tk_rawset(L, tk_upvalueindex(3));
        tk_pushvalue(L, -1);
        tk_setfield(L, tk_upvalueindex(1), key);
        tk_insert(L, -2);
    } else {
        tk_pushlightuserdata(L, (void *)&loading, 0);
        tk_setfield(L, tk_upvalueindex(1), key);
    }
    top = tk_gettop(L) - 1;
    if (tk_pcall(L, 0, TK_MULTRET, TK_NOHANDLER) != TK_OK) {
        if (exportsflag) {
            tk_pushvalue(L, top);
            tk_pushnil(L);
            tk_rawset(L, tk_upvalueindex(3));
        }
        tk_pushnil(L);
        tk_setfield(L, tk_upvalueindex(1), key);
        tk_error(L);
        return 0;
    }
    n = tk_gettop(L) - top;
    if (n != 1) {
        if (exportsflag) {
            tk_pushvalue(L, top);
            tk_pushnil(L);
            tk_rawset(L, tk_upvalueindex(3));
        }
        tk_pushnil(L);
        tk_setfield(L, tk_upvalueindex(1), key);
        return requireerror(L, path, "module must return a single value");
    }
    if (exportsflag) {
        /* placeholder at top - 1, result at top */
        int ph = tk_gettop(L) - 1, res = tk_gettop(L);
        tk_pushvalue(L, ph);
        tk_pushnil(L);
        tk_rawset(L, tk_upvalueindex(3));
        tk_pushvalue(L, ph);
        tk_rawget(L, tk_upvalueindex(2));
        if (tk_toboolean(L, -1) && tk_type(L, res) == TK_TTABLE) {
            /* Given to an importer: it becomes the module's table. */
            tk_pop(L, 1);
            tk_pushnil(L);
            tk_setmetatable(L, ph);
            tk_pushnil(L);
            while (tk_next(L, res)) {
                tk_pushvalue(L, -2);
                tk_insert(L, -2);
                tk_rawset(L, ph);
            }
            if (!tk_getmetatable(L, res))
                tk_pushnil(L);
            tk_setmetatable(L, ph);
            tk_freeze(L, ph);
            tk_settop(L, ph);
        } else {
            tk_pop(L, 1);
            tk_remove(L, ph);
        }
    }
    tkL_sealtypes(L, -1); /* its exported types (docs/language/modules.md) */
    tk_pushvalue(L, -1);
    tk_setfield(L, tk_upvalueindex(1), key);
    return 1;
}

void cli_openfilerequire(tk_State *L)
{
    tk_createtable(L, 0, 0); /* loaded modules */
    tk_createtable(L, 0, 0); /* placeholders given to a cyclic importer */
    tk_createtable(L, 0, 0); /* placeholders of modules being loaded */
    tk_pushcclosure(L, filerequire, "require", 3);
    tk_setglobal(L, "require");
}
