/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork runtime API (docs/embedding/c-api.md).
**
** Stack indices are 1-based (docs/language/values.md): in a C function
** called with n arguments they are 1...n; negative indices count from the
** top (-1 is the top value).
*/
#ifndef TORK_H
#define TORK_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "torkconf.h"

/* The release (docs/embedding/README.md). */
#define TORK_VERSION_MAJOR 0
#define TORK_VERSION_MINOR 2
#define TORK_VERSION_PATCH 0
#define TORK_VERSION "0.2.0"

#ifdef __cplusplus
extern "C" {
#endif

/* A thread of execution. The first thread of a state is the state itself. */
typedef struct tk_State tk_State;

/* Optional AOT direct-binding tags for host C headers (--extern-header).
   Zero-cost in C; lets a C function with a custom symbol name bind to
   `Mod.name` or top-level `name` without any Tork-side annotations. */
#ifndef TORK_HOST
#define TORK_HOST(mod, name)
#endif
#ifndef TORK_HOST_GLOBAL
#define TORK_HOST_GLOBAL(name)
#endif

/* The host's allocator (docs/internals/values.md). nsize == 0 frees ptr; otherwise it
   behaves like realloc, with osize the old size (0 when ptr is NULL). */
typedef void *(*tk_Alloc)(void *ud, void *ptr, size_t osize, size_t nsize);

/* A C function: arguments at 1...tk_gettop(L); returns how many results it
   pushed. */
typedef int (*tk_CFunction)(tk_State *L);
typedef int (*tk_Continuation)(tk_State *L, int status);

/* State options. A zeroed tk_Config is the default. */
typedef struct tk_Config {
    uint64_t hash_seed;  /* string hash seed; pass a random one for untrusted scripts */
    size_t   heap_limit; /* bytes held from the allocator; 0 for no limit (docs/internals/values.md) */
    const uint8_t *bytecode_key; /* optional 32-byte key overriding TORK_PROFILE_HEADER key */
} tk_Config;

/* Status codes. */
enum {
    TK_OK,
    TK_YIELD,
    TK_ERRRUN,
    TK_ERRSYNTAX,
    TK_ERRMEM,
    TK_ERRERR,
    TK_BREAK,
    TK_ERRABORT  /* tk_abort: no script catches it (docs/internals/threads.md) */
};

/* Value types (docs/internals/values.md). */
enum {
    TK_TNONE = -1,
    TK_TNIL,
    TK_TBOOLEAN,
    TK_TNUMBER,
    TK_TINTEGER,
    TK_TVECTOR,
    TK_TLIGHTUSERDATA,
    TK_TSTRING,
    TK_TTABLE,
    TK_TFUNCTION,
    TK_TUSERDATA,
    TK_TBUFFER,
    TK_TTHREAD
};

/* All results of a call. */
#define TK_MULTRET (-1)

/* Values a C function may push without tk_checkstack. */
#define TK_MINSTACK 20

/* Pseudo-indices, outside the range of any stack index (docs/embedding/c-api.md). */
#define TK_MAXCSTACK 8000
#define TK_REGISTRYINDEX (-TK_MAXCSTACK - 2000)
#define TK_GLOBALSINDEX (-TK_MAXCSTACK - 2001)   /* docs/embedding/c-api.md */
#define tk_upvalueindex(i) (TK_GLOBALSINDEX - (i))   /* the first is tk_upvalueindex(1) */
#define TK_NOHANDLER 0                           /* tk_pcall without a handler (docs/embedding/c-api.md) */

/* Userdata tags are 0..<TK_UTAG_LIMIT; light userdata tags that can have
   a name (tk_setlightuserdataname) are 0..<TK_LUTAG_LIMIT. */
#define TK_UTAG_LIMIT 128
#define TK_LUTAG_LIMIT 128

/* No reference (tk_ref of nil). */
#define TK_NOREF (-1)

/* Memory categories (docs/internals/values.md): one byte per thread. */
#define TK_MEMCATS 256

/* tk_gc commands (docs/internals/gc.md). STOP pauses automatic steps; STEP
   still runs. */
enum {
    TK_GC_STOP,
    TK_GC_RESTART,
    TK_GC_COLLECT,
    TK_GC_COUNT,      /* heap in KB */
    TK_GC_COUNTB,     /* remainder of the heap in bytes, below 1 KB */
    TK_GC_ISRUNNING,
    TK_GC_STEP,       /* a step of arg KB of work; returns 1 when it ended a cycle */
    TK_GC_SETGOAL,    /* percent: the next cycle starts at live * goal; returns the old one */
    TK_GC_SETSTEPMUL, /* percent: work per step relative to allocation; returns the old one */
    TK_GC_SETSTEPSIZE /* KB allocated between steps; returns the old one */
};

/* The interrupt callback (docs/embedding/sandbox.md): called with gc >= 0 before and
   after each collection step, and with gc < 0 at the next loop back-edge
   or call after tk_requestinterrupt. Then it may raise an error to stop the
   script, or yield the coroutine with tk_yield(L, 0). */
typedef void (*tk_Interrupt)(tk_State *L, int gc);

typedef struct tk_Debug tk_Debug;
/* A debug hook (docs/embedding/c-api.md): runs with the thread stopped at an
   instruction; it may use the API, break (tk_break) or raise. */
typedef void (*tk_Hook)(tk_State *L, tk_Debug *ar);

/* Host callbacks (docs/embedding/c-api.md). */
typedef struct tk_Callbacks {
    void *userdata;
    tk_Interrupt interrupt;
    void (*panic)(tk_State *L, int status);  /* an error outside any protected call */
    void (*userthread)(tk_State *parent, tk_State *T);  /* T created; parent NULL when T is freed */
    int16_t (*useratom)(const char *s, size_t len);
    double (*clock)(tk_State *L);  /* seconds from a monotonic clock, for os.clock (docs/library/README.md) */
    tk_Hook debugbreak;       /* at a breakpoint (tk_breakpoint) */
    tk_Hook debugstep;        /* before each instruction while single-stepping (tk_singlestep) */
    tk_Hook debuginterrupt;   /* a coroutine L resumed stopped at a break; ar describes it */
    void (*debugprotectederror)(tk_State *L);  /* an error about to be caught (do/catch, try?, pcall,
                                                  a protected call a yield may cross), before the
                                                  frames unwind; it may break only at the last */
    /* Every object or block from the runtime's allocator: after it is made
       (osize its old size when grown; type a TK_T* value, or TK_TNONE for a
       block that is not an object; tag a userdata's), and before it is
       freed (docs/embedding/c-api.md). They must not call into the runtime. Set
       them through a pointer from a fresh tk_callbacks call: that call
       turns the reporting on until a collection cycle ends with both
       unset (docs/embedding/c-api.md). */
    void (*onallocate)(tk_State *L, void *block, size_t osize, size_t nsize, uint8_t memcat, int type, int tag);
    void (*onfree)(tk_State *L, void *block);
    void (*preresume)(tk_State *T);   /* before tk_resume runs T */
    void (*postresume)(tk_State *T);  /* after it stops: yield, return, break or error */
    void (*userfinalizer)(tk_State *L, tk_State *T);  /* T made to run finalizers, before the first */
} tk_Callbacks;

/* ---- State ---- */

/* cfg may be NULL; alloc may be NULL for the C library's realloc and free.
   Returns NULL when the allocator fails. */
TORK_API tk_State *tk_newstate(tk_Alloc alloc, void *ud, const tk_Config *cfg);
TORK_API void      tk_close(tk_State *L);
/* A new coroutine sharing L's globals, pushed on L (docs/internals/threads.md). */
TORK_API tk_State *tk_newthread(tk_State *L);
TORK_API void      tk_openlibs(tk_State *L);
/* Freezes the globals and every library and marks them a safe environment;
   tk_sandboxthread gives a thread its own writable environment over them
   (docs/embedding/sandbox.md). */
TORK_API void      tk_sandbox(tk_State *L);
TORK_API void      tk_sandboxthread(tk_State *T);
TORK_API tk_Callbacks *tk_callbacks(tk_State *L);
TORK_API tk_State *tk_mainthread(tk_State *L);
/* Back to a fresh thread with an empty stack; tk_isthreadreset tells
   whether it is one. */
TORK_API void      tk_resetthread(tk_State *L);
TORK_API int       tk_isthreadreset(tk_State *L);
/* A pointer the host keeps per thread; the runtime never reads it. */
TORK_API void     *tk_getthreaddata(tk_State *L);
TORK_API void      tk_setthreaddata(tk_State *L, void *data);
TORK_API tk_Alloc  tk_getallocf(tk_State *L, void **ud);
/* The memory cage (docs/embedding/c-api.md): from now on every block that holds
   collectable objects comes from alloc, as from tk_Alloc; type is the
   TK_T* type of a block holding one large object, TK_TNONE for a page of
   small ones. Other memory stays with the state's allocator. Call it right
   after tk_newstate, before the state makes a large object. */
typedef void *(*tk_CageAlloc)(void *ud, void *ptr, size_t osize, size_t nsize, int type);
TORK_API void      tk_setmemorycage(tk_State *L, tk_CageAlloc alloc, void *ud);

/* ---- Loading and calling ---- */

/* Loads bytecode, or the error buffer of a failed compile, as a function
   on top of the stack; env is a table's index or TK_GLOBALSINDEX. On
   failure pushes the message and returns TK_ERRSYNTAX. */
TORK_API int  tk_load(tk_State *L, const char *chunkname, const char *bytecode, size_t size, int env);
TORK_API void tk_call(tk_State *L, int nargs, int nresults);
TORK_API int  tk_pcall(tk_State *L, int nargs, int nresults, int errfunc);
TORK_API void tk_error(tk_State *L);   /* raises the value on top; never returns */
/* Stops L with TK_ERRABORT, which no script handler catches, without
   allocating. From a C function or a callback running on L
   (docs/internals/threads.md). Never returns. */
TORK_API void tk_abort(tk_State *L);
/* Re-raises the failure a protected call returned, with its error value on
   top: status is TK_ERRRUN, TK_ERRSYNTAX, TK_ERRMEM, TK_ERRERR or
   TK_ERRABORT, and is kept. Allocates nothing. Never returns. */
TORK_API void tk_rethrow(tk_State *L, int status);
/* Calls fn protected with ud as its only argument (a light userdata) and
   no results; on failure the error is on top. */
TORK_API int  tk_cpcall(tk_State *L, tk_CFunction fn, void *ud);
/* From a C function with a continuation (tk_pushcclosurek): a call or
   protected call the callee may yield across. `return tk_callyieldable(...)`
   returns the continuation's result, run at once with the status, or -1
   when the call yielded; the resume then runs the continuation. */
TORK_API int  tk_callyieldable(tk_State *L, int nargs, int nresults);
TORK_API int  tk_pcallyieldable(tk_State *L, int nargs, int nresults, int errfunc);
/* Concatenates the n values on top (with __concat), leaving the result;
   n = 0 pushes the empty string. */
TORK_API void tk_concat(tk_State *L, int n);

/* ---- Coroutines (docs/internals/threads.md) ---- */

/* Starts or continues T with nargs values from its top (below them, the
   function to start it with). Returns TK_YIELD with the yielded values on
   T's stack, TK_OK with the results when it returned, or an error status
   with the error on top; T is then dead. A message is pushed and TK_ERRRUN
   returned when T cannot be resumed. */
TORK_API int  tk_resume(tk_State *T, tk_State *from, int nargs);
/* Ends a C function: `return tk_yield(L, n)` yields its top n values. On
   the resume, the C function's continuation (tk_pushcclosurek) runs, or the
   resume's values become its results. */
TORK_API int  tk_yield(tk_State *L, int nresults);
TORK_API int  tk_status(tk_State *L);
TORK_API int  tk_isyieldable(tk_State *L);
/* Resumes T raising the value on top of T in the C function it yielded
   from, instead of returning its values. */
TORK_API int  tk_resumeerror(tk_State *T, tk_State *from);
/* co as seen from L: running, suspended, normal, finished or failed. */
enum { TK_CORUN, TK_COSUS, TK_CONOR, TK_COFIN, TK_COERR };
TORK_API int  tk_costatus(tk_State *L, tk_State *co);

/* ---- Stack ---- */

TORK_API int  tk_absindex(tk_State *L, int idx);
TORK_API int  tk_gettop(tk_State *L);
TORK_API void tk_settop(tk_State *L, int idx);
TORK_API void tk_pushvalue(tk_State *L, int idx);
TORK_API void tk_remove(tk_State *L, int idx);
TORK_API void tk_insert(tk_State *L, int idx);
TORK_API void tk_replace(tk_State *L, int idx);
TORK_API int  tk_checkstack(tk_State *L, int n);
/* tk_checkstack without the limit of TK_MAXCSTACK values per C frame; still
   bounded by the stack's maximum, an error past it. */
TORK_API void tk_rawcheckstack(tk_State *L, int n);
/* Moves the top n values of from onto to, or pushes a copy of from's value
   at idx onto to; both threads of one state. */
TORK_API void tk_xmove(tk_State *from, tk_State *to, int n);
TORK_API void tk_xpush(tk_State *from, tk_State *to, int idx);
#define tk_pop(L, n) tk_settop(L, -(n)-1)

/* ---- Push ---- */

TORK_API void tk_pushnil(tk_State *L);
TORK_API void tk_pushboolean(tk_State *L, int b);
TORK_API void tk_pushnumber(tk_State *L, double n);
TORK_API void tk_pushinteger(tk_State *L, int64_t i);
TORK_API void tk_pushvector(tk_State *L, float x, float y, float z);
TORK_API void tk_pushlstring(tk_State *L, const char *s, size_t len);
TORK_API void tk_pushstring(tk_State *L, const char *s);
TORK_API const char *tk_pushfstring(tk_State *L, const char *fmt, ...);
TORK_API const char *tk_pushvfstring(tk_State *L, const char *fmt, va_list ap);
TORK_API void tk_pushcclosure(tk_State *L, tk_CFunction fn, const char *name, int nup);
TORK_API void tk_pushcclosurek(tk_State *L, tk_CFunction fn, const char *name, int nup, tk_Continuation k);
TORK_API void tk_pushlightuserdata(tk_State *L, void *p, uint32_t tag);
TORK_API void tk_pushunsigned(tk_State *L, unsigned n);
/* Pushes L itself; returns 1 when it is the main thread. */
TORK_API int  tk_pushthread(tk_State *L);
#define tk_pushcfunction(L, fn, name) tk_pushcclosure(L, fn, name, 0)

/* ---- Read ---- */

TORK_API int          tk_type(tk_State *L, int idx);
TORK_API const char  *tk_typename(tk_State *L, int type);
TORK_API int          tk_isnumber(tk_State *L, int idx);   /* a number, or a string that converts */
TORK_API int          tk_isstring(tk_State *L, int idx);   /* a string or a number */
TORK_API int          tk_iscfunction(tk_State *L, int idx);
TORK_API int          tk_toboolean(tk_State *L, int idx);
TORK_API double       tk_tonumberx(tk_State *L, int idx, int *ok);
TORK_API int64_t      tk_tointegerx(tk_State *L, int idx, int *ok);
TORK_API const float *tk_tovector(tk_State *L, int idx);
/* A string or a number (a number is converted in place); NULL otherwise. */
TORK_API const char  *tk_tolstring(tk_State *L, int idx, size_t *len);
TORK_API void        *tk_touserdata(tk_State *L, int idx);
TORK_API void        *tk_touserdatatagged(tk_State *L, int idx, int tag);
TORK_API int          tk_userdatatag(tk_State *L, int idx);
TORK_API void        *tk_tolightuserdata(tk_State *L, int idx, uint32_t *tag);
/* The thread at idx, or NULL; valid while the thread is reachable. */
TORK_API tk_State   *tk_tothread(tk_State *L, int idx);
TORK_API const void  *tk_topointer(tk_State *L, int idx);
TORK_API size_t       tk_objlen(tk_State *L, int idx);     /* raw length of a string, table or userdata */
TORK_API int          tk_rawequal(tk_State *L, int a, int b);
TORK_API int          tk_equal(tk_State *L, int a, int b);  /* may call __eq */
TORK_API int          tk_lessthan(tk_State *L, int a, int b);
/* A number through a 64-bit integer, wrapping to 32 bits. */
TORK_API unsigned     tk_tounsignedx(tk_State *L, int idx, int *ok);
/* A string (not a number) and its host atom (tk_Callbacks.useratom), or
   NULL. */
TORK_API const char  *tk_tolstringatom(tk_State *L, int idx, size_t *len, int *atom);
TORK_API void        *tk_tolightuserdatatagged(tk_State *L, int idx, uint32_t tag);
TORK_API int          tk_lightuserdatatag(tk_State *L, int idx);   /* -1 when not light userdata */
#define tk_tounsigned(L, i) tk_tounsignedx(L, i, NULL)
#define tk_pushlightuserdatatagged(L, p, tag) tk_pushlightuserdata(L, p, tag)
#define tk_tostringatom(L, i, atom) tk_tolstringatom(L, i, NULL, atom)
#define tk_tonumber(L, i) tk_tonumberx(L, i, NULL)
#define tk_tointeger(L, i) tk_tointegerx(L, i, NULL)
#define tk_tostring(L, i) tk_tolstring(L, i, NULL)
#define tk_isnil(L, i) (tk_type(L, i) == TK_TNIL)
#define tk_isnone(L, i) (tk_type(L, i) == TK_TNONE)
#define tk_isnoneornil(L, i) (tk_type(L, i) <= TK_TNIL)
#define tk_istable(L, i) (tk_type(L, i) == TK_TTABLE)
#define tk_isfunction(L, i) (tk_type(L, i) == TK_TFUNCTION)

/* ---- Tables. Getters return the type of the value pushed. ---- */

TORK_API void tk_createtable(tk_State *L, int narr, int nhash);
TORK_API int  tk_gettable(tk_State *L, int idx);
TORK_API int  tk_getfield(tk_State *L, int idx, const char *k);
TORK_API int  tk_rawget(tk_State *L, int idx);
TORK_API int  tk_rawgeti(tk_State *L, int idx, int64_t n);   /* key n as a number, 1-based */
TORK_API void tk_settable(tk_State *L, int idx);
TORK_API void tk_setfield(tk_State *L, int idx, const char *k);
TORK_API void tk_rawset(tk_State *L, int idx);
TORK_API void tk_rawseti(tk_State *L, int idx, int64_t n);
TORK_API int  tk_next(tk_State *L, int idx);
TORK_API int  tk_getmetatable(tk_State *L, int idx);
TORK_API void tk_setmetatable(tk_State *L, int idx);
TORK_API void tk_freeze(tk_State *L, int idx);
/* The table that method calls on tables fall back to (docs/language/values.md). */
TORK_API void tk_settablemethods(tk_State *L);   /* pops a table or nil */
TORK_API int  tk_gettablemethods(tk_State *L);   /* pushes it or nil; returns its type */
TORK_API int  tk_rawgetfield(tk_State *L, int idx, const char *k);
TORK_API void tk_rawsetfield(tk_State *L, int idx, const char *k);
/* Raw access with a light userdata key. */
TORK_API int  tk_rawgetptagged(tk_State *L, int idx, void *p, uint32_t tag);
TORK_API void tk_rawsetptagged(tk_State *L, int idx, void *p, uint32_t tag);
#define tk_rawgetp(L, idx, p) tk_rawgetptagged(L, idx, p, 0)
#define tk_rawsetp(L, idx, p) tk_rawsetptagged(L, idx, p, 0)
/* Iterates without a key: start with iter 0; each call pushes a key and
   its value and returns the next iter, or returns -1 at the end. */
TORK_API int  tk_rawiter(tk_State *L, int idx, int iter);
/* Read-only can be turned off again from C, unlike freeze in Tork. */
TORK_API void tk_setreadonly(tk_State *L, int idx, int enabled);
TORK_API int  tk_getreadonly(tk_State *L, int idx);
/* A safe environment lets the interpreter cache global lookups
   (docs/internals/tables.md). */
TORK_API void tk_setsafeenv(tk_State *L, int idx, int enabled);
TORK_API void tk_clonetable(tk_State *L, int idx);   /* pushes a shallow copy */
TORK_API void tk_cleartable(tk_State *L, int idx);
/* The environment of a function or thread: pushes it (nil for other
   values); tk_setfenv pops a table and sets it, returning 0 when the value
   has no environment. */
TORK_API void tk_getfenv(tk_State *L, int idx);
TORK_API int  tk_setfenv(tk_State *L, int idx);
#define tk_newtable(L) tk_createtable(L, 0, 0)
#define tk_getglobal(L, k) tk_getfield(L, TK_GLOBALSINDEX, k)
#define tk_setglobal(L, k) tk_setfield(L, TK_GLOBALSINDEX, k)

/* ---- Userdata (docs/embedding/c-api.md) ---- */

TORK_API void *tk_newuserdata(tk_State *L, size_t size);
/* A new userdata with the tag's metatable, if one is set. */
TORK_API void *tk_newuserdatatagged(tk_State *L, size_t size, int tag);
/* Destructors run when the collector frees the userdata. They get only the
   payload and must not call into the runtime. */
typedef void (*tk_Destructor)(void *payload);
TORK_API void         tk_setuserdatadtor(tk_State *L, int tag, tk_Destructor dtor);
TORK_API tk_Destructor tk_getuserdatadtor(tk_State *L, int tag);
/* A userdata with its own destructor instead of its tag's. */
TORK_API void *tk_newuserdatadtor(tk_State *L, size_t size, tk_Destructor dtor);
TORK_API void  tk_setuserdatatag(tk_State *L, int idx, int tag);
/* Pops a table (or nil) and makes it the metatable of new userdata with the
   tag. */
TORK_API void  tk_setuserdatametatable(tk_State *L, int tag);
TORK_API void  tk_getuserdatametatable(tk_State *L, int tag);
#define tk_newuserdatataggedwithmetatable(L, size, tag) tk_newuserdatatagged(L, size, tag)
/* The __type of the tag's metatable, or "userdata". */
TORK_API const char *tk_getuserdataname(tk_State *L, int tag);
/* The name typeof gives light userdata with the tag; set once. */
TORK_API void        tk_setlightuserdataname(tk_State *L, int tag, const char *name);
TORK_API const char *tk_getlightuserdataname(tk_State *L, int tag);

/* ---- The host's objects in the collection (docs/internals/gc.md): when the
   collector marks a userdata of the tag, markfn runs with its payload, so
   the host can mark its native objects. The embedder callback runs when a
   cycle starts, with markref NULL (forget what was marked), and again at
   the end of marking with markref, for each reference reachable from a
   native object marked since; it is called until it marks nothing new. A
   weak reference keeps its value only while markref marks it. These
   callbacks run inside the collector: they may only read the state. A
   state with either set runs only major cycles. ---- */

typedef void (*tk_UserdataMark)(tk_State *L, void *payload);
typedef void (*tk_EmbedderMark)(tk_State *L, int ref);
typedef void (*tk_EmbedderGc)(tk_State *L, tk_EmbedderMark markref);
TORK_API void tk_setuserdatamark(tk_State *L, int tag, tk_UserdataMark markfn);
TORK_API void tk_setembeddergc(tk_State *L, tk_EmbedderGc fn);
/* A weak reference to the value at idx (TK_NOREF for nil); tk_weakunref
   frees it and returns TK_NOREF; tk_getweakref pushes the value, nil once
   collected, and returns its type. */
TORK_API int  tk_weakref(tk_State *L, int idx);
TORK_API int  tk_weakunref(tk_State *L, int ref);
TORK_API int  tk_getweakref(tk_State *L, int ref);

/* ---- Direct userdata access (docs/embedding/c-api.md): the interpreter calls
   these instead of the userdata's __index, __newindex and __namecall
   functions, with the key's atom and a slot cached per instruction (0 at
   first; shared by every tag: a callback must check a slot another tag's
   callback set). get and set run in the C frame the metamethod would
   (arguments: the userdata and the key, and the value for set; get pushes
   one result). namecall runs as the __namecall function, and returns its
   result count or -1 for a yield. Only the metamethods the tag's metatable
   has when registering are replaced; returns 0 when the tag has no
   metatable. ---- */

typedef void (*tk_UserdataDirectAccess)(tk_State *L, void *data, int atom, uint16_t *cachedslot, int utag);
typedef int  (*tk_UserdataDirectNamecall)(tk_State *L, void *data, int atom, uint16_t *cachedslot, int utag);
TORK_API int tk_registeruserdatadirectaccess(tk_State *L, int tag, tk_UserdataDirectAccess get,
                                             tk_UserdataDirectAccess set, tk_UserdataDirectNamecall namecall);
/* A getter for one field of userdata with the tag, run without a call
   frame: it gets the payload and writes the field's value with
   tk_userdatadirectfield_set*. It takes precedence over __index. */
typedef void (*tk_UserdataDirectFieldGet)(void *payload, void *result);
TORK_API void tk_registeruserdatadirectfieldget(tk_State *L, int tag, const char *field, tk_UserdataDirectFieldGet fn);
TORK_API void tk_userdatadirectfield_setnumber(void *result, double n);
TORK_API void tk_userdatadirectfield_setvector(void *result, float x, float y, float z);
TORK_API void tk_userdatadirectfield_setboolean(void *result, int b);
TORK_API void tk_userdatadirectfield_setinteger64(void *result, int64_t n);
TORK_API void tk_userdatadirectfield_setnil(void *result);

/* ---- Buffers: zeroed blocks of bytes (docs/library/README.md). ---- */

TORK_API void *tk_newbuffer(tk_State *L, size_t size);
/* The bytes of the buffer at idx and its length, or NULL. */
TORK_API void *tk_tobuffer(tk_State *L, int idx, size_t *len);

/* ---- References ---- */

/* A reference to the value at idx, which stays on the stack (TK_NOREF for
   nil); tk_getref pushes it. */
TORK_API int  tk_ref(tk_State *L, int idx);
TORK_API void tk_unref(tk_State *L, int ref);
TORK_API void tk_getref(tk_State *L, int ref);

/* ---- Host method calls: obj.m() on a userdata whose metatable has
   __namecall calls it, with the method name available here, and its atom
   when the useratom callback is set (docs/embedding/c-api.md). ---- */

TORK_API const char *tk_namecallatom(tk_State *L, int *atom);

/* ---- Debugging (docs/embedding/c-api.md). tk_getinfo fills ar for the function
   at level (0 is the running function, 1 its caller), or for the function
   at stack index level when level is negative; what holds the options
   's' (source, what, linedefined), 'l' (currentline), 'n' (name),
   'a' (nparams, isvararg), 'u' (nupvals) and 'f' (pushes the function).
   Returns 0 when there is no such level. ---- */

#define TK_IDSIZE 64

struct tk_Debug {
    const char *name;           /* n: the declared name, or NULL */
    const char *what;           /* s: "Tork" or "C" */
    const char *source;         /* s: the chunk name it was loaded with */
    const char *short_src;      /* s: a printable form of source */
    int linedefined;            /* s */
    int currentline;            /* l: -1 when there is none */
    int protoid;                /* p: unique in the state for each prototype; 0 for C */
    int bytecodeid;             /* p: the prototype's index in its bytecode; -1 for C */
    unsigned char nupvals;      /* u */
    unsigned char nparams;      /* a */
    char isvararg;              /* a */
    void *userdata;             /* tk_callhook's; NULL in other hooks */
    char ssbuf[TK_IDSIZE];
};

TORK_API int tk_getinfo(tk_State *L, int level, const char *what, tk_Debug *ar);
TORK_API int tk_stackdepth(tk_State *L);   /* frames above the base: level 0 is the running one */
/* Pushes argument n (from 1) of the Tork function at level; 0 when it has
   none. */
TORK_API int tk_getargument(tk_State *L, int level, int n);
/* Local n (from 1, in scope at the frame's instruction) of the Tork
   function at level: pushes its value, or sets it from the popped top, and
   returns its name; NULL when there is none. Names need debug level 2. */
TORK_API const char *tk_getlocal(tk_State *L, int level, int n);
TORK_API const char *tk_setlocal(tk_State *L, int level, int n);
/* Upvalue n (from 1) of the function at funcindex, pushed or set from the
   popped top; returns its name, "" without one (C functions, debug level
   below 2), or NULL when there is no upvalue n. */
TORK_API const char *tk_getupvalue(tk_State *L, int funcindex, int n);
TORK_API const char *tk_setupvalue(tk_State *L, int funcindex, int n);
/* The identity of the shared variable that upvalue n of the Tork function
   at funcindex captures, the same for every closure sharing it; NULL for a
   value capture, a C function or no upvalue n. */
TORK_API const void *tk_upvalueid(tk_State *L, int funcindex, int n);
/* Makes upvalue n1 of the function at f1 share upvalue n2 of the function
   at f2; both shared variables of Tork functions. Returns 1, or 0 and
   changes nothing. Allocates nothing. */
TORK_API int tk_upvaluejoin(tk_State *L, int f1, int n1, int f2, int n2);
/* Breaks: from a debug hook, stops the thread where it is; from a C
   function, `return tk_break(L)` stops after it, as tk_yield. tk_resume
   then returns TK_BREAK; the next resume continues at the instruction (a
   breakpoint's hook runs again there). */
TORK_API int  tk_break(tk_State *L);
/* While on, debugstep runs before each instruction of L; it takes effect
   when L next enters the interpreter (a call from C, a resume). */
TORK_API void tk_singlestep(tk_State *L, int enabled);
/* Sets or clears a breakpoint on the instructions of the first line at or
   after line that has any, in the Tork function at funcindex and the
   functions it defines; returns that line, or -1. */
TORK_API int  tk_breakpoint(tk_State *L, int funcindex, int line, int enabled);
TORK_API int  tk_atbreakpoint(tk_State *L);   /* from a hook: stopped at a breakpoint */
/* Runs hook on a thread stopped at a yield or break, with ar->userdata. */
TORK_API void tk_callhook(tk_State *L, tk_Hook hook, void *userdata);
/* A short trace of L's frames, one per line, pushed as a string and
   returned (docs/embedding/c-api.md). */
TORK_API const char *tk_debugtrace(tk_State *L);

/* Coverage (docs/embedding/c-api.md): with tkc_Options.coverage set, the compiler
   counts each statement's runs. For the Tork function at funcindex and
   each function it defines (depth 0, 1, ...), cb gets hits per line: -1
   for a line without counted code, else the largest count there. */
typedef void (*tk_Coverage)(void *ctx, const char *function, int linedefined, int depth, const int *hits, size_t size);
TORK_API void tk_getcoverage(tk_State *L, int funcindex, void *ctx, tk_Coverage cb);

/* A new closure of the Tork function at idx's prototype, with its
   upvalues and environment, pushed. */
TORK_API void tk_clonefunction(tk_State *L, int idx);
/* Writes a JSON description of the heap (docs/embedding/c-api.md): every object
   with its type, size, memory category and references, then the roots.
   category may be NULL; else it names memory categories. */
typedef void (*tk_HeapWriter)(void *ctx, const char *s, size_t len);
TORK_API void tk_heapdump(tk_State *L, void *ctx, tk_HeapWriter writer, const char *(*category)(tk_State *L, uint8_t memcat));
/* Whether the function at idx is a main chunk that declares public names
   (docs/language/modules.md). */
TORK_API int tk_usesexport(tk_State *L, int idx);
/* Pushes the bytecode listing of the Tork function at idx and of every
   function nested in it, for tools (docs/toolchain/disasm.md, docs/toolchain/repl.md).
   Raises an error for any other value. The format may change. */
TORK_API void tk_disasm(tk_State *L, int idx);

/* ---- GC, memory. tk_totalbytes with a negative category returns the
   total. ---- */

TORK_API int    tk_gc(tk_State *L, int what, int arg);
TORK_API void   tk_setinterrupt(tk_State *L, tk_Interrupt fn);
/* Safe from another thread or a signal handler: it only sets a flag. */
TORK_API void   tk_requestinterrupt(tk_State *L);
TORK_API void   tk_setmemcat(tk_State *L, int category);
/* Seconds from the host's clock (tk_Callbacks.clock), or processor time
   from C's clock() when the host sets none. */
TORK_API double tk_clock(tk_State *L);
TORK_API size_t tk_totalbytes(tk_State *L, int category);
/* Bytes allocated per second since the last cycle ended, or -1 when that
   was under a millisecond ago. The first call returns -1: the collector
   keeps the times only from then on. */
TORK_API int64_t tk_allocationrate(tk_State *L);
/* A keyed permutation of pointer values, so a host can show identities
   (heap dumps, tostring) without revealing addresses; the identity until a
   key is set. */
TORK_API void      tk_setpointerencodekey(tk_State *L, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
TORK_API uintptr_t tk_encodepointer(tk_State *L, uintptr_t p);

/* ---- Finalizers (docs/internals/gc.md): a table registered here has its
   metatable's __deinit called once, after the collector finds it
   unreachable, on a finalizer thread at the next safe point; also by
   tk_runfinalizers and tk_close. ---- */

TORK_API void tk_addfinalizer(tk_State *L, int idx);
/* Whether finalizers are waiting to run. */
TORK_API int  tk_hasfinalizers(tk_State *L);
/* Runs pending finalizers for up to budget seconds (all when budget <= 0);
   returns the number still pending. */
TORK_API int  tk_runfinalizers(tk_State *L, double budget);
/* Called with the error when a finalizer fails; NULL restores the default,
   which prints to stderr. */
TORK_API void tk_setfinalizererror(tk_State *L, tk_CFunction handler);

/* ---- Task scheduler: the optional task library (docs/library/task.md). ---- */

/* Resumes the timers due at now and the tasks ready when it starts, until
   budget seconds have passed (no limit when budget <= 0); returns the
   number of tasks not finished (docs/library/task.md). */
TORK_API int    tk_taskstep(tk_State *L, double now, double budget);
/* 0 when a task is ready, the seconds from the last step's now until the
   first timer, or -1 when no task can run without the host (docs/library/task.md). */
TORK_API double tk_tasknext(tk_State *L);
/* A reference to the running task, or TK_NOREF outside a task. A host
   operation takes one, returns tk_yield(L, 0), and later passes it, once,
   to tk_taskresume or tk_taskfail, which release it. */
TORK_API int    tk_taskcurrent(tk_State *L);
/* Pops nresults values and makes them the results of the call the task is
   suspended in, and queues it. Returns 1, or 0 when the task no longer
   waits (it was cancelled), which drops the values. */
TORK_API int    tk_taskresume(tk_State *L, int task, int nresults);
/* Pops a value and raises it in the task where it is suspended, and queues
   it. Returns as tk_taskresume. */
TORK_API int    tk_taskfail(tk_State *L, int task);
/* Called with the error and the task when a task fails with nobody waiting
   for it; NULL restores the default, which prints to stderr. */
TORK_API void   tk_settaskerror(tk_State *L, tk_CFunction handler);

#ifdef __cplusplus
}
#endif

#ifndef TORK_NO_COMPILER
#include "tork_compile.h"
#endif

#endif
