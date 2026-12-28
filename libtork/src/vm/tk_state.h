/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The global state and threads (docs/internals/values.md, docs/internals/gc.md, docs/internals/threads.md). All runtime state
** lives here: there is no mutable static data.
*/
#ifndef TK_STATE_H
#define TK_STATE_H

#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>

#include "tk_value.h"
#include "tk_opcodes.h"

/* Userdata tags, with the runtime's own: internal userdata and per-object
   destructors (tk_value.h). */
#define TKI_NUTAGS (TK_UTAG_LIMIT + 2)

/* Allocator size classes (docs/internals/values.md). */
#define TKI_NCLASSES 39
#define TKI_MAXSMALL 1024

struct tki_Page;

typedef struct tki_PageList {
    struct tki_Page *head; /* pages with free slots come first */
    struct tki_Page *tail;
} tki_PageList;

/* Header of a large block (over TKI_MAXSMALL bytes). */
typedef struct tki_Large {
    struct tki_Large *next, *prev;
} tki_Large;

/* The string intern table (docs/internals/strings.md). The collector halves a sparse
   table in steps: bucket half + i is moved onto bucket i for i < merged,
   and lookups follow (tki_strbucket). */
typedef struct tki_StrTab {
    tki_String **buckets;
    uint32_t mask;  /* bucket count - 1; the count is a power of two */
    uint32_t count;
    uint32_t half;  /* (mask + 1) / 2 */
    uint32_t merged; /* upper buckets moved down so far; 0 when not shrinking */
} tki_StrTab;

/* Names of metamethods, interned at state creation. The first six have
   "absent" bits in table flags (docs/internals/tables.md). */
enum {
    TKI_TM_INDEX,
    TKI_TM_NEWINDEX,
    TKI_TM_LEN,
    TKI_TM_EQ,
    TKI_TM_CALL,
    TKI_TM_ITER,
    TKI_TM_CONCAT,
    TKI_TM_UNM,
    TKI_TM_ADD,
    TKI_TM_SUB,
    TKI_TM_MUL,
    TKI_TM_DIV,
    TKI_TM_IDIV,
    TKI_TM_MOD,
    TKI_TM_POW,
    TKI_TM_LT,
    TKI_TM_LE,
    TKI_TM_TOSTRING,
    TKI_TM_MODE,
    TKI_TM_METATABLE,
    TKI_TM_NAME,
    TKI_TM_NAMECALL,
    TKI_TM_TYPE,
    TKI_TM_N
};

#define TKI_TM_NFAST 6

/* A protected region: tki_protect pushes one, tki_throw jumps to the
   innermost (docs/internals/instructions.md). */
typedef struct tki_Jmp {
    struct tki_Jmp *prev;
    jmp_buf buf;
    volatile int status;
} tki_Jmp;

/* A call frame (docs/internals/threads.md). Positions are stack offsets, so the stack
   can move. A Tork frame's registers are base..top; a C frame's values are
   base..L->top, and top is its limit. */
typedef struct tki_Frame {
    uint32_t func;       /* the function */
    uint32_t base;
    uint32_t top;
    int16_t nresults;    /* results the caller wants; TK_MULTRET for all */
    uint8_t flags;       /* TKI_FR_* */
    uint8_t callslot;    /* TKI_FR_HANDLE: the protected call's function, from base */
    union {
        const uint32_t *pc;  /* Tork: the next instruction, saved before calls and errors */
        uint32_t errfunc;    /* TKI_FR_HANDLE: stack slot of the message handler + 1, or 0 */
        uint32_t line;       /* TKI_AOT without the slot for it: where an error was, or 0 */
    } u;
} tki_Frame;

#define TKI_FR_TORK 1    /* a Tork function */
#define TKI_FR_FRESH 2   /* entered from C: its return leaves tki_execute */
#define TKI_FR_ARMED 4   /* a fresh frame whose tki_execute catches errors for TRY */
#define TKI_FR_HANDLE 8  /* a C frame in a yieldable protected call (pcall): after a
                            resume, errors below it go to its continuation */
/* An in-frame protected region, installed by TRY (docs/internals/instructions.md). */
typedef struct tki_Handler {
    uint32_t frame;      /* index of its frame */
    uint16_t pad16;
    uint8_t reg;         /* where the error value goes */
    uint8_t pad;
    const uint32_t *pc;  /* where execution continues */
} tki_Handler;

