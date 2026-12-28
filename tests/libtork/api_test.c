/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** docs/embedding/c-api.md: a small host using only the public API (tork.h,
** tork_lib.h, tork_compile.h): C functions called from Tork and Tork called
** from C, userdata with tags, destructors and __namecall atoms, errors
** crossing the boundary both ways, references, 1-based stack indices,
** (docs/internals/gc.md) a host stepping the collector itself, (4.2) coroutines
** driven from C with a C function that yields and continues, (4.3) a
** host interrupting a running script from a signal handler, and (8.4) the
** rest of the C API: direct userdata access, the host's objects in the
** collection, string building, debugging, the memory cage and the
** allocation callbacks.
*/
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "tork.h"
#include "tork_lib.h"
#include "tork_math.h"
#include "tork_concurrency.h"
#include "tork_foundation.h"

#define CHECK(c) \
    do { \
        if (!(c)) { \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1); \
        } \
    } while (0)

static void runnamed(tk_State *L, const char *name, const char *src)
{
    if (tk_loadstring(L, name, src, strlen(src), TK_GLOBALSINDEX) != TK_OK ||
        tk_pcall(L, 0, 0, TK_NOHANDLER) != TK_OK) {
        fprintf(stderr, "script failed: %s\n", tk_tostring(L, -1));
        exit(1);
    }
}

static void run(tk_State *L, const char *src)
{
    if (tk_dostring(L, src) != TK_OK) {
        fprintf(stderr, "script failed: %s\n", tk_tostring(L, -1));
        exit(1);
    }
}

/* ---- C functions. ---- */

/* Its arguments as one string: the count, then each ("-" for nil). */
static int c_args(tk_State *L)
{
    char buf[128];
    int n = tk_gettop(L), i;
    size_t k = (size_t)snprintf(buf, sizeof buf, "%d", n);
    for (i = 1; i <= n && k < sizeof buf; i++)
        k += (size_t)snprintf(buf + k, sizeof buf - k, " %s", tk_isnil(L, i) ? "-" : tk_isstring(L, i) ? tk_tostring(L, i) : "?");
    tk_pushstring(L, buf);
    return 1;
}

static int c_add(tk_State *L)
{
    double a = tkL_checknumber(L, 1), b = tkL_checknumber(L, 2);
    tk_pushnumber(L, a + b);
    return 1;
}

static int hoststringprefix(tk_State *L)
{
    tk_pushboolean(L, 1);
    return 1;
}

static int registrationsetter(tk_State *L)
{
    CHECK(tk_gettop(L) == 3 && tk_isfunction(L, 3));
    CHECK(tk_checkstack(L, 200));
    tk_gc(L, TK_GC_COLLECT, 0);
    tk_pushvalue(L, 2); tk_pushvalue(L, 3);
    tk_rawset(L, tk_upvalueindex(1));
    return 0;
}

/* A host may install methods before opening the standard libraries. */
static void hoststringmethods(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    const void *prefix;
    CHECK(L);
    tk_pushstring(L, "");
    tk_createtable(L, 0, 1);
    tk_createtable(L, 0, 2);
    tk_pushcfunction(L, hoststringprefix, "hasPrefix");
    prefix = tk_topointer(L, -1);
    tk_setfield(L, -2, "hasPrefix");
    tk_pushboolean(L, 0);
    tk_setfield(L, -2, "hasSuffix");
    tk_setfield(L, -2, "__index");
    tk_setmetatable(L, -2);
    tk_pop(L, 1);
    tk_openlibs(L);
    tk_pushstring(L, "");
    CHECK(tk_getmetatable(L, -1));
    CHECK(tk_getfield(L, -1, "__index") == TK_TTABLE);
    CHECK(tk_getfield(L, -1, "hasPrefix") == TK_TFUNCTION);
    CHECK(tk_topointer(L, -1) == prefix);
    tk_pop(L, 1);
    CHECK(tk_getfield(L, -1, "hasSuffix") == TK_TBOOLEAN);
    CHECK(!tk_toboolean(L, -1));
    tk_settop(L, 0);
    run(L, "assert((\"host\").hasPrefix(\"different\"))");
    {
        static const tkL_Reg fields[] = {
            {"first", hoststringprefix}, {"second", hoststringprefix}, {NULL, NULL}
        };
        int i;
        tk_createtable(L, 0, 2); /* the setter's storage */
        tk_createtable(L, 0, 0); /* the registration target */
        tk_createtable(L, 0, 1);
        tk_pushvalue(L, 1); tk_pushcclosure(L, registrationsetter, "register", 1);
        tk_setfield(L, -2, "__newindex"); tk_setmetatable(L, -2);
        tkL_register(L, NULL, fields);
        CHECK(tk_gettop(L) == 2);
        for (i = 0; fields[i].name; i++) {
            CHECK(tk_rawgetfield(L, 2, fields[i].name) == TK_TNIL); tk_pop(L, 1);
            CHECK(tk_rawgetfield(L, 1, fields[i].name) == TK_TFUNCTION);
            tk_call(L, 0, 1); CHECK(tk_toboolean(L, -1)); tk_pop(L, 1);
        }
        tk_settop(L, 0);
    }
    tk_close(L);
}

/* Battery imports must be canonical, isolated, retryable and free of globals. */
typedef struct MathAlloc { size_t live, calls, fail; } MathAlloc;
static void *mathalloc(void *ud, void *p, size_t old, size_t n)
{
    MathAlloc *a = (MathAlloc *)ud;
    void *r;
    if (!n) { free(p); a->live -= old; return NULL; }
    a->calls++;
    if (a->fail && a->calls >= a->fail) return NULL;
    r = realloc(p, n);
    if (r) a->live = a->live - old + n;
    return r;
}
static int realizemath(tk_State *L) { CHECK(tkL_findmodule(L, "Math")); return 1; }
static int realizeconcurrency(tk_State *L) { CHECK(tkL_findmodule(L, "Concurrency")); return 1; }
static int realizefoundation(tk_State *L) { CHECK(tkL_findmodule(L, "Foundation")); return 1; }
static void mathdtor(void *p) { (void)p; }

static void importfailures(tk_CFunction loader)
{
    int offset, failed = 0, succeeded = 0;
    for (offset = 1; offset <= 2048; offset++) {
        MathAlloc a = {0, 0, 0};
        tk_State *L = tk_newstate(mathalloc, &a, NULL);
        int status;
        const void *module;
        CHECK(L); tk_openlibs(L);
        tork_open_math(L); tork_open_concurrency(L); tork_open_foundation(L);
        tk_sandbox(L);
        tk_pushcfunction(L, loader, "battery.import");
        a.fail = a.calls + (size_t)offset;
        status = tk_pcall(L, 0, 1, 0); a.fail = 0;
        if (status != TK_OK) {
            CHECK(status == TK_ERRMEM || status == TK_ERRRUN); failed++;
            tk_pop(L, 1);
            tk_pushcfunction(L, loader, "battery.retry");
            CHECK(tk_pcall(L, 0, 1, 0) == TK_OK);
        } else succeeded++;
        CHECK(tk_istable(L, -1)); module = tk_topointer(L, -1); tk_pop(L, 1);
        tork_open_math(L); tork_open_concurrency(L); tork_open_foundation(L);
        tk_pushcfunction(L, loader, "battery.cached");
        CHECK(tk_pcall(L, 0, 1, 0) == TK_OK && tk_topointer(L, -1) == module);
        tk_pop(L, 1);
        CHECK(tk_getglobal(L, "Math") == TK_TNIL); tk_pop(L, 1);
        CHECK(tk_getglobal(L, "Concurrency") == TK_TNIL); tk_pop(L, 1);
        tk_close(L); CHECK(a.live == 0);
        if (succeeded) break;
    }
    CHECK(failed && succeeded);
}

