/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Values and object headers (docs/internals/values.md, docs/internals/strings.md, docs/internals/tables.md).
*/
#ifndef TK_VALUE_H
#define TK_VALUE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "tork.h"

/* ---- Portability helpers: each extension has a portable fallback. ---- */

#ifdef TORK_ASSERT
#include <assert.h>
#define tki_assert(c) assert(c)
#else
#define tki_assert(c) ((void)0)
#endif

/* Compile-time assertion that works in C99 and C++. */
#define TKI_CAT_(a, b) a##b
#define TKI_CAT(a, b) TKI_CAT_(a, b)
#define TKI_STATIC_ASSERT(c) typedef char TKI_CAT(tki_static_assert_, __LINE__)[(c) ? 1 : -1]

#if defined(__GNUC__) || defined(__clang__)
#define tki_likely(x) __builtin_expect(!!(x), 1)
#define tki_unlikely(x) __builtin_expect(!!(x), 0)
#define TKI_NOINLINE __attribute__((noinline))
#define TKI_NORETURN __attribute__((noreturn))
/* A function no hot path calls (tools, heap dumps, rare library
   functions): compiled for size, so -O3's inlining and unrolling do not
   grow the runtime for it (R1's size metric). */
#if defined(__clang__)
#define TKI_COLD __attribute__((cold, minsize))
#else
#define TKI_COLD __attribute__((cold))
#endif
#elif defined(_MSC_VER)
#define tki_likely(x) (x)
#define tki_unlikely(x) (x)
#define TKI_NOINLINE __declspec(noinline)
#define TKI_NORETURN __declspec(noreturn)
#define TKI_COLD
#else
#define tki_likely(x) (x)
#define tki_unlikely(x) (x)
#define TKI_NOINLINE
#define TKI_NORETURN
#define TKI_COLD
#endif

/* ---- Type tags (docs/internals/values.md). ---- */

enum {
    TKI_TNIL = TK_TNIL,
    TKI_TBOOLEAN = TK_TBOOLEAN,
    TKI_TNUMBER = TK_TNUMBER,
    TKI_TINTEGER = TK_TINTEGER,
    TKI_TVECTOR = TK_TVECTOR,
    TKI_TLIGHTUD = TK_TLIGHTUSERDATA,
    TKI_TSTRING = TK_TSTRING,
    TKI_TTABLE = TK_TTABLE,
    TKI_TFUNCTION = TK_TFUNCTION,
    TKI_TUSERDATA = TK_TUSERDATA,
    TKI_TBUFFER = TK_TBUFFER,
    TKI_TTHREAD = TK_TTHREAD,
    /* Internal object kinds that never appear in a value. */
    TKI_TPROTO,
    TKI_TUPVAL,
    /* A table key whose object the collector may have freed (docs/internals/tables.md). */
    TKI_TDEADKEY,
    /* In a register from SELF to its CALL: a method of a userdata with
       __namecall, its name (u.obj) and SELF's word index (x.ltag). The
       CALL resolves it, so the name is read when the call happens
       (docs/embedding/c-api.md). */
    TKI_TNAMECALL,
    TKI_NTAGS
};

/* ---- Values (docs/internals/values.md). ---- */

struct tki_Obj;

union tki_U {
    double num;
    int64_t i64;
    void *ptr;            /* light userdata */
    struct tki_Obj *obj;  /* any collectable object */
    float vec[2];         /* vector x, y */
    int b;                /* boolean */
};

union tki_X {
    float vz;       /* vector z */
    uint32_t ltag;  /* light userdata tag */
};

typedef struct tk_Value {
    union tki_U u;
    union tki_X x;
    uint8_t tag;
    uint8_t pad[3];
} tk_Value;

#define tki_iscollectable(v) ((v)->tag >= TKI_TSTRING)
#define tki_isnil(v) ((v)->tag == TKI_TNIL)