/* Extra stack slots above every frame's limit, for metamethod calls and
   the C API's minimum. */
#define TKI_EXTRASTACK 5
#define TKI_BASICSTACK (2 * TK_MINSTACK)
#define TKI_THREADSTACK 32     /* values, of a coroutine (docs/language/concurrency.md) */
#define TKI_MAXSTACK 1000000   /* values */
#define TKI_MAXCCALLS 200      /* nested C calls and metamethods */

struct tk_State {
    tki_Obj h;
    uint8_t status;      /* TK_OK, TK_YIELD while suspended, or the error that ended it */
    uint8_t memcat;      /* category charged for allocations made by this thread */
    uint16_t nccalls;    /* nested C calls */
    uint16_t baseccalls; /* nccalls at which a yield is allowed (docs/internals/threads.md) */
    uint8_t active;      /* being resumed: running, or resuming another thread */
    uint8_t singlestep;  /* tk_singlestep */
    uint32_t ybase;      /* while suspended: the real base of the frame that yielded */
    struct tki_Global *g;
    tki_Obj *gclist;
    tki_Jmp *jmp;
    tk_Value *top;       /* first free slot */
    tk_Value *stack;
    tk_Value *stacklast; /* stack + stacksize - TKI_EXTRASTACK */
    uint32_t stacksize;
    uint32_t nhandlers, hcap;
    tki_Frame *ci;       /* current frame */
    tki_Frame *frames;
    tki_Frame *frameslast;
    tki_Handler *handlers;
    tki_Upval *openupval;
    struct tki_Table *gt;          /* globals */
    struct tki_String *namecall;   /* method name of the current __namecall */
    void *userdata;                /* tk_setthreaddata: the host's */
};