static void mathinitialization(void)
{
    int slot, kind;
    for (slot = 0; slot < 3; slot++) for (kind = 0; kind < 2; kind++) {
        tk_State *L = tkL_newstate();
        const void *meta;
        int tag = TORK_MATH_UTAG + slot;
        CHECK(L); tk_openlibs(L); tork_open_math(L);
        if (kind) tk_setuserdatadtor(L, tag, mathdtor);
        else { tk_createtable(L, 0, 0); tk_setuserdatametatable(L, tag); }
        tk_getuserdatametatable(L, tag); meta = tk_topointer(L, -1); tk_pop(L, 1);
        tk_pushcfunction(L, realizemath, "Math.import");
        CHECK(tk_pcall(L, 0, 1, 0) == TK_ERRRUN); tk_pop(L, 1);
        tk_getuserdatametatable(L, tag); CHECK(meta == tk_topointer(L, -1)); tk_pop(L, 1);
        if (kind) CHECK(tk_getuserdatadtor(L, tag) == mathdtor);
        tk_close(L);
    }
    importfailures(realizemath);
    {
        tk_State *L = tkL_newstate(), *other = tkL_newstate(), *T;
        const void *module;
        CHECK(L && other); tk_openlibs(L); tk_openlibs(other);
        CHECK(tk_getglobal(L, "Math") == TK_TNIL); tk_pop(L, 1);
        CHECK(!tkL_findmodule(L, "Math") && !tkL_findmodule(L, "Concurrency"));
        tork_open_math(L); tork_open_math(other); tkL_openrequire(L); tkL_openrequire(other);
        run(L, "import Math; Math.seedRandom(7); expected = Math.random(); Math.seedRandom(7)");
        CHECK(tkL_findmodule(L, "Math")); module = tk_topointer(L, -1); tk_pop(L, 1);
        tk_sandbox(L); T = tk_newthread(L); tk_sandboxthread(T);
        tk_createtable(T, 0, 0); tk_setglobal(T, "Math");
        tork_open_math(T);
        CHECK(tkL_findmodule(T, "Math") && tk_topointer(T, -1) == module); tk_pop(T, 1);
        CHECK(tk_getglobal(T, "Math") == TK_TTABLE && tk_topointer(T, -1) != module); tk_pop(T, 1);
        run(T, "import Math; assert(Math.Easing.inQuad(0.5) == 0.25); assert(Math.random() == expected)");
        run(other, "import Math; Math.seedRandom(7); expected = Math.random(); assert(expected >= 0)");
        run(L, "import Math; Math.seedRandom(7); assert(Math.random() == expected)");
        tk_close(other); tk_close(L);
    }
    {
        tk_State *L = tkL_newstate();
        CHECK(L); tk_openlibs(L); tkL_openrequire(L); tork_open_foundation(L);
        tk_pushcfunction(L, realizefoundation, "Foundation.missing");
        CHECK(tk_pcall(L, 0, 1, 0) == TK_ERRRUN); tk_pop(L, 1);
        tork_open_math(L);
        run(L, "Math = [random: { () in error(\"shadowed\") }]; import Foundation; assert(#(try Foundation.UUID()).uuidString == 36)");
        CHECK(tkL_findmodule(L, "Math")); tk_pop(L, 1);
        tk_close(L);
    }
    importfailures(realizefoundation);
}

static void concurrencyinitialization(void)
{
    tk_State *L = tkL_newstate(), *T;
    CHECK(L); tork_open_concurrency(L);
    tk_pushcfunction(L, realizeconcurrency, "Concurrency.missing");
    CHECK(tk_pcall(L, 0, 1, 0) == TK_ERRRUN); tk_pop(L, 1);
    tk_openlibs(L); tkL_openrequire(L);
    run(L, "import Concurrency; let s = Concurrency.AsyncStream({ c in c.yield(3); c.finish() }); assert(s.next() == 3)");
    run(L, "queued = 0; Task { queued += 1 }");
    tork_open_concurrency(L); tk_opentask(L);
    CHECK(tk_taskstep(L, 0, 0) == 0);
    run(L, "assert(queued == 1)");
    tk_sandbox(L); T = tk_newthread(L); tk_sandboxthread(T);
    tk_createtable(T, 0, 0); tk_setglobal(T, "Task");
    run(T, "import Concurrency; let ch = Concurrency.Channel(1); assert(try ch.trySend(9)); assert(ch.tryReceive() == 9)");
    tk_close(L);
    /* First imports from a sandboxed child use canonical module dependencies,
       even when that child shadows the corresponding globals. */
    L = tkL_newstate(); CHECK(L); tk_openlibs(L); tkL_openrequire(L);
    tork_open_math(L); tork_open_concurrency(L); tork_open_foundation(L);
    tk_sandbox(L); T = tk_newthread(L); tk_sandboxthread(T);
    tk_createtable(T, 0, 0); tk_setglobal(T, "Task");
    tk_createtable(T, 0, 0); tk_setglobal(T, "Math");
    run(T, "import Math; import Concurrency; import Foundation; "
           "assert(Math.sqrt(81) == 9); "
           "let ch = Concurrency.Channel(1); assert(try ch.trySend(7)); assert(ch.tryReceive() == 7); "
           "assert(String(Foundation.Duration.seconds(1)) == \"1 seconds\"); "
           "assert(#(try Foundation.UUID()).uuidString == 36)");
    tk_close(L);
    importfailures(realizeconcurrency);
}

/* Calls its first argument with the rest, and returns every result plus the
   count: Tork called from C inside a call from Tork. */
static int c_apply(tk_State *L)
{
    int n = tk_gettop(L);
    tkL_checktype(L, 1, TK_TFUNCTION);
    tk_call(L, n - 1, TK_MULTRET);
    tk_pushnumber(L, tk_gettop(L));
    return tk_gettop(L);
}

static int c_fail(tk_State *L)
{
    tkL_error(L, "c failure %d", 42);
    return 0;
}

/* Upvalues of a C closure: a counter. */
static int c_counter(tk_State *L)
{
    double n = tk_tonumber(L, tk_upvalueindex(1)) + 1;
    tk_pushnumber(L, n);
    tk_replace(L, tk_upvalueindex(1));
    tk_pushnumber(L, n);
    return 1;
}

/* Yields 7; on the resume its continuation returns ten times the value it
   was resumed with. */
static int c_yieldk_cont(tk_State *L, int status)
{
    CHECK(status == TK_OK && tk_gettop(L) == 1);
    tk_pushnumber(L, tk_tonumber(L, -1) * 10);
    return 1;
}

static int c_yieldk(tk_State *L)
{
    tk_pushnumber(L, 7);
    return tk_yield(L, 1);
}

/* ---- Interrupts: a timer signal requests one; the callback stops the
   script, or yields it when it runs in a coroutine. ---- */

static tk_State *interrupted;
static int interrupts;

static void onalarm(int sig)
{
    /* Installed again: with System V semantics (glibc in C99 mode) the
       handler is reset after each signal. */
    signal(sig, onalarm);
    tk_requestinterrupt(interrupted);
}

static void oninterrupt(tk_State *L, int gc)
{
    if (gc >= 0)
        return;
    interrupts++;
    if (tk_isyieldable(L)) {
        tk_yield(L, 0);
        return;
    }
    tkL_error(L, "timeout");
}

static void settimer(void)
{
    struct itimerval t;
    memset(&t, 0, sizeof t);
    t.it_value.tv_usec = 20000;
    setitimer(ITIMER_REAL, &t, NULL);
}

/* ---- Userdata: a vector type with a tag, a destructor and __namecall. ---- */

#define VEC_TAG 7
enum { ATOM_LENGTH = 1, ATOM_SCALE = 2 };

typedef struct Vec {
    double x, y;
} Vec;

static int destroyed;

static void vec_dtor(void *p)
{
    Vec *v = (Vec *)p;
    CHECK(v->x == 3 || v->x == 6 || v->x == 0);
    destroyed++;
}

static int16_t atomof(const char *s, size_t len)
{
    if (len == 6 && memcmp(s, "length", 6) == 0)
        return ATOM_LENGTH;
    if (len == 5 && memcmp(s, "scale", 5) == 0)
        return ATOM_SCALE;
    return -1;
}

static int vec_new(tk_State *L)
{
    Vec *v = (Vec *)tk_newuserdatatagged(L, sizeof(Vec), VEC_TAG);
    v->x = tkL_checknumber(L, 1);
    v->y = tkL_checknumber(L, 2);
    return 1;
}

static Vec *checkvec(tk_State *L, int i)
{
    Vec *v = (Vec *)tk_touserdatatagged(L, i, VEC_TAG);
    if (v == NULL)
        tkL_typeerror(L, i, "Vec");
    return v;
}

static int vec_namecall(tk_State *L)
{
    Vec *v = checkvec(L, 1);
    int atom;
    const char *name = tk_namecallatom(L, &atom);
    switch (atom) {
    case ATOM_LENGTH:
        tk_pushnumber(L, v->x * v->x + v->y * v->y);
        return 1;
    case ATOM_SCALE: {
        double k = tkL_checknumber(L, 2);
        Vec *r = (Vec *)tk_newuserdatatagged(L, sizeof(Vec), VEC_TAG);
        r->x = v->x * k;
        r->y = v->y * k;
        return 1;
    }
    default:
        tkL_error(L, "%s is not a method of Vec", name ? name : "?");
        return 0;
    }
}

static int vec_index(tk_State *L)
{
    Vec *v = checkvec(L, 1);
    const char *k = tkL_checkstring(L, 2);
    if (strcmp(k, "x") == 0)
        tk_pushnumber(L, v->x);
    else if (strcmp(k, "y") == 0)
        tk_pushnumber(L, v->y);
    else
        tk_pushnil(L);
    return 1;
}

static void openvec(tk_State *L)
{
    tk_callbacks(L)->useratom = atomof;
    tk_setuserdatadtor(L, VEC_TAG, vec_dtor);
    tk_createtable(L, 0, 3);
    tk_pushcfunction(L, vec_namecall, "namecall");
    tk_setfield(L, -2, "__namecall");
    tk_pushcfunction(L, vec_index, "index");
    tk_setfield(L, -2, "__index");
    tk_pushstring(L, "Vec");
    tk_setfield(L, -2, "__type");
    tk_setuserdatametatable(L, VEC_TAG);
    tk_pushcfunction(L, vec_new, "Vec");
    tk_setglobal(L, "Vec");
}