static inline void tki_setnil(tk_Value *v) { v->tag = TKI_TNIL; }
static inline void tki_setnum(tk_Value *v, double n) { v->u.num = n; v->tag = TKI_TNUMBER; }
static inline void tki_setint(tk_Value *v, int64_t i) { v->u.i64 = i; v->tag = TKI_TINTEGER; }
static inline void tki_setbool(tk_Value *v, int b)
{
    v->u.i64 = 0;
    v->u.b = b != 0;
    v->tag = TKI_TBOOLEAN;
}
static inline void tki_setlud(tk_Value *v, void *p, uint32_t t)
{
    v->u.i64 = 0;
    v->u.ptr = p;
    v->x.ltag = t;
    v->tag = TKI_TLIGHTUD;
}
static inline void tki_setvec(tk_Value *v, float x, float y, float z)
{
    v->u.vec[0] = x;
    v->u.vec[1] = y;
    v->x.vz = z;
    v->tag = TKI_TVECTOR;
}
static inline void tki_setobj(tk_Value *v, void *o, int t)
{
    v->u.obj = (struct tki_Obj *)o;
    v->tag = (uint8_t)t;
}
#define tki_setstr(v, s) tki_setobj(v, s, TKI_TSTRING)
#define tki_settab(v, t) tki_setobj(v, t, TKI_TTABLE)

#define tki_strv(v) ((tki_String *)(v)->u.obj)
#define tki_tabv(v) ((tki_Table *)(v)->u.obj)
#define tki_clv(v) ((tki_Closure *)(v)->u.obj)
#define tki_udv(v) ((tki_Udata *)(v)->u.obj)

/* Truthiness: only nil and false are false. */
#define tki_isfalse(v) ((v)->tag == TKI_TNIL || ((v)->tag == TKI_TBOOLEAN && (v)->u.b == 0))

/* ---- Object header (docs/internals/values.md). ---- */

typedef struct tki_Obj {
    uint8_t kind;    /* type tag or internal kind; 0 marks a free allocator slot */
    uint8_t gcbits;  /* color and GC flags */
    uint8_t sclass;  /* allocator size class, or TKI_LARGE */
    uint8_t memcat;  /* host memory category */
} tki_Obj;

#define TKI_LARGE 0xFF

/* gcbits. An object is white (one of two whites), gray (no color bit), or
   black. Fixed objects are never collected. */
#define TKI_WHITE0 0x01
#define TKI_WHITE1 0x02
#define TKI_WHITES (TKI_WHITE0 | TKI_WHITE1)
#define TKI_BLACK 0x04
#define TKI_FIXED 0x08
#define TKI_OLD 0x10    /* survived a cycle: minor cycles neither traverse nor free it (docs/internals/gc.md) */
/* Marked during a major sweep without the gray list: that sweep keeps it.
   The two bits alternate between major cycles, so a mark set behind the
   sweep is not taken for one of the next major sweep. */
/* A table made by TOBJ: stores to its type's declared properties bypass
   __newindex. On a frozen template the same bit identifies a cached class
   layout, distinct from a field-membership table (docs/internals/tables.md).
   Not a GC flag; it shares the byte. */
#define TKI_TYPEDOBJ 0x80
#define TKI_KEEP0 0x20
#define TKI_KEEP1 0x40
#define TKI_KEEPS (TKI_KEEP0 | TKI_KEEP1)

/* ---- Strings (docs/internals/strings.md). ---- */

/* String flags. An orphan was built in place (tki_strbegin) but an equal
   string was interned first: it is garbage and not in the intern table. */
#define TKI_SF_ORPHAN 0x01

typedef struct tki_String {
    tki_Obj h;
    uint8_t flags;  /* TKI_SF_* */
    uint8_t pad;
    int16_t atom;   /* host atom for __namecall (docs/embedding/c-api.md), or TKI_NOATOM */
    uint32_t hash;
    uint32_t len;
    struct tki_String *chain;  /* intern table bucket chain */
    /* len bytes and a terminating 0 follow */
} tki_String;

#define TKI_NOATOM (-32768)

#define tki_strdata(s) ((char *)((s) + 1))
#define tki_strsize(len) (sizeof(tki_String) + (size_t)(len) + 1)

/* ---- Tables (docs/internals/tables.md). ---- */

/* A node key is a value whose tag word also holds the chain link: the tag is
   in the low 6 bits, and the high 26 bits hold the offset to the next node of
   the chain, modulo capacity, or 0 at the end (docs/internals/tables.md), so a
   hash part holds up to 2^26 nodes. */
