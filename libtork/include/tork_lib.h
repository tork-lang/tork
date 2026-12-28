/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Standard library helpers
** (docs/internals/repository.md): argument checks, errors with
** positions, library registration. Messages number arguments from 1 (docs/embedding/c-api.md).
*/
#ifndef TORK_LIB_H
#define TORK_LIB_H

#include <string.h>

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tkL_Reg {
    const char *name;
    tk_CFunction func;
} tkL_Reg;

/* Sets each function as a field of a table: the one on top of the stack
   when libname is NULL; otherwise the global libname, made if needed and
   left on top. */
TORK_API void tkL_register(tk_State *L, const char *libname, const tkL_Reg *l);

/* "chunk:line: " of the function at the level (1 = the caller of the
   running C function), pushed; "" when it is not Tork code. */
TORK_API void tkL_where(tk_State *L, int level);
/* Raises a formatted message with the position of the caller. */
TORK_API void tkL_error(tk_State *L, const char *fmt, ...);
/* "invalid argument #<narg> to '<function>' (<msg>)". */
TORK_API void tkL_argerror(tk_State *L, int narg, const char *msg);
TORK_API void tkL_typeerror(tk_State *L, int narg, const char *tname);

TORK_API void        tkL_checkany(tk_State *L, int narg);
TORK_API void        tkL_checktype(tk_State *L, int narg, int t);
TORK_API double      tkL_checknumber(tk_State *L, int narg);
TORK_API double      tkL_optnumber(tk_State *L, int narg, double def);
TORK_API int         tkL_checkint(tk_State *L, int narg);   /* a number, truncated to int */
TORK_API int         tkL_optint(tk_State *L, int narg, int def);
TORK_API const char *tkL_checklstring(tk_State *L, int narg, size_t *len);
TORK_API const char *tkL_optlstring(tk_State *L, int narg, const char *def, size_t *len);
TORK_API int         tkL_checkboolean(tk_State *L, int narg);
TORK_API int         tkL_optboolean(tk_State *L, int narg, int def);
TORK_API int64_t     tkL_checkinteger64(tk_State *L, int narg);   /* an integer value */
TORK_API int64_t     tkL_optinteger64(tk_State *L, int narg, int64_t def);
TORK_API unsigned    tkL_checkunsigned(tk_State *L, int narg);
TORK_API unsigned    tkL_optunsigned(tk_State *L, int narg, unsigned def);
TORK_API const float *tkL_checkvector(tk_State *L, int narg);
TORK_API const float *tkL_optvector(tk_State *L, int narg, const float *def);
TORK_API void       *tkL_checkbuffer(tk_State *L, int narg, size_t *len);
/* The index of the string argument in lst (NULL-terminated), def when the
   argument is absent and def is not NULL. */
TORK_API int         tkL_checkoption(tk_State *L, int narg, const char *def, const char *const lst[]);
/* tk_checkstack, raising "stack overflow (msg)" when it fails. */
TORK_API void        tkL_checkstack(tk_State *L, int n, const char *msg);
#define tkL_checkinteger tkL_checkint
#define tkL_optinteger tkL_optint
#define tkL_checkstring(L, n) tkL_checklstring(L, n, NULL)
#define tkL_optstring(L, n, d) tkL_optlstring(L, n, d, NULL)
#define tkL_argcheck(L, cond, narg, msg) ((void)((cond) || (tkL_argerror(L, narg, msg), 0)))
#define tkL_argexpected(L, cond, narg, tname) ((void)((cond) || (tkL_typeerror(L, narg, tname), 0)))
#define tkL_opt(L, f, n, d) (tk_isnoneornil(L, (n)) ? (d) : f(L, (n)))

/* Metatables by name, kept in the registry. tkL_newmetatable pushes the
   one named tname, made if needed; returns 0 when it already existed. */
TORK_API int   tkL_newmetatable(tk_State *L, const char *tname);
#define tkL_getmetatable(L, n) tk_getfield(L, TK_REGISTRYINDEX, (n))
/* The payload of a userdata whose metatable is the one named tname, or of
   the tag; a type error otherwise. */
TORK_API void *tkL_checkudata(tk_State *L, int narg, const char *tname);
TORK_API void *tkL_checkudatatagged(tk_State *L, int narg, int tag);
/* Pushes field e of obj's metatable and returns its type, or pushes
   nothing and returns TK_TNIL. */
TORK_API int   tkL_getmetafield(tk_State *L, int obj, const char *e);
/* Calls metamethod e with obj, leaving its result: returns 0 when there is
   none. */
TORK_API int   tkL_callmeta(tk_State *L, int obj, const char *e);
/* Walks the dotted path fname from the table at idx, making missing
   tables, and pushes the last; returns NULL, or the part of fname that
   names a value that is not a table (then pushes nothing). */