static void *countalloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    size_t *live = (size_t *)ud;
    *live = *live - osize + nsize;
    if (nsize == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, nsize);
}

/* A host with asynchronous operations (docs/library/task.md):
   fetch(name) starts an operation and suspends the task; the host finishes
   operations later, in its own order, with a result or an error. */
#define MAXOPS 8
static int opref[MAXOPS];
static char opname[MAXOPS][16];
static int nops, taskerrors;

static int c_fetch(tk_State *L)
{
    const char *name = tk_tostring(L, 1);
    CHECK(nops < MAXOPS && name);
    opref[nops] = tk_taskcurrent(L);
    if (opref[nops] == TK_NOREF) {
        tk_pushstring(L, "fetch outside a task");
        tk_error(L);
    }
    snprintf(opname[nops], sizeof opname[nops], "%s", name);
    nops++;
    return tk_yield(L, 0);
}

static int c_taskerror(tk_State *L)
{
    CHECK(strcmp(tk_tostring(L, 1), "host:12: lost") == 0 && tk_istable(L, 2));
    taskerrors++;
    return 0;
}

/* Finishes the oldest operation: "bad" fails, others return name .. "!". */
static void finishop(tk_State *L)
{
    int i;
    CHECK(nops > 0);
    if (strcmp(opname[0], "bad") == 0) {
        tk_pushstring(L, "no such page");
        tk_taskfail(L, opref[0]);
    } else {
        tk_pushfstring(L, "%s!", opname[0]);
        tk_pushnumber(L, 200);
        tk_taskresume(L, opref[0], 2);
    }
    for (i = 1; i < nops; i++) {
        opref[i - 1] = opref[i];
        memcpy(opname[i - 1], opname[i], sizeof opname[i]);
    }
    nops--;
}

/* Finalizers from C (docs/internals/gc.md): counted by both kinds of
   instance. */
static int finalized;

static int c_finalized(tk_State *L)
{
    (void)L;
    finalized++;
    return 0;
}

static void hostfinalizers(tk_State *L)
{
    tk_pushcfunction(L, c_finalized, "finalized");
    tk_setglobal(L, "finalized");
    runnamed(L, "=fin", "class Handle { deinit { finalized() } }\n"
                        "held = Handle()\n"
                        "makeHandle = { () in let dropped = Handle() }\n"
                        "do { let dropped = Handle() }");
    /* A plain table registered from C, its finalizer a C function. */
    tk_newtable(L);
    tk_newtable(L);
    tk_pushcfunction(L, c_finalized, "__deinit");
    tk_setfield(L, -2, "__deinit");
    tk_setmetatable(L, -2);
    tk_addfinalizer(L, -1);
    tk_pop(L, 1);
}

/* ---- Host control (docs/internals/threads.md, docs/internals/gc.md):
   aborts no script catches, failures passed on with their status, threads C
   calls without resuming them, shared variables.
   ---- */

static int guardedstatus;

static int c_stop(tk_State *L)
{
    tk_abort(L);
    return 0;
}

/* Runs its argument, as a host's native call does, then passes a failure
   on unchanged. */
static int c_guarded(tk_State *L)
{
    guardedstatus = tk_pcall(L, 0, 0, TK_NOHANDLER);
    if (guardedstatus != TK_OK)
        tk_rethrow(L, guardedstatus);
    return 0;
}

static void onabort(tk_State *L, int gc)
{
    if (gc < 0)
        tk_abort(L);
}

/* The script must stop with TK_ERRABORT, a nil error and nothing caught. */
static void aborts(tk_State *L, const char *src)
{
    CHECK(tk_loadstring(L, "=abort", src, strlen(src), TK_GLOBALSINDEX) == TK_OK);
    CHECK(tk_pcall(L, 0, 0, 1) == TK_ERRABORT && tk_isnil(L, -1));
    tk_pop(L, 1);
    tk_getglobal(L, "caught");
    CHECK(tk_isnil(L, -1));
    tk_pop(L, 1);
}

static void hostcontrol(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL), *T;
    const void *id;
    tk_openlibs(L);
    tk_pushcfunction(L, c_stop, "stop");
    tk_setglobal(L, "stop");
    tk_pushcfunction(L, c_guarded, "guarded");
    tk_setglobal(L, "guarded");
    /* The host's message handler (index 1) does not run for an abort. */
    run(L, "handler = { e in caught = true; return e }");
    tk_getglobal(L, "handler");
    aborts(L, "do { stop() } catch { caught = true }");
    aborts(L, "let (ok, e) = pcall(stop)\ncaught = true");
    aborts(L, "xpcall(stop, { e in caught = true; return e })\ncaught = true");
    /* An abort raised by the message handler is just as terminal, both
       before and after the protected call crosses a yield. */
    aborts(L, "xpcall({ error(\"bad\") }, { e in stop() })\ncaught = true");
    aborts(L, "let co = Coroutine.create({\n"
              "    xpcall({ Coroutine.yield(); error(\"bad\") }, { e in stop() })\n"
              "    caught = true\n"
              "})\nCoroutine.resume(co)\nCoroutine.resume(co)\ncaught = true");
    aborts(L, "Coroutine.resume(Coroutine.create({ do { stop() } catch { caught = true } }))\n"
              "caught = true");
    aborts(L, "do { guarded(stop) } catch { caught = true }");
    CHECK(guardedstatus == TK_ERRABORT);
    /* A script that catches every error is still stopped at an interrupt. */
    tk_setinterrupt(L, onabort);
    tk_requestinterrupt(L);
    aborts(L, "while true { do { while true { } } catch { caught = true } }");
    tk_setinterrupt(L, NULL);
    tk_settop(L, 0);

    /* A coroutine C calls without resuming it keeps what its registers
       hold while collection cycles start and end during the call. */
    T = tk_newthread(L);
    run(L, "churn = {\n"
           "    for i in 1...300 {\n"
           "        let keep = [i, i + 1]\n"
           "        for _ in 1...300 { let garbage = [0, 0, 0] }\n"
           "        assert(keep[1] == i && keep[2] == i + 1)\n"
           "    }\n"
           "}");
    tk_getglobal(T, "churn");
    CHECK(tk_pcall(T, 0, 0, TK_NOHANDLER) == TK_OK);
    tk_settop(L, 0);

    /* Shared variables: one identity per variable, none for a value
       capture; a joined closure sees the other variable. */
    run(L, "var shared = 1\n"
           "var other = 10\n"
           "let fixed = 5\n"
           "inc = { shared += 1 }\n"
           "get = { shared }\n"
           "setOther = { other = 20 }\n"
           "getFixed = { fixed }");
    tk_getglobal(L, "inc");
    tk_getglobal(L, "get");
    tk_getglobal(L, "setOther");
    tk_getglobal(L, "getFixed");
    id = tk_upvalueid(L, 1, 1);
    CHECK(id != NULL && id == tk_upvalueid(L, 2, 1) && tk_upvalueid(L, 3, 1) != id);
    CHECK(tk_upvalueid(L, 4, 1) == NULL && tk_upvalueid(L, 1, 2) == NULL);
    CHECK(!tk_upvaluejoin(L, 2, 1, 4, 1) && tk_upvaluejoin(L, 2, 1, 3, 1));
    CHECK(tk_upvalueid(L, 2, 1) == tk_upvalueid(L, 3, 1));
    tk_pushvalue(L, 3);
    tk_call(L, 0, 0);
    tk_pushvalue(L, 1);
    tk_call(L, 0, 0);
    tk_pushvalue(L, 2);
    tk_call(L, 0, 1);
    CHECK(tk_tonumber(L, -1) == 20);
    tk_close(L);
}

static void hosttasks(tk_State *L)
{
    const char *src =
        "results = []\n"
        "let a = Task { () async in let (body, code) = await fetch(\"a\"); results.append(body .. code) }\n"
        "let b = Task { () async in\n"
        "    await Task.sleep(2)\n"
        "    let (ok, e) = pcall(fetch, \"bad\")\n"
        "    results.append(e)\n"
        "    return await fetch(\"b\")\n"
        "}\n"
        "Task { () async in results.append(\"b gave \" .. (await b)) }\n"
        "Task.delay(1, { results.append(\"timer\") })\n"
        "let orphan = Task { () async in await Task.sleep(5); fetch(\"never\") }\n"
        "Task { () async in await Task.sleep(3); error(\"lost\") }\n"
        "Task { () async in await Task.sleep(4); orphan.cancel() }\n";
    double now = 0;
    int left, steps = 0;
    tk_pushcfunction(L, c_fetch, "fetch");
    tk_setglobal(L, "fetch");
    tk_settaskerror(L, c_taskerror);
    CHECK(tk_taskcurrent(L) == TK_NOREF);
    runnamed(L, "=host", src);
    /* The host loop: run what is ready, finish one operation per turn, and
       jump the clock to the next timer when nothing else can happen. */
    while ((left = tk_taskstep(L, now, 0)) > 0) {
        double next = tk_tasknext(L);
        CHECK(++steps < 100);
        if (next == 0)
            continue;
        if (nops > 0)
            finishop(L);
        else if (next > 0)
            now += next;
        else
            break;
    }
    CHECK(left == 0 && nops == 0 && taskerrors == 1);
    runnamed(L, "=check", "assert(results.joined(separator: \",\") == \"a!200,timer,no such page,b gave b!\", results.joined(separator: \",\"))");
    tk_settaskerror(L, NULL);
}