#define TKI_KEYTAGBITS 6
#define TKI_KEYTAGMASK ((1u << TKI_KEYTAGBITS) - 1)
typedef struct tki_Key {
    union tki_U u;
    union tki_X x;
    uint32_t tl;
} tki_Key;

#define tki_keytag(k) ((int)((k)->tl & TKI_KEYTAGMASK))
#define tki_keylink(k) ((k)->tl >> TKI_KEYTAGBITS)

typedef struct tki_Node {
    tk_Value val;
    tki_Key key;
} tki_Node;

/* Table flags. The six "absent" bits cache that the table, used as a
   metatable, has no such metamethod (docs/internals/tables.md); any store that can add a key
   clears them. */
#define TKI_TF_READONLY 0x01
#define TKI_TF_SAFEENV 0x02
#define TKI_TF_ABSENT 0xFC
/* On an instance (TKI_TYPEDOBJ) the SAFEENV bit means a struct: an instance
   is never an environment. */
#define TKI_TF_STRUCT TKI_TF_SAFEENV
/* Nested structs a copy or a comparison follows, within the C stack. */
#define TKI_MAXSTRUCTDEPTH 200
#define tki_valisstruct(v) ((v)->tag == TKI_TTABLE && tki_isstruct(tki_tabv(v)))
#define tki_isstruct(t) (((t)->h.gcbits & TKI_TYPEDOBJ) && ((t)->flags & TKI_TF_STRUCT))

typedef struct tki_Table {
    tki_Obj h;
    uint8_t flags;   /* readonly, safe-env, metamethod-absent bits */
    uint8_t lgcap;   /* log2 of node capacity, 0 when there is no hash part */
    uint16_t pad;    /* free-node cursor of a hash part up to 2^15 nodes (docs/internals/tables.md) */
    uint32_t asize;  /* array part capacity */
    uint32_t acount; /* hint: last known used length of the array part */
    tk_Value *array; /* number keys 1, 2, ..., asize, key k in slot k - 1 */
    tki_Node *nodes; /* 1 << lgcap nodes; larger node arrays have an 8-byte prefix for the cursor */
    struct tki_Table *meta;
    tki_Obj *gclist; /* gray list link */
} tki_Table;

/* ---- Userdata (docs/embedding/c-api.md, docs/internals/values.md): 16 bytes. One word
   holds the tag (low 8 bits) and the payload length (high 24 bits); a
   payload of TKI_UDLONG bytes or more keeps its length in a uint64_t right
   after the header, and its payload starts 8 bytes later. ---- */

typedef struct tki_Udata {
    tki_Obj h;
    uint32_t taglen;
    struct tki_Table *meta;
#if UINTPTR_MAX <= 0xFFFFFFFFu
    uint32_t pad;
#endif
    /* the payload follows, 8-byte aligned */
} tki_Udata;

/* The tag of the runtime's own userdata, beyond the host's tags: typeof
   ignores __type for them. */
#define TKI_UTAG_PROXY TK_UTAG_LIMIT
/* A userdata with its own destructor (tk_newuserdatadtor), stored after
   the payload; the length counts it. */
#define TKI_UTAG_IDTOR (TK_UTAG_LIMIT + 1)

#define TKI_UDLONG 0xFFFFFFu
#define tki_udtag(u) ((int)((u)->taglen & 0xFF))
#define tki_udislong(u) (((u)->taglen >> 8) == TKI_UDLONG)
#define tki_udlen(u) \
    (tki_udislong(u) ? (size_t) * (const uint64_t *)(const void *)((u) + 1) : (size_t)((u)->taglen >> 8))
#define tki_uddata(u) ((void *)((char *)((u) + 1) + (tki_udislong(u) ? 8 : 0)))
#define tki_udsize(len) (sizeof(tki_Udata) + (size_t)(len) + ((len) >= TKI_UDLONG ? 8 : 0))

/* ---- Buffers (docs/internals/values.md, docs/library/README.md): a fixed-size block of bytes after
   an 8-byte header, zeroed when made. ---- */

typedef struct tki_Buffer {
    tki_Obj h;
    uint32_t len;
    /* len bytes follow, 8-byte aligned */
} tki_Buffer;

#define TKI_MAXBUFFER (1u << 30) /* bytes */
#define tki_bufdata(b) ((char *)((b) + 1))
#define tki_bufsize(len) (sizeof(tki_Buffer) + ((len) < 8 ? 8 : (size_t)(len)))
#define tki_bufv(v) ((tki_Buffer *)(v)->u.obj)