typedef struct tki_Global {
    tk_Alloc alloc;
    void *ud;
    tk_CageAlloc cagealloc;   /* tk_setmemorycage: object pages and large objects */
    void *cageud;

    /* Accounting (docs/internals/values.md). totalbytes counts live allocations (slot
       sizes for small objects); hostbytes counts what is held from the
       allocator, which the heap limit applies to. */
    size_t totalbytes;
    size_t hostbytes;
    size_t heaplimit;
    size_t gcthreshold;  /* collect when totalbytes reaches this */
    size_t memcatbytes[TK_MEMCATS];

    uint64_t seed;
    uint64_t rngstate;   /* math.random */
    tki_StrTab strt;

    tki_PageList pages[TKI_NCLASSES];   /* objects, walked by the sweep */
    tki_PageList bpages[TKI_NCLASSES];  /* small non-GC blocks (docs/internals/values.md) */
    /* What allocation's fast paths take from: each list's head, or NULL
       while the host's allocation callbacks may be set, so that every
       allocation takes a slow path, which reports it (docs/embedding/c-api.md). */
    struct tki_Page *fast[TKI_NCLASSES], *bfast[TKI_NCLASSES];
    uint8_t hooksarmed;
    tki_Large *large;
    uint64_t blkclassused;  /* block classes that have had a page, a bit each */
    uint64_t objclassused;  /* object classes that have had a page, a bit each */

    /* Collector (docs/internals/gc.md). */
    uint8_t currentwhite;
    uint8_t gcstopped;
    uint8_t gcstate;     /* TKI_GCPAUSE, TKI_GCMARK or TKI_GCSWEEP */
    uint8_t gcremarked;  /* times the roots were marked again before the atomic phase */
    uint8_t gcminor;     /* the cycle in progress, or the next one, is a minor one (docs/internals/gc.md) */
    uint8_t gcmajormark; /* a major cycle is marking: old objects are traced too */
    uint8_t gcwhitening; /* a major cycle is whitening the gray lists before marking */
    uint8_t gckeep;      /* the KEEP bit of the current or last major sweep */
    uint8_t gcbignursery; /* a minor cycle kept most of its nursery: only major cycles run (docs/internals/gc.md) */
    uint16_t gcgoal;     /* percent: next cycle at live * goal / 100 */
    uint16_t gcstepmul;  /* percent: work per step, relative to the debt */
    size_t gcstepsize;   /* bytes allocated between steps */
    size_t gcestimate;   /* live bytes: the heap at the atomic phase, less what the sweep freed */
    size_t gcmajorbase;  /* live bytes after the last major cycle */
    size_t gcprevlive;   /* live bytes after the last cycle */
    size_t gcnursery;    /* bytes allocated between the last cycle and this one */
    size_t gcsweepkept;  /* bytes of empty object pages this sweep kept */
    size_t gcremarkwork; /* marking work since the last remark */
    size_t gcfinbytes;   /* bytes of the instances the last atomic phase queued for finalizers */
    tki_Obj *gray;
    tki_Obj *grayagain;  /* threads to scan again in the atomic phase */
    tki_Obj *gcpartial;  /* a large table being traversed piece by piece */
    uint32_t gcpartialpos;  /* where its traversal continues */
    tki_Obj *weak;       /* weak tables found while marking */
    struct tki_Page *allpages;     /* object pages, newest first, for the sweep */
    struct tki_Page **sweeppage;   /* link to the next page to sweep */
    uint32_t sweeppos;   /* where the sweep of sweepcur continues, or 0 */
    struct tki_Page *sweepcur;
    uint8_t sweepyoung, sweepwasfull, sweepwasempty; /* that page's sweep so far */
    tki_Large *sweeplarge;         /* next large object to sweep */
#ifdef TORK_ASSERT
    int gcstress;        /* testing: a full cycle at every step */
#endif

    tk_Value registry;
    tk_Value tasks;      /* the task scheduler's state (tklib_task.c), or nil */

    /* Finalizers (docs/internals/gc.md). fin holds the registered instances,
       pend those found unreachable, waiting for their finalizer; pend's
       room covers both lists, so the atomic phase never allocates. */
    tki_Obj **fin, **pend;
    uint32_t nfin, capfin, npend, cappend, pendhead;
    struct tk_State *finthread; /* runs them */
    tk_Value finerror;   /* the handler of tk_setfinalizererror, or nil */
    uint8_t finrunning;
    uint32_t reffree;    /* head of the free list of references, or 0 */
    tki_Table *typemt[TKI_TTHREAD + 1];  /* metatables per basic type */
    tki_Table *tablemethods;              /* what method calls on tables fall back to (docs/language/values.md) */
    tki_String *tmname[TKI_TM_N];
    tki_String *memerr;                   /* preallocated "not enough memory" */
    tki_String *errerr;                   /* preallocated "error in error handling" */
    tki_String *fieldsname;               /* "__fields": a type's stored properties (docs/language/types.md) */
    tki_String *deinitname;               /* "__deinit": a type's finalizer (docs/internals/gc.md) */

    /* Userdata tags (docs/embedding/c-api.md). */
    tki_Table *udatamt[TK_UTAG_LIMIT];
    tk_Destructor udtor[TK_UTAG_LIMIT];
    struct tki_Tags *tags;
    tk_Callbacks cb;               /* the rarer per-tag registrations, made on first use */

    /* The host's objects in the collection (docs/internals/gc.md). */
    tk_EmbedderGc embeddergc;
    tk_Value weakreg;                    /* weak references: a table with weak values, or nil */
    uint32_t weakfree, weaktop;          /* its free list, and its last slot ever used */
    uint8_t gcnominor;                   /* a host marks its objects: major cycles only */

    uint64_t ptrkey[8];                  /* tk_setpointerencodekey's round keys */
    uint8_t ptrencode;                   /* a key is set */
    uint32_t *ncword;                    /* the direct namecall's SELF word 1: its cached slot */
    uint32_t nprotoid;                   /* prototypes loaded so far: the last tk_Debug protoid */
    uint32_t nstepping;                  /* threads single-stepping: every prototype has BREAK over it */

    /* tk_allocationrate: totalbytes and the clock when the last cycle
       ended and when this one's atomic phase began. */
    double gcendtime, gcatomictime;
    size_t gcendbytes, gcatomicbytes;
    uint8_t gctiming;   /* tk_allocationrate was called: the cycles take the times */

    volatile sig_atomic_t interruptreq;  /* bitmask: TKI_INT_HOST (1) | TKI_INT_FIN (2) */
    volatile sig_atomic_t hostinterrupt; /* reserved padding so mainthread offset stays fixed */
    struct {
        tki_Obj *obj;                    /* the library's C function, or a type value's table */
        uint8_t tag;                     /* TKI_TFUNCTION or TKI_TTABLE */
        int (*fast)(tk_State *L, tk_Value *res, int nres, const tk_Value *args, int nargs);
    } builtins[TK_NBUILTINS];
    struct tki_CClosure *interruptcl;    /* runs the interrupt callback as a C call */

    /* Scratch buffer for building strings (docs/internals/strings.md). */
    char *sbuf;
    size_t sbuflen, sbufcap;

    /* Direct field getters by tag (docs/embedding/c-api.md): TKI_NUTAGS tables of
       field name -> the getter, its pointer's bytes in a light userdata
       value; a shared table of NULLs (tki_nofields) until the first. */
    struct tki_Table *const *udfields;
    struct tk_State mainthread;
    /* After mainthread, so its offset stays where it was measured
       (docs/internals/threads.md). */
    tki_String *typenames[TKI_TTHREAD + 1]; /* type()'s results, made fixed on first use */
    uint8_t bckey[32];                      /* optional tk_Config.bytecode_key */
    uint8_t hasbckey;

    /* Fills in the source, line and parameters of an ahead-of-time compiled
       function (TKI_AOT). Its frames keep their current line at func + 2. */
    void (*aotinfo)(const struct tki_CClosure *cl, tk_Debug *ar);
} tki_Global;