/* ---- docs/embedding/c-api.md: the rest of the C API. ---- */

#define PT_TAG 9
enum { ATOM_Z = 3, ATOM_SUM = 4 };

typedef struct Pt {
    double x, y, z;
} Pt;

static int16_t ptatom(const char *s, size_t len)
{
    if (len == 1 && *s == 'z')
        return ATOM_Z;
    if (len == 3 && memcmp(s, "sum", 3) == 0)
        return ATOM_SUM;
    return atomof(s, len);
}

static void pt_x(void *p, void *res) { tk_userdatadirectfield_setnumber(res, ((Pt *)p)->x); }
static void pt_y(void *p, void *res) { tk_userdatadirectfield_setnumber(res, ((Pt *)p)->y); }

static int slotseen[4], nslots;

static void pt_get(tk_State *L, void *p, int atom, uint16_t *slot, int tag)
{
    CHECK(tag == PT_TAG);
    if (nslots < 4)
        slotseen[nslots++] = *slot;
    *slot = 7; /* the next run of the same instruction sees it */
    if (atom == ATOM_Z)
        tk_pushnumber(L, ((Pt *)p)->z);
    else
        tk_pushnil(L);
}

static void pt_set(tk_State *L, void *p, int atom, uint16_t *slot, int tag)
{
    (void)slot;
    (void)tag;
    if (atom != ATOM_Z)
        tkL_error(L, "cannot set %s", tk_tostring(L, 2));
    ((Pt *)p)->z = tkL_checknumber(L, 3);
}

static int pt_namecall(tk_State *L, void *p, int atom, uint16_t *slot, int tag)
{
    Pt *v = (Pt *)p;
    (void)slot;
    (void)tag;
    if (atom != ATOM_SUM)
        tkL_error(L, "no method");
    tk_pushnumber(L, v->x + v->y + v->z + tkL_optnumber(L, 2, 0));
    return 1;
}

static int pt_slow(tk_State *L)
{
    tkL_error(L, "the metamethod ran instead of the direct callback");
    return 0;
}

static int pt_new(tk_State *L)
{
    Pt *v = (Pt *)tk_newuserdatatagged(L, sizeof(Pt), PT_TAG);
    v->x = tkL_checknumber(L, 1);
    v->y = tkL_checknumber(L, 2);
    v->z = 0;
    return 1;
}

static void directaccess(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    tk_openlibs(L);
    openvec(L);
    tk_callbacks(L)->useratom = ptatom;
    tk_createtable(L, 0, 3);
    tk_pushcfunction(L, pt_slow, "__index");
    tk_setfield(L, -2, "__index");
    tk_pushcfunction(L, pt_slow, "__newindex");
    tk_setfield(L, -2, "__newindex");
    tk_pushcfunction(L, pt_slow, "__namecall");
    tk_setfield(L, -2, "__namecall");
    tk_setuserdatametatable(L, PT_TAG);
    CHECK(tk_registeruserdatadirectaccess(L, PT_TAG, pt_get, pt_set, pt_namecall));
    tk_registeruserdatadirectfieldget(L, PT_TAG, "x", pt_x);
    tk_registeruserdatadirectfieldget(L, PT_TAG, "y", pt_y);
    tk_pushcfunction(L, pt_new, "Point");
    tk_setglobal(L, "Point");
    run(L, "let p = Point(1, 2)\n"
           "var s = 0\n"
           "for _ in 1...3 { s += p.x + p.y }\n"
           "assert(s == 9)\n"
           "p.z = 4\n"
           "for _ in 1...2 { assert(p.z == 4) }\n"
           "assert(p.w == nil)\n"
           "assert(p.sum() == 7 && p.sum(p.sum()) == 14)\n"
           /* A method call in the arguments does not change the outer
              call's name (it was read after them). */
           "let v = Vec(3, 4)\n"
           "assert(v.scale(v.length() - 24).length() == 25)\n"
           "let (ok, e) = pcall({ p.q = 1 })\n"
           "assert(!ok && e.firstRange(of: \"cannot set q\") != nil, e)");
    /* Each instruction's slot: 0 at first, then what the callback left
       (p.z twice in the loop, then p.w). */
    CHECK(nslots == 3 && slotseen[0] == 0 && slotseen[1] == 7 && slotseen[2] == 0);
    tk_close(L);
}

/* Native objects holding weak references, kept alive by the userdata
   that stand for them (docs/internals/gc.md). */
#define NAT_TAG 10
typedef struct Native {
    int ref, marked, done;
} Native;

static Native natives[2];

static void nat_mark(tk_State *L, void *p)
{
    (void)L;
    natives[*(int *)p].marked = 1;
}

static void embeddergc(tk_State *L, tk_EmbedderMark markref)
{
    int i;
    for (i = 0; i < 2; i++) {
        if (markref == NULL) {
            natives[i].marked = natives[i].done = 0;
        } else if (natives[i].marked && !natives[i].done) {
            natives[i].done = 1;
            markref(L, natives[i].ref);
        }
    }
}

static void hostobjects(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    int i;
    tk_openlibs(L);
    tk_setuserdatamark(L, NAT_TAG, nat_mark);
    tk_setembeddergc(L, embeddergc);
    for (i = 0; i < 2; i++) {
        tk_newtable(L);
        natives[i].ref = tk_weakref(L, -1);
        tk_pop(L, 1);
    }
    *(int *)tk_newuserdatatagged(L, sizeof(int), NAT_TAG) = 0;
    tk_setglobal(L, "holder"); /* stands for native 0 */
    tk_gc(L, TK_GC_COLLECT, 0);
    CHECK(tk_getweakref(L, natives[0].ref) == TK_TTABLE);
    CHECK(tk_getweakref(L, natives[1].ref) == TK_TNIL);
    tk_settop(L, 0);
    tk_pushnil(L);
    tk_setglobal(L, "holder");
    tk_gc(L, TK_GC_COLLECT, 0);
    CHECK(tk_getweakref(L, natives[0].ref) == TK_TNIL);
    CHECK(tk_weakunref(L, natives[0].ref) == TK_NOREF);
    tk_close(L);
}

/* String building past the inline buffer, with values added from the
   stack while the buffer object is on it. */
static void strbuf(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    tkL_Strbuf b;
    int i;
    tk_pushstring(L, "below");
    tkL_buffinit(L, &b);
    for (i = 0; i < 300; i++) {
        tkL_addchar(&b, 'a' + i % 26);
        tk_pushnumber(L, i % 10);
        tkL_addvalue(&b);
    }
    tk_pushboolean(L, 1);
    tkL_addvalueany(&b, -1);
    tk_pop(L, 1);
    tkL_addstring(&b, "!");
    tkL_pushresult(&b);
    {
        size_t len;
        const char *s = tk_tolstring(L, -1, &len);
        CHECK(len == 600 + 4 + 1 && memcmp(s, "a0b1c2", 6) == 0 && memcmp(s + 600, "true!", 5) == 0);
    }
    CHECK(tk_gettop(L) == 2 && strcmp(tk_tostring(L, 1), "below") == 0);
    tk_close(L);
}

/* Debugging (docs/embedding/c-api.md). */
static int breakhits, steps;
static char tracebuf[512];

static void onbreak(tk_State *L, tk_Debug *ar)
{
    const char *name;
    breakhits++;
    CHECK(tk_atbreakpoint(L));
    CHECK(ar->currentline == 3);
    if (breakhits % 2 == 0)
        return; /* the hook runs again when the thread resumes */
    CHECK(tk_getargument(L, 0, 2) && tk_tonumber(L, -1) == 20);
    tk_pop(L, 1);
    name = tk_getlocal(L, 0, 3);
    CHECK(name && strcmp(name, "c") == 0 && tk_tonumber(L, -1) == 30);
    tk_pop(L, 1);
    tk_pushnumber(L, 100);
    CHECK(strcmp(tk_setlocal(L, 0, 3), "c") == 0);
    CHECK(tk_getlocal(L, 0, 9) == NULL);
    snprintf(tracebuf, sizeof tracebuf, "%s", tk_debugtrace(L));
    tk_pop(L, 1);
    tk_break(L);
}