/* ---- Functions (docs/internals/instructions.md). ---- */

/* An import path constant (GPATH, docs/internals/tables.md): its names, and the
   value it resolved to in env while env was safe. hint holds the node
   index where each name was last found, for environments that are not
   safe. A constant holding it is light userdata pointing here. */
typedef struct tki_Import {
    tk_Value value;
    struct tki_Table *env;   /* the environment value is valid for, or NULL */
    struct tki_String *name[3];
    uint16_t hint[3];
    uint8_t n;
    uint8_t pad;
} tki_Import;

/* A JTABLE's map, in its prototype's block: the keys (strings and
   numbers) sorted as tki_jumpcmp, for a binary search; off is the jump
   from the word after the JTABLE. */
typedef struct tki_JumpEntry {
    tk_Value key;
    int32_t off;
    uint32_t hash;   /* a string key's hash, else 0 */
} tki_JumpEntry;

typedef struct tki_JumpMap {
    uint32_t n;
    uint32_t pad;
    tki_JumpEntry e[1];
} tki_JumpMap;

#define TKI_JUMPMAPSIZE(n) (offsetof(tki_JumpMap, e) + (size_t)(n) * sizeof(tki_JumpEntry))

/* The order of a jump map's keys, a string (whose hash is ah) or a
   number, never NaN: by tag, numbers by value, strings by hash, then by
   identity. Strings of different hashes are in the same order in every
   state with the same hash seed. */
static inline int tki_jumpcmp(const tk_Value *a, uint32_t ah, const tki_JumpEntry *b)
{
    if (a->tag != b->key.tag)
        return a->tag < b->key.tag ? -1 : 1;
    if (a->tag == TKI_TSTRING) {
        if (ah != b->hash)
            return ah < b->hash ? -1 : 1;
        return (uintptr_t)a->u.obj < (uintptr_t)b->key.u.obj ? -1 : a->u.obj != b->key.u.obj;
    }
    return a->u.num < b->key.u.num ? -1 : a->u.num > b->key.u.num;
}

/* A local variable's name and where it is live (debug level 2,
   tk_getlocal): words startpc..<endpc, in register reg. */
typedef struct tki_LocVar {
    struct tki_String *name;
    uint32_t startpc, endpc;
    uint32_t reg;
} tki_LocVar;

/* A prototype. Its arrays share one host block (blocksize bytes). */
typedef struct tki_Proto {
    tki_Obj h;
    uint8_t nparams;
    uint8_t maxregs;
    uint8_t flags;      /* TK_PF_* */
    uint8_t nupvals;
    uint32_t ncode;     /* words */
    uint32_t nk, nchild, nlineinfo, nimports;
    uint32_t id;        /* tk_Debug protoid */
    uint32_t *code;     /* field instructions keep their caches here (docs/internals/tables.md) */
    uint32_t *abslines; /* per 256 words: first instruction there, its line, its lineinfo offset;
                           built on the first lookup (TKI_NOLINES until then) */
    tk_Value *k;
    struct tki_Proto **child;
    uint8_t *upinfo;    /* nupvals pairs: source kind (TK_UP*), index */
    uint8_t *lineinfo;  /* per instruction: zigzag line delta, 0xFF then a varint when large */
    tki_Import *imports;
    uint8_t *jumps;     /* njumps JTABLE maps, one after the other */
    struct tki_Calls *calls; /* with TK_PF_LABELS: the calls whose arguments have labels */
    uint32_t njumps;
    uint32_t bcid;      /* tk_Debug bytecodeid */
    struct tki_String *name;
    struct tki_String *source;
    uint32_t linedefined;
    uint32_t blocksize;
    struct tki_ProtoDebug *dbg;  /* debugging (docs/embedding/c-api.md), or NULL */
    tki_Obj *gclist;
} tki_Proto;

/* A CALL whose arguments have labels (docs/internals/instructions.md#calls-with-labels),
   with the cache of the places they last went to. */