#define tki_white(g) ((uint8_t)(g)->currentwhite)
#define tki_otherwhite(g) ((uint8_t)((g)->currentwhite ^ TKI_WHITES))

#define tki_iswhite(o) (((o)->gcbits & TKI_WHITES) != 0)
#define tki_isold(o) (((o)->gcbits & (TKI_OLD | TKI_FIXED)) != 0)

/* Per-tag registrations few hosts make, kept out of the global state
   until the first one (tki_gettags). */
/* A tag's direct access (docs/embedding/c-api.md), with the metamethods it
   replaces. */
typedef struct tki_UdAccess {
    tk_UserdataDirectAccess get, set;
    tk_UserdataDirectNamecall namecall;
    tk_Value gettm, settm, nctm;
} tki_UdAccess;

typedef struct tki_Tags {
    struct tki_String *ludname[TK_LUTAG_LIMIT];  /* tk_setlightuserdataname, fixed */
    tk_UserdataMark udmark[TK_UTAG_LIMIT];       /* tk_setuserdatamark */
    tki_UdAccess *udaccess;                      /* TK_UTAG_LIMIT of them, or NULL */
    struct tki_CClosure *ncdirect;               /* runs a direct namecall, fixed */
} tki_Tags;

typedef void (*tki_PFunc)(tk_State *L, void *ud);

/* A builtin's register-based version (docs/internals/instructions.md): the nargs values at
   args in, results written from res (nres wanted, TK_MULTRET for all).
   Returns how many it wrote, or -1 to leave the call to the C function
   (for any argument it does not handle, so errors come from there). */
typedef int (*tki_Builtin)(tk_State *L, tk_Value *res, int nres, const tk_Value *args, int nargs);

/* setjmp without saving the signal mask, where the platform has it: the
   mask is never changed, and saving it is a system call on macOS and the
   BSDs. glibc's setjmp already does not save it (and declares _setjmp only
   with feature macros the core does not set). */
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
#define TKI_SETJMP(b) _setjmp(b)
#define TKI_LONGJMP(b, v) _longjmp(b, v)
#else
#define TKI_SETJMP(b) setjmp(b)
#define TKI_LONGJMP(b, v) longjmp(b, v)
#endif

/* Chunk names for messages (docs/internals/threads.md): "=name" and "@file" show as
   name and file, anything else as [string "..."]. */
#define TKI_IDSIZE 64

/* Stack positions. */
#define tki_stackidx(L, p) ((uint32_t)((p) - (L)->stack))
#define tki_fbase(L, ci) ((L)->stack + (ci)->base)
#define tki_ftop(L, ci) ((L)->stack + (ci)->top)
#define tki_ffunc(L, ci) ((L)->stack + (ci)->func)

#define TKI_INT_HOST 1
#define TKI_INT_FIN 2

#if defined(__GNUC__) || defined(__clang__)
static inline void tki_intset(tki_Global *g, sig_atomic_t bit)
{
    __atomic_fetch_or(&g->interruptreq, bit, __ATOMIC_RELEASE);
}
static inline sig_atomic_t tki_inttake(tki_Global *g)
{
    return __atomic_exchange_n(&g->interruptreq, 0, __ATOMIC_ACQUIRE);
}
#else
static inline void tki_intset(tki_Global *g, sig_atomic_t bit)
{
    g->interruptreq |= bit;
}
static inline sig_atomic_t tki_inttake(tki_Global *g)
{
    sig_atomic_t v = g->interruptreq;
    g->interruptreq = 0;
    return v;
}
#endif