static void onstep(tk_State *L, tk_Debug *ar)
{
    (void)L;
    (void)ar;
    steps++;
}

static int linehits[8];

static void oncoverage(void *ctx, const char *fn, int linedefined, int depth, const int *hits, size_t size)
{
    size_t i;
    (void)ctx;
    (void)linedefined;
    if (fn && strcmp(fn, "loop") == 0 && depth == 1)
        for (i = 0; i < size && i < 8; i++)
            linehits[i] = hits[i];
}

static int c_relay_cont(tk_State *L, int status)
{
    CHECK(status == TK_OK);
    tk_pushnumber(L, tk_tonumber(L, -1) + 1);
    return 1;
}

/* Calls its argument, which yields, and adds one to its result. */
static int c_relay(tk_State *L)
{
    return tk_callyieldable(L, 0, 1);
}

static void loaddebug(tk_State *L, const char *src, int coverage)
{
    tkc_Options opt;
    size_t n;
    char *bc;
    memset(&opt, 0, sizeof opt);
    opt.optimize = 1;
    opt.debuginfo = 2;
    opt.coverage = coverage;
    bc = tkc_compile(src, strlen(src), "=dbg", &opt, &n);
    CHECK(tk_load(L, "=dbg", bc, n, TK_GLOBALSINDEX) == TK_OK);
    tkc_free(bc);
}

static void debugging(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL), *T;
    tk_Debug ar;
    tk_openlibs(L);
    tk_callbacks(L)->debugbreak = onbreak;
    loaddebug(L, "target = { a, b in\n"
                 "    let c = a + b\n"
                 "    let d = c * 2\n"
                 "    return d\n"
                 "}\n"
                 "var n = 5\n"
                 "getn = { n }", 0);
    tk_call(L, 0, 0);
    tk_getglobal(L, "target");
    CHECK(tk_breakpoint(L, -1, 3, 1) == 3);
    T = tk_newthread(L);
    tk_pushvalue(L, -2);
    tk_xmove(L, T, 1);
    tk_pushnumber(T, 10);
    tk_pushnumber(T, 20);
    CHECK(tk_resume(T, L, 2) == TK_BREAK && breakhits == 1);
    CHECK(tk_costatus(L, T) == TK_CONOR && strstr(tracebuf, "dbg:3") != NULL);
    CHECK(tk_resume(T, L, 0) == TK_OK && breakhits == 2 && tk_tonumber(T, -1) == 200);
    tk_settop(L, 0);
    /* Upvalue names, and the prototype's identity. */
    tk_getglobal(L, "getn");
    CHECK(strcmp(tk_getupvalue(L, -1, 1), "n") == 0 && tk_tonumber(L, -1) == 5);
    tk_pop(L, 1);
    tk_pushnumber(L, 8);
    CHECK(strcmp(tk_setupvalue(L, -2, 1), "n") == 0);
    tk_pushvalue(L, -1);
    tk_call(L, 0, 1);
    CHECK(tk_tonumber(L, -1) == 8);
    tk_pop(L, 1);
    CHECK(tk_getinfo(L, -1, "p", &ar) && ar.protoid > 0 && ar.bytecodeid >= 0);
    tk_settop(L, 0);

    /* Single-stepping counts every instruction of the call. */
    tk_callbacks(L)->debugstep = onstep;
    tk_getglobal(L, "getn");
    T = tk_newthread(L);
    tk_singlestep(T, 1);
    tk_pushvalue(L, -2);
    tk_xmove(L, T, 1);
    CHECK(tk_resume(T, L, 0) == TK_OK && steps == 2); /* UGET, RET */
    tk_settop(L, 0);

    /* Coverage: each statement's runs. */
    loaddebug(L, "func loop() {\n"
                 "    var s = 0\n"
                 "    for i in 1...3 {\n"
                 "        s += i\n"
                 "    }\n"
                 "    return s\n"
                 "}\n"
                 "loop()", 1);
    tk_pushvalue(L, -1);
    tk_call(L, 0, 0);
    tk_getcoverage(L, -1, NULL, oncoverage);
    CHECK(linehits[2] == 1 && linehits[4] == 3 && linehits[6] == 1 && linehits[5] == -1);
    tk_settop(L, 0);

    /* A C call a yield crosses: the continuation finishes it. */
    tk_pushcclosurek(L, c_relay, "relay", 0, c_relay_cont);
    tk_setglobal(L, "relay");
    run(L, "let co = Coroutine.create({ return relay({ Coroutine.yield(1); return 41 }) })\n"
           "let (ok1, y) = Coroutine.resume(co)\n"
           "assert(ok1 && y == 1)\n"
           "let (ok2, r) = Coroutine.resume(co)\n"
           "assert(ok2 && r == 42 && Coroutine.status(co) == \"dead\", String(r))");
    tk_close(L);
}

/* The cage, and the allocation callbacks. */
static size_t caged, cagecalls;
static long objects;

static void *cage(void *ud, void *ptr, size_t osize, size_t nsize, int type)
{
    (void)type;
    cagecalls++;
    return countalloc(ud, ptr, osize, nsize);
}

static void onallocate(tk_State *L, void *block, size_t osize, size_t nsize, uint8_t memcat, int type, int tag)
{
    (void)L;
    (void)memcat;
    (void)tag;
    CHECK(block != NULL && nsize > 0);
    if (osize == 0 && type != TK_TNONE)
        objects++;
}

static void onfree(tk_State *L, void *block)
{
    (void)L;
    CHECK(block != NULL);
}

static size_t dumped, braces;

static void writer(void *ctx, const char *s, size_t len)
{
    size_t i;
    (void)ctx;
    for (i = 0; i < len; i++)
        braces += s[i] == '{' ? 1 : s[i] == '}' ? (size_t)-1 : 0;
    dumped += len;
}

static int c_cp(tk_State *L)
{
    if (tk_touserdata(L, 1) == NULL)
        tkL_error(L, "no data");
    *(int *)tk_touserdata(L, 1) = 1;
    return 0;
}

static int dtors;
static void own_dtor(void *p) { dtors += *(int *)p; }

static void memory(void)
{
    size_t live = 0, host;
    tk_State *L = tk_newstate(countalloc, &live, NULL);
    int flag = 0;
    uintptr_t a, b;
    tk_setmemorycage(L, cage, &caged);
    tk_callbacks(L)->onallocate = onallocate;
    tk_callbacks(L)->onfree = onfree;
    tk_openlibs(L);
    run(L, "var t = [:]\n"
           "for i in 1...2000 { t[i] = \"s\" .. i }\n"
           "big = String(repeating: \"x\", count: 5000)");
    CHECK(caged > 0 && cagecalls > 0 && objects > 2000);
    host = live;
    tk_heapdump(L, NULL, writer, NULL);
    CHECK(dumped > 0 && braces == 0);

    /* Pointer encoding is a permutation once keyed. */
    CHECK(tk_encodepointer(L, 0x1000) == 0x1000);
    tk_setpointerencodekey(L, 1, 2, 3, 4);
    a = tk_encodepointer(L, 0x1000);
    b = tk_encodepointer(L, 0x1008);
    CHECK(a != 0x1000 && a != b);

    /* A protected C call, failing and not. */
    CHECK(tk_cpcall(L, c_cp, NULL) == TK_ERRRUN && strstr(tk_tostring(L, -1), "no data"));
    tk_pop(L, 1);
    CHECK(tk_cpcall(L, c_cp, &flag) == TK_OK && flag == 1);

    /* A userdata's own destructor; a tag set later. */
    *(int *)tk_newuserdatadtor(L, sizeof(int), own_dtor) = 5;
    tk_pop(L, 1);
    tk_newuserdata(L, 4);
    tk_setuserdatatag(L, -1, VEC_TAG);
    CHECK(tk_userdatatag(L, -1) == VEC_TAG);
    tk_pop(L, 1);
    tk_gc(L, TK_GC_COLLECT, 0);
    CHECK(dtors == 5);

    /* Threads. */
    {
        tk_State *T = tk_newthread(L);
        CHECK(tk_mainthread(T) == L && tk_isthreadreset(T));
        tk_setthreaddata(T, &flag);
        CHECK(tk_getthreaddata(T) == &flag && tk_costatus(L, T) == TK_COFIN);
        tk_pushnumber(L, 3);
        tk_xpush(L, T, -1);
        CHECK(!tk_isthreadreset(T) && tk_tonumber(T, -1) == 3);
        tk_resetthread(T);
        CHECK(tk_isthreadreset(T));
        tk_settop(L, 0);
    }
    tk_close(L);
    CHECK(caged == 0 && live == 0 && host > 0);
}