typedef struct tki_Call {
    uint32_t pc;          /* the word after the CALL */
    uint32_t lab;         /* from the tki_Calls: a count, then each label's length (0: none) and bytes;
                             the top bit: a receiver, without a label, comes before them */
    const void *callee;   /* cached: a prototype's id, or a host function's name */
    uint8_t key;          /* cached: the callee's kind, and whether __call added the first argument */
    uint8_t nargs;        /* cached: the argument count */
    uint8_t slot[6];      /* cached: each argument's parameter, TKI_NOSLOT for none */
} tki_Call;

typedef struct tki_Calls {
    uint32_t n;           /* sorted by pc */
    tki_Call e[1];
} tki_Calls;

#define TKI_NOSLOT 0xFF

/* What only debugging needs, apart so prototypes stay small: one block
   holding this, then the locals, then the upvalue names. */
typedef struct tki_ProtoDebug {
    uint8_t *ops;          /* the opcodes under BREAK, one per word; made on the first */
    tki_LocVar *locvars;   /* debug level 2, by startpc */
    struct tki_String **upnames;   /* nupvals names, or NULL */
    uint32_t nlocvars;
    uint32_t size;         /* of the block */
} tki_ProtoDebug;

/* A closure: Tork (isc 0) or C. Upvalues are values; an upvalue captured
   by reference holds a TKI_TUPVAL value pointing to its box. */
#define TKI_CLOSUREHEAD \
    tki_Obj h; \
    uint8_t isc;    /* a C function; TKI_AOT: one compiled from Tork */ \
    uint8_t nupvals; \
    uint16_t pad;   /* C: TKI_CL_*, set on the first call */ \
    struct tki_Table *env; \
    tki_Obj *gclist

typedef struct tki_Closure {
    TKI_CLOSUREHEAD;
} tki_Closure;

typedef struct tki_LClosure {
    TKI_CLOSUREHEAD;
    tki_Proto *p;
    tk_Value up[1];
} tki_LClosure;

typedef struct tki_CClosure {
    TKI_CLOSUREHEAD;
    tk_CFunction f;
    tk_Continuation cont;
    const char *name;
    tk_Value up[1];
} tki_CClosure;

#define TKI_NOLINES 0xFFFFFFFFu
#define TKI_AOT 2

/* A C closure's pad: whether its name lists labels (docs/embedding/c-api.md). */
#define TKI_CL_INORDER 1
#define TKI_CL_LABELS 2

#define tki_lclsize(n) (offsetof(tki_LClosure, up) + (size_t)(n) * sizeof(tk_Value))
#define tki_cclsize(n) (offsetof(tki_CClosure, up) + (size_t)(n) * sizeof(tk_Value))

/* An upvalue box: open while v points into a thread's stack, closed when it
   points to its own value. An open box keeps its thread alive. */
typedef struct tki_Upval {
    tki_Obj h;
    uint32_t pad;
    tk_Value *v;
    union {
        tk_Value value;  /* closed */
        struct {
            struct tki_Upval *next;  /* the thread's list, by stack slot, highest first */
            struct tk_State *thread;
        } open;
    } u;
} tki_Upval;

#define tki_upisopen(uv) ((uv)->v != &(uv)->u.value)

/* ---- Layout checks (docs/embedding/c-api.md). ---- */

TKI_STATIC_ASSERT(sizeof(tk_Value) == 16);
TKI_STATIC_ASSERT(sizeof(tki_Obj) == 4);
TKI_STATIC_ASSERT(sizeof(tki_Key) == 16);
TKI_STATIC_ASSERT(TKI_NTAGS <= (1 << TKI_KEYTAGBITS));
TKI_STATIC_ASSERT(sizeof(tki_Node) == 32);
TKI_STATIC_ASSERT(offsetof(tk_Value, tag) == 12);
TKI_STATIC_ASSERT(sizeof(tki_String) == 16 + sizeof(void *) || sizeof(void *) == 4);
TKI_STATIC_ASSERT(sizeof(tki_Table) == 16 + 4 * sizeof(void *));
TKI_STATIC_ASSERT(sizeof(tki_Udata) == 16);
TKI_STATIC_ASSERT(sizeof(tki_Buffer) == 8);
TKI_STATIC_ASSERT(offsetof(tki_LClosure, up) % 8 == 0);
TKI_STATIC_ASSERT(offsetof(tki_CClosure, up) % 8 == 0);

#endif