TORK_API const char *tkL_findtable(tk_State *L, int idx, const char *fname, int szhint);
/* Named modules, as batteries register them (docs/batteries/README.md).
   tkL_registermodule stores a loader for name; tkL_findmodule pushes the
   module and returns 1, calling its loader (with name) the first time and
   caching the result, or returns 0 and pushes nothing when no module has
   that name. A host's require uses it for bare names. */
TORK_API void tkL_registermodule(tk_State *L, const char *name, tk_CFunction loader);
TORK_API int  tkL_findmodule(tk_State *L, const char *name);
/* Makes read-only each type table among the fields of the export table at
   idx: a table that is its own __index (docs/language/modules.md). Loaders
   call it once a module, or a lazily run part of one, has loaded. */
TORK_API void tkL_sealtypes(tk_State *L, int idx);
/* Bundles (docs/toolchain/build.md). tkL_loadbundle registers
   a bundle's files and library targets as modules and its aliases, and
   pushes its entry function, returning TK_OK; on failure it pushes the
   message and returns an error status, as tk_load does. tkL_openrequire
   sets the global require to require-by-string over registered modules,
   reading no files. */
TORK_API int  tkL_loadbundle(tk_State *L, const char *data, size_t size);
TORK_API void tkL_openrequire(tk_State *L);
/* tk_newstate with the default allocator. */
TORK_API tk_State *tkL_newstate(void);

/* String building: characters go into the inline
   buffer, then into a buffer object on the stack. While a tkL_Strbuf is in
   use it owns the stack slot above what was there at tkL_buffinit (only
   once it outgrew the inline buffer); tkL_addvalue takes the value on top,
   above that slot. tkL_pushresult leaves the string. */
#define TKL_BUFFERSIZE 512

typedef struct tkL_Strbuf {
    char *p;          /* next free character */
    char *end;
    tk_State *L;
    void *storage;    /* the buffer object's bytes, once in use */
    char buffer[TKL_BUFFERSIZE];
} tkL_Strbuf;
typedef tkL_Strbuf tkL_Buffer;

#define tkL_addchar(B, c) ((void)((B)->p < (B)->end || tkL_prepbuffsize(B, 1)), (*(B)->p++ = (char)(c)))
#define tkL_addstring(B, s) tkL_addlstring(B, s, strlen(s))

TORK_API void  tkL_buffinit(tk_State *L, tkL_Strbuf *B);
TORK_API char *tkL_buffinitsize(tk_State *L, tkL_Strbuf *B, size_t size);
/* Room for size more characters; returns where they go. */
TORK_API char *tkL_prepbuffsize(tkL_Strbuf *B, size_t size);
TORK_API void  tkL_addlstring(tkL_Strbuf *B, const char *s, size_t len);
/* Adds the string or number on top of the stack and pops it. */
TORK_API void  tkL_addvalue(tkL_Strbuf *B);
/* Adds tostring of the value at idx. */
TORK_API void  tkL_addvalueany(tkL_Strbuf *B, int idx);
TORK_API void  tkL_pushresult(tkL_Strbuf *B);
/* tkL_pushresult after writing size characters at tkL_prepbuffsize's
   pointer. */
TORK_API void  tkL_pushresultsize(tkL_Strbuf *B, size_t size);

/* tostring() of the value at idx: pushes the string and returns it. */
TORK_API const char *tkL_tolstring(tk_State *L, int idx, size_t *len);
/* The type name of the value at idx, honouring __type, as typeof gives it. */
TORK_API const char *tkL_typename(tk_State *L, int idx);

/* Pushes a traceback of L1 from level on (1 is the caller of the running
   C function), after msg when it is not NULL. */
TORK_API void tkL_traceback(tk_State *L, tk_State *L1, const char *msg, int level);

/* Open one standard library into the globals. */
TORK_API int tk_openbase(tk_State *L);
TORK_API int tk_opencoroutine(tk_State *L);
TORK_API int tk_openstring(tk_State *L);
TORK_API int tk_opentable(tk_State *L);
TORK_API int tk_openbit32(tk_State *L);
TORK_API int tk_openinteger(tk_State *L);
TORK_API int tk_openvector(tk_State *L);
TORK_API int tk_openbuffer(tk_State *L);
TORK_API int tk_openutf8(tk_State *L);
TORK_API int tk_openos(tk_State *L);
TORK_API int tk_opendebug(tk_State *L);
TORK_API int tk_opentask(tk_State *L);   /* the scheduler (docs/library/task.md) */

#ifdef __cplusplus
}
#endif

#endif