/* Raw iteration and table flags. */
static void tables(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    int it = 0, n = 0;
    double sum = 0;
    tk_createtable(L, 3, 2);
    for (n = 1; n <= 3; n++) {
        tk_pushnumber(L, n);
        tk_rawseti(L, -2, n);
    }
    tk_pushnumber(L, 10);
    tk_rawsetfield(L, -2, "a");
    tk_pushnumber(L, 20);
    tk_rawsetptagged(L, -2, &it, 3);
    n = 0;
    while ((it = tk_rawiter(L, -1, it)) >= 0) {
        sum += tk_tonumber(L, -1);
        n++;
        tk_pop(L, 2);
    }
    CHECK(n == 5 && sum == 36);
    CHECK(tk_rawgetptagged(L, -1, &it, 3) == TK_TNUMBER && tk_rawgetptagged(L, -2, &it, 4) == TK_TNIL);
    tk_pop(L, 2);
    tk_setreadonly(L, -1, 1);
    CHECK(tk_getreadonly(L, -1));
    tk_setreadonly(L, -1, 0);
    tk_clonetable(L, -1);
    CHECK(tk_rawgetfield(L, -1, "a") == TK_TNUMBER);
    tk_close(L);
}

/* The compiler's host options (docs/embedding/c-api.md). */
static void onlibconstant(void *ud, const char *lib, const char *member, tkc_Constant *k)
{
    (void)ud;
    (void)lib;
    if (strcmp(member, "Red") == 0) {
        k->type = TK_TNUMBER;
        k->n = 7;
    } else if (strcmp(member, "Name") == 0) {
        k->type = TK_TSTRING;
        k->s = "red";
        k->len = 3;
    }
}

static int c_notvector(tk_State *L)
{
    tk_pushboolean(L, 0);
    return 1;
}

/* A namespace's module the host names is called plainly, through a selection
   or the namespace (docs/language/modules.md#sub-modules). */
static int onsubmodule(void *ud, const char *ns, const char *name)
{
    (void)ud;
    return strcmp(ns, "Store") == 0 && strcmp(name, "Money") == 0;
}

static int c_twice(tk_State *L)
{
    tk_pushnumber(L, tk_type(L, 1) == TK_TNUMBER ? tk_tonumber(L, 1) * 2 : -1);
    return 1;
}

static int c_store(tk_State *L)
{
    tk_getfield(L, TK_REGISTRYINDEX, "Store");
    return 1;
}

static void submodules(void)
{
    const char *src = "import Store.Money\nimport Store\na = Money.amount(21)\nb = Store.Money.amount(4)\n";
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    tkc_Options opt;
    size_t n;
    char *bc;
    int pass;
    tk_openlibs(L);
    tk_newtable(L);
    tk_newtable(L);
    tk_pushcfunction(L, c_twice, "amount");
    tk_setfield(L, -2, "amount");
    tk_setfield(L, -2, "Money");
    tk_setfield(L, TK_REGISTRYINDEX, "Store");
    tk_pushcfunction(L, c_store, "require");
    tk_setglobal(L, "require");
    memset(&opt, 0, sizeof opt);
    for (pass = 0; pass < 2; pass++) {
        /* Without the host's answer both are method calls: the module is self. */
        opt.submodule = pass == 0 ? onsubmodule : NULL;
        bc = tkc_compile(src, strlen(src), "=submodules", &opt, &n);
        CHECK(tk_load(L, "=submodules", bc, n, TK_GLOBALSINDEX) == TK_OK);
        tkc_free(bc);
        CHECK(tk_pcall(L, 0, 0, TK_NOHANDLER) == TK_OK);
        tk_getglobal(L, "a");
        tk_getglobal(L, "b");
        CHECK(pass == 0 ? tk_tonumber(L, -2) == 42 && tk_tonumber(L, -1) == 8
                        : tk_tonumber(L, -2) == -1 && tk_tonumber(L, -1) == -1);
        tk_pop(L, 2);
    }
    tk_close(L);
}

static void compileroptions(void)
{
    static const char *const mutables[] = {"Config", NULL}, *const libs[] = {"Color", NULL};
    const char *src = "speed = { Config.speed }\n"
                      "made = Vec.new(1, 2, 3)\n"
                      "isvec = made is Vec3\n"
                      "red = Color.Red\n"
                      "name = Color.Name\n"
                      "other = { Color.Blue }";
    tk_State *L = tk_newstate(NULL, NULL, NULL), *T;
    tkc_Options opt;
    size_t n;
    char *bc;
    tk_openlibs(L);
    tk_newtable(L);
    tk_pushnumber(L, 1);
    tk_setfield(L, -2, "speed");
    tk_setglobal(L, "Config");
    tk_newtable(L);
    tk_pushcfunction(L, c_notvector, "new");
    tk_setfield(L, -2, "new");
    tk_setglobal(L, "Vec");
    tk_sandbox(L);
    T = tk_newthread(L);
    tk_sandboxthread(T);
    memset(&opt, 0, sizeof opt);
    opt.optimize = 2;
    opt.mutableglobals = mutables;
    opt.vectorlib = "Vec";
    opt.vectorctor = "new";
    opt.vectortype = "Vec3";
    opt.knownlibs = libs;
    opt.libconstant = onlibconstant;
    bc = tkc_compile(src, strlen(src), "=opts", &opt, &n);
    CHECK(tk_load(T, "=opts", bc, n, TK_GLOBALSINDEX) == TK_OK);
    tkc_free(bc);
    CHECK(tk_pcall(T, 0, 0, TK_NOHANDLER) == TK_OK);
    /* A mutable global's path is read again after the host changes its
       frozen table. */
    tk_getglobal(T, "speed");
    tk_call(T, 0, 1);
    CHECK(tk_tonumber(T, -1) == 1);
    tk_getglobal(T, "Config");
    tk_setreadonly(T, -1, 0);
    tk_pushnumber(T, 2);
    tk_setfield(T, -2, "speed");
    tk_setreadonly(T, -1, 1);
    tk_getglobal(T, "speed");
    tk_call(T, 0, 1);
    CHECK(tk_tonumber(T, -1) == 2);
    /* The host's constructor makes a vector; Vec3 names Vector in `is`. */
    tk_getglobal(T, "made");
    tk_getglobal(T, "isvec");
    CHECK(tk_type(T, -2) == TK_TVECTOR && tk_toboolean(T, -1));
    /* Known members fold to the host's values; Color does not exist, and
       an unknown member is still read at run time. */
    tk_getglobal(T, "red");
    tk_getglobal(T, "name");
    CHECK(tk_tonumber(T, -2) == 7 && strcmp(tk_tostring(T, -1), "red") == 0);
    tk_getglobal(T, "other");
    CHECK(tk_pcall(T, 0, 0, TK_NOHANDLER) == TK_ERRRUN);
    tk_close(L);

    /* Renamed namespaces keep guarded builtins and mutable-global lookup.
       Warm paths before replacing the tables, and retain a first-class
       reference to the original function across the replacement. */
    {
        static const char *const names[] = {"Bit32", "Int", NULL};
        static const char *const off[] = {"Bit32.bitAnd", NULL};
        const char *probe = "firstBits = Bit32.bitAnd\n"
                            "probe = { (a, b) in\n"
                            "  assert(Bit32.bitAnd(12, 10) == a)\n"
                            "  assert(Int.remainder(-7i, 2i) == b)\n"
                            "  assert(firstBits(12, 10) == 8)\n"
                            "}\n";
        int level, mode;
        for (level = 0; level <= 2; level++) {
            for (mode = 0; mode < 3; mode++) {
                L = tk_newstate(NULL, NULL, NULL);
                tk_openlibs(L);
                tk_sandbox(L);
                T = tk_newthread(L);
                tk_sandboxthread(T);
                memset(&opt, 0, sizeof opt);
                opt.optimize = level;
                if (mode == 1)
                    opt.builtins_off = off;
                if (mode == 2)
                    opt.mutableglobals = names;
                bc = tkc_compile(probe, strlen(probe), "=namespaces", &opt, &n);
                CHECK(tk_load(T, "=namespaces", bc, n, TK_GLOBALSINDEX) == TK_OK);
                tkc_free(bc);
                CHECK(tk_pcall(T, 0, 0, TK_NOHANDLER) == TK_OK);
                run(T, "probe(8, -1i); probe(8, -1i)");
                if (mode != 2)
                    tk_setsafeenv(T, TK_GLOBALSINDEX, 0);
                tk_newtable(T);
                tk_pushcfunction(T, c_notvector, "bitAnd");
                tk_setfield(T, -2, "bitAnd");
                tk_setglobal(T, "Bit32");
                tk_newtable(T);
                tk_pushcfunction(T, c_notvector, "remainder");
                tk_setfield(T, -2, "remainder");
                tk_setglobal(T, "Int");
                run(T, "probe(false, false)");
                tk_close(L);
            }
        }
    }
}

static void noopdtor(void *p) { (void)p; }

