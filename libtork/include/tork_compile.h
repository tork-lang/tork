/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork compiler API (docs/embedding/c-api.md, docs/internals/compiler.md). Part of libtork, removable with
** TORK_NO_COMPILER (docs/embedding/README.md).
*/
#ifndef TORK_COMPILE_H
#define TORK_COMPILE_H

#include <stddef.h>

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A library member's value for tkc_Options.libconstant: type is TK_TNIL,
   TK_TBOOLEAN (b), TK_TNUMBER (n), TK_TINTEGER (i), TK_TVECTOR (v) or
   TK_TSTRING (s and len); it starts as TK_TNONE, which leaves the member
   unknown. */
typedef struct tkc_Constant {
    int type;
    int b;
    double n;
    int64_t i;
    float v[3];
    const char *s;
    size_t len;
} tkc_Constant;

typedef struct tkc_Options {
    int optimize;                      /* 0, 1 or 2 (docs/internals/compiler.md) */
    int debuginfo;                     /* 2 keeps local and upvalue names (tk_getlocal); lines are always kept */
    const char *const *builtins_off;   /* "lib.name" calls not compiled as builtins (docs/internals/instructions.md), NULL-terminated */
    tk_Alloc alloc;                    /* all compiler memory; NULL uses realloc/free (docs/embedding/c-api.md) */
    void *ud;
    int coverage;                      /* 1 counts statements, 2 also expressions (tk_getcoverage) */
    /* The REPL's mode (docs/toolchain/repl.md): each top-level
       declaration is also stored in the global of its name (a var only
       lives there), and declared reports each one, plain when it names a
       type or an import. plainnames lists globals that calls go through
       plainly, as through an import (docs/language/types.md), NULL-terminated. */
    /* In REPL mode, plainnames also accepts "Module.Member" selections;
       declared reports them with that spelling and plain = 1. */
    int repl;
    const char *const *plainnames;
    void (*declared)(void *ud, const char *name, int plain);
    void *declaredud;
    /* Host options (docs/embedding/c-api.md). mutableglobals lists
       globals a host may change: paths through them are looked up each
       time and their members are never builtins. A call of
       vectorlib.vectorctor is Vector's builtin; vectortype is
       another name of Vector in `is`. At optimization level 2, libconstant
       gives the value of a member of a library in knownlibs, which is then
       a constant. Lists are NULL-terminated; every field may be NULL. */
    const char *const *mutableglobals;
    const char *vectorlib, *vectorctor, *vectortype;
    const char *const *knownlibs;
    void (*libconstant)(void *ud, const char *library, const char *member, tkc_Constant *k);
    void *libconstantud;
    /* Must be 0: vectors are floats. */
    int vectorprecision;
    /* A namespace's modules (docs/language/modules.md#sub-modules): 1 when
       name is a module of the namespace ns. import ns.name then binds that
       module, and calls through it are plain. NULL: no namespaces. */
    int (*submodule)(void *ud, const char *ns, const char *name);
    void *submoduleud;
    /* 1 strips prototype names (keeping TK_PF_NAMED label lists), line
       tables and local/upvalue debug info (docs/internals/bytecode-format.md). */
    int strip;
    /* Optional import-path rewriter for stripped bundles: given the raw path
       or module name of an import, returns the replacement string (or NULL to
       keep it unchanged). */
    const char *(*importpath)(void *ud, const char *path);
    void *importpathud;
    /* 1 lowers @requires/@ensures attributes to runtime checks at function
       entry and return (0 by default: contracts erase to nothing). */
    int check_contracts;
} tkc_Options;

/* Compiles source to bytecode. Always returns a buffer (NULL only when even
   that cannot be allocated): a failed compile returns one that tk_load turns
   into the error message, so hosts have one error path. opt may be NULL. */
TORK_API char *tkc_compile(const char *src, size_t len, const char *chunkname,
                           const tkc_Options *opt, size_t *outsize);
TORK_API void  tkc_free(char *bytecode);

/* Compiles and loads source as a function on top of the stack; returns
   tk_load's status. */
TORK_API int tk_loadstring(tk_State *L, const char *chunkname, const char *src, size_t len, int env);
/* Compiles, loads and runs source with no arguments and no results. On
   failure the error is on top of the stack. */
TORK_API int tk_dostring(tk_State *L, const char *src);

#ifdef __cplusplus
}
#endif

#endif
