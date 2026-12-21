/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** docs/embedding/README.md: the amalgamation alone, built in one configuration
** (docs/embedding/README.md), runs the conformance scripts that
** apply to that configuration at both optimization levels. Only tork.h is
** used, as a host would.
**
**   dist_test <conformance dir> <bytecode dir>
**
** With the compiler it saves each script's bytecode in the bytecode
** folder; built with TORK_NO_COMPILER it loads that bytecode instead. A
** script that names a left-out library (TORK_NO_LIB_<NAME>), calls a table
** method (TORK_NO_LIB_TABLE) or uses tasks (TORK_NO_TASK) does not apply and
** is skipped; the left-out globals must be absent. tests/libtork/dist.py
** builds and runs every configuration.
*/
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"

static int failures;

/* The globals a left-out library would have set. */
static const char *const absent[] = {
    "Math", "Concurrency",
#ifdef TORK_NO_LIB_BASE
    "print", "assert", "error", "pcall", "setMetatable", "Concurrency",
#endif
#ifdef TORK_NO_LIB_COROUTINE
    "Coroutine",
#endif
#ifdef TORK_NO_LIB_STRING
    /* String methods and String's members (docs/library/README.md#string-methods). */
    ".substring(", ".bytes(", ".uppercased(", ".lowercased(", ".capitalized(", ".reversed(",
    ".split(", ".firstRange(", ".rangeOfFirstMatch(", ".firstMatch(", ".matches(",
    ".replacingMatches(", ".unicodeScalars(",
    "String(format:", "String(repeating:", "String(bytes:", "String.format", "String.repeating",
    "String.bytes", "Buffer(packing:", "Buffer.packing", "Buffer.packedSize", ".unpacked(",
#endif
#ifdef TORK_NO_LIB_TABLE
    "table", "Array", "Concurrency",
#endif
#ifdef TORK_NO_LIB_BIT32
    "Bit32",
#endif
#ifdef TORK_NO_LIB_INTEGER
    "Int",
#endif
#ifdef TORK_NO_LIB_VECTOR
    "Vector",
#endif
#ifdef TORK_NO_LIB_BUFFER
    "Buffer(", ".readUInt8(", ".readInt8(", ".readUInt32(", ".writeUInt8(", ".count()",
#endif
#ifdef TORK_NO_LIB_UTF8
    "String.characterPattern", ".byteOffset(", "String(unicodeScalars:", "String.unicodeScalars",
#endif
#ifdef TORK_NO_LIB_OS
    "OS",
#endif
#ifdef TORK_NO_LIB_DEBUG
    "Debug",
#endif
#ifdef TORK_NO_TASK
    "Task", "Concurrency", "CancellationError", "async", "await",
#endif
    NULL
};