static void hardening(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    /* tk_setpointerencodekey encodes String(t) output so raw addresses are hidden. */
    tk_openlibs(L);
    tk_setpointerencodekey(L, 0x1122334455667788ULL, 0x99aabbccddeeff00ULL,
                           0x0f1e2d3c4b5a6978ULL, 0x8796a5b4c3d2e1f0ULL);
    tk_newtable(L);
    {
        const void *raw = tk_topointer(L, -1);
        uintptr_t enc = tk_encodepointer(L, (uintptr_t)raw);
        char want[64];
        const char *got = tkL_tolstring(L, -1, NULL);
        snprintf(want, sizeof want, "table: 0x%llx", (unsigned long long)enc);
        CHECK(strcmp(got, want) == 0);
        tk_pop(L, 2);
    }
    /* tk_objlen on tk_newuserdatadtor returns the payload size, not payload + destructor. */
    tk_newuserdatadtor(L, 24, noopdtor);
    CHECK(tk_objlen(L, -1) == 24);
    tk_pop(L, 1);
    /* bindlabels with > 256 arguments returns a clean error instead of overflowing stack buffer. */
    runnamed(L, "=labels256",
             "func f(a: Double = 0, b: Double = 0) { return a - b }\n"
             "let lib = [f: f]\n"
             "let g = lib.f\n"
             "var args = []\n"
             "for i in 1...260 { args.append(i) }\n"
             "let (ok, e) = pcall({ let r = g(b: 2, a: 1, args.unpack()); return r })\n"
             "assert(!ok && e.firstRange(of: \"too many arguments\") != nil, String(e))");
    tk_close(L);
}

/* Release stripping (docs/internals/bytecode-format.md): omits names, lines and
   locals while keeping TK_PF_NAMED label lists working and formatting stripped
   frames as chunk#bcid+pc. */
static void stripping(void)
{
    static const char *src =
        "func calc(a: Double = 10, b: Double = 2) -> Double {\n"
        "    return a - b\n"
        "}\n"
        "let fn = calc\n"
        "assert(fn(b: 3, a: 20) == 17)\n"
        "func boom() { error(\"failmsg\") }\n"
        "let (ok, err) = pcall(boom)\n"
        "assert(!ok)\n"
        "return err\n";
    tkc_Options opt;
    size_t sz = 0;
    char *bc;
    tk_Config cfg;
    uint8_t key[32];
    tk_State *L;
    const char *err;
    memset(&opt, 0, sizeof opt);
    opt.optimize = 1;
    opt.debuginfo = 2; /* must be overridden by strip */
    opt.strip = 1;
    bc = tkc_compile(src, strlen(src), "=mod0", &opt, &sz);
    CHECK(bc != NULL && sz > 6 && bc[0] == 'T' && (bc[5] & 1) != 0);
    /* Prototype name "boom" and function name prefix "calc" must not appear. */
    {
        size_t i;
        int found_boom = 0, found_calc = 0;
        for (i = 0; i + 4 <= sz; i++) {
            if (memcmp(bc + i, "boom", 4) == 0) found_boom = 1;
            if (memcmp(bc + i, "calc", 4) == 0) found_calc = 1;
        }
        CHECK(!found_boom && !found_calc);
    }
    memset(&cfg, 0, sizeof cfg);
    memset(key, 0x5A, sizeof key);
    cfg.bytecode_key = key;
    L = tk_newstate(NULL, NULL, &cfg);
    CHECK(L != NULL);
    tk_openlibs(L);
    CHECK(tk_load(L, "=mod0", bc, sz, TK_GLOBALSINDEX) == TK_OK);
    tkc_free(bc);
    CHECK(tk_pcall(L, 0, 1, TK_NOHANDLER) == TK_OK);
    err = tk_tostring(L, -1);
    CHECK(err != NULL && strncmp(err, "mod0#", 5) == 0 && strstr(err, "+") != NULL && strstr(err, "failmsg") != NULL);
    tk_close(L);
}