/* tk_api.c */
tki_Udata *tki_newudata(tk_State *L, size_t len, int tag);
tki_Tags *tki_gettags(tk_State *L);
extern struct tki_Table *const tki_nofields[TKI_NUTAGS];
/* The string's host atom, asked of the useratom callback the first time. */
int tki_stratom(tki_Global *g, struct tki_String *s);
tki_Buffer *tki_newbuffer(tk_State *L, size_t len);
int tki_pcallk(tk_State *L, int nargs, int nresults, int errfunc);
tk_State *tki_newthread(tk_State *L);

/* tk_call.c: frames, calls and errors (docs/internals/threads.md). */
int tki_protect(tk_State *L, tki_PFunc f, void *ud);
TKI_NORETURN void tki_throw(tk_State *L, int status);
/* Calls the interrupt callback for a request, from a Tork frame. */
void tki_interrupt(tk_State *L);
/* Stopped with its frames in place: a yield or a break (tk_break). */
#define tki_suspended(L) ((L)->status == TK_YIELD || (L)->status == TK_BREAK)
/* tk_debug.c: runs a debug hook at the thread's current instruction. */
void tki_callhook(tk_State *L, tk_Hook hook, void *userdata);
void tki_growstack(tk_State *L, int n);
#define tki_checkstack(L, n) \
    do { \
        if (tki_unlikely((L)->stacklast - (L)->top <= (n))) \
            tki_growstack(L, n); \
    } while (0)
tki_Frame *tki_growframes(tk_State *L);
void tki_initstack(tk_State *L, tk_State *T, uint32_t n);
void tki_freestack(tk_State *L);
/* Calls the function at func with the values above it as arguments; leaves
   nresults results (all for TK_MULTRET) at func and sets the top. */
void tki_call(tk_State *L, tk_Value *func, int nresults);
/* Prepares a call of the value at func with nargs arguments: pushes a Tork
   frame (TKI_PCR_TORK), or runs a C function to completion (TKI_PCR_C) or
   until it yields (TKI_PCR_YIELD, its frame left in place). Resolves
   __call. */
enum { TKI_PCR_C, TKI_PCR_TORK, TKI_PCR_YIELD };
int tki_precall(tk_State *L, tk_Value *func, int nargs, int nresults);
/* A CALL of a Tork function that binds by label (TK_PF_NAMED): binds the
   arguments at func and makes room for its frame, so the CALL can push it
   (docs/internals/instructions.md#calls-with-labels). Returns the argument
   count; the stack and the frames may move. */
int tki_bindcall(tk_State *L, tk_Value *func, int nargs);
/* Moves n results from first to the current frame's function slot,
   adjusted to the wanted count, pops the frame and sets the top. */
void tki_poscall(tk_State *L, tk_Value *first, int n);
/* Raises the value on top of the stack. */
TKI_NORETURN void tki_errorv(tk_State *L);
/* Raises a message with the current line, as runtime errors have. */
TKI_NORETURN void tki_runerror(tk_State *L, const char *fmt, ...);
/* "chunk:line: " of a Tork frame, or "" for a C frame. */
void tki_where(tk_State *L, tki_Frame *ci, char *buf, size_t n);
/* The error value of a caught error with this status. */
tk_Value tki_errvalue(tk_State *L, int status);
void tki_closeupvals(tk_State *L, tk_Value *level);
/* Back to a fresh, empty thread: open upvalues closed, frames and stack
   cleared. */
void tki_resetthread(tk_State *co);
/* tk_resume, but the suspended C function's call raises the value on top of
   L instead of returning (the task scheduler's tk_taskfail). */
int tki_resumeerror(tk_State *L, tk_State *from);

/* Calls fn(L, ud) in a C frame for the value at func with the nargs values
   above it, as tki_precall calls a C function; fn returns its result count.
   Leaves nresults results at func. Yielding is not allowed. */
void tki_calldirect(tk_State *L, tk_Value *func, int nargs, int nresults, int (*fn)(tk_State *L, void *ud), void *ud);

/* tk_api.c */
const char *tki_pushvfstring(tk_State *L, const char *fmt, va_list ap);
void tki_chunkid(char *out, const struct tki_String *source);
void tki_chunkidz(char *out, const char *s, size_t len);
/* The current line of an ahead-of-time compiled function's frame, or 0. */
int tki_aotline(const tk_State *L, const tki_Frame *ci);

#endif