static char *readfile(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *s;
    long n;
    if (f == NULL)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    s = (char *)malloc((size_t)n + 1);
    if (s == NULL || fread(s, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(s);
        return NULL;
    }
    s[n] = '\0';
    fclose(f);
    *len = (size_t)n;
    return s;
}

#ifdef TORK_NO_LIB_TABLE
/* A call of a table method. The library has no global name in source. */
static int tablemethod(const char *src)
{
    static const char *const names[] = {
        "append", "appendContents", "insert", "remove", "removeFirst", "removeLast",
        "removeAll", "sort", "sorted", "joined", "isEmpty", "count", "copy",
        "contains", "firstIndex", "dropFirst", "dropLast", "unpack",
        "map", "compactMap", "flatMap", "filter", "reduce", "forEach", "allSatisfy",
        "first", "last", "lastIndex", "containsWhere", "firstIndexWhere", "firstWhere",
        "reversed", "keys", "values", "mapValues", "filterEntries", "forEachEntry",
        "merge", "updateValue", "removeValue", "contentsEqual", NULL
    };
    int i;
    for (i = 0; names[i]; i++) {
        char pat[64];
        snprintf(pat, sizeof pat, ".%s(", names[i]);
        if (strstr(src, pat) != NULL)
            return 1;
    }
    return 0;
}
#endif

/* Whether the source names w as a whole word. */
static int mentions(const char *src, const char *w)
{
    size_t n = strlen(w);
    const char *p;
    for (p = strstr(src, w); p; p = strstr(p + 1, w))
        if ((p == src || !(isalnum((unsigned char)p[-1]) || p[-1] == '_')) &&
            !(isalnum((unsigned char)p[n]) || p[n] == '_'))
            return 1;
    return 0;
}

static int finalizererror(tk_State *L)
{
    tk_pushvalue(L, 1);
    tk_setglobal(L, "finalizererror");
    return 0;
}

#ifndef TORK_NO_TASK
static int taskerror(tk_State *L)
{
    tk_pushvalue(L, 1);
    tk_setfield(L, TK_REGISTRYINDEX, "taskerror");
    return 0;
}

/* Drives the scheduler on simulated time until no task can run, as
   vm_test does. */
static int runtasks(tk_State *L)
{
    double now = 0, next;
    int left;
    tk_settaskerror(L, taskerror);
    while ((left = tk_taskstep(L, now, 0)) > 0 && (next = tk_tasknext(L)) >= 0)
        now += next;
    if (tk_getfield(L, TK_REGISTRYINDEX, "taskerror") != TK_TNIL)
        return TK_ERRRUN;
    tk_pop(L, 1);
    if (left > 0) {
        tk_pushfstring(L, "%d tasks never finished", left);
        return TK_ERRRUN;
    }
    return TK_OK;
}
#endif

/* Runs the bytecode as vm_test runs a script; returns the status with the
   error on top. */
static int run(tk_State *L, const char *name, const char *bc, size_t n)
{
    int status;
    tk_setfinalizererror(L, finalizererror);
    if (strstr(name, "sandbox")) {
        tk_State *T;
        tk_sandbox(L);
        T = tk_newthread(L);
        tk_sandboxthread(T);
        status = tk_load(T, name, bc, n, TK_GLOBALSINDEX);
        if (status == TK_OK)
            status = tk_resume(T, L, 0);
        if (status != TK_OK) {
            tk_pushstring(L, tk_tostring(T, -1));
            if (status == TK_YIELD)
                status = TK_ERRRUN;
        }
        return status;
    }
    status = tk_load(L, name, bc, n, TK_GLOBALSINDEX);
    if (status == TK_OK)
        status = tk_pcall(L, 0, 0, TK_NOHANDLER);
#ifndef TORK_NO_TASK
    if (status == TK_OK)
        status = runtasks(L);
#endif
    return status;
}

/* The bytecode of one script at one level: compiled and saved, or, without
   the compiler, loaded from what the full build saved. */
static char *bytecode(const char *src, size_t len, const char *name, const char *bcpath, int level, size_t *n)
{
#ifndef TORK_NO_COMPILER
    tkc_Options opt;
    char *bc;
    FILE *f;
    memset(&opt, 0, sizeof opt);
    opt.optimize = level;
    bc = tkc_compile(src, len, name, &opt, n);
    if (bc && (f = fopen(bcpath, "wb")) != NULL) {
        fwrite(bc, 1, *n, f);
        fclose(f);
    }
    return bc;
#else
    (void)src;
    (void)len;
    (void)name;
    (void)level;
    return readfile(bcpath, n);
#endif
}

static void freebc(char *bc)
{
#ifndef TORK_NO_COMPILER
    tkc_free(bc);
#else
    free(bc);
#endif
}

int main(int argc, char **argv)
{
    DIR *d;
    struct dirent *e;
    int ran = 0, skipped = 0, i;
    tk_State *L;
    if (argc != 3) {
        fprintf(stderr, "usage: dist_test <conformance dir> <bytecode dir>\n");
        return 2;
    }

    /* The left-out parts are really out. */
    L = tk_newstate(NULL, NULL, NULL);
    tk_openlibs(L);
    if (tkL_findmodule(L, "Math") || tkL_findmodule(L, "Concurrency")) failures++;
    for (i = 0; absent[i]; i++)
        if (strcmp(absent[i], "async") && strcmp(absent[i], "await") && tk_getglobal(L, absent[i]) != TK_TNIL) {
            fprintf(stderr, "global '%s' is present\n", absent[i]);
            failures++;
        }
    {
        static const char *const removed[] = {"integer", "bit32", "coroutine", "debug", "utf8", "math", "vector", "task", "os", NULL};
        for (i = 0; removed[i]; i++) {
            if (tk_getglobal(L, removed[i]) != TK_TNIL) {
                fprintf(stderr, "removed global '%s' is present\n", removed[i]);
                failures++;
            }
            tk_pop(L, 1);
        }
    }
#ifdef TORK_NO_LIB_UTF8
    if (tk_getglobal(L, "String") == TK_TTABLE) {
        if (tk_getfield(L, -1, "characterPattern") != TK_TNIL ||
            tk_getfield(L, -2, "unicodeScalars") != TK_TNIL) {
            fprintf(stderr, "disabled UTF-8 members are present\n");
            failures++;
        }
    }
#endif
    tk_close(L);

    d = opendir(argv[1]);
    if (d == NULL) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    while ((e = readdir(d)) != NULL) {
        size_t l = strlen(e->d_name), len;
        char path[1024], name[512], *src;
        int level, applies = 1;
        if (l < 6 || strcmp(e->d_name + l - 5, ".tork") != 0)
            continue;
        snprintf(path, sizeof path, "%s/%s", argv[1], e->d_name);
        snprintf(name, sizeof name, "@%s", e->d_name);
        src = readfile(path, &len);
        if (src == NULL) {
            fprintf(stderr, "cannot read %s\n", path);
            failures++;
            continue;
        }
        for (i = 0; absent[i]; i++)
            if (strpbrk(absent[i], ".(:") ? strstr(src, absent[i]) != NULL : mentions(src, absent[i]))
                applies = 0;
#ifdef TORK_NO_LIB_TABLE
        if (tablemethod(src))
            applies = 0;
#endif
#ifdef TORK_NO_LIB_BASE
        applies = 0; /* every script checks itself with base functions */
#endif
        if (!applies) {
            skipped++;
            free(src);
            continue;
        }
        for (level = 1; level <= 2; level++) {
            char bcpath[1024], *bc;
            size_t n;
            int status;
            snprintf(bcpath, sizeof bcpath, "%s/%.*s.%d.tbc", argv[2], (int)(l - 5), e->d_name, level);
            bc = bytecode(src, len, name, bcpath, level, &n);
            if (bc == NULL) {
                fprintf(stderr, "%s: no bytecode at level %d\n", path, level);
                failures++;
                continue;
            }
            L = tk_newstate(NULL, NULL, NULL);
            tk_openlibs(L);
            status = run(L, name, bc, n);
            if (status != TK_OK) {
                fprintf(stderr, "%s at level %d: %s\n", path, level,
                        tk_tostring(L, -1) ? tk_tostring(L, -1) : "(error object)");
                failures++;
            }
            tk_close(L);
            freebc(bc);
        }
        ran++;
        free(src);
    }
    closedir(d);
    printf("  %d conformance scripts at levels 1 and 2, %d not applying\n", ran, skipped);
    return failures ? 1 : 0;
}