int main(void)
{
    size_t live = 0;
    tk_State *L = tk_newstate(countalloc, &live, NULL);
    int ref, top, i;
    CHECK(L);
    tk_openlibs(L);

    /* Stack indices are 1-based; negative ones count from the top. */
    for (i = 0; i < 5; i++)
        tk_pushnumber(L, i);
    CHECK(tk_gettop(L) == 5 && tk_tonumber(L, 1) == 0 && tk_tonumber(L, -1) == 4);
    CHECK(tk_absindex(L, -1) == 5 && tk_absindex(L, 2) == 2);
    tk_remove(L, 2);
    tk_insert(L, 1);
    CHECK(tk_tonumber(L, 1) == 4 && tk_tonumber(L, 2) == 0 && tk_tonumber(L, 3) == 2);
    tk_settop(L, 2);
    CHECK(tk_gettop(L) == 2 && tk_type(L, 3) == TK_TNONE);
    tk_settop(L, 0);

    /* Numeric reads agree on success, including zero and NaN; strings still
       convert, and a failed conversion overwrites the success flag. */
    {
        int ok = 0;
        tk_pushnumber(L, -0.0);
        CHECK(signbit(tk_tonumberx(L, -1, &ok)) && ok && tk_isnumber(L, -1));
        tk_pushnumber(L, NAN);
        CHECK(isnan(tk_tonumberx(L, -1, &ok)) && ok && tk_isnumber(L, -1));
        tk_pushstring(L, "12.5");
        CHECK(tk_tonumberx(L, -1, &ok) == 12.5 && ok && tk_isnumber(L, -1));
        tk_pushstring(L, "not a number");
        CHECK(tk_tonumberx(L, -1, &ok) == 0 && !ok && !tk_isnumber(L, -1));
        ok = 1;
        CHECK(tk_tonumberx(L, 5, &ok) == 0 && !ok && !tk_isnumber(L, 5));
        tk_settop(L, 0);
    }

    /* C functions called from Tork, Tork called from C inside them. */
    tk_pushcfunction(L, c_add, "add");
    tk_setglobal(L, "add");
    tk_pushcfunction(L, c_apply, "apply");
    tk_setglobal(L, "apply");
    tk_pushcfunction(L, c_fail, "fail");
    tk_setglobal(L, "fail");
    tk_pushnumber(L, 0);
    tk_pushcclosure(L, c_counter, "counter", 1);
    tk_setglobal(L, "counter");
    run(L, "assert(add(2, 3) == 5)\n"
           "let (a, b, n) = apply({ x, y in return (x * 10, y * 10) }, 1, 2)\n"
           "assert(a == 10 && b == 20 && n == 2)\n"
           "counter(); counter()\n"
           "assert(counter() == 3)\n"
           "let (ok, e) = pcall(add, 1, [:])\n"
           "assert(!ok && e == \"invalid argument #2 to 'add' (number expected, got table)\", e)");

    /* A host function whose name lists its labels binds them as a Tork
       function does (docs/embedding/c-api.md#host-functions-with-labels):
       left out, an argument is nil, or absent after the last one given; a
       method's receiver is its first parameter. Without labels in its name,
       arguments stay in order. An argument with no parameter comes after
       the parameters. */
    tk_pushcfunction(L, c_args, "Text(_:style:color:width:)");
    tk_setglobal(L, "Text");
    tk_pushcfunction(L, c_args, "plain");
    tk_setglobal(L, "Plain");
    tk_newtable(L);
    tk_pushcfunction(L, c_args, "animate(_:_:_:duration:)");
    tk_setfield(L, -2, "animate");
    tk_setglobal(L, "node");
    run(L, "assert(Text(\"a\", width: \"w\") == \"4 a - - w\")\n"
           "assert(Text(\"a\", style: \"s\") == \"2 a s\")\n"
           "assert(Text(\"a\") == \"1 a\")\n"
           "assert(Text(\"a\", sytle: \"s\", color: \"c\") == \"5 a - c - s\")\n"
           "assert(Plain(\"a\", width: \"w\") == \"2 a w\")\n"
           "assert(node.animate(\"x\", \"1\", duration: \"d\") == \"4 ? x 1 d\")\n"
           "let t = Text\n"
           "for _ in 1...2 { assert(t(\"b\", color: \"c\") == \"3 b - c\") }");

    /* A C error caught by Tork, at the caller's line; a Tork error caught
       by C through apply. */
    runnamed(L, "=boundary", "var got = \"\"\n"
           "do {\n"
           "    fail()\n"
           "} catch {\n"
           "    got = error\n"
           "}\n"
           "assert(got == \"boundary:3: c failure 42\", got)");
    tk_getglobal(L, "apply");
    /* A compile error names the whole file: editors open what it says. */
    {
        const char *file = "@/a/project/folder/whose/path/is/longer/than/sixty/three/characters/main.tork";
        CHECK(tk_loadstring(L, file, "let = 3", 7, TK_GLOBALSINDEX) == TK_ERRSYNTAX);
        CHECK(strncmp(tk_tostring(L, -1), file + 1, strlen(file + 1)) == 0);
        CHECK(strncmp(tk_tostring(L, -1) + strlen(file + 1), ":1:5: ", 6) == 0);
        tk_pop(L, 1);
    }
    CHECK(tk_loadstring(L, "=inner", "error(\"from tork\")", strlen("error(\"from tork\")"), TK_GLOBALSINDEX) == TK_OK);
    CHECK(tk_pcall(L, 1, 0, TK_NOHANDLER) == TK_ERRRUN);
    CHECK(strcmp(tk_tostring(L, -1), "inner:1: from tork") == 0);
    tk_settop(L, 0);

    /* A message handler runs before the frames unwind. */
    CHECK(tk_loadstring(L, "=hdef", "return { e in \"handled \" .. e }", strlen("return { e in \"handled \" .. e }"), TK_GLOBALSINDEX) == TK_OK);
    tk_call(L, 0, 1);
    CHECK(tk_loadstring(L, "=h", "return 1 + nil", strlen("return 1 + nil"), TK_GLOBALSINDEX) == TK_OK);
    CHECK(tk_pcall(L, 0, 1, 1) == TK_ERRRUN);
    CHECK(strcmp(tk_tostring(L, -1), "handled h:1: attempt to perform arithmetic (add) on number and nil") == 0);
    tk_settop(L, 0);

    /* Calling Tork from C with arguments and results. */
    run(L, "func scale(_ x: Double, _ k: Double) { return (x * k, k) }");
    tk_getglobal(L, "scale");
    CHECK(tk_type(L, -1) == TK_TNIL); /* a module function is a local */
    tk_settop(L, 0);
    run(L, "scale = { x, k in return (x * k, k) }");
    tk_getglobal(L, "scale");
    tk_pushnumber(L, 4);
    tk_pushnumber(L, 2.5);
    tk_call(L, 2, 2);
    CHECK(tk_gettop(L) == 2 && tk_tonumber(L, 1) == 10 && tk_tonumber(L, 2) == 2.5);
    tk_settop(L, 0);

    /* A custom environment for a chunk. */
    tk_createtable(L, 0, 1);
    tk_pushnumber(L, 99);
    tk_setfield(L, 1, "secret");
    CHECK(tk_loadstring(L, "=env", "return secret", strlen("return secret"), 1) == TK_OK);
    tk_call(L, 0, 1);
    CHECK(tk_tonumber(L, -1) == 99);
    tk_settop(L, 0);

    /* Tables through the API: keys are 1-based. */
    tk_createtable(L, 3, 0);
    for (i = 0; i < 3; i++) {
        tk_pushnumber(L, i * 2);
        tk_rawseti(L, 1, i + 1);
    }
    CHECK(tk_objlen(L, 1) == 3);
    tk_rawgeti(L, 1, 3);
    CHECK(tk_tonumber(L, -1) == 4);
    tk_pop(L, 1);
    tk_pushnil(L);
    top = 0;
    while (tk_next(L, 1)) {
        top += (int)tk_tonumber(L, -1);
        tk_pop(L, 1);
    }
    CHECK(top == 6);

    /* References keep values alive and are reused. */
    ref = tk_ref(L, 1);
    CHECK(ref != TK_NOREF);
    tk_settop(L, 0);
    tk_gc(L, TK_GC_COLLECT, 0);
    tk_getref(L, ref);
    CHECK(tk_istable(L, -1) && tk_objlen(L, -1) == 3);
    tk_unref(L, ref);
    tk_pushnumber(L, 5);
    CHECK(tk_ref(L, -1) == ref);
    tk_pushnil(L);
    CHECK(tk_ref(L, -1) == TK_NOREF);
    tk_settop(L, 0);

    /* A coroutine driven from C: the script calls a C function that
       yields; the host resumes it with a value its continuation uses. */
    {
        tk_State *T;
        const char *body = "return yieldk() + select(1, ...)";
        tk_pushcclosurek(L, c_yieldk, "yieldk", 0, c_yieldk_cont);
        tk_setglobal(L, "yieldk");
        T = tk_newthread(L);
        CHECK(tk_loadstring(T, "=co", body, strlen(body), TK_GLOBALSINDEX) == TK_OK);
        tk_pushnumber(T, 1);
        CHECK(tk_resume(T, L, 1) == TK_YIELD);
        CHECK(tk_gettop(T) == 1 && tk_tonumber(T, -1) == 7);
        tk_pop(T, 1);
        tk_pushnumber(T, 5);
        CHECK(tk_resume(T, L, 1) == TK_OK && tk_status(T) == TK_OK);
        CHECK(tk_gettop(T) == 1 && tk_tonumber(T, -1) == 51);
        tk_pop(T, 1);
        CHECK(tk_resume(T, L, 0) == TK_ERRRUN && strcmp(tk_tostring(T, -1), "cannot resume dead coroutine") == 0);
        tk_settop(L, 0);
        T = tk_newthread(L);
        CHECK(tk_loadstring(T, "=co", "error(\"stop\")", 13, TK_GLOBALSINDEX) == TK_OK);
        CHECK(tk_resume(T, L, 0) == TK_ERRRUN && tk_status(T) == TK_ERRRUN);
        CHECK(strcmp(tk_tostring(T, -1), "co:1: stop") == 0);
        tk_settop(L, 0);
    }

    /* An endless loop is stopped from outside; a coroutine in one yields at
       the interrupt and goes on when resumed. */
    {
        tk_State *T;
        const char *spin = "while true { }";
        const char *count = "n = 0\nwhile true { n += 1 }";
        interrupted = L;
        signal(SIGALRM, onalarm);
        tk_setinterrupt(L, oninterrupt);
        settimer();
        CHECK(tk_loadstring(L, "=spin", spin, strlen(spin), TK_GLOBALSINDEX) == TK_OK);
        CHECK(tk_pcall(L, 0, 0, TK_NOHANDLER) == TK_ERRRUN);
        CHECK(strcmp(tk_tostring(L, -1), "spin:1: timeout") == 0 && interrupts == 1);
        tk_settop(L, 0);
        T = tk_newthread(L);
        CHECK(tk_loadstring(T, "=count", count, strlen(count), TK_GLOBALSINDEX) == TK_OK);
        settimer();
        CHECK(tk_resume(T, L, 0) == TK_YIELD && interrupts == 2);
        tk_getglobal(L, "n");
        top = (int)tk_tonumber(L, -1);
        settimer();
        CHECK(tk_resume(T, L, 0) == TK_YIELD && interrupts == 3);
        tk_getglobal(L, "n");
        CHECK(top > 0 && tk_tonumber(L, -1) > top);
        tk_settop(L, 0);
        tk_setinterrupt(L, NULL);
    }

    /* Userdata with a tag, its metatable, __namecall atoms and a
       destructor. */
    openvec(L);
    runnamed(L, "=vec", "let v = Vec(3, 4)\n"
           "assert(v.length() == 25 && v.x == 3 && v.y == 4)\n"
           "let w = v.scale(2)\n"
           "assert(w.x == 6 && typeName(of: w) == \"Vec\" && type(of: w) == \"userdata\")\n"
           "let (ok, e) = pcall({ return v.missing() })\n"
           "assert(!ok && e == \"vec:5: missing is not a method of Vec\", e)\n"
           "for _ in 0..<100 { let tmp = Vec(0, 0) }");
    /* The host drives the collector: no automatic steps, then small steps
       until two cycles end (the first may have started before the garbage
       was made). */
    tk_gc(L, TK_GC_STOP, 0);
    for (i = 0; i < 2; i++) {
        int steps = 0;
        while (!tk_gc(L, TK_GC_STEP, 1))
            CHECK(++steps < 100000);
    }
    CHECK(destroyed >= 100);
    {
        /* SETGOAL returns the old goal: setting it back returns ours. */
        int goal = tk_gc(L, TK_GC_SETGOAL, 150);
        CHECK(goal >= 100 && tk_gc(L, TK_GC_SETGOAL, goal) == 150);
    }
    tk_gc(L, TK_GC_RESTART, 0);
    hosttasks(L);
    hostfinalizers(L);
    /* Collector steps find the two dropped instances; their finalizers
       wait for the host, never running inside a step. The one still held
       runs at tk_close. */
    for (i = 0; i < 2; i++) {
        int steps = 0;
        while (!tk_gc(L, TK_GC_STEP, 1))
            CHECK(++steps < 100000);
    }
    CHECK(tk_hasfinalizers(L) && finalized == 0);
    CHECK(tk_runfinalizers(L, 0) == 0 && finalized == 2 && !tk_hasfinalizers(L));
    /* A full collection runs what it queued (docs/internals/gc.md). */
    runnamed(L, "=fin2", "makeHandle()");
    tk_gc(L, TK_GC_COLLECT, 0);
    CHECK(finalized == 3 && !tk_hasfinalizers(L));
    tk_close(L);
    CHECK(finalized == 4);
    CHECK(destroyed == 102);
    CHECK(live == 0);
    directaccess();
    hoststringmethods();
    mathinitialization();
    concurrencyinitialization();
    hostobjects();
    strbuf();
    debugging();
    hostcontrol();
    compileroptions();
    stripping();
    submodules();
    memory();
    tables();
    hardening();
    printf("  api: functions, userdata, errors, references, a host driving tasks, finalizers,\n"
           "       direct access, host objects, string buffers, debugging, host control, the cage\n");
    return 0;
}
