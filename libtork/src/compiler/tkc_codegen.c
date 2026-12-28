/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Code generation (docs/internals/compiler.md): one pass over the resolved AST with a
** linear register allocator, emitting Tork's instruction set
** (tk_opcodes.h). Each function is serialized as soon as it is complete,
** children before parents (docs/internals/bytecode-format.md), and its buffers are freed.
**
** Registers: locals take the next free register at their declaration and
** temporaries are allocated above them, freed in reverse order. Module
** locals have registers reserved at the start of the main chunk, so a
** function may capture one before its declaration runs (docs/language/variables.md).
** A call's function slot is always the top register, so everything above it
** is dead when the call runs.
*/
#include <math.h>
#include <stdio.h>

#include "tkc_code.h"
#include "tk_opcodes.h"

#ifndef TORK_NO_COMPILER

/* ---- Output buffers. ---- */

void tkc_bufput(tkc_C *C, tkc_Buf *b, const void *p, size_t n)
{
    if (n == 0)
        return; /* p may be NULL, and memcpy must not be given NULL even for 0 bytes */
    if (b->cap - b->n < n) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap - b->n < n)
            cap *= 2;
        b->p = (uint8_t *)tkc_realloc(C, b->p, b->cap, cap);
        b->cap = cap;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}

static void putbyte(tkc_C *C, tkc_Buf *b, int v)
{
    uint8_t c = (uint8_t)v;
    tkc_bufput(C, b, &c, 1);
}

void tkc_bufvarint(tkc_C *C, tkc_Buf *b, uint32_t v)
{
    uint8_t tmp[5];
    int n = 0;
    do {
        tmp[n++] = (uint8_t)((v & 0x7F) | (v >= 0x80 ? 0x80 : 0));
        v >>= 7;
    } while (v);
    tkc_bufput(C, b, tmp, (size_t)n);
}

static void putu64(tkc_C *C, tkc_Buf *b, uint64_t v)
{
    uint8_t tmp[8];
    int i;
    for (i = 0; i < 8; i++)
        tmp[i] = (uint8_t)(v >> (8 * i));
    tkc_bufput(C, b, tmp, 8);
}

/* ---- Per-function state. ---- */

/* A constant: kind TK_K*, with its payload. */
typedef struct KVal {
    uint8_t kind;
    uint8_t npath;               /* TK_KIMPORT: names in path */
    double n;
    int64_t i;
    tkc_Name *s;
    struct Template *t;
    struct JumpMap *jm;
    union {
        tkc_Name *path[TK_MAXIMPORT];
        float v[3];              /* TK_KVECTOR */
    } u;
} KVal;

/* A JTABLE's map: each key and the word its case starts at. */
typedef struct JumpMap {
    uint32_t n, pc;
    KVal *keys;
    uint32_t *target;
} JumpMap;

typedef struct Template {
    uint32_t n;
    tkc_Name **keys;
    KVal *vals;
} Template;

typedef struct Jump {
    uint32_t pc;
    int32_t next;
} Jump;

typedef int32_t JL; /* a list of pending jumps: index of its head, or -1 */
#define NOJUMP (-1)

typedef struct Block {
    struct Block *prev;
    uint8_t base;       /* first register of the block's locals */
    uint8_t isloop;
    uint8_t nactive;    /* active locals at entry */
    int trydepth;
    JL breaks, continues;
} Block;

/* A function being inlined at a call (docs/internals/compiler.md): its results go to
   target, its returns jump to exits, and its upvalues map to registers or
   upvalues of the function it is inlined into. */
typedef struct Inline {
    struct Inline *prev;
    tkc_Func *f;
    int target, nres;
    JL exits;
    int trydepth;
    uint32_t nactive;
    tkc_Node *last;      /* the body's last statement, a return that falls into exits */
    int32_t *upmap;      /* a register, or VUP(i) for upvalue i of the function */
    int16_t *alias;      /* see Bind, or NULL */
} Inline;

/* A let of an inlined call's results: a result that is a caller's local
   never assigned may be that local's register instead of a copy, when the
   new local is never assigned either. alias[i] is -2 when result i may be
   shared, -1 when it may not, else the register it shares. */
typedef struct Bind {
    const tkc_Node *call;
    int16_t *alias;
} Bind;

#define VUP(i) (-2 - (i))
#define NOVAR (-1)

/* A local's name and where it is live, for debug level 2
   (docs/internals/bytecode-format.md): words start..<end in register reg; slot is its place in active. */
typedef struct LocRec {
    tkc_Name *name;
    uint32_t start, end, slot;
    int reg;
} LocRec;

#define NOEND 0xFFFFFFFFu

/* A CALL whose arguments have labels and whose callee the compiler did not
   bind (docs/internals/instructions.md#calls-with-labels): the word after it
   and the label of each argument up to the last labeled one. */
typedef struct CallSite {
    uint32_t pc, skip;   /* skip: 1 when a receiver or a new object comes before c's arguments */
    struct tkc_ECall *c;
} CallSite;


typedef struct FS {
    struct FS *prev;
    tkc_Gen *g;
    tkc_C *C;
    tkc_Func *f;
    uint32_t *code;
    uint32_t *lines;     /* per word */
    uint32_t ncode, codecap, linescap;
    uint32_t loadpc;            /* the last table load of an expression */
    KVal *k;
    uint32_t nk, kcap;
    uint32_t *khash;     /* open addressing over k, index + 1; 0 is empty */
    uint32_t khcap;
    uint32_t *child;     /* proto indexes */
    uint32_t nchild, childcap;
    Jump *jumps;
    uint32_t njumps, jumpcap;
    int16_t *upmap;      /* resolver upvalue index -> emitted index, -1 when folded */
    uint32_t line;
    uint32_t lasttarget; /* last jump target, for peepholes */
    int freereg, maxregs;
    tkc_Local **active;  /* locals in scope, innermost last */
    uint32_t nactive, activecap;
    tkc_Local **sealed;  /* main chunk: module-level let literals stored so far (docs/language/variables.md) */
    uint32_t nsealed, sealedcap;
    LocRec *locs;        /* debug level 2 */
    uint32_t nlocs, loccap;
    CallSite *sites;     /* in word order */
    uint32_t nsites, sitecap;
    uint8_t hasloops;
    Block *bl;
    int trydepth;
    uint8_t nupvals;
    uint8_t hastry;
    JL tryqfail;         /* a multret try? whose failure path the consumer finishes */
    Inline *inl;         /* the innermost function inlined here */
    Bind *bind;          /* the let whose call is being compiled, or NULL */
    /* An optional chain being compiled (docs/language/control-flow.md): its ?. links jump
       to optexit (the result must become nil) or optdirect (the result
       register already holds the nil). */
    int inopt;
    JL optexit, optdirect;
    /* Field templates already made in this function, by type. */
    struct tkc_TypeInfo *tpltype[8];
    uint32_t tplk[8];
    uint32_t ntpl;
    uint32_t emptyk;     /* the empty template's constant, plus one */
    int exports;         /* main chunk: declares public names */
} FS;

#define ERR(fs, pos, ...) tkc_error((fs)->C, (pos), __VA_ARGS__)

static void stmt(FS *fs, tkc_Node *s);
static void block(FS *fs, tkc_Node *b);
static int tryinline(FS *fs, tkc_ECall *c, int base, int nres);
static tkc_Func *knownfunc(FS *fs, tkc_ECall *c);
static int lastisreturn(const tkc_Node *body);
static int alwaysreturns(const tkc_Node *n);
static void exprto(FS *fs, tkc_Node *e, int target);
static int exprany(FS *fs, tkc_Node *e);
static int exprnext(FS *fs, tkc_Node *e);
static void multi(FS *fs, tkc_Node *e, int base, int nres);
static void cond(FS *fs, tkc_Node *e, int jumpif, JL *list);
static uint32_t function(FS *parent, tkc_Func *f);
static int iscallish(const tkc_Node *e);

static void *grow(FS *fs, void *p, uint32_t *cap, uint32_t n, size_t elem)
{
    /* Large elements (constants) start with a few: most functions hold a
       handful, and the compiler's peak memory is gated (docs/contributing.md). */
    uint32_t nc = *cap ? *cap : (elem >= 32 ? 4u : 16u);
    if (*cap) {
        if (*cap > 0x7FFFFFFFu)
            tkc_nomem(fs->C);
        nc = *cap * 2;
    }
    while (nc < n) {
        if (nc > 0x7FFFFFFFu)
            tkc_nomem(fs->C);
        nc *= 2;
    }
    if ((size_t)nc > SIZE_MAX / elem)
        tkc_nomem(fs->C);
    p = tkc_realloc(fs->C, p, (size_t)*cap * elem, (size_t)nc * elem);
    *cap = nc;
    return p;
}

static void setline(FS *fs, uint32_t pos)
{
    uint32_t line, col;
    tkc_where(fs->C, pos, &line, &col);
    fs->line = line;
}

/* ---- Emitting. ---- */

static uint32_t emit(FS *fs, uint32_t w)
{
    if (fs->ncode == fs->codecap) {
        uint32_t cap = fs->codecap;
        fs->code = (uint32_t *)grow(fs, fs->code, &cap, fs->ncode + 1, sizeof(uint32_t));
        fs->codecap = cap;
        fs->lines = (uint32_t *)tkc_realloc(fs->C, fs->lines, fs->linescap * sizeof(uint32_t),
                                            cap * sizeof(uint32_t));
        fs->linescap = cap;
    }
    fs->code[fs->ncode] = w;
    fs->lines[fs->ncode] = fs->line;
    return fs->ncode++;
}

static uint32_t emitabc(FS *fs, int op, int a, int b, int c)
{
    return emit(fs, TK_ABC(op, a, b, c));
}

static uint32_t emitad(FS *fs, int op, int a, int d)
{
    return emit(fs, TK_AD(op, a, d));
}

static uint32_t emit2(FS *fs, uint32_t w0, uint32_t w1)
{
    uint32_t pc = emit(fs, w0);
    emit(fs, w1);
    return pc;
}

/* ---- Registers. ---- */

static void reserve(FS *fs, int n)
{
    fs->freereg += n;
    if (fs->freereg > TK_MAXREGS)
        ERR(fs, fs->f->pos, "out of registers: a function can use at most %d", TK_MAXREGS);
    if (fs->freereg > fs->maxregs)
        fs->maxregs = fs->freereg;
}

static void addactive(FS *fs, tkc_Local *l, int reg)
{
    if (fs->nactive == fs->activecap)
        fs->active = (tkc_Local **)grow(fs, fs->active, &fs->activecap, fs->nactive + 1, sizeof(tkc_Local *));
    l->reg = (int16_t)reg;
    if (fs->g->debuglevel >= 2 && reg >= 0 && l->name) {
        LocRec *r;
        if (fs->nlocs == fs->loccap)
            fs->locs = (LocRec *)grow(fs, fs->locs, &fs->loccap, fs->nlocs + 1, sizeof(LocRec));
        r = &fs->locs[fs->nlocs++];
        r->name = l->name;
        r->start = fs->ncode;
        r->end = NOEND;
        r->slot = fs->nactive;
        r->reg = reg;
    }
    fs->active[fs->nactive++] = l;
}

/* Leaves the first n locals active; the others' records end here. */
static void setnactive(FS *fs, uint32_t n)
{
    uint32_t i;
    for (i = fs->nlocs; i-- > 0;) {
        if (fs->locs[i].end != NOEND)
            continue;
        if (fs->locs[i].slot < n)
            break;
        fs->locs[i].end = fs->ncode;
    }
    fs->nactive = n;
}

/* A counter of the next statement or expression's runs (tk_getcoverage). */
static void coverage(FS *fs, int level)
{
    if (fs->g->coverage >= level)
        emitabc(fs, TK_OP_COVERAGE, 0, 0, 0);
}

/* A new local in the next register. A local bound to a literal takes none:
   every use is folded (docs/internals/compiler.md). */
static void declare(FS *fs, tkc_Local *l, int reg)
{
    if (l == NULL)
        return;
    if (l->flags & TKC_LF_CONST) {
        l->reg = -1;
        return;
    }
    addactive(fs, l, reg);
}

/* ---- Constants. ---- */

static uint32_t khash(const KVal *v)
{
    uint64_t b;
    switch (v->kind) {
    case TK_KNUMBER: memcpy(&b, &v->n, 8); break;
    case TK_KINTEGER: b = (uint64_t)v->i; break;
    case TK_KSTRING: b = (uint64_t)(uintptr_t)v->s; break;
    case TK_KVECTOR: memcpy(&b, v->u.v, 8); break;
    case TK_KIMPORT:
        b = (uint64_t)(uintptr_t)v->u.path[0] ^ (uint64_t)(uintptr_t)v->u.path[v->npath - 1] * 31 ^ v->npath;
        break;
    default: b = 0; break;
    }
    b ^= (uint64_t)v->kind << 56;
    b *= 0x9E3779B97F4A7C15ull;
    return (uint32_t)(b >> 32);
}

static int ksame(const KVal *a, const KVal *b)
{
    if (a->kind != b->kind)
        return 0;
    switch (a->kind) {
    case TK_KNUMBER: return memcmp(&a->n, &b->n, 8) == 0;
    case TK_KINTEGER: return a->i == b->i;
    case TK_KSTRING: return a->s == b->s;
    case TK_KVECTOR: return memcmp(a->u.v, b->u.v, sizeof a->u.v) == 0;
    case TK_KIMPORT:
        return a->npath == b->npath && memcmp(a->u.path, b->u.path, a->npath * sizeof(tkc_Name *)) == 0;
    case TK_KTEMPLATE: case TK_KJUMPS: return 0;
    default: return 1;
    }
}

static void stringindex(FS *fs, tkc_Name *s)
{
    tkc_Gen *g = fs->g;
    if (s->sidx == 0) {
        if (g->nstrings == g->strcap)
            g->strings = (tkc_Name **)grow(fs, g->strings, &g->strcap, g->nstrings + 1, sizeof(tkc_Name *));
        g->strings[g->nstrings++] = s;
        s->sidx = g->nstrings;
    }
}

static uint32_t addk(FS *fs, const KVal *v)
{
    uint32_t h, i;
    if (v->kind != TK_KTEMPLATE && v->kind != TK_KJUMPS && fs->khcap) {
        for (h = khash(v) & (fs->khcap - 1); (i = fs->khash[h]) != 0; h = (h + 1) & (fs->khcap - 1))
            if (ksame(&fs->k[i - 1], v))
                return i - 1;
    }
    if (fs->nk == 0x7FFFFFFF)
        ERR(fs, fs->f->pos, "too many constants");
    if (fs->nk == fs->kcap)
        fs->k = (KVal *)grow(fs, fs->k, &fs->kcap, fs->nk + 1, sizeof(KVal));
    fs->k[fs->nk] = *v;
    if (v->kind == TK_KSTRING) {
        stringindex(fs, v->s);
    } else if (v->kind == TK_KIMPORT) {
        int j;
        for (j = 0; j < v->npath; j++)
            stringindex(fs, v->u.path[j]);
    }
    fs->nk++;
    /* Keep the hash at most half full. */
    if (fs->nk * 2 > fs->khcap) {
        uint32_t ncap = fs->khcap ? fs->khcap * 2 : 64, j;
        tkc_realloc(fs->C, fs->khash, fs->khcap * sizeof(uint32_t), 0);
        fs->khash = NULL;
        fs->khcap = 0;
        fs->khash = (uint32_t *)tkc_realloc(fs->C, NULL, 0, ncap * sizeof(uint32_t));
        memset(fs->khash, 0, ncap * sizeof(uint32_t));
        fs->khcap = ncap;
        for (j = 0; j < fs->nk; j++) {
            if (fs->k[j].kind == TK_KTEMPLATE || fs->k[j].kind == TK_KJUMPS)
                continue;
            for (h = khash(&fs->k[j]) & (ncap - 1); fs->khash[h]; h = (h + 1) & (ncap - 1))
                ;
            fs->khash[h] = j + 1;
        }
    } else if (v->kind != TK_KTEMPLATE && v->kind != TK_KJUMPS) {
        for (h = khash(v) & (fs->khcap - 1); fs->khash[h]; h = (h + 1) & (fs->khcap - 1))
            ;
        fs->khash[h] = fs->nk;
    }
    return fs->nk - 1;
}

static uint32_t kstring(FS *fs, tkc_Name *s)
{
    KVal v;
    memset(&v, 0, sizeof v);
    v.kind = TK_KSTRING;
    v.s = s;
    return addk(fs, &v);
}

static uint32_t knumber(FS *fs, double d)
{
    KVal v;
    memset(&v, 0, sizeof v);
    v.kind = TK_KNUMBER;
    v.n = d;
    return addk(fs, &v);
}

static int globalpath(const tkc_Node *e, tkc_Name **path);

/* The host's value of a known library's member (tkc_Options.libconstant,
   docs/embedding/c-api.md): at level 2, and not where the
   environment can change. */
static int libconstant(FS *fs, const tkc_Node *e, KVal *out)
{
    const tkc_Gen *g = fs->g;
    tkc_Name *path[TK_MAXIMPORT];
    tkc_Constant k;
    if (g->libconstant == NULL || g->optimize < 2 || globalpath(e, path) != 2 ||
        !(path[0]->flags & TKC_NF_KNOWN))
        return 0;
    memset(&k, 0, sizeof k);
    k.type = TK_TNONE;
    g->libconstant(g->libconstantud, path[0]->data, path[1]->data, &k);
    switch (k.type) {
    case TK_TNIL: out->kind = TK_KNIL; return 1;
    case TK_TBOOLEAN: out->kind = k.b ? TK_KTRUE : TK_KFALSE; return 1;
    case TK_TNUMBER: out->kind = TK_KNUMBER; out->n = k.n; return 1;
    case TK_TINTEGER: out->kind = TK_KINTEGER; out->i = k.i; return 1;
    case TK_TVECTOR:
        out->kind = TK_KVECTOR;
        memcpy(out->u.v, k.v, sizeof out->u.v);
        return 1;
    case TK_TSTRING:
        if (k.s == NULL)
            return 0;
        out->kind = TK_KSTRING;
        out->s = tkc_intern(fs->C, k.s, k.len);
        return 1;
    default:
        return 0;
    }
}

/* The constant value of an expression, folding literals, let constants,
   negation, not and number arithmetic. */
static int constant(FS *fs, const tkc_Node *e, KVal *out)
{
    KVal a, b;
    memset(out, 0, sizeof *out);
    switch (e->kind) {
    case TKC_ENIL: out->kind = TK_KNIL; return 1;
    case TKC_ETRUE: out->kind = TK_KTRUE; return 1;
    case TKC_EFALSE: out->kind = TK_KFALSE; return 1;
    case TKC_ENUMBER:
        out->kind = TK_KNUMBER;
        out->n = ((const tkc_ENumber *)(const void *)e)->n;
        return 1;
    case TKC_EINTEGER:
        out->kind = TK_KINTEGER;
        out->i = ((const tkc_EInteger *)(const void *)e)->i;
        return 1;
    case TKC_ESTRING:
        out->kind = TK_KSTRING;
        out->s = ((const tkc_EString *)(const void *)e)->s;
        return 1;
    case TKC_ENAME: {
        const tkc_EName *n = (const tkc_EName *)(const void *)e;
        if (n->h.res != TKC_RGLOBAL && n->local && (n->local->flags & TKC_LF_CONST))
            return constant(fs, n->local->value.konst, out);
        return 0;
    }
    case TKC_EPAREN:
        return constant(fs, ((const tkc_EUnary *)(const void *)e)->e, out);
    case TKC_EFIELD:
        return libconstant(fs, e, out);
    case TKC_EUNARY: {
        const tkc_EUnary *u = (const tkc_EUnary *)(const void *)e;
        if (!constant(fs, u->e, &a))
            return 0;
        if (u->h.op == TKC_UCOPY) {
            *out = a;
            return 1;
        }
        if (u->h.op == TKC_UNEG && a.kind == TK_KNUMBER) {
            out->kind = TK_KNUMBER;
            out->n = -a.n;
            return 1;
        }
        if (u->h.op == TKC_UNOT) {
            out->kind = (a.kind == TK_KNIL || a.kind == TK_KFALSE) ? TK_KTRUE : TK_KFALSE;
            return 1;
        }
        return 0;
    }
    case TKC_ECALL: {
        /* Int(x) and Int.exactly(x) of a constant number, where Int is a
           known library (tkc_Options.knownlibs) at level 2, as libconstant
           (docs/library/README.md#type-values). */
        const tkc_ECall *c = (const tkc_ECall *)(const void *)e;
        const tkc_Node *fn = c->fn;
        int exact = 0;
        double d;
        if (fs->g->optimize < 2 || c->h.res != TKC_CPLAIN || c->n != 1 || (c->labels && c->labels[0]))
            return 0;
        if (fn->kind == TKC_EFIELD && ((const tkc_EField *)(const void *)fn)->name->len == 7 &&
            strcmp(((const tkc_EField *)(const void *)fn)->name->data, "exactly") == 0) {
            exact = 1;
            fn = ((const tkc_EField *)(const void *)fn)->obj;
        }
        if (fn->kind != TKC_ENAME || fn->res != TKC_RGLOBAL)
            return 0;
        {
            const tkc_Name *n = ((const tkc_EName *)(const void *)fn)->name;
            if (strcmp(n->data, "Int") != 0 || !(n->flags & TKC_NF_KNOWN) || (n->flags & TKC_NF_MUTABLE))
                return 0;
        }
        if (!constant(fs, c->args[0], &a) || a.kind != TK_KNUMBER)
            return 0;
        d = a.n;
        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) {
            if (!exact)
                return 0; /* the runtime's error */
            out->kind = TK_KNIL;
            return 1;
        }
        if (exact && (double)(int64_t)d != d) {
            out->kind = TK_KNIL;
            return 1;
        }
        out->kind = TK_KINTEGER;
        out->i = (int64_t)d;
        return 1;
    }
    case TKC_EBINARY: {
        const tkc_EBinary *x = (const tkc_EBinary *)(const void *)e;
        double l, r;
        if (!constant(fs, x->l, &a) || !constant(fs, x->r, &b))
            return 0;
        if (a.kind != TK_KNUMBER || b.kind != TK_KNUMBER)
            return 0;
        l = a.n;
        r = b.n;
        out->kind = TK_KNUMBER;
        switch (x->h.op) {
        case TKC_BADD: out->n = l + r; return 1;
        case TKC_BSUB: out->n = l - r; return 1;
        case TKC_BMUL: out->n = l * r; return 1;
        case TKC_BDIV: out->n = l / r; return 1;
        case TKC_BIDIV: out->n = floor(l / r); return 1;
        case TKC_BMOD: out->n = l - floor(l / r) * r; return 1;
        case TKC_BPOW: out->n = r == 2 ? l * l : pow(l, r); return 1;
        default: return 0;
        }
    }
    default:
        return 0;
    }
}

/* Loads a constant into a register. */
static void loadk(FS *fs, const KVal *v, int target)
{
    uint32_t i;
    switch (v->kind) {
    case TK_KNIL:
        emitabc(fs, TK_OP_KNIL, target, 0, 0);
        return;
    case TK_KTRUE: case TK_KFALSE:
        emitabc(fs, TK_OP_KBOOL, target, v->kind == TK_KTRUE, 0);
        return;
    case TK_KNUMBER:
        if (v->n >= TK_MINSD && v->n <= TK_MAXSD && v->n == (double)(int)v->n &&
            !(v->n == 0 && signbit(v->n))) {
            emitad(fs, TK_OP_KNUM, target, (int)v->n);
            return;
        }
        break;
    default:
        break;
    }
    i = addk(fs, v);
    if (i <= TK_MAXD)
        emitad(fs, TK_OP_KCONST, target, (int)i);
    else
        emit2(fs, TK_ABC(TK_OP_KCONSTX, target, 0, 0), i);
}

/* ---- Jumps. ---- */

static JL addjump(FS *fs, JL list, uint32_t pc)
{
    if (fs->njumps == fs->jumpcap)
        fs->jumps = (Jump *)grow(fs, fs->jumps, &fs->jumpcap, fs->njumps + 1, sizeof(Jump));
    fs->jumps[fs->njumps].pc = pc;
    fs->jumps[fs->njumps].next = list;
    return (JL)fs->njumps++;
}

static JL concatjumps(FS *fs, JL a, JL b)
{
    JL l;
    if (a == NOJUMP)
        return b;
    if (b == NOJUMP)
        return a;
    for (l = a; fs->jumps[l].next != NOJUMP; l = fs->jumps[l].next)
        ;
    fs->jumps[l].next = b;
    return a;
}

static TKC_NORETURN void toolong(FS *fs)
{
    ERR(fs, fs->f->pos, "jump distance is too long; simplify the code to compile");
}

/* Points the jump at pc to target. */
static void setjump(FS *fs, uint32_t pc, uint32_t target)
{
    uint32_t i = fs->code[pc];
    int op = TK_OP(i);
    int32_t off;
    switch (op) {
    case TK_OP_JMP: case TK_OP_LOOP:
        off = (int32_t)target - (int32_t)(pc + 1);
        if (off < TK_MINE || off > TK_MAXE)
            toolong(fs);
        fs->code[pc] = TK_EOP(op, off);
        break;
    case TK_OP_JT: case TK_OP_JF: case TK_OP_JNIL: case TK_OP_JNNIL:
    case TK_OP_GFORPREP: case TK_OP_GFORLOOP: case TK_OP_TRY: case TK_OP_RFORLOOP: case TK_OP_RFORLOOPX:
        off = (int32_t)target - (int32_t)(pc + 1);
        if (off < TK_MINSD || off > TK_MAXSD)
            toolong(fs);
        fs->code[pc] = TK_AD(op, TK_A(i), off);
        break;
    case TK_OP_NFORPREP: case TK_OP_NFORLOOP: case TK_OP_AFORPREP: case TK_OP_AFORLOOP:
    case TK_OP_RFORPREP:
        off = (int32_t)target - (int32_t)(pc + 1);
        if (off < TK_MINSD / 2 || off > TK_MAXSD / 2)
            toolong(fs);
        fs->code[pc] = TK_AD(op, TK_A(i), off * 2 + (TK_SD(i) & 1));
        break;
    case TK_OP_JEQK: case TK_OP_JNEK:
        off = (int32_t)target - (int32_t)(pc + 2);
        if (off < TK_MINSD || off > TK_MAXSD)
            toolong(fs);
        fs->code[pc + 1] = TK_KJUMP(TK_KEY(fs->code[pc + 1]), off);
        break;
    default: /* JEQ JNE JLT JLE JNLT JNLE */
        fs->code[pc + 1] = (uint32_t)((int32_t)target - (int32_t)(pc + 2));
        break;
    }
}

static void patch(FS *fs, JL list, uint32_t target)
{
    for (; list != NOJUMP; list = fs->jumps[list].next)
        setjump(fs, fs->jumps[list].pc, target);
}

static void patchhere(FS *fs, JL list)
{
    if (list != NOJUMP)
        fs->lasttarget = fs->ncode;
    patch(fs, list, fs->ncode);
}

static JL jump(FS *fs)
{
    return addjump(fs, NOJUMP, emit(fs, TK_EOP(TK_OP_JMP, 0)));
}

static void jumpback(FS *fs, uint32_t target)
{
    uint32_t pc = emit(fs, TK_EOP(TK_OP_LOOP, 0));
    setjump(fs, pc, target);
}

/* ---- Blocks and scopes. ---- */

static void enterblock(FS *fs, Block *b, int isloop)
{
    b->prev = fs->bl;
    b->base = (uint8_t)fs->freereg;
    b->nactive = (uint8_t)0;
    b->isloop = (uint8_t)isloop;
    if (isloop == 1)
        fs->hasloops = 1;
    b->trydepth = fs->trydepth;
    b->breaks = b->continues = NOJUMP;
    fs->bl = b;
    b->nactive = (uint8_t)(fs->nactive > 255 ? 255 : fs->nactive);
}

/* The lowest register of an active local from `from` on that is boxed, or
   -1. */
static int boxedfrom(FS *fs, uint32_t from)
{
    uint32_t i;
    int r = -1;
    for (i = from; i < fs->nactive; i++)
        if (tkc_boxed(fs->active[i]) && (r < 0 || fs->active[i]->reg < r))
            r = fs->active[i]->reg;
    return r;
}

static uint32_t activeat(FS *fs, int reg)
{
    uint32_t i = fs->nactive;
    while (i > 0 && fs->active[i - 1]->reg >= reg)
        i--;
    return i;
}

/* Ends a scope: closes the boxes of its locals (each loop iteration and
   scope gets fresh ones) and frees their registers. */
static void endscope(FS *fs, uint32_t nactive, int base, int close)
{
    int r = boxedfrom(fs, nactive);
    if (r >= 0 && close)
        emitabc(fs, TK_OP_UCLOSE, r, 0, 0);
    setnactive(fs, nactive);
    fs->freereg = base;
}

static void leaveblock(FS *fs)
{
    Block *b = fs->bl;
    fs->bl = b->prev;
    endscope(fs, activeat(fs, b->base), b->base, 1);
}

/* Leaving protected regions and scopes before a jump out of them. */
static void exitto(FS *fs, int trydepth, int base)
{
    int n = fs->trydepth - trydepth, r;
    while (n-- > 0)
        emitabc(fs, TK_OP_ENDTRY, 0, 0, 0);
    r = boxedfrom(fs, activeat(fs, base));
    if (r >= 0)
        emitabc(fs, TK_OP_UCLOSE, r, 0, 0);
}

/* ---- Names. ---- */

/* Where a variable is, seen from the code being generated: a register of
   this function (an active local, also of an inlined function), or
   VUP(i) for its upvalue i; NOVAR when it is not reachable. */
static int32_t lookupvar(FS *fs, tkc_Local *l)
{
    tkc_Func *ctx = fs->inl ? fs->inl->f : fs->f;
    uint32_t i;
    if (l->reg >= 0)
        for (i = fs->nactive; i-- > 0;)
            if (fs->active[i] == l)
                return l->reg;
    for (i = 0; i < ctx->nupvals; i++) {
        if (ctx->upvals[i] == l) {
            if (fs->inl)
                return fs->inl->upmap[i];
            return fs->upmap[i] < 0 ? NOVAR : VUP(fs->upmap[i]);
        }
    }
    return NOVAR;
}

/* Upvalue upidx of the code being generated: VUP(i), or a register when it
   is a variable of the function an inline frame is in. */
static int32_t upref(FS *fs, uint32_t upidx)
{
    int32_t r;
    if (fs->inl)
        r = fs->inl->upmap[upidx];
    else
        r = VUP(fs->upmap[upidx]);
    tki_assert_c(r != NOVAR);
    return r;
}

/* A field or global key: its constant index, which must fit 16 bits; the
   node cache starts empty (docs/internals/tables.md). */
static int keyk(FS *fs, tkc_Name *name, uint32_t *w)
{
    uint32_t k = kstring(fs, name);
    if (k > 0xFFFF)
        return 0;
    *w = TK_KEYNODE(k, 0);
    return 1;
}

static void getglobal(FS *fs, tkc_Name *name, int target)
{
    uint32_t w;
    if (!keyk(fs, name, &w)) {
        /* A key past 65535 constants: index the environment directly is
           not possible, so load the name and use the table path. */
        ERR(fs, fs->f->pos, "too many constants in one function");
    }
    emit2(fs, TK_ABC(TK_OP_GGET, target, 0, 0), w);
}

static void setglobal(FS *fs, tkc_Name *name, int src)
{
    uint32_t w;
    if (!keyk(fs, name, &w))
        ERR(fs, fs->f->pos, "too many constants in one function");
    emit2(fs, TK_ABC(TK_OP_GSET, src, 0, 0), w);
}

static void getfield(FS *fs, int target, int obj, tkc_Name *name)
{
    uint32_t w;
    if (keyk(fs, name, &w)) {
        fs->loadpc = fs->ncode;
        emit2(fs, TK_ABC(TK_OP_TGETF, target, obj, 0), w);
    } else {
        int t = fs->freereg;
        reserve(fs, 1);
        emit2(fs, TK_ABC(TK_OP_KCONSTX, t, 0, 0), kstring(fs, name));
        fs->loadpc = fs->ncode;
        emitabc(fs, TK_OP_TGET, target, obj, t);
        fs->freereg = t;
    }
}

static void setfield(FS *fs, int src, int obj, tkc_Name *name)
{
    uint32_t w;
    if (keyk(fs, name, &w)) {
        emit2(fs, TK_ABC(TK_OP_TSETF, src, obj, 0), w);
    } else {
        int t = fs->freereg;
        reserve(fs, 1);
        emit2(fs, TK_ABC(TK_OP_KCONSTX, t, 0, 0), kstring(fs, name));
        emitabc(fs, TK_OP_TSET, src, obj, t);
        fs->freereg = t;
    }
}

/* A global path g.f or g.f.h: its names, outermost first; 0 when e is not
   one. */
static int globalpath(const tkc_Node *e, tkc_Name **path)
{
    const tkc_Node *x = e;
    tkc_Name *rev[TK_MAXIMPORT];
    int n = 0, j;
    while (x->kind == TKC_EFIELD) {
        const tkc_EField *f = (const tkc_EField *)(const void *)x;
        if ((f->h.flags & TKC_NF_OPT) || n == TK_MAXIMPORT - 1)
            return 0;
        rev[n++] = f->name;
        x = f->obj;
    }
    if (n == 0 || x->kind != TKC_ENAME || x->res != TKC_RGLOBAL)
        return 0;
    path[0] = ((const tkc_EName *)(const void *)x)->name;
    if (path[0]->flags & TKC_NF_MUTABLE)
        return 0;
    for (j = 0; j < n; j++)
        path[j + 1] = rev[n - 1 - j];
    return n + 1;
}

/* Whether list (NULL-terminated, may be NULL) has "lib.name". */
static int haspath(const char *const *list, const tkc_Name *lib, const tkc_Name *name)
{
    for (; list && *list; list++)
        if (strncmp(*list, lib->data, lib->len) == 0 && (*list)[lib->len] == '.' &&
            strcmp(*list + lib->len + 1, name->data) == 0)
            return 1;
    return 0;
}

/* The builtin a call of library.name reaches (docs/internals/instructions.md), or -1;
   with TK_BIANY for the host's vector constructor (docs/embedding/c-api.md). */
int tkc_builtin(const tkc_Gen *g, const tkc_Node *fn)
{
    static const char *const names[TK_NBUILTINS][2] = {
#define TK_BINAMES(id, lib, name) {lib, name},
        TK_BUILTINS(TK_BINAMES)
#undef TK_BINAMES
    };
    tkc_Name *path[TK_MAXIMPORT];
    int id;
    if (fn->kind == TKC_ENAME && fn->res == TKC_RGLOBAL) {
        /* A type value itself: Int(x). */
        const tkc_Name *n = ((const tkc_EName *)(const void *)fn)->name;
        if (n->flags & TKC_NF_MUTABLE)
            return -1;
        for (id = 0; id < TK_NBUILTINS; id++)
            if (names[id][0][0] == 0 && strcmp(names[id][1], n->data) == 0)
                return id;
        return -1;
    }
    if (globalpath(fn, path) != 2)
        return -1;
    if (g->vectorlib && g->vectorctor && strcmp(path[0]->data, g->vectorlib) == 0 &&
        strcmp(path[1]->data, g->vectorctor) == 0)
        return TK_BI_VECTOR_CREATE | TK_BIANY;
    if (haspath(g->builtins_off, path[0], path[1]))
        return -1;
    for (id = 0; id < TK_NBUILTINS; id++)
        if (strcmp(names[id][0], path[0]->data) == 0 && strcmp(names[id][1], path[1]->data) == 0)
            return id;
    return -1;
}

/* The builtin a method call value.name(...) may reach, or -1: the first
   type whose method table has the name; BUILTIN's check keeps other
   receivers correct (docs/internals/instructions.md#builtin-calls). */
static int methodbuiltin(const tkc_Node *fn)
{
    static const char *const names[TK_NBUILTINS][2] = {
#define TK_BINAMES(id, lib, name) {lib, name},
        TK_BUILTINS(TK_BINAMES)
#undef TK_BINAMES
    };
    const tkc_Name *m;
    int id;
    if (fn->kind != TKC_EFIELD)
        return -1;
    m = ((const tkc_EField *)(const void *)fn)->name;
    for (id = 0; id < TK_NBUILTINS; id++)
        if (names[id][0][0] == '@' && strcmp(names[id][1], m->data) == 0)
            return id;
    return -1;
}

/* GPATH for a global path (docs/internals/tables.md): one instruction and, in a
   safe environment, one cached value instead of a lookup per name. */
static int getpath(FS *fs, const tkc_Node *e, int target)
{
    KVal v;
    uint32_t k;
    memset(&v, 0, sizeof v);
    v.kind = TK_KIMPORT;
    v.npath = (uint8_t)globalpath(e, v.u.path);
    if (v.npath == 0)
        return 0;
    k = addk(fs, &v);
    if (k > TK_MAXD)
        return 0;
    setline(fs, e->pos);
    emitad(fs, TK_OP_GPATH, target, (int)k);
    return 1;
}

/* ---- Types (docs/language/types.md). ---- */

static tkc_Name *cname(FS *fs, const char *str)
{
    return tkc_intern(fs->C, str, strlen(str));
}

/* The field template of a type's instances: every stored property of its
   known chain, with its literal default or nil. One per type per
   function. */
static uint32_t fieldtemplate(FS *fs, tkc_TypeInfo *t)
{
    Template *tp;
    KVal tv;
    uint32_t i, k;
    for (i = 0; i < fs->ntpl; i++)
        if (fs->tpltype[i] == t)
            return fs->tplk[i];
    tp = tkc_new(fs->C, Template);
    tp->n = t->nfields;
    tp->keys = (tkc_Name **)tkc_arena(fs->C, (t->nfields ? t->nfields : 1) * sizeof(tkc_Name *));
    tp->vals = (KVal *)tkc_arena(fs->C, (t->nfields ? t->nfields : 1) * sizeof(KVal));
    for (i = 0; i < t->nfields; i++) {
        tkc_Member *m = t->fields[i];
        tp->keys[i] = m->name;
        stringindex(fs, m->name);
        memset(&tp->vals[i], 0, sizeof(KVal));
        tp->vals[i].kind = TK_KNIL;
        if ((m->flags & TKC_MF_CONSTDEF) && constant(fs, m->value, &tp->vals[i]) && tp->vals[i].kind == TK_KSTRING)
            stringindex(fs, tp->vals[i].s);
    }
    memset(&tv, 0, sizeof tv);
    tv.kind = TK_KTEMPLATE;
    tv.t = tp;
    k = addk(fs, &tv);
    if (fs->ntpl < 8) {
        fs->tpltype[fs->ntpl] = t;
        fs->tplk[fs->ntpl++] = k;
    }
    return k;
}

static uint32_t emptytemplate(FS *fs)
{
    KVal tv;
    if (fs->emptyk == 0) {
        memset(&tv, 0, sizeof tv);
        tv.kind = TK_KTEMPLATE;
        tv.t = tkc_new(fs->C, Template);
        memset(tv.t, 0, sizeof(Template));
        fs->emptyk = addk(fs, &tv) + 1;
    }
    return fs->emptyk - 1;
}

/* An expression that reads no local or upvalue, so it can be compiled in
   any function. */
static int ctxfree(const tkc_Node *e)
{
    uint32_t i;
    switch (e->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_ENUMBER: case TKC_EINTEGER:
    case TKC_ESTRING:
        return 1;
    case TKC_ENAME:
        return e->res == TKC_RGLOBAL;
    case TKC_EARRAY: case TKC_EINTERP: {
        const tkc_EList *l = (const tkc_EList *)(const void *)e;
        for (i = 0; i < l->n; i++)
            if (!ctxfree(l->items[i]))
                return 0;
        return 1;
    }
    case TKC_ETABLE: {
        const tkc_ETable *t = (const tkc_ETable *)(const void *)e;
        for (i = 0; i < t->n; i++)
            if (!ctxfree(t->keys[i]) || !ctxfree(t->vals[i]))
                return 0;
        return 1;
    }
    case TKC_EUNARY: case TKC_EPAREN:
        return e->op != TKC_UTRYQ && ctxfree(((const tkc_EUnary *)(const void *)e)->e);
    case TKC_EBINARY:
        return ctxfree(((const tkc_EBinary *)(const void *)e)->l) && ctxfree(((const tkc_EBinary *)(const void *)e)->r);
    case TKC_EFIELD:
        return !(e->flags & TKC_NF_OPT) && ctxfree(((const tkc_EField *)(const void *)e)->obj);
    default:
        return 0;
    }
}

static tkc_Member *typeinit(const tkc_TypeInfo *t)
{
    for (; t; t = t->parent) {
        tkc_MemberLink *k;
        for (k = t->mems; k; k = k->next)
            if (k->m->kind == TKC_MINIT)
                return k->m;
    }
    return NULL;
}

static int typeruntime(const tkc_TypeInfo *t)
{
    for (; t->parent; t = t->parent)
        ;
    return t->parentexpr != NULL;
}

/* TOBJ's C operand (docs/internals/instructions.md): 2 when the chain reaches
   an unseen parent, for defaults and finalization; otherwise 1 for a known
   deinit, or 0. An unseen parent takes precedence over a known deinit. */
static int finalizable(const tkc_TypeInfo *t)
{
    int hasdeinit = 0;
    if (t->is_value)
        return 3;
    for (; t; t = t->parent) {
        hasdeinit |= t->hasdeinit;
        if (t->parent == NULL && t->parentexpr)
            return 2;
    }
    return hasdeinit;
}

static tkc_Name *labelof(const tkc_ECall *c, uint32_t i)
{
    return c->labels ? c->labels[i] : NULL;
}

/* Records the CALL just emitted when its arguments have labels
   (docs/internals/instructions.md#calls-with-labels). */
static void addsite(FS *fs, tkc_ECall *c, uint32_t skip)
{
    uint32_t i;
    CallSite *s;
    if (c->labels == NULL || (c->h.flags & TKC_NF_INORDER))
        return;
    for (i = 0; i < c->n && !c->labels[i]; i++)
        ;
    if (i == c->n)
        return;
    if (fs->nsites == fs->sitecap)
        fs->sites = (CallSite *)grow(fs, fs->sites, &fs->sitecap, fs->nsites + 1, sizeof(CallSite));
    s = &fs->sites[fs->nsites++];
    s->pc = fs->ncode;
    s->skip = skip;
    s->c = c;
}

static tkc_Node *nilnode(FS *fs, uint32_t pos)
{
    tkc_ENumber *nil = tkc_new(fs->C, tkc_ENumber);
    memset(nil, 0, sizeof *nil);
    nil->h.kind = TKC_ENIL;
    nil->h.pos = pos;
    return &nil->h;
}

/* A labeled call of a function the compiler knows, f, whose first skip
   parameters come before c's arguments: puts each argument in its
   parameter's place, labeled ones at their label and the others in order
   at the unlabeled ones, with nil in between, and drops the labels
   (docs/language/functions.md#argument-labels). An argument with no
   parameter to go to is extra. A call whose arguments would then be
   evaluated in another order stays as it is. */
static void bindknown(FS *fs, tkc_ECall *c, tkc_Func *f, uint32_t skip)
{
    uint32_t i, j, u = skip, n;
    uint32_t *slot;
    tkc_Node **args;
    if (c->labels == NULL || c->n == 0)
        return;
    slot = (uint32_t *)tkc_arena(fs->C, c->n * sizeof(uint32_t));
    for (i = 0; i < c->n; i++) {
        uint32_t to = f->nparams;
        if (c->labels[i])
            for (j = skip; j < f->nparams; j++)
                if (f->params[j].label == c->labels[i]) {
                    to = j;
                    break;
                }
        if (to == f->nparams) {
            while (u < f->nparams && f->params[u].label)
                u++;
            to = u < f->nparams ? u++ : f->nparams;
        }
        if (to == f->nparams && i > 0 && slot[i - 1] >= to)
            to = slot[i - 1] + 1;
        if (i > 0 && to <= slot[i - 1])
            return;
        slot[i] = to;
    }
    n = slot[c->n - 1] + 1 - skip;
    args = (tkc_Node **)tkc_arena(fs->C, n * sizeof(tkc_Node *));
    for (i = 0; i < n; i++)
        args[i] = NULL;
    for (i = 0; i < c->n; i++) {
        tkc_Node *a = c->args[i];
        if (c->labels[i] && iscallish(a)) {
            /* One value (docs/language/functions.md#argument-labels). */
            tkc_EUnary *p = tkc_new(fs->C, tkc_EUnary);
            memset(p, 0, sizeof *p);
            p->h.kind = TKC_EPAREN;
            p->h.pos = a->pos;
            p->e = a;
            a = &p->h;
        }
        args[slot[i] - skip] = a;
    }
    for (i = 0; i < n; i++)
        if (args[i] == NULL)
            args[i] = nilnode(fs, c->h.pos);
    c->args = args;
    c->n = n;
    c->labels = NULL;
}

/* Calls T.<name>(o, false) or (o, args...): fn and its arguments from the
   top. */
static void typecall(FS *fs, int treg, tkc_Name *name, int o, tkc_ECall *args, int skipnil)
{
    int r = fs->freereg, b = 0;
    uint32_t i;
    JL skip = NOJUMP;
    reserve(fs, 1);
    getfield(fs, r, treg, name);
    if (skipnil)
        skip = addjump(fs, NOJUMP, emitad(fs, TK_OP_JNIL, r, 0));
    reserve(fs, 1);
    emitabc(fs, TK_OP_MOV, r + 1, o, 0);
    if (args == NULL) {
        reserve(fs, 1);
        emitabc(fs, TK_OP_KBOOL, r + 2, 0, 0);
    } else {
        for (i = 0; i < args->n; i++) {
            tkc_Node *a = args->args[i];
            if (i == args->n - 1 && iscallish(a) && !labelof(args, i)) {
                multi(fs, a, fs->freereg, -1);
                b = -1;
            } else {
                exprnext(fs, a);
            }
        }
    }
    emitabc(fs, TK_OP_CALL, r, b < 0 ? 0 : fs->freereg - r, 1);
    if (args)
        addsite(fs, args, 1);
    patchhere(fs, skip);
    fs->freereg = r;
}

/* Type(args) where the type is known: one TOBJ, the defaults that are not
   literals, then the init or the labelled field stores (docs/language/types.md).
   target is the top register. */
static void construct(FS *fs, tkc_ECall *c, int target)
{
    tkc_TypeInfo *t = c->type;
    tkc_Member *init = typeinit(t);
    int runtime = typeruntime(t), treg;
    uint32_t i, j;
    treg = exprany(fs, c->fn);
    setline(fs, c->h.pos);
    emit2(fs, TK_ABC(TK_OP_TOBJ, target, treg, finalizable(t)), fieldtemplate(fs, t));
    /* Defaults that are not literals: inline when they read nothing local,
       else through __fill. */
    {
        int fill = runtime, inl = !runtime;
        for (i = 0; i < t->nfields; i++) {
            tkc_Member *m = t->fields[i];
            if (m->value && !(m->flags & TKC_MF_CONSTDEF)) {
                fill = 1;
                if (!ctxfree(m->value))
                    inl = 0;
            }
        }
        if (fill && inl) {
            for (i = 0; i < t->nfields; i++) {
                tkc_Member *m = t->fields[i];
                int given = 0, r, base = fs->freereg;
                if (!m->value || (m->flags & TKC_MF_CONSTDEF))
                    continue;
                for (j = 0; init == NULL && j < c->n; j++)
                    if (c->labels && c->labels[j] == m->name)
                        given = 1;
                if (given)
                    continue;
                r = exprany(fs, m->value);
                setfield(fs, r, target, m->name);
                fs->freereg = base;
            }
        } else if (fill) {
            typecall(fs, treg, cname(fs, "__fill"), target, NULL, 0);
        }
    }
    if (init || runtime) {
        if (init)
            bindknown(fs, c, init->f, 1);
        typecall(fs, treg, cname(fs, "__init"), target, c, init == NULL);
    } else {
        for (i = 0; i < c->n; i++) {
            int base = fs->freereg, r = exprany(fs, c->args[i]);
            setline(fs, c->args[i]->pos);
            setfield(fs, r, target, c->labels[i]);
            fs->freereg = base;
        }
    }
}

/* .circle(radius: 2): ["circle", 2], with the enum as its metatable when
   it is known (docs/language/types.md). target is the top
   register. */
static void casevalue(FS *fs, tkc_ECall *c, int target)
{
    tkc_EField *f = (tkc_EField *)(void *)c->fn;
    uint32_t i;
    KVal v;
    if (f->obj) {
        int treg = exprany(fs, f->obj);
        emit2(fs, TK_ABC(TK_OP_TOBJ, target, treg, 0), emptytemplate(fs));
        fs->freereg = target + 1;
    } else {
        emit2(fs, TK_ABC(TK_OP_TNEW, target, 0, 0), c->n + 1);
    }
    memset(&v, 0, sizeof v);
    v.kind = TK_KSTRING;
    v.s = f->name;
    reserve(fs, 1);
    loadk(fs, &v, target + 1);
    for (i = 0; i < c->n; i++)
        exprnext(fs, c->args[i]);
    emit2(fs, TK_ABC(TK_OP_TFILL, target, c->n + 1, 1), 0);
}

/* ---- Expressions. ---- */

static TKC_NORETURN void notyet(FS *fs, uint32_t pos, const char *what)
{
    ERR(fs, pos, "%s is not supported yet", what);
}

static int iscallish(const tkc_Node *e)
{
    if (e->kind == TKC_ECALL)
        /* An optional chain, a construction and a case value have one
           value. */
        return !(e->flags & TKC_NF_OPT) && e->res != TKC_CCTOR && e->res != TKC_CCASE;
    if (e->kind == TKC_EVARARG)
        return 1;
    if (e->kind == TKC_EUNARY) {
        const tkc_EUnary *u = (const tkc_EUnary *)(const void *)e;
        if (u->h.op == TKC_UTRY || u->h.op == TKC_UAWAIT || u->h.op == TKC_UTRYQ)
            return iscallish(u->e);
    }
    return 0;
}

/* Whether the TKC_UCOPY e moves a variable that never holds a struct. */
static int nocopy(const tkc_Node *e)
{
    const tkc_Node *in = ((const tkc_EUnary *)(const void *)e)->e;
    const tkc_Local *l = in->kind == TKC_ENAME ? ((const tkc_EName *)(const void *)in)->local : NULL;
    return l && l->nostruct;
}

/* The register of a local holding the value, or a new temporary. A local
   in parentheses or cast with `as T` is the local itself: the cast is erased
   (docs/language/types.md). */
static int exprany(FS *fs, tkc_Node *e)
{
    tkc_Node *in = e;
    while (in->kind == TKC_EPAREN || (in->kind == TKC_EUNARY && in->op == TKC_UCOPY && nocopy(in)))
        in = ((tkc_EUnary *)(void *)in)->e;
    if (in->kind == TKC_ENAME)
        e = in;
    if (e->kind == TKC_ENAME && e->res == TKC_RLOCAL) {
        tkc_Local *l = ((tkc_EName *)(void *)e)->local;
        if (!(l->flags & TKC_LF_CONST)) {
            tki_assert_c(l->reg >= 0);
            return l->reg;
        }
    } else if (e->kind == TKC_ENAME && e->res == TKC_RUPVAL && fs->inl) {
        tkc_Local *l = ((tkc_EName *)(void *)e)->local;
        if (!(l->flags & TKC_LF_CONST)) {
            int32_t u = upref(fs, ((tkc_EName *)(void *)e)->upidx);
            if (u >= 0)
                return u;
        }
    }
    return exprnext(fs, e);
}

/* The value into a new register at the top. */
static int exprnext(FS *fs, tkc_Node *e)
{
    int r = fs->freereg;
    if (iscallish(e)) {
        multi(fs, e, r, 1);
        fs->freereg = r + 1;
    } else {
        reserve(fs, 1);
        exprto(fs, e, r);
    }
    return r;
}

/* A temporary at the top: an expression may build in it, since nothing
   above it is live. */
static int istop(FS *fs, int target)
{
    return target == fs->freereg - 1;
}

/* A number constant usable as the K operand of an arithmetic instruction. */
static int numk(FS *fs, tkc_Node *e, int *kidx)
{
    KVal v;
    uint32_t i;
    if (!constant(fs, e, &v) || v.kind != TK_KNUMBER)
        return 0;
    i = knumber(fs, v.n);
    if (i > 255)
        return 0;
    *kidx = (int)i;
    return 1;
}

static int arithop(int op, int k)
{
    static const uint8_t r[] = {TK_OP_ADD, TK_OP_SUB, TK_OP_MUL, TK_OP_DIV, TK_OP_IDIV, TK_OP_MOD, TK_OP_POW};
    static const uint8_t rk[] = {TK_OP_ADDK, TK_OP_SUBK, TK_OP_MULK, TK_OP_DIVK, TK_OP_IDIVK, TK_OP_MODK, TK_OP_POWK};
    return k ? rk[op - TKC_BADD] : r[op - TKC_BADD];
}

static void arith(FS *fs, int op, tkc_Node *l, tkc_Node *r, int target, uint32_t pos)
{
    int base = fs->freereg, kc, rl, rr;
    KVal v;
    if (constant(fs, l, &v) && v.kind == TK_KNUMBER && (op == TKC_BSUB || op == TKC_BDIV) && !numk(fs, r, &kc)) {
        int ka;
        if (numk(fs, l, &ka)) {
            rr = exprany(fs, r);
            emitabc(fs, op == TKC_BSUB ? TK_OP_RSUBK : TK_OP_RDIVK, target, rr, ka);
            fs->freereg = base;
            return;
        }
    }
    (void)pos;
    if (istop(fs, target) && !(l->kind == TKC_ENAME && l->res == TKC_RLOCAL)) {
        /* A new top register holds the left operand first. */
        exprto(fs, l, target);
        rl = target;
    } else {
        rl = exprany(fs, l);
    }
    if (numk(fs, r, &kc)) {
        emitabc(fs, arithop(op, 1), target, rl, kc);
    } else {
        rr = exprany(fs, r);
        emitabc(fs, arithop(op, 0), target, rl, rr);
    }
    fs->freereg = base;
}

/* Operands of a .. chain into consecutive registers from the top. */
static void concatops(FS *fs, tkc_Node *e)
{
    while (e->kind == TKC_EBINARY && e->op == TKC_BCONCAT) {
        tkc_EBinary *b = (tkc_EBinary *)(void *)e;
        exprnext(fs, b->l);
        e = b->r;
    }
    exprnext(fs, e);
}

/* A table constructor builds at the top register. */
static void tableat(FS *fs, tkc_Node *e, int t);

static int ischain(const tkc_Node *e)
{
    return (e->flags & TKC_NF_OPT) &&
           (e->kind == TKC_EFIELD || e->kind == TKC_EINDEX || e->kind == TKC_ECALL);
}

static void exprto_(FS *fs, tkc_Node *e, int target);
static int safeinto(const tkc_Node *e);

/* An optional chain: every ?. link that finds nil makes the whole chain
   nil (docs/language/control-flow.md). */
static void optchain(FS *fs, tkc_Node *e, int target)
{
    JL exit = fs->optexit, direct = fs->optdirect;
    fs->inopt = 1;
    fs->optexit = fs->optdirect = NOJUMP;
    exprto_(fs, e, target);
    fs->inopt = 0;
    if (fs->optexit != NOJUMP) {
        JL done = jump(fs);
        patchhere(fs, fs->optexit);
        emitabc(fs, TK_OP_KNIL, target, 0, 0);
        patchhere(fs, done);
    }
    patchhere(fs, fs->optdirect);
    fs->optexit = exit;
    fs->optdirect = direct;
}

/* Only the objects of a chain's links continue the chain; any other
   expression starts afresh. */
static void exprto(FS *fs, tkc_Node *e, int target)
{
    int chain = ischain(e);
    if (fs->g->coverage >= 2) {
        setline(fs, e->pos);
        coverage(fs, 2);
    }
    if (chain && !fs->inopt) {
        optchain(fs, e, target);
    } else if (!chain && fs->inopt) {
        fs->inopt = 0;
        exprto_(fs, e, target);
        fs->inopt = 1;
    } else {
        exprto_(fs, e, target);
    }
}

/* A ?. link's nil test on the object in register r. */
static void optlink(FS *fs, int r, int direct)
{
    uint32_t pc = emitad(fs, TK_OP_JNIL, r, 0);
    if (direct)
        fs->optdirect = addjump(fs, fs->optdirect, pc);
    else
        fs->optexit = addjump(fs, fs->optexit, pc);
}

static void exprto_(FS *fs, tkc_Node *e, int target)
{
    int base = fs->freereg;
    KVal v;
    /* Instructions take the line where their expression starts; operands
       compiled later move it on. */
    setline(fs, e->pos);
    switch (e->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_ENUMBER: case TKC_EINTEGER:
    case TKC_ESTRING:
        constant(fs, e, &v);
        loadk(fs, &v, target);
        return;
    case TKC_ENAME: {
        tkc_EName *n = (tkc_EName *)(void *)e;
        if (n->h.res == TKC_RGLOBAL) {
            setline(fs, e->pos);
            getglobal(fs, n->name, target);
        } else if (n->local->flags & TKC_LF_CONST) {
            constant(fs, n->local->value.konst, &v);
            loadk(fs, &v, target);
        } else if (n->h.res == TKC_RLOCAL) {
            if (n->local->reg != target)
                emitabc(fs, TK_OP_MOV, target, n->local->reg, 0);
        } else {
            int32_t u = upref(fs, n->upidx);
            if (u >= 0) {
                if (u != target)
                    emitabc(fs, TK_OP_MOV, target, u, 0);
            } else {
                emitabc(fs, TK_OP_UGET, target, VUP(u), 0);
            }
        }
        return;
    }
    case TKC_ECALL:
        if (e->res == TKC_CCTOR || e->res == TKC_CCASE) {
            int t = target;
            if (!istop(fs, target)) {
                t = fs->freereg;
                reserve(fs, 1);
            }
            if (e->res == TKC_CCTOR)
                construct(fs, (tkc_ECall *)(void *)e, t);
            else
                casevalue(fs, (tkc_ECall *)(void *)e, t);
            if (t != target)
                emitabc(fs, TK_OP_MOV, target, t, 0);
            fs->freereg = base;
            return;
        }
        /* fall through */
    case TKC_EVARARG:
        if (istop(fs, target)) {
            /* The call builds in the target. */
            multi(fs, e, target, 1);
            fs->freereg = base;
            return;
        }
        multi(fs, e, base, 1);
        if (target != base)
            emitabc(fs, TK_OP_MOV, target, base, 0);
        fs->freereg = base;
        return;
    case TKC_EFIELD: {
        tkc_EField *f = (tkc_EField *)(void *)e;
        int o;
        if (f->h.flags & TKC_NF_QDOT) {
            if (istop(fs, target) || safeinto(f->obj)) {
                /* The object goes to the result register: a nil there is
                   already the chain's result. */
                exprto(fs, f->obj, target);
                optlink(fs, target, 1);
                o = target;
            } else {
                o = exprany(fs, f->obj);
                optlink(fs, o, 0);
            }
            setline(fs, e->pos);
            getfield(fs, target, o, f->name);
            fs->freereg = base;
            return;
        }
        if (libconstant(fs, e, &v)) {
            loadk(fs, &v, target);
            return;
        }
        if (getpath(fs, e, target))
            return;
        /* In a top temporary the object builds in the target, so t.a.b.c
           needs one register, not one per link. */
        if (istop(fs, target) && f->obj->kind != TKC_ENAME) {
            exprto(fs, f->obj, target);
            o = target;
        } else {
            o = exprany(fs, f->obj);
        }
        setline(fs, e->pos);
        getfield(fs, target, o, f->name);
        if (o != target)
        fs->freereg = base;
        return;
    }
    case TKC_EINDEX: {
        tkc_EIndex *x = (tkc_EIndex *)(void *)e;
        int o = exprany(fs, x->obj), opt = fs->inopt;
        fs->inopt = 0; /* the key is not part of the chain */
        if (constant(fs, x->key, &v) && v.kind == TK_KNUMBER && v.n >= 1 && v.n <= 256 && v.n == (double)(int)v.n) {
            fs->inopt = opt;
            setline(fs, e->pos);
            fs->loadpc = fs->ncode;
            emitabc(fs, TK_OP_TGETN, target, o, (int)v.n - 1);
        } else if (constant(fs, x->key, &v) && v.kind == TK_KSTRING) {
            fs->inopt = opt;
            setline(fs, e->pos);
            getfield(fs, target, o, v.s);
        } else {
            int k = exprany(fs, x->key);
            fs->inopt = opt;
            setline(fs, e->pos);
            fs->loadpc = fs->ncode;
            emitabc(fs, TK_OP_TGET, target, o, k);
        }
        fs->freereg = base;
        return;
    }
    case TKC_EUNARY: {
        tkc_EUnary *u = (tkc_EUnary *)(void *)e;
        int r;
        switch (u->h.op) {
        case TKC_UNEG:
            if (constant(fs, e, &v)) {
                loadk(fs, &v, target);
                return;
            }
            r = exprany(fs, u->e);
            setline(fs, e->pos);
            emitabc(fs, TK_OP_NEG, target, r, 0);
            break;
        case TKC_UNOT:
            if (constant(fs, e, &v)) {
                loadk(fs, &v, target);
                return;
            }
            r = exprany(fs, u->e);
            emitabc(fs, TK_OP_NOT, target, r, 0);
            break;
        case TKC_ULEN:
            r = exprany(fs, u->e);
            setline(fs, e->pos);
            emitabc(fs, TK_OP_LEN, target, r, 0);
            break;
        case TKC_UTRY:
            exprto(fs, u->e, target);
            return;
        case TKC_UAWAIT: /* only on a call: the resolver made the rest Task.await calls */
            exprto(fs, u->e, target);
            return;
        case TKC_UTRYQ:
            multi(fs, e, base, 1);
            if (target != base)
                emitabc(fs, TK_OP_MOV, target, base, 0);
            break;
        case TKC_UCOPY:
            if (constant(fs, e, &v)) {
                loadk(fs, &v, target);
                return;
            }
            {
                const tkc_Node *in = u->e;
                while (in->kind == TKC_EPAREN)
                    in = ((const tkc_EUnary *)(const void *)in)->e;
                if (nocopy(e)) {
                    exprto(fs, u->e, target);
                    return;
                }
                if ((in->kind == TKC_EFIELD || in->kind == TKC_EINDEX) && !(in->flags & TKC_NF_OPT)) {
                    /* The load copies: no instruction of its own. */
                    uint32_t start = fs->ncode, w;
                    int op;
                    fs->loadpc = UINT32_MAX;
                    exprto(fs, u->e, target);
                    if (fs->loadpc != UINT32_MAX && fs->loadpc >= start) {
                        w = fs->code[fs->loadpc];
                        op = TK_OP(w);
                        if (TK_A(w) == target && fs->loadpc + (op == TK_OP_TGETF ? 2u : 1u) == fs->ncode) {
                            fs->code[fs->loadpc] = TK_SETOP(w, op == TK_OP_TGETF ? TK_OP_TGETFC :
                                                               op == TK_OP_TGETN ? TK_OP_TGETNC : TK_OP_TGETC);
                            return;
                        }
                    }
                    emitabc(fs, TK_OP_COPY, target, target, 0);
                    return;
                }
            }
            r = exprany(fs, u->e);
            setline(fs, e->pos);
            emitabc(fs, TK_OP_COPY, target, r, 0);
            break;
        default: /* x! */
            exprto(fs, u->e, target);
            setline(fs, e->pos);
            emitabc(fs, TK_OP_UNWRAP, target, 0, 0);
            return;
        }
        fs->freereg = base;
        return;
    }
    case TKC_EBINARY: {
        tkc_EBinary *b = (tkc_EBinary *)(void *)e;
        switch (b->h.op) {
        case TKC_BADD: case TKC_BSUB: case TKC_BMUL: case TKC_BDIV: case TKC_BIDIV: case TKC_BMOD:
        case TKC_BPOW:
            if (constant(fs, e, &v)) {
                loadk(fs, &v, target);
                return;
            }
            arith(fs, b->h.op, b->l, b->r, target, e->pos);
            return;
        case TKC_BCONCAT: {
            int first = fs->freereg;
            if (istop(fs, target)) {
                /* The chain starts in the target. */
                first = target;
                fs->freereg = target;
            }
            concatops(fs, e);
            setline(fs, e->pos);
            emitabc(fs, TK_OP_CAT, target, first, fs->freereg - 1);
            fs->freereg = base;
            return;
        }
        case TKC_BAND: case TKC_BOR: {
            JL end = NOJUMP;
            exprto(fs, b->l, target);
            end = addjump(fs, NOJUMP, emitad(fs, b->h.op == TKC_BAND ? TK_OP_JF : TK_OP_JT, target, 0));
            exprto(fs, b->r, target);
            patchhere(fs, end);
            return;
        }
        case TKC_BCOALESCE: {
            /* b is evaluated only when a is nil (docs/language/control-flow.md). */
            JL end;
            exprto(fs, b->l, target);
            end = addjump(fs, NOJUMP, emitad(fs, TK_OP_JNNIL, target, 0));
            exprto(fs, b->r, target);
            patchhere(fs, end);
            return;
        }
        default: {
            /* A comparison as a value. */
            JL f = NOJUMP;
            cond(fs, e, 0, &f);
            emitabc(fs, TK_OP_KBOOL, target, 1, 1);
            patchhere(fs, f);
            emitabc(fs, TK_OP_KBOOL, target, 0, 0);
            fs->freereg = base;
            return;
        }
        }
    }
    case TKC_EIS: case TKC_ETERNARY: {
        JL f = NOJUMP, end;
        if (e->kind == TKC_EIS) {
            cond(fs, e, 0, &f);
            emitabc(fs, TK_OP_KBOOL, target, 1, 1);
            patchhere(fs, f);
            emitabc(fs, TK_OP_KBOOL, target, 0, 0);
        } else {
            tkc_ETernary *t = (tkc_ETernary *)(void *)e;
            cond(fs, t->c, 0, &f);
            exprto(fs, t->a, target);
            end = jump(fs);
            patchhere(fs, f);
            exprto(fs, t->b, target);
            patchhere(fs, end);
        }
        fs->freereg = base;
        return;
    }
    case TKC_EPAREN:
        exprto(fs, ((tkc_EUnary *)(void *)e)->e, target);
        return;
    case TKC_EARRAY: case TKC_ETABLE:
        if (istop(fs, target)) {
            tableat(fs, e, target);
        } else {
            int t = fs->freereg;
            reserve(fs, 1);
            tableat(fs, e, t);
            emitabc(fs, TK_OP_MOV, target, t, 0);
        }
        fs->freereg = base;
        return;
    case TKC_EFUNC: {
        uint32_t idx = function(fs, ((tkc_EFunc *)(void *)e)->f);
        emitad(fs, TK_OP_CLOSURE, target, (int)idx);
        return;
    }
    case TKC_EINTERP: {
        /* One ICAT over the pieces; empty strings are left out
           (docs/internals/instructions.md). */
        tkc_EList *l = (tkc_EList *)(void *)e;
        uint32_t j;
        int first = fs->freereg;
        if (istop(fs, target)) {
            first = target;
            fs->freereg = target;
        }
        for (j = 0; j < l->n; j++) {
            tkc_Node *x = l->items[j];
            if (x->kind == TKC_ESTRING && ((tkc_EString *)(void *)x)->s->len == 0)
                continue;
            exprnext(fs, x);
        }
        if (fs->freereg == first) {
            /* Only empty strings: the empty string. */
            exprto(fs, l->items[0], target);
        } else {
            setline(fs, e->pos);
            emitabc(fs, TK_OP_ICAT, target, first, fs->freereg - 1);
        }
        fs->freereg = base;
        return;
    }
    case TKC_EOBJ: {
        tkc_EObj *o = (tkc_EObj *)(void *)e;
        int m = exprany(fs, o->meta);
        setline(fs, e->pos);
        emit2(fs, TK_ABC(TK_OP_TOBJ, target, m, finalizable(o->type)), fieldtemplate(fs, o->type));
        fs->freereg = base;
        return;
    }
    case TKC_ESUPER: {
        /* super.name: the parent type's field (the resolver set obj). */
        tkc_EField *f = (tkc_EField *)(void *)e;
        int o = exprany(fs, f->obj);
        setline(fs, e->pos);
        getfield(fs, target, o, f->name);
        fs->freereg = base;
        return;
    }
    case TKC_EMEMBER:
        notyet(fs, e->pos, "this member expression");
    default:
        ERR(fs, e->pos, "unexpected expression");
    }
}

/* ---- Tables. ---- */

#define FILLBATCH 64

static void tableat(FS *fs, tkc_Node *e, int t)
{
    uint32_t i;
    if (e->kind == TKC_EARRAY) {
        tkc_EList *l = (tkc_EList *)(void *)e;
        uint32_t n = l->n, start = 0;
        int multret = n > 0 && iscallish(l->items[n - 1]);
        /* A trailing call most often returns one value, so its slot is
           reserved; a trailing ... lets TFILL size the array. */
        int dots = multret && l->items[n - 1]->kind == TKC_EVARARG;
        /* A let's array is read-only from the start: TFILL stores raw slots. */
        emit2(fs, TK_ABC(TK_OP_TNEW, t, 0, (e->flags & TKC_NF_SEAL) ? 1 : 0), dots ? n - 1 : n);
        while (start < n) {
            uint32_t cnt = 0;
            int last = 0;
            while (start + cnt < n && cnt < FILLBATCH) {
                tkc_Node *x = l->items[start + cnt];
                if (start + cnt == n - 1 && multret) {
                    multi(fs, x, fs->freereg, -1);
                    last = 1;
                } else {
                    exprnext(fs, x);
                }
                cnt++;
            }
            if (last) {
                if (fs->tryqfail != NOJUMP) {
                    JL fail = fs->tryqfail, done;
                    fs->tryqfail = NOJUMP;
                    emit2(fs, TK_ABC(TK_OP_TFILL, t, 0, 0), start);
                    done = jump(fs);
                    patchhere(fs, fail);
                    emitabc(fs, TK_OP_KNIL, t + (int)cnt, 0, 0);
                    emit2(fs, TK_ABC(TK_OP_TFILL, t, cnt, 1), start);
                    patchhere(fs, done);
                } else {
                    emit2(fs, TK_ABC(TK_OP_TFILL, t, 0, 0), start);
                }
            } else {
                emit2(fs, TK_ABC(TK_OP_TFILL, t, cnt, 1), start);
            }
            fs->freereg = t + 1;
            start += cnt;
        }
        return;
    }
    {
        tkc_ETable *x = (tkc_ETable *)(void *)e;
        uint32_t n = x->n;
        int strkeys = n > 0;
        KVal kv;
        /* String keys without duplicates use a template constant
           (TCLONE): keys with constant values need no store at all. */
        for (i = 0; i < n && strkeys; i++) {
            uint32_t j;
            if (!constant(fs, x->keys[i], &kv) || kv.kind != TK_KSTRING)
                strkeys = 0;
            for (j = 0; j < i && strkeys; j++) {
                KVal kj;
                constant(fs, x->keys[j], &kj);
                if (kj.s == kv.s)
                    strkeys = 0;
            }
        }
        if (strkeys) {
            Template *tp = tkc_new(fs->C, Template);
            KVal tv;
            uint32_t ti;
            tp->n = n;
            tp->keys = (tkc_Name **)tkc_arena(fs->C, n * sizeof(tkc_Name *));
            tp->vals = (KVal *)tkc_arena(fs->C, n * sizeof(KVal));
            for (i = 0; i < n; i++) {
                constant(fs, x->keys[i], &kv);
                tp->keys[i] = kv.s;
                stringindex(fs, kv.s);
                if (constant(fs, x->vals[i], &tp->vals[i]) && tp->vals[i].kind != TK_KTEMPLATE) {
                    if (tp->vals[i].kind == TK_KSTRING)
                        stringindex(fs, tp->vals[i].s);
                } else {
                    memset(&tp->vals[i], 0, sizeof(KVal));
                    tp->vals[i].kind = TK_KFALSE; /* a placeholder, stored over */
                }
            }
            memset(&tv, 0, sizeof tv);
            tv.kind = TK_KTEMPLATE;
            tv.t = tp;
            ti = addk(fs, &tv);
            if (ti > TK_MAXD)
                ERR(fs, e->pos, "too many constants in one function");
            {
                /* A let's literal of constants only is a read-only copy;
                   with computed values it is sealed once they are stored
                   (docs/language/variables.md#constant-tables). */
                int computed = 0;
                for (i = 0; i < n; i++)
                    computed |= !constant(fs, x->vals[i], &kv);
                emitad(fs, (e->flags & TKC_NF_SEAL) && !computed ? TK_OP_TCLONER : TK_OP_TCLONE, t, (int)ti);
                for (i = 0; i < n; i++) {
                    if (!constant(fs, x->vals[i], &kv)) {
                        int base = fs->freereg, r = exprany(fs, x->vals[i]);
                        setfield(fs, r, t, tp->keys[i]);
                        fs->freereg = base;
                    }
                }
                if ((e->flags & TKC_NF_SEAL) && computed)
                    emitabc(fs, TK_OP_TSEAL, t, 0, 0);
            }
            return;
        }
        {
            int lg = 0;
            while ((1u << lg) < n)
                lg++;
            /* [:] under a let is read-only from the start. */
            emit2(fs, TK_ABC(TK_OP_TNEW, t, n ? lg + 1 : 0, (e->flags & TKC_NF_SEAL) && n == 0 ? 1 : 0), 0);
        }
        for (i = 0; i < n; i++) {
            int base = fs->freereg, r;
            tkc_Node *key = x->keys[i];
            if (constant(fs, key, &kv) && kv.kind == TK_KSTRING) {
                r = exprany(fs, x->vals[i]);
                setline(fs, key->pos);
                setfield(fs, r, t, kv.s);
            } else if (constant(fs, key, &kv) && kv.kind == TK_KNUMBER && kv.n >= 1 && kv.n <= 256 &&
                       kv.n == (double)(int)kv.n) {
                r = exprany(fs, x->vals[i]);
                setline(fs, key->pos);
                emitabc(fs, TK_OP_TSETN, r, t, (int)kv.n - 1);
            } else {
                int k = exprany(fs, key);
                r = exprany(fs, x->vals[i]);
                setline(fs, key->pos);
                emitabc(fs, TK_OP_TSET, r, t, k);
            }
            fs->freereg = base;
        }
        if ((e->flags & TKC_NF_SEAL) && n > 0)
            emitabc(fs, TK_OP_TSEAL, t, 0, 0);
    }
}

/* ---- Calls and multiple values. ---- */

static void emitcall(FS *fs, tkc_ECall *c, int base, int nres)
{
    uint32_t i;
    int b, opt;
    tkc_Func *known;
    tki_assert_c(base == fs->freereg);
    if (c->labels && (known = knownfunc(fs, c)) != NULL)
        bindknown(fs, c, known, 0);
    switch (c->h.res) {
    case TKC_CMETHOD: {
        tkc_EField *f = (tkc_EField *)(void *)c->fn;
        uint32_t w;
        int o;
        if (c->fn->kind != TKC_EFIELD)
            ERR(fs, c->h.pos, "unexpected method call");
        o = exprany(fs, f->obj);
        if (f->h.flags & TKC_NF_QDOT)
            optlink(fs, o, 0);
        fs->freereg = base;
        reserve(fs, 2);
        setline(fs, c->h.pos);
        if (!keyk(fs, f->name, &w))
            ERR(fs, c->h.pos, "too many constants in one function");
        emit2(fs, TK_ABC(TK_OP_SELF, base, o, 0), w);
        break;
    }
    case TKC_CPLAIN:
        exprnext(fs, c->fn);
        break;
    case TKC_CSUPER:
        /* The parent's function with self first (the resolver added it). */
        exprnext(fs, c->fn);
        break;
    default:
        ERR(fs, c->h.pos, "unexpected call");
    }
    b = 0;
    opt = fs->inopt;
    fs->inopt = 0; /* the arguments are not part of a chain */
    for (i = 0; i < c->n; i++) {
        tkc_Node *a = c->args[i];
        if (fs->g->importpath && i == 0 && c->n == 1 && c->h.res == TKC_CPLAIN &&
            c->fn->kind == TKC_ENAME && c->fn->res == TKC_RGLOBAL &&
            ((tkc_EName *)(void *)c->fn)->name->len == 7 &&
            memcmp(((tkc_EName *)(void *)c->fn)->name->data, "require", 7) == 0 &&
            a->kind == TKC_ESTRING) {
            const char *mapped = fs->g->importpath(fs->g->importpathud, ((tkc_EString *)(void *)a)->s->data);
            if (mapped != NULL) {
                KVal kv;
                memset(&kv, 0, sizeof kv);
                kv.kind = TK_KSTRING;
                kv.s = tkc_intern(fs->C, mapped, strlen(mapped));
                reserve(fs, 1);
                loadk(fs, &kv, fs->freereg - 1);
                continue;
            }
        }
        /* A labeled argument is one value (docs/language/functions.md#argument-labels). */
        if (i == c->n - 1 && iscallish(a) && !labelof(c, i)) {
            multi(fs, a, fs->freereg, -1);
            b = -1;
        } else {
            exprnext(fs, a);
        }
    }
    fs->inopt = opt;
    setline(fs, c->h.pos);
    if (b < 0 && fs->tryqfail != NOJUMP) {
        /* A trailing try? that failed passes one nil instead. */
        JL fail = fs->tryqfail, done;
        int last = fs->freereg;
        fs->tryqfail = NOJUMP;
        emitabc(fs, TK_OP_CALL, base, 0, nres + 1);
        addsite(fs, c, c->h.res == TKC_CMETHOD);
        done = jump(fs);
        patchhere(fs, fail);
        emitabc(fs, TK_OP_KNIL, last, 0, 0);
        emitabc(fs, TK_OP_CALL, base, last - base + 1, nres + 1);
        addsite(fs, c, c->h.res == TKC_CMETHOD);
        patchhere(fs, done);
    } else {
        int id = b < 0 ? -1 : c->h.res == TKC_CPLAIN ? tkc_builtin(fs->g, c->fn)
                 : c->h.res == TKC_CMETHOD ? methodbuiltin(c->fn) : -1;
        if (nres >= 255)
            tkc_error(fs->C, c->h.pos, "too many results");
        if (id >= 0)
            emit2(fs, TK_ABC(TK_OP_BUILTIN, base, fs->freereg - base, nres + 1), (uint32_t)id);
        emitabc(fs, TK_OP_CALL, base, b < 0 ? 0 : fs->freereg - base, nres + 1);
        addsite(fs, c, c->h.res == TKC_CMETHOD);
    }
    fs->freereg = base;
}

/* A call, vararg or try? leaving nres results at base (TK_MULTRET for all,
   with the top set). On return freereg is base. */
static void multi(FS *fs, tkc_Node *e, int base, int nres)
{
    fs->freereg = base;
    if (e->kind == TKC_ECALL) {
        if (nres < 0 || !tryinline(fs, (tkc_ECall *)(void *)e, base, nres))
            emitcall(fs, (tkc_ECall *)(void *)e, base, nres);
    } else if (e->kind == TKC_EVARARG) {
        if (nres >= 255)
            tkc_error(fs->C, e->pos, "too many results");
        if (nres > 0)
            reserve(fs, nres);
        emitabc(fs, TK_OP_VARARG, base, nres + 1, 0);
    } else {
        tkc_EUnary *u = (tkc_EUnary *)(void *)e;
        if (u->h.op == TKC_UTRYQ) {
            /* try? (docs/language/errors.md): a protected region around the
               operand; all its results, or one nil. */
            JL fail, done;
            uint32_t trypc;
            int n = nres < 0 ? 1 : nres;
            reserve(fs, n ? n : 1); /* the handler leaves the error at base */
            fs->freereg = base;
            fs->hastry = 1;
            trypc = emitad(fs, TK_OP_TRY, base, 0);
            fs->trydepth++;
            if (iscallish(u->e)) {
                multi(fs, u->e, base, nres);
            } else {
                reserve(fs, 1);
                exprto(fs, u->e, base);
                if (nres < 0)
                    nres = 1; /* one value: the consumer takes a fixed count */
            }
            fs->trydepth--;
            emitabc(fs, TK_OP_ENDTRY, 0, 0, 0);
            fail = addjump(fs, NOJUMP, trypc);
            if (nres < 0) {
                /* The consumer emits its fixed-count form on this path. */
                fs->tryqfail = fail;
            } else if (n == 0) {
                patchhere(fs, fail);
            } else {
                done = jump(fs);
                patchhere(fs, fail);
                emitabc(fs, TK_OP_KNIL, base, n - 1, 0);
                patchhere(fs, done);
            }
        } else {
            multi(fs, u->e, base, nres);
        }
    }
    fs->freereg = base;
}

/* Values of a list into n registers from base (n < 0: all, top set when the
   last is a call). Returns the count compiled as fixed values, or -1 when
   the last one is multiple. */
static int explist(FS *fs, uint32_t count, tkc_Node **items, int base, int n)
{
    uint32_t i;
    fs->freereg = base;
    for (i = 0; i < count; i++) {
        tkc_Node *e = items[i];
        int left = n < 0 ? -1 : n - (int)i;
        if (i == count - 1 && iscallish(e) && (left < 0 || left > 1)) {
            multi(fs, e, fs->freereg, left);
            if (left < 0)
                return -1;
            reserve(fs, left);
            return n;
        }
        if (n >= 0 && (int)i >= n) {
            /* Extra values are evaluated and dropped. */
            int t = fs->freereg;
            if (iscallish(e)) {
                multi(fs, e, t, 0);
            } else {
                exprnext(fs, e);
            }
            fs->freereg = t;
            continue;
        }
        exprnext(fs, e);
    }
    if (n >= 0 && (int)count < n) {
        int first = base + (int)count;
        reserve(fs, n - (int)count);
        emitabc(fs, TK_OP_KNIL, first, n - (int)count - 1, 0);
    }
    return n < 0 ? (int)count : n;
}

/* ---- Inlining small local functions (docs/internals/compiler.md). ---- */

#define INLINECOST 40   /* AST nodes in the body */
#define INLINEDEPTH 4
#define LOOPWEIGHT 3    /* a loop body counts this many times, as it runs more than once */

/* The size of a body in nodes, a loop's body LOOPWEIGHT times, or a large
   number when it holds something that is never inlined or refers to the
   function itself. */
static int cost(const tkc_Node *n, int budget, const tkc_Local *self)
{
    int c = 1;
    uint32_t i;
    if (n == NULL || budget <= 0)
        return n == NULL ? 0 : 1000;
    switch (n->kind) {
    case TKC_SBLOCK: case TKC_SRETURN: case TKC_EARRAY: case TKC_EINTERP: case TKC_ETUPLE: {
        const tkc_EList *l = (const tkc_EList *)(const void *)n;
        for (i = 0; i < l->n && c <= budget; i++)
            c += cost(l->items[i], budget - c, self);
        return c;
    }
    case TKC_SLOCAL: {
        const tkc_SLocal *x = (const tkc_SLocal *)(const void *)n;
        for (i = 0; i < x->nv; i++)
            c += cost(x->vals[i], budget - c, self);
        return c;
    }
    case TKC_SASSIGN: {
        const tkc_SAssign *x = (const tkc_SAssign *)(const void *)n;
        for (i = 0; i < x->nt; i++)
            c += cost(x->targets[i], budget - c, self);
        for (i = 0; i < x->nv; i++)
            c += cost(x->vals[i], budget - c, self);
        return c;
    }
    case TKC_SEXPR: case TKC_STHROW:
        return c + cost(((const tkc_SExpr *)(const void *)n)->e, budget - 1, self);
    case TKC_SIF: case TKC_SWHILE: {
        const tkc_SIf *x = (const tkc_SIf *)(const void *)n;
        int w = n->kind == TKC_SWHILE ? LOOPWEIGHT : 1;
        for (i = 0; i < x->n; i++)
            c += w * cost(x->conds[i].e, (budget - c) / w, self);
        c += w * cost(x->body, (budget - c) / w, self);
        return c + cost(x->orelse, budget - c, self);
    }
    case TKC_SREPEAT:
        c += LOOPWEIGHT * cost(((const tkc_SRepeat *)(const void *)n)->body, (budget - 1) / LOOPWEIGHT, self);
        return c + LOOPWEIGHT * cost(((const tkc_SRepeat *)(const void *)n)->cond, (budget - c) / LOOPWEIGHT, self);
    case TKC_SFOR: {
        const tkc_SFor *x = (const tkc_SFor *)(const void *)n;
        c += cost(x->a, budget - c, self) + cost(x->b, budget - c, self) + cost(x->c, budget - c, self);
        return c + LOOPWEIGHT * cost(x->body, (budget - c) / LOOPWEIGHT, self);
    }
    case TKC_SBREAK: case TKC_SCONTINUE:
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_ENUMBER: case TKC_EINTEGER:
    case TKC_ESTRING: case TKC_EMEMBER:
        return c;
    case TKC_ENAME:
        /* A function that calls itself gains nothing from one level of
           inlining. */
        return ((const tkc_EName *)(const void *)n)->local == self ? 1000 : c;
    case TKC_EFIELD:
        return c + cost(((const tkc_EField *)(const void *)n)->obj, budget - 1, self);
    case TKC_EINDEX:
        return c + cost(((const tkc_EIndex *)(const void *)n)->obj, budget - 1, self) +
               cost(((const tkc_EIndex *)(const void *)n)->key, budget - 1, self);
    case TKC_ECALL: {
        const tkc_ECall *x = (const tkc_ECall *)(const void *)n;
        c += 2 + cost(x->fn, budget - c, self);
        for (i = 0; i < x->n; i++)
            c += cost(x->args[i], budget - c, self);
        return c;
    }
    case TKC_EUNARY: case TKC_EPAREN:
        return c + cost(((const tkc_EUnary *)(const void *)n)->e, budget - 1, self);
    case TKC_EBINARY:
        return c + cost(((const tkc_EBinary *)(const void *)n)->l, budget - 1, self) +
               cost(((const tkc_EBinary *)(const void *)n)->r, budget - 1, self);
    case TKC_ETERNARY: {
        const tkc_ETernary *x = (const tkc_ETernary *)(const void *)n;
        return c + cost(x->c, budget - 1, self) + cost(x->a, budget - 1, self) + cost(x->b, budget - 1, self);
    }
    case TKC_ETABLE: {
        const tkc_ETable *x = (const tkc_ETable *)(const void *)n;
        for (i = 0; i < x->n; i++)
            c += cost(x->keys[i], budget - c, self) + cost(x->vals[i], budget - c, self);
        return c;
    }
    case TKC_EFUNC:
        return c + 4;
    case TKC_SSWITCH: {
        /* A switch of plain values, as an if chain: no bindings, where
           clauses or type tests. */
        const tkc_SSwitch *x = (const tkc_SSwitch *)(const void *)n;
        uint32_t j;
        c += cost(x->subj, budget - c, self);
        for (i = 0; i < x->ncase && c <= budget; i++) {
            const tkc_Case *k = &x->cases[i];
            if (k->where)
                return 1000;
            for (j = 0; j < k->npat; j++) {
                const tkc_Pat *pt = &k->pats[j];
                if ((pt->kind != TKC_PEXPR && pt->kind != TKC_PCASE) || pt->nbind)
                    return 1000;
                c += 1 + (pt->kind == TKC_PEXPR ? cost(pt->a, budget - c, self) : 0);
            }
            c += cost(k->body, budget - c, self);
        }
        return c + cost(x->dflt, budget - c, self);
    }
    default:
        /* do/catch, guard, types, varargs: compiled as calls. */
        return 1000;
    }
}

/* The function a plain call reaches when it is a local func declaration
   that is never reassigned, else NULL. */
static tkc_Func *knownfunc(FS *fs, tkc_ECall *c)
{
    tkc_EName *n;
    tkc_Local *l;
    if (c->h.res != TKC_CPLAIN || c->fn->kind != TKC_ENAME || c->fn->res == TKC_RGLOBAL)
        return NULL;
    n = (tkc_EName *)(void *)c->fn;
    l = n->local;
    (void)fs;
    if (l == NULL || !(l->flags & TKC_LF_FUNC) || (l->flags & TKC_LF_ASSIGNED) || l->decl == NULL)
        return NULL;
    return l->decl;
}

static int tryinline(FS *fs, tkc_ECall *c, int base, int nres)
{
    tkc_Func *f;
    Inline in, *x;
    FS *y;
    uint32_t i, saved;
    int depth = 0, pbase;
    uint16_t *oldflags;
    int16_t *oldregs;
    tkc_Node **oldkonst;
    Block b;
    if (fs->g->optimize < 2 || (f = knownfunc(fs, c)) == NULL)
        return 0;
    if (c->labels)
        bindknown(fs, c, f, 0);
    if (c->labels || (f->flags & (TKC_FF_VARARG | TKC_FF_PACK | TKC_FF_METHOD | TKC_FF_INIT | TKC_FF_DEINIT)))
        return 0;
    for (x = fs->inl; x; x = x->prev, depth++)
        if (x->f == f)
            return 0; /* recursive */
    for (y = fs; y; y = y->prev)
        if (y->f == f)
            return 0;
    if (depth >= INLINEDEPTH || fs->freereg > 128 || cost(f->body, INLINECOST, ((tkc_EName *)(void *)c->fn)->local) > INLINECOST)
        return 0;
    /* Every variable it reaches must be reachable here. */
    in.upmap = (int32_t *)tkc_arena(fs->C, (f->nupvals ? f->nupvals : 1) * sizeof(int32_t));
    for (i = 0; i < f->nupvals; i++) {
        tkc_Local *l = f->upvals[i];
        in.upmap[i] = (l->flags & TKC_LF_CONST) ? NOVAR : lookupvar(fs, l);
        if (in.upmap[i] == NOVAR && !(l->flags & TKC_LF_CONST))
            return 0;
    }

    /* The results take the call's registers; the parameters come next. */
    fs->freereg = base;
    reserve(fs, nres);
    pbase = fs->freereg;
    saved = fs->nactive;
    oldflags = (uint16_t *)tkc_arena(fs->C, (f->nparams ? f->nparams : 1) * sizeof(uint16_t));
    oldregs = (int16_t *)tkc_arena(fs->C, (f->nparams ? f->nparams : 1) * sizeof(int16_t));
    oldkonst = (tkc_Node **)tkc_arena(fs->C, (f->nparams ? f->nparams : 1) * sizeof(tkc_Node *));
    for (i = 0; i < f->nparams; i++) {
        tkc_Local *pl = f->params[i].b.local;
        oldflags[i] = pl ? pl->flags : 0;
        oldregs[i] = pl ? pl->reg : -1;
        oldkonst[i] = pl ? pl->value.konst : NULL;
    }
    for (i = 0; i < f->nparams || i < c->n; i++) {
        tkc_Local *pl = i < f->nparams ? f->params[i].b.local : NULL;
        tkc_Node *a = i < c->n ? c->args[i] : NULL;
        int fixed = pl && !(pl->flags & TKC_LF_ASSIGNED) && f->params[i].def == NULL;
        KVal v;
        if (i >= f->nparams) {
            /* An extra argument: evaluated for its effects. */
            int t = fs->freereg;
            if (iscallish(a))
                multi(fs, a, t, 0);
            else
                exprnext(fs, a);
            fs->freereg = t;
            continue;
        }
        if (a && i == c->n - 1 && iscallish(a) && f->nparams - i > 1) {
            /* The last argument fills the remaining parameters. */
            uint32_t j, r = (uint32_t)fs->freereg;
            multi(fs, a, (int)r, (int)(f->nparams - i));
            reserve(fs, (int)(f->nparams - i));
            for (j = i; j < f->nparams; j++)
                if (f->params[j].b.local)
                    addactive(fs, f->params[j].b.local, (int)(r + j - i));
            break;
        }
        if (fixed && a && a->kind == TKC_ENAME && a->res == TKC_RLOCAL &&
            !(((tkc_EName *)(void *)a)->local->flags & (TKC_LF_CONST | TKC_LF_ASSIGNED))) {
            /* A parameter never assigned shares the caller's local. */
            addactive(fs, pl, ((tkc_EName *)(void *)a)->local->reg);
        } else if (fixed && (a == NULL || constant(fs, a, &v))) {
            /* A constant argument is folded into the body. */
            pl->flags |= TKC_LF_CONST;
            pl->value.konst = a;
            if (a == NULL) {
                tkc_ENumber *nil = tkc_new(fs->C, tkc_ENumber);
                memset(nil, 0, sizeof *nil);
                nil->h.kind = TKC_ENIL;
                nil->h.pos = c->h.pos;
                pl->value.konst = &nil->h;
            }
        } else {
            int r;
            if (a) {
                r = exprnext(fs, a);
            } else {
                r = fs->freereg;
                reserve(fs, 1);
                emitabc(fs, TK_OP_KNIL, r, 0, 0);
            }
            if (pl)
                addactive(fs, pl, r);
        }
    }
    (void)pbase;

    in.prev = fs->inl;
    in.f = f;
    in.target = base;
    in.nres = nres;
    in.exits = NOJUMP;
    in.trydepth = fs->trydepth;
    in.nactive = saved;
    in.last = lastisreturn(f->body) ? ((tkc_EList *)(void *)f->body)->items[((tkc_EList *)(void *)f->body)->n - 1] : NULL;
    in.alias = fs->bind && fs->bind->call == &c->h ? fs->bind->alias : NULL;
    fs->bind = NULL;
    fs->inl = &in;
    for (i = 0; i < f->nparams; i++) {
        tkc_Param *pa = &f->params[i];
        if (pa->def && pa->b.local) {
            JL skip = addjump(fs, NOJUMP, emitad(fs, TK_OP_JNNIL, pa->b.local->reg, 0));
            exprto(fs, pa->def, pa->b.local->reg);
            patchhere(fs, skip);
        }
    }
    enterblock(fs, &b, 0);
    block(fs, f->body);
    if (in.last == NULL && !alwaysreturns(f->body)) {
        /* Falling off the end returns nothing. */
        int r = boxedfrom(fs, saved);
        if (r >= 0)
            emitabc(fs, TK_OP_UCLOSE, r, 0, 0);
        if (nres > 0)
            emitabc(fs, TK_OP_KNIL, base, nres - 1, 0);
    } else {
        /* A return's jump to the end just before it: none is needed. */
        JL *l = &in.exits;
        while (*l != NOJUMP && fs->jumps[*l].pc + 1 != fs->ncode)
            l = &fs->jumps[*l].next;
        if (*l != NOJUMP && TK_OP(fs->code[fs->ncode - 1]) == TK_OP_JMP && fs->lasttarget < fs->ncode) {
            *l = fs->jumps[*l].next;
            fs->ncode--;
        }
    }
    fs->bl = b.prev;
    patchhere(fs, in.exits);
    fs->inl = in.prev;
    for (i = 0; i < f->nparams; i++) {
        tkc_Local *pl = f->params[i].b.local;
        if (pl) {
            pl->flags = oldflags[i];
            pl->reg = oldregs[i];
            pl->value.konst = oldkonst[i];
        }
    }
    setnactive(fs, saved);
    fs->freereg = base;
    return 1;
}

/* ---- Conditions. ---- */

static int swapcmp(int op)
{
    return op == TKC_BGT ? TKC_BLT : op == TKC_BGE ? TKC_BLE : op;
}

static void compare(FS *fs, tkc_EBinary *b, int jumpif, JL *list)
{
    int base = fs->freereg, op = b->h.op, ra, rb, jop;
    tkc_Node *l = b->l, *r = b->r;
    KVal v;
    uint32_t pc;
    if (op == TKC_BEQ || op == TKC_BNE) {
        int eq = (op == TKC_BEQ) == jumpif;
        tkc_Node *other = l;
        int c = constant(fs, r, &v);
        if (!c && constant(fs, l, &v)) {
            other = r;
            c = 1;
        }
        if (c && v.kind == TK_KNIL) {
            ra = exprany(fs, other);
            setline(fs, b->h.pos);
            pc = emitad(fs, eq ? TK_OP_JNIL : TK_OP_JNNIL, ra, 0);
            *list = addjump(fs, *list, pc);
            fs->freereg = base;
            return;
        }
        if (c && v.kind != TK_KTEMPLATE) {
            uint32_t ki = v.kind == TK_KNUMBER ? knumber(fs, v.n) : addk(fs, &v);
            if (ki <= 0xFFFF) {
                ra = exprany(fs, other);
                setline(fs, b->h.pos);
                pc = emit2(fs, TK_ABC(eq ? TK_OP_JEQK : TK_OP_JNEK, ra, 0, 0), TK_KJUMP(ki, 0));
                *list = addjump(fs, *list, pc);
                fs->freereg = base;
                return;
            }
        }
        ra = exprany(fs, l);
        rb = exprany(fs, r);
        setline(fs, b->h.pos);
        pc = emit2(fs, TK_ABC(eq ? TK_OP_JEQ : TK_OP_JNE, ra, rb, 0), 0);
        *list = addjump(fs, *list, pc);
        fs->freereg = base;
        return;
    }
    if (op == TKC_BGT || op == TKC_BGE) {
        ra = exprany(fs, l);
        rb = exprany(fs, r);
        op = swapcmp(op);
        {
            int t = ra;
            ra = rb;
            rb = t;
        }
    } else {
        ra = exprany(fs, l);
        rb = exprany(fs, r);
    }
    if (op == TKC_BLT)
        jop = jumpif ? TK_OP_JLT : TK_OP_JNLT;
    else
        jop = jumpif ? TK_OP_JLE : TK_OP_JNLE;
    setline(fs, b->h.pos);
    pc = emit2(fs, TK_ABC(jop, ra, rb, 0), 0);
    *list = addjump(fs, *list, pc);
    fs->freereg = base;
}

/* Jumps to *list when the truth of e equals jumpif; falls through
   otherwise. */
static void cond(FS *fs, tkc_Node *e, int jumpif, JL *list)
{
    int base = fs->freereg, r;
    KVal v;
    if (constant(fs, e, &v)) {
        int truth = !(v.kind == TK_KNIL || v.kind == TK_KFALSE);
        if (truth == jumpif)
            *list = concatjumps(fs, *list, jump(fs));
        return;
    }
    switch (e->kind) {
    case TKC_EPAREN:
        cond(fs, ((tkc_EUnary *)(void *)e)->e, jumpif, list);
        return;
    case TKC_EUNARY:
        if (e->op == TKC_UNOT) {
            cond(fs, ((tkc_EUnary *)(void *)e)->e, !jumpif, list);
            return;
        }
        break;
    case TKC_EBINARY: {
        tkc_EBinary *b = (tkc_EBinary *)(void *)e;
        switch (b->h.op) {
        case TKC_BEQ: case TKC_BNE: case TKC_BLT: case TKC_BLE: case TKC_BGT: case TKC_BGE:
            compare(fs, b, jumpif, list);
            return;
        case TKC_BAND:
            if (jumpif) {
                JL skip = NOJUMP;
                cond(fs, b->l, 0, &skip);
                cond(fs, b->r, 1, list);
                patchhere(fs, skip);
            } else {
                cond(fs, b->l, 0, list);
                cond(fs, b->r, 0, list);
            }
            return;
        case TKC_BOR:
            if (jumpif) {
                cond(fs, b->l, 1, list);
                cond(fs, b->r, 1, list);
            } else {
                JL skip = NOJUMP;
                cond(fs, b->l, 1, &skip);
                cond(fs, b->r, 0, list);
                patchhere(fs, skip);
            }
            return;
        default:
            break;
        }
        break;
    }
    case TKC_EIS: {
        tkc_EIs *is = (tkc_EIs *)(void *)e;
        tkc_EType *t = (tkc_EType *)(void *)is->type;
        int x;
        x = exprany(fs, is->e);
        if (t->h.op == 0) {
            /* A declared type: its chain (docs/language/types.md). */
            int tr = exprany(fs, t->path);
            r = fs->freereg;
            reserve(fs, 1);
            setline(fs, e->pos);
            emitabc(fs, TK_OP_ISA, r, x, tr);
        } else {
            r = fs->freereg;
            reserve(fs, 1);
            emitabc(fs, TK_OP_ISTYPE, r, x, t->h.op - 1);
        }
        *list = addjump(fs, *list, emitad(fs, jumpif ? TK_OP_JT : TK_OP_JF, r, 0));
        fs->freereg = base;
        return;
    }
    default:
        break;
    }
    r = exprany(fs, e);
    *list = addjump(fs, *list, emitad(fs, jumpif ? TK_OP_JT : TK_OP_JF, r, 0));
    fs->freereg = base;
}

/* ---- Assignment. ---- */

typedef struct LValue {
    uint8_t kind;   /* 0 local, 1 upvalue, 2 global, 3 field, 4 index, 5 constant index */
    int reg, obj, key;
    tkc_Name *name;
} LValue;

enum { LV_LOCAL, LV_UPVAL, LV_GLOBAL, LV_FIELD, LV_INDEX, LV_INDEXN };

static void lvalue(FS *fs, tkc_Node *t, LValue *lv)
{
    KVal v;
    memset(lv, 0, sizeof *lv);
    switch (t->kind) {
    case TKC_ENAME: {
        tkc_EName *n = (tkc_EName *)(void *)t;
        if (n->h.res == TKC_RLOCAL) {
            lv->kind = LV_LOCAL;
            lv->reg = n->local->reg;
        } else if (n->h.res == TKC_RUPVAL) {
            int32_t u = upref(fs, n->upidx);
            if (u >= 0) {
                lv->kind = LV_LOCAL;
                lv->reg = u;
            } else {
                lv->kind = LV_UPVAL;
                lv->reg = VUP(u);
            }
        } else {
            lv->kind = LV_GLOBAL;
            lv->name = n->name;
        }
        return;
    }
    case TKC_EFIELD: {
        tkc_EField *f = (tkc_EField *)(void *)t;
        lv->kind = LV_FIELD;
        lv->obj = exprany(fs, f->obj);
        lv->name = f->name;
        if (f->h.flags & TKC_NF_QDOT)
            optlink(fs, lv->obj, 0);
        return;
    }
    case TKC_EINDEX: {
        tkc_EIndex *x = (tkc_EIndex *)(void *)t;
        lv->obj = exprany(fs, x->obj);
        fs->inopt = 0;
        if (constant(fs, x->key, &v) && v.kind == TK_KSTRING) {
            lv->kind = LV_FIELD;
            lv->name = v.s;
        } else if (constant(fs, x->key, &v) && v.kind == TK_KNUMBER && v.n >= 1 && v.n <= 256 &&
                   v.n == (double)(int)v.n) {
            lv->kind = LV_INDEXN;
            lv->key = (int)v.n - 1; /* the array slot */
        } else {
            lv->kind = LV_INDEX;
            lv->key = exprany(fs, x->key);
        }
        return;
    }
    default:
        ERR(fs, t->pos, "cannot assign to this expression");
    }
}

static void store(FS *fs, const LValue *lv, int src)
{
    switch (lv->kind) {
    case LV_LOCAL:
        if (lv->reg != src)
            emitabc(fs, TK_OP_MOV, lv->reg, src, 0);
        break;
    case LV_UPVAL:
        emitabc(fs, TK_OP_USET, src, lv->reg, 0);
        break;
    case LV_GLOBAL:
        setglobal(fs, lv->name, src);
        break;
    case LV_FIELD:
        setfield(fs, src, lv->obj, lv->name);
        break;
    case LV_INDEXN:
        emitabc(fs, TK_OP_TSETN, src, lv->obj, lv->key);
        break;
    default:
        emitabc(fs, TK_OP_TSET, src, lv->obj, lv->key);
        break;
    }
}

static void load(FS *fs, const LValue *lv, int target)
{
    switch (lv->kind) {
    case LV_LOCAL:
        if (lv->reg != target)
            emitabc(fs, TK_OP_MOV, target, lv->reg, 0);
        break;
    case LV_UPVAL:
        emitabc(fs, TK_OP_UGET, target, lv->reg, 0);
        break;
    case LV_GLOBAL:
        getglobal(fs, lv->name, target);
        break;
    case LV_FIELD:
        getfield(fs, target, lv->obj, lv->name);
        break;
    case LV_INDEXN:
        emitabc(fs, TK_OP_TGETN, target, lv->obj, lv->key);
        break;
    default:
        emitabc(fs, TK_OP_TGET, target, lv->obj, lv->key);
        break;
    }
}

/* An expression that may be compiled straight into the register of a local
   it reads: the result is written only after every operand is read. */
static int safeinto(const tkc_Node *e)
{
    switch (e->kind) {
    case TKC_EARRAY: case TKC_ETABLE: case TKC_ETERNARY:
        return 0;
    case TKC_EBINARY:
        return e->op != TKC_BAND && e->op != TKC_BOR;
    default:
        return 1;
    }
}

/* Compiles e into the register of a live local. A call (or a chain) builds
   in its target when the target is the top register, which would overwrite
   the local before e reads it (x = f(x)), so the target is never the top. */
static void exprtolocal(FS *fs, tkc_Node *e, int reg)
{
    int base = fs->freereg;
    if (istop(fs, reg))
        reserve(fs, 1);
    exprto(fs, e, reg);
    fs->freereg = base;
}

static void assign_(FS *fs, tkc_SAssign *s);

/* a?.b = v stores, and evaluates v, only when the chain reaches its last
   link (docs/language/control-flow.md). */
static TKC_NOINLINE void assign(FS *fs, tkc_SAssign *s)
{
    uint32_t i;
    for (i = 0; i < s->nt; i++)
        if (s->targets[i]->flags & TKC_NF_OPT)
            break;
    if (i == s->nt) {
        assign_(fs, s);
        return;
    }
    if (s->nt != 1)
        ERR(fs, s->h.pos, "an assignment through an optional chain has one target");
    {
        JL exit = fs->optexit, direct = fs->optdirect;
        fs->optexit = fs->optdirect = NOJUMP;
        fs->inopt = 1;
        assign_(fs, s);
        fs->inopt = 0;
        patchhere(fs, concatjumps(fs, fs->optexit, fs->optdirect));
        fs->optexit = exit;
        fs->optdirect = direct;
    }
}

static void assign_(FS *fs, tkc_SAssign *s)
{
    int base = fs->freereg;
    uint32_t i;
    setline(fs, s->h.pos);
    if (s->h.op != TKC_BNONE) {
        /* Compound assignment: read, operate, write (one target). */
        LValue lv;
        int t, op = s->h.op;
        lvalue(fs, s->targets[0], &lv);
        fs->inopt = 0;
        if (op == TKC_BCOALESCE) {
            /* x ??= v: a nil test, then the store (docs/language/control-flow.md). */
            JL skip;
            if (lv.kind == LV_LOCAL) {
                skip = addjump(fs, NOJUMP, emitad(fs, TK_OP_JNNIL, lv.reg, 0));
                exprtolocal(fs, s->vals[0], lv.reg);
            } else {
                t = fs->freereg;
                reserve(fs, 1);
                load(fs, &lv, t);
                skip = addjump(fs, NOJUMP, emitad(fs, TK_OP_JNNIL, t, 0));
                exprto(fs, s->vals[0], t);
                store(fs, &lv, t);
            }
            patchhere(fs, skip);
            fs->freereg = base;
            return;
        }
        if (op == TKC_BCONCAT) {
            t = fs->freereg;
            reserve(fs, 2);
            load(fs, &lv, t);
            exprto(fs, s->vals[0], t + 1);
            emitabc(fs, TK_OP_CAT, t, t, t + 1);
        } else if (lv.kind == LV_LOCAL) {
            int kc;
            t = lv.reg;
            if (numk(fs, s->vals[0], &kc)) {
                emitabc(fs, arithop(op, 1), t, t, kc);
            } else {
                int r = exprany(fs, s->vals[0]);
                emitabc(fs, arithop(op, 0), t, t, r);
            }
        } else {
            int kc;
            t = fs->freereg;
            reserve(fs, 1);
            load(fs, &lv, t);
            if (numk(fs, s->vals[0], &kc)) {
                emitabc(fs, arithop(op, 1), t, t, kc);
            } else {
                int r = exprany(fs, s->vals[0]);
                emitabc(fs, arithop(op, 0), t, t, r);
            }
        }
        store(fs, &lv, t);
        fs->freereg = base;
        return;
    }
    if (s->nt == 1 && s->nv == 1) {
        LValue lv;
        lvalue(fs, s->targets[0], &lv);
        fs->inopt = 0;
        if (lv.kind == LV_LOCAL && safeinto(s->vals[0])) {
            exprtolocal(fs, s->vals[0], lv.reg);
        } else {
            int r = exprany(fs, s->vals[0]);
            store(fs, &lv, r);
        }
        fs->freereg = base;
        return;
    }
    {
        /* Targets left to right, then every value, then the stores. */
        LValue *lvs = (LValue *)tkc_arena(fs->C, s->nt * sizeof(LValue));
        int vbase;
        for (i = 0; i < s->nt; i++)
            lvalue(fs, s->targets[i], &lvs[i]);
        vbase = fs->freereg;
        explist(fs, s->nv, s->vals, vbase, (int)s->nt);
        for (i = s->nt; i-- > 0;)
            store(fs, &lvs[i], vbase + (int)i);
    }
    fs->freereg = base;
}

/* ---- Statements. ---- */

/* A module local's type, from its declaration to the end. */
/* A module-level let literal, sealed when the module's top level ends. */
static void addsealed(FS *fs, tkc_Local *l)
{
    if (!l->sealend || l->reg < 0 || tkc_boxed(l))
        return;
    if (fs->nsealed == fs->sealedcap)
        fs->sealed = (tkc_Local **)grow(fs, fs->sealed, &fs->sealedcap, fs->nsealed + 1, sizeof(tkc_Local *));
    fs->sealed[fs->nsealed++] = l;
}

/* The module's top level ends: its let literals become read-only. */
static void sealmodule(FS *fs)
{
    uint32_t i;
    for (i = 0; i < fs->nsealed; i++)
        emitabc(fs, TK_OP_TSEAL, fs->sealed[i]->reg, 0, 0);
}

static TKC_NOINLINE void localstmt(FS *fs, tkc_SLocal *s)
{
    uint32_t i;
    int base = fs->freereg;
    int module = fs->prev == NULL && s->nt > 0 && s->targets[0].local &&
                 (s->targets[0].local->flags & TKC_LF_MODULE);
    setline(fs, s->h.pos);
    if (module) {
        /* Module locals already have their registers. */
        if (s->nt == 1 && s->nv == 1) {
            tkc_Local *l = s->targets[0].local;
            if (l->flags & TKC_LF_CONST)
                return;
            if (tkc_boxed(l))
                exprtolocal(fs, s->vals[0], l->reg);
            else
                exprto(fs, s->vals[0], l->reg);
            addsealed(fs, l);
            return;
        }
        explist(fs, s->nv, s->vals, base, (int)s->nt);
        for (i = 0; i < s->nt; i++) {
            tkc_Local *l = s->targets[i].local;
            if (l && !(l->flags & TKC_LF_CONST)) {
                emitabc(fs, TK_OP_MOV, l->reg, base + (int)i, 0);
                addsealed(fs, l);
            }
        }
        fs->freereg = base;
        return;
    }
    if (s->nt == 1 && s->nv == 1 && s->targets[0].local && (s->targets[0].local->flags & TKC_LF_CONST))
        return;
    if (s->nv == 0) {
        reserve(fs, (int)s->nt);
        emitabc(fs, TK_OP_KNIL, base, (int)s->nt - 1, 0);
    } else if (s->nv == 1 && s->vals[0]->kind == TKC_ECALL && s->nt <= 16 && fs->g->optimize >= 2) {
        int16_t alias[16];
        Bind bind;
        for (i = 0; i < s->nt; i++) {
            tkc_Local *l = s->targets[i].local;
            alias[i] = l && !(l->flags & (TKC_LF_ASSIGNED | TKC_LF_CONST | TKC_LF_ASYNC)) ? -2 : -1;
        }
        bind.call = s->vals[0];
        bind.alias = alias;
        fs->bind = &bind;
        explist(fs, s->nv, s->vals, base, (int)s->nt);
        fs->bind = NULL;
        fs->freereg = base + (int)s->nt;
        for (i = 0; i < s->nt; i++) {
            tkc_Local *l = s->targets[i].local;
            if (l)
                addactive(fs, l, alias[i] >= 0 ? alias[i] : base + (int)i);
        }
        return;
    } else {
        explist(fs, s->nv, s->vals, base, (int)s->nt);
    }
    fs->freereg = base + (int)s->nt;
    for (i = 0; i < s->nt; i++) {
        tkc_Local *l = s->targets[i].local;
        if (l)
            addactive(fs, l, base + (int)i);
    }
}

/* The block a break (any loop or switch) or a continue (loops only)
   leaves. */
static Block *loopblock(FS *fs, int brk)
{
    Block *b = fs->bl;
    while (b && !(brk ? b->isloop != 0 : b->isloop == 1))
        b = b->prev;
    return b;
}

/* Whether result i of the inline's only return, e, can be the register of
   a caller's local (see Bind): one below the call's registers that keeps its
   value as long as anything declared at the call is in scope. */
static int shares(const Inline *in, const tkc_EList *r, const tkc_Node *e, int i)
{
    const tkc_Local *l;
    if (in->alias == NULL || in->alias[i] != -2 || &r->h != in->last || in->exits != NOJUMP ||
        e->kind != TKC_ENAME || e->res != TKC_RLOCAL)
        return 0;
    l = ((const tkc_EName *)(const void *)e)->local;
    return l != NULL && l->reg >= 0 && l->reg < in->target && !tkc_boxed(l) &&
           !(l->flags & (TKC_LF_ASSIGNED | TKC_LF_CONST | TKC_LF_MODULE));
}

/* A return of an inlined function: its values to the frame's target, its
   scopes closed, a jump to the end of the inlined body. */
static void inlineret(FS *fs, tkc_EList *r)
{
    Inline *in = fs->inl;
    int base = fs->freereg, k = fs->trydepth - in->trydepth, b;
    if (in->nres == 1 && r->n == 1 && !iscallish(r->items[0])) {
        tkc_Node *e = r->items[0];
        if (shares(in, r, e, 0))
            in->alias[0] = (int16_t)((tkc_EName *)(void *)e)->local->reg;
        else
            exprto(fs, e, in->target);
    } else if (in->nres == 0) {
        uint32_t i;
        for (i = 0; i < r->n; i++) {
            if (iscallish(r->items[i]))
                multi(fs, r->items[i], base, 0);
            else
                exprnext(fs, r->items[i]);
            fs->freereg = base;
        }
    } else {
        /* Single values go straight to the result registers, which nothing
           in the body reads; a call that fills several goes through
           temporaries. */
        int i;
        for (i = 0; i < (int)r->n; i++) {
            tkc_Node *e = r->items[i];
            int left = in->nres - i;
            if (i == (int)r->n - 1 && iscallish(e) && left > 1) {
                int k;
                multi(fs, e, base, left);
                for (k = 0; k < left; k++)
                    emitabc(fs, TK_OP_MOV, in->target + i + k, base + k, 0);
                i = in->nres;
                break;
            }
            if (left <= 0) {
                if (iscallish(e))
                    multi(fs, e, base, 0);
                else
                    exprnext(fs, e);
            } else if (shares(in, r, e, i)) {
                in->alias[i] = (int16_t)((tkc_EName *)(void *)e)->local->reg;
            } else {
                exprto(fs, e, in->target + i);
            }
            fs->freereg = base;
        }
        if (i < in->nres)
            emitabc(fs, TK_OP_KNIL, in->target + i, in->nres - i - 1, 0);
    }
    /* The values are computed inside the protected regions they leave. */
    while (k-- > 0)
        emitabc(fs, TK_OP_ENDTRY, 0, 0, 0);
    b = boxedfrom(fs, in->nactive);
    if (b >= 0)
        emitabc(fs, TK_OP_UCLOSE, b, 0, 0);
    if (&r->h != in->last)
        in->exits = concatjumps(fs, in->exits, jump(fs));
    fs->freereg = base;
}

static TKC_NOINLINE void retstmt(FS *fs, tkc_EList *r)
{
    int base = fs->freereg, n;
    setline(fs, r->h.pos);
    if (fs->inl) {
        inlineret(fs, r);
        return;
    }
    if (fs->prev == NULL)
        sealmodule(fs); /* the module's top level ends here */
    if (fs->trydepth > 0) {
        /* Inside do/catch the values are computed while the handlers are
           still installed, then the regions end: `return f()` is caught. */
        int k;
        n = r->n ? explist(fs, r->n, r->items, base, -1) : 0;
        if (n < 0 && fs->tryqfail != NOJUMP) {
            JL fail = fs->tryqfail;
            fs->tryqfail = NOJUMP;
            for (k = fs->trydepth; k > 0; k--)
                emitabc(fs, TK_OP_ENDTRY, 0, 0, 0);
            emitabc(fs, TK_OP_RET, base, 0, 0);
            patchhere(fs, fail);
            emitabc(fs, TK_OP_KNIL, base + (int)r->n - 1, 0, 0);
            n = (int)r->n;
        }
        for (k = fs->trydepth; k > 0; k--)
            emitabc(fs, TK_OP_ENDTRY, 0, 0, 0);
        if (n >= 255)
            tkc_error(fs->C, r->h.pos, "too many return values");
        emitabc(fs, TK_OP_RET, base, n < 0 ? 0 : n + 1, 0);
        fs->freereg = base;
        return;
    }
    if (r->n == 0) {
        emitabc(fs, TK_OP_RET, 0, 1, 0);
        return;
    }
    if (r->n == 1 && !iscallish(r->items[0])) {
        int x = exprany(fs, r->items[0]);
        emitabc(fs, TK_OP_RET, x, 2, 0);
        fs->freereg = base;
        return;
    }
    {
        /* Leading values that are already the topmost locals, in order,
           are returned from where they are: return (x, x + 1) with x the
           last local needs no copy of x. */
        uint32_t k = r->n < (uint32_t)base ? r->n : (uint32_t)base;
        int start;
        for (; k > 0; k--) {
            uint32_t j;
            for (j = 0; j < k; j++) {
                const tkc_Node *x = r->items[j];
                const tkc_Local *l = x->kind == TKC_ENAME && x->res == TKC_RLOCAL
                                         ? ((const tkc_EName *)(const void *)x)->local : NULL;
                /* A local a later value's call may assign (one captured
                   by reference) is copied, as evaluation order needs. */
                if (l == NULL || (l->flags & TKC_LF_CONST) || tkc_boxed(l) ||
                    l->reg != base - (int)k + (int)j)
                    break;
            }
            if (j == k)
                break;
        }
        start = base - (int)k;
        n = k < r->n ? explist(fs, r->n - k, r->items + k, base, -1) : 0;
        if (n >= 0)
            n += (int)k;
        if (n < 0 && fs->tryqfail != NOJUMP) {
            JL fail = fs->tryqfail;
            int last = start + (int)r->n - 1;
            fs->tryqfail = NOJUMP;
            if (r->n >= 255)
                tkc_error(fs->C, r->h.pos, "too many return values");
            emitabc(fs, TK_OP_RET, start, 0, 0);
            patchhere(fs, fail);
            emitabc(fs, TK_OP_KNIL, last, 0, 0);
            emitabc(fs, TK_OP_RET, start, (int)r->n + 1, 0);
        } else {
            if (n >= 255)
                tkc_error(fs->C, r->h.pos, "too many return values");
            emitabc(fs, TK_OP_RET, start, n < 0 ? 0 : n + 1, 0);
        }
    }
    fs->freereg = base;
}

/* The conditions of if, guard and while: `let x = e` takes the next
   register and a nil test, and its local is active from there on; the
   others jump to *fail when false (docs/language/control-flow.md). */
static void conds(FS *fs, tkc_Cond *c, uint32_t n, JL *fail)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (c[i].bind) {
            int r = fs->freereg;
            reserve(fs, 1);
            exprto(fs, c[i].e, r);
            *fail = addjump(fs, *fail, emitad(fs, TK_OP_JNIL, r, 0));
            if (c[i].bind->local)
                addactive(fs, c[i].bind->local, r);
        } else {
            cond(fs, c[i].e, 0, fail);
        }
    }
}

static TKC_NOINLINE void ifstmt(FS *fs, tkc_SIf *s)
{
    JL f = NOJUMP, end = NOJUMP;
    uint32_t na = fs->nactive;
    int base = fs->freereg;
    Block b;
    setline(fs, s->h.pos);
    conds(fs, s->conds, s->n, &f);
    enterblock(fs, &b, 0);
    block(fs, s->body);
    leaveblock(fs);
    endscope(fs, na, base, 0); /* let bindings are captured by value */
    if (s->orelse) {
        tkc_EList *ob = s->orelse->kind == TKC_SBLOCK ? (tkc_EList *)(void *)s->orelse : NULL;
        if (ob == NULL || ob->n > 0) {
            /* No jump past the rest after a body that never ends. */
            if (!alwaysreturns(s->body))
                end = jump(fs);
            patchhere(fs, f);
            if (s->orelse->kind == TKC_SIF) {
                ifstmt(fs, (tkc_SIf *)(void *)s->orelse);
            } else {
                enterblock(fs, &b, 0);
                block(fs, s->orelse);
                leaveblock(fs);
            }
            patchhere(fs, end);
            return;
        }
    }
    patchhere(fs, f);
}

static TKC_NOINLINE void whilestmt(FS *fs, tkc_SIf *s)
{
    uint32_t top = fs->ncode, na = fs->nactive;
    int base = fs->freereg;
    JL exit = NOJUMP;
    Block b;
    setline(fs, s->h.pos);
    fs->lasttarget = top;
    conds(fs, s->conds, s->n, &exit);
    enterblock(fs, &b, 1);
    block(fs, s->body);
    leaveblock(fs);
    endscope(fs, na, base, 0);
    patch(fs, b.continues, top);
    jumpback(fs, top);
    patchhere(fs, concatjumps(fs, exit, b.breaks));
}

static TKC_NOINLINE void repeatstmt(FS *fs, tkc_SRepeat *s)
{
    uint32_t top = fs->ncode;
    JL exit = NOJUMP;
    Block b;
    uint32_t na;
    fs->lasttarget = top;
    /* The condition sees the body's locals: the scope ends
       after it. */
    enterblock(fs, &b, 1);
    na = fs->nactive;
    block(fs, s->body);
    patchhere(fs, b.continues);
    setline(fs, s->cond->pos);
    cond(fs, s->cond, 0, &exit);
    {
        int r = boxedfrom(fs, na);
        if (r >= 0)
            emitabc(fs, TK_OP_UCLOSE, r, 0, 0);
    }
    jumpback(fs, top);
    patchhere(fs, exit);
    fs->bl = b.prev;
    endscope(fs, na, b.base, 1);
    patchhere(fs, b.breaks);
}

static TKC_NOINLINE void forstmt(FS *fs, tkc_SFor *s)
{
    int base = fs->freereg;
    uint32_t prep, body;
    Block b = {0};
    setline(fs, s->h.pos);
    switch (s->h.op) {
    case TKC_FNUM: case TKC_FSTRIDE: {
        int excl = (s->h.flags & TKC_NF_EXCL) != 0;
        int range = s->h.op == TKC_FNUM;
        exprnext(fs, s->a);
        exprnext(fs, s->b);
        if (!range)
            exprnext(fs, s->c);
        else
            reserve(fs, 1); /* a step register for errors to convert (fornum) */
        prep = emitad(fs, range ? TK_OP_RFORPREP : TK_OP_NFORPREP, base, excl);
        body = fs->ncode;
        fs->lasttarget = body;
        enterblock(fs, &b, 1);
        if (s->vars[0].local)
            declare(fs, s->vars[0].local, base);
        block(fs, s->body);
        leaveblock(fs);
        /* The variable lives below the block's registers: end it too. */
        setnactive(fs, b.nactive);
        patchhere(fs, b.continues);
        setline(fs, s->h.pos);
        {
            uint32_t loop = range ? emitad(fs, excl ? TK_OP_RFORLOOPX : TK_OP_RFORLOOP, base, 0)
                                  : emitad(fs, TK_OP_NFORLOOP, base, excl);
            setjump(fs, loop, body);
        }
        setjump(fs, prep, fs->ncode);
        break;
    }
    case TKC_FARRAY: case TKC_FENUM: case TKC_FGEN: {
        int enumerate = s->h.op == TKC_FENUM, gen = s->h.op == TKC_FGEN;
        if (gen && iscallish(s->a)) {
            multi(fs, s->a, base, 3);
            fs->freereg = base;
            reserve(fs, 3);
        } else {
            exprnext(fs, s->a);
            reserve(fs, 2);
            emitabc(fs, TK_OP_KNIL, base + 1, 1, 0);
        }
        reserve(fs, 3);
        prep = emitad(fs, gen ? TK_OP_GFORPREP : TK_OP_AFORPREP, base, gen ? 0 : enumerate);
        body = fs->ncode;
        fs->lasttarget = body;
        enterblock(fs, &b, 1);
        if (s->vars[0].local)
            declare(fs, s->vars[0].local, base + 3);
        if (s->nvars > 1 && s->vars[1].local)
            declare(fs, s->vars[1].local, base + 4);
        block(fs, s->body);
        leaveblock(fs);
        setnactive(fs, b.nactive);
        patchhere(fs, b.continues);
        setline(fs, s->h.pos);
        setjump(fs, prep, fs->ncode);
        {
            uint32_t loop = emitad(fs, gen ? TK_OP_GFORLOOP : TK_OP_AFORLOOP, base, gen ? 0 : enumerate);
            setjump(fs, loop, body);
        }
        break;
    }
    }
    patchhere(fs, b.breaks);
    fs->freereg = base;
}

/* ---- switch (docs/language/control-flow.md). ---- */

#define DENSECASES 8    /* more constant keys than this use JTABLE */

/* The bindings of a pattern, in order. */
static uint32_t patbinds(tkc_Pat *pt, tkc_Bind **out)
{
    uint32_t n = 0, k;
    if (pt->kind == TKC_PLET)
        out[n++] = &pt->bind;
    else if (pt->kind == TKC_PCASE)
        for (k = 0; k < pt->nbind && n < 64; k++)
            if (pt->binds[k].kind == TKC_PBLET)
                out[n++] = &pt->binds[k].b;
    return n;
}

/* Jumps to *list when register a equals the value of e (or differs, when
   eq is 0). */
static void eqjump(FS *fs, int a, tkc_Node *e, int eq, JL *list)
{
    KVal v;
    int base = fs->freereg;
    uint32_t pc;
    if (constant(fs, e, &v) && v.kind == TK_KNIL) {
        pc = emitad(fs, eq ? TK_OP_JNIL : TK_OP_JNNIL, a, 0);
    } else if (constant(fs, e, &v) && v.kind != TK_KTEMPLATE &&
               (v.kind == TK_KNUMBER ? knumber(fs, v.n) : addk(fs, &v)) <= 0xFFFF) {
        uint32_t ki = v.kind == TK_KNUMBER ? knumber(fs, v.n) : addk(fs, &v);
        pc = emit2(fs, TK_ABC(eq ? TK_OP_JEQK : TK_OP_JNEK, a, 0, 0), TK_KJUMP(ki, 0));
    } else {
        int r = exprany(fs, e);
        pc = emit2(fs, TK_ABC(eq ? TK_OP_JEQ : TK_OP_JNE, a, r, 0), 0);
    }
    *list = addjump(fs, *list, pc);
    fs->freereg = base;
}

/* The test of one pattern on the subject: a jump to *list when the match
   result equals jumpif. Bindings are loaded on the matching path, and a
   jump on a match comes after them. */
static void pattest(FS *fs, tkc_Pat *pt, int subj, int tag, int jumpif, JL *list)
{
    int base = fs->freereg;
    JL fail = NOJUMP, *miss = jumpif ? &fail : list;
    uint32_t k;
    setline(fs, pt->pos);
    switch (pt->kind) {
    case TKC_PEXPR:
        eqjump(fs, subj, pt->a, jumpif, list);
        return;
    case TKC_PRANGE: {
        /* a <= s and s <= b (s < b for ..<): two compares. */
        int ra = exprany(fs, pt->a), rb;
        *miss = addjump(fs, *miss, emit2(fs, TK_ABC(TK_OP_JNLE, ra, subj, 0), 0));
        rb = exprany(fs, pt->b);
        if (jumpif)
            *list = addjump(fs, *list, emit2(fs, TK_ABC((pt->flags & TKC_NF_EXCL) ? TK_OP_JLT : TK_OP_JLE, subj, rb, 0), 0));
        else
            *list = addjump(fs, *list, emit2(fs, TK_ABC((pt->flags & TKC_NF_EXCL) ? TK_OP_JNLT : TK_OP_JNLE, subj, rb, 0), 0));
        patchhere(fs, fail);
        fs->freereg = base;
        return;
    }
    case TKC_PIS: {
        tkc_EType *t = (tkc_EType *)(void *)pt->a;
        int r = fs->freereg;
        reserve(fs, 1);
        if (t->h.op == 0) {
            int tr = exprany(fs, t->path);
            emitabc(fs, TK_OP_ISA, r, subj, tr);
        } else {
            emitabc(fs, TK_OP_ISTYPE, r, subj, t->h.op - 1);
        }
        *list = addjump(fs, *list, emitad(fs, jumpif ? TK_OP_JT : TK_OP_JF, r, 0));
        fs->freereg = base;
        return;
    }
    case TKC_PLET:
        if (pt->bind.local)
            emitabc(fs, TK_OP_COPY, pt->bind.local->reg, subj, 0);
        if (jumpif)
            *list = concatjumps(fs, *list, jump(fs));
        return;
    case TKC_PCASE:
        /* The case's value, or the tag of a case table
           (docs/language/types.md), then its values from index 2. */
        eqjump(fs, (pt->flags & TKC_PAT_TAG) ? tag : subj, pt->a, 0, miss);
        for (k = 0; k < pt->nbind; k++) {
            tkc_PatBind *pb = &pt->binds[k];
            if (pb->kind == TKC_PBLET && pb->b.local) {
                emitabc(fs, TK_OP_TGETNC, pb->b.local->reg, subj, (int)k + 1);
            } else if (pb->kind == TKC_PBEXPR) {
                int r = fs->freereg;
                reserve(fs, 1);
                emitabc(fs, TK_OP_TGETN, r, subj, (int)k + 1);
                eqjump(fs, r, pb->e, 0, miss);
                fs->freereg = base;
            }
        }
        if (jumpif) {
            *list = concatjumps(fs, *list, jump(fs));
            patchhere(fs, fail);
        }
        return;
    default:
        ERR(fs, pt->pos, "unexpected pattern");
    }
}

/* A constant key for a jump table, or 0. */
static int densekey(FS *fs, const tkc_Pat *pt, int tagged, KVal *v)
{
    if (pt->kind == TKC_PEXPR && !tagged)
        return constant(fs, pt->a, v) && (v->kind == TK_KSTRING || (v->kind == TK_KNUMBER && v->n == v->n));
    if (pt->kind == TKC_PCASE && pt->nbind == 0 && pt->binds == NULL && (tagged || !(pt->flags & TKC_PAT_TAG)))
        return constant(fs, pt->a, v) && (v->kind == TK_KSTRING || (v->kind == TK_KNUMBER && v->n == v->n));
    return 0;
}

static int lastexits(const tkc_Node *body)
{
    const tkc_EList *l = (const tkc_EList *)(const void *)body;
    tkc_Node *x;
    if (l->n == 0)
        return 0;
    x = l->items[l->n - 1];
    return x->kind == TKC_SRETURN || x->kind == TKC_STHROW || x->kind == TKC_SBREAK || x->kind == TKC_SCONTINUE;
}

static TKC_NOINLINE void switchstmt(FS *fs, tkc_SSwitch *s)
{
    int base = fs->freereg, subj, tag = -1, tagged = 0, dense = 1;
    uint32_t i, j, nkeys = 0;
    JL end = NOJUMP;
    Block b;
    setline(fs, s->h.pos);
    subj = exprany(fs, s->subj);
    if (subj >= base)
        fs->freereg = subj + 1;
    for (i = 0; i < s->ncase; i++)
        for (j = 0; j < s->cases[i].npat; j++) {
            tkc_Pat *pt = &s->cases[i].pats[j];
            if (pt->kind == TKC_PCASE && (pt->flags & TKC_PAT_TAG))
                tagged = 1;
        }
    if (tagged) {
        /* The tag: the subject, or element 1 of a table subject. */
        int r;
        JL skip;
        tag = fs->freereg;
        reserve(fs, 2);
        r = tag + 1;
        emitabc(fs, TK_OP_MOV, tag, subj, 0);
        emitabc(fs, TK_OP_ISTYPE, r, subj, TK_TTABLE);
        skip = addjump(fs, NOJUMP, emitad(fs, TK_OP_JF, r, 0));
        emitabc(fs, TK_OP_TGETN, tag, subj, 0);
        patchhere(fs, skip);
        fs->freereg = tag + 1;
    }
    /* A jump table when every pattern is a constant key and no case has a
       where clause. */
    for (i = 0; i < s->ncase && dense; i++) {
        if (s->cases[i].where)
            dense = 0;
        for (j = 0; j < s->cases[i].npat && dense; j++) {
            KVal v;
            if (!densekey(fs, &s->cases[i].pats[j], tagged, &v))
                dense = 0;
            nkeys++;
        }
    }
    enterblock(fs, &b, 2);
    if (dense && nkeys > DENSECASES) {
        JumpMap *jm = tkc_new(fs->C, JumpMap);
        KVal kv;
        uint32_t ki, n = 0, c;
        JL dflt;
        jm->keys = (KVal *)tkc_arena(fs->C, nkeys * sizeof(KVal));
        jm->target = (uint32_t *)tkc_arena(fs->C, nkeys * sizeof(uint32_t));
        memset(&kv, 0, sizeof kv);
        kv.kind = TK_KJUMPS;
        kv.jm = jm;
        ki = addk(fs, &kv);
        if (ki > TK_MAXD)
            ERR(fs, s->h.pos, "too many constants in one function");
        jm->pc = emitad(fs, TK_OP_JTABLE, tagged ? tag : subj, (int)ki);
        dflt = jump(fs);
        for (i = 0; i < s->ncase; i++) {
            tkc_Case *cs = &s->cases[i];
            Block cb;
            for (j = 0; j < cs->npat; j++) {
                KVal v;
                densekey(fs, &cs->pats[j], tagged, &v);
                for (c = 0; c < n; c++)
                    if (ksame(&jm->keys[c], &v))
                        break;
                if (c < n)
                    continue; /* an earlier case has it */
                if (v.kind == TK_KSTRING)
                    stringindex(fs, v.s);
                jm->keys[n] = v;
                jm->target[n++] = fs->ncode;
            }
            fs->lasttarget = fs->ncode;
            enterblock(fs, &cb, 0);
            block(fs, cs->body);
            leaveblock(fs);
            if (!lastexits(cs->body))
                end = concatjumps(fs, end, jump(fs));
        }
        jm->n = n;
        patchhere(fs, dflt);
    } else {
        for (i = 0; i < s->ncase; i++) {
            tkc_Case *cs = &s->cases[i];
            tkc_Bind *bs[64];
            uint32_t nb = patbinds(&cs->pats[0], bs), na = fs->nactive;
            int cbase = fs->freereg;
            JL body = NOJUMP, next = NOJUMP;
            Block cb;
            for (j = 0; j < nb; j++) {
                int r = fs->freereg;
                reserve(fs, 1);
                if (bs[j]->local)
                    bs[j]->local->reg = (int16_t)r;
            }
            for (j = 0; j + 1 < cs->npat; j++)
                pattest(fs, &cs->pats[j], subj, tag, 1, &body);
            pattest(fs, &cs->pats[cs->npat - 1], subj, tag, 0, &next);
            patchhere(fs, body);
            for (j = 0; j < nb; j++)
                if (bs[j]->local)
                    addactive(fs, bs[j]->local, bs[j]->local->reg);
            if (cs->where) {
                setline(fs, cs->where->pos);
                cond(fs, cs->where, 0, &next);
            }
            enterblock(fs, &cb, 0);
            block(fs, cs->body);
            leaveblock(fs);
            endscope(fs, na, cbase, 1);
            if ((i + 1 < s->ncase || s->dflt) && !lastexits(cs->body))
                end = concatjumps(fs, end, jump(fs));
            patchhere(fs, next);
        }
    }
    if (s->dflt) {
        Block db;
        enterblock(fs, &db, 0);
        block(fs, s->dflt);
        leaveblock(fs);
    }
    fs->bl = b.prev;
    patchhere(fs, concatjumps(fs, end, b.breaks));
    endscope(fs, activeat(fs, base), base, 1);
}

static TKC_NOINLINE void dostmt(FS *fs, tkc_SDo *s)
{
    int base = fs->freereg;
    uint32_t i, trypc;
    JL done, fail;
    Block b;
    int catchall = 0;
    if (s->ncatch == 0) {
        enterblock(fs, &b, 0);
        block(fs, s->body);
        leaveblock(fs);
        return;
    }
    setline(fs, s->h.pos);
    reserve(fs, 1);
    fs->hastry = 1;
    trypc = emitad(fs, TK_OP_TRY, base, 0);
    fs->trydepth++;
    enterblock(fs, &b, 0);
    block(fs, s->body);
    leaveblock(fs);
    fs->trydepth--;
    emitabc(fs, TK_OP_ENDTRY, 0, 0, 0);
    done = jump(fs);
    fail = addjump(fs, NOJUMP, trypc);
    patchhere(fs, fail);
    /* The error value is in R(base); each catch tests it in turn. */
    for (i = 0; i < s->ncatch && !catchall; i++) {
        tkc_Catch *c = &s->catches[i];
        JL next = NOJUMP;
        setline(fs, c->pos);
        if (c->type) {
            tkc_EType *t = (tkc_EType *)(void *)c->type;
            int r = fs->freereg;
            if (t->h.op == 0) {
                int tr = exprany(fs, t->path);
                r = fs->freereg;
                reserve(fs, 1);
                emitabc(fs, TK_OP_ISA, r, base, tr);
            } else {
                reserve(fs, 1);
                emitabc(fs, TK_OP_ISTYPE, r, base, t->h.op - 1);
            }
            next = addjump(fs, NOJUMP, emitad(fs, TK_OP_JF, r, 0));
            fs->freereg = base + 1;
        } else {
            catchall = 1;
        }
        enterblock(fs, &b, 0);
        if (c->bind.local)
            declare(fs, c->bind.local, base);
        block(fs, c->body);
        leaveblock(fs);
        if (!catchall) {
            done = concatjumps(fs, done, jump(fs));
            patchhere(fs, next);
        }
    }
    if (!catchall)
        emitabc(fs, TK_OP_THROW, base, 0, 0);
    patchhere(fs, done);
    fs->freereg = base;
}

static TKC_NOINLINE void funcstmt(FS *fs, tkc_SFunc *s)
{
    int base = fs->freereg;
    setline(fs, s->h.pos);
    if (s->npath == 1) {
        tkc_Local *l = s->b.local;
        uint32_t idx;
        int reg;
        if (!(l->flags & TKC_LF_MODULE) || fs->prev != NULL || fs->inl != NULL) {
            /* A local function is in scope in its own body. Module
               functions have their registers already. */
            reg = fs->freereg;
            reserve(fs, 1);
            addactive(fs, l, reg);
        }
        reg = l->reg;
        idx = function(fs, s->f);
        emitad(fs, TK_OP_CLOSURE, reg, (int)idx);
        return;
    }
    {
        tkc_EField *t = (tkc_EField *)(void *)s->target;
        int o = exprany(fs, t->obj), r = fs->freereg;
        uint32_t idx;
        reserve(fs, 1);
        idx = function(fs, s->f);
        emitad(fs, TK_OP_CLOSURE, r, (int)idx);
        setline(fs, s->h.pos);
        setfield(fs, r, o, t->name);
        fs->freereg = base;
    }
}

/* Metatable fields a class takes from its parent when it does not declare
   them (docs/language/types.md): those of docs/internals/tables.md but __index. */
static const char *const metanames[] = {
    "__newindex", "__call", "__concat", "__unm", "__add", "__sub", "__mul", "__div", "__idiv",
    "__mod", "__pow", "__len", "__eq", "__lt", "__le", "__iter", "__tostring", "__mode",
    "__metatable", "__name", "__deinit"
};

/* The metatable field an instance method also fills (docs/language/types.md). */
static const char *metafield(const tkc_Member *m)
{
    if (m->kind != TKC_MFUNC || (m->flags & TKC_MF_STATIC))
        return NULL;
    if (strcmp(m->name->data, "description") == 0)
        return "__tostring";
    if (strcmp(m->name->data, "callAsFunction") == 0)
        return "__call";
    if (strcmp(m->name->data, "makeIterator") == 0)
        return "__iter";
    return NULL;
}

/* Whether t declares the metatable field n itself. */
static int declares(const tkc_TypeInfo *t, const char *n)
{
    tkc_MemberLink *k;
    for (k = t->mems; k; k = k->next) {
        const tkc_Member *m = k->m;
        const char *mf = metafield(m);
        if ((m->kind == TKC_MOP || (m->kind == TKC_MPROP && (m->flags & TKC_MF_STATIC))) && strcmp(m->name->data, n) == 0)
            return 1;
        if (mf && strcmp(mf, n) == 0)
            return 1;
        if (m->kind == TKC_MSUBSCRIPT && m->f2 && strcmp(n, "__newindex") == 0)
            return 1;
        if (m->kind == TKC_MDEINIT && strcmp(n, "__deinit") == 0)
            return 1;
    }
    return 0;
}

/* Whether class t copies metatable field n from its parent: it does not
   declare it, and a known parent does, or the parent is from elsewhere. */
static int inherits(const tkc_TypeInfo *t, const char *n)
{
    const tkc_TypeInfo *a;
    if (declares(t, n))
        return 0;
    for (a = t->parent; a; a = a->parent)
        if (declares(a, n))
            return 1;
    return typeruntime(t);
}

static void addkey(FS *fs, Template *tp, tkc_Name *n)
{
    uint32_t i;
    for (i = 0; i < tp->n; i++)
        if (tp->keys[i] == n)
            return;
    stringindex(fs, n);
    memset(&tp->vals[tp->n], 0, sizeof(KVal));
    tp->vals[tp->n].kind = TK_KNIL;
    tp->keys[tp->n++] = n;
}

static void closureinto(FS *fs, tkc_Func *f, int treg, tkc_Name *n1, const char *n2)
{
    int r = fs->freereg;
    reserve(fs, 1);
    emitad(fs, TK_OP_CLOSURE, r, (int)function(fs, f));
    setfield(fs, r, treg, n1);
    if (n2)
        setfield(fs, r, treg, cname(fs, n2));
    fs->freereg = r;
}

/* class, enum and extension declarations (docs/language/types.md): the
   type table, its own metatable with the constructor and the parent, the
   members, the parent's metamethods, then the statics in order. */
static TKC_NOINLINE void typedecl(FS *fs, tkc_SType *s)
{
    tkc_TypeInfo *t = s->info;
    int ext = s->h.op == TKC_TEXTENSION, cls = s->h.op == TKC_TCLASS, base, treg, meta = -1, pr = -1;
    /* An enum's cases go in its type table only when the type can be read
       as a value: public (another module reads them), or used as one here.
       Type.case written directly is folded to its value and needs no slot. */
    int caseslots = !ext && ((s->h.flags & TKC_NF_PUBLIC) || t->escapes);
    tkc_Node *parent = (cls && (t->parent || t->parentexpr)) ? ((tkc_EType *)(void *)s->inherits[0])->path : NULL;
    uint32_t i, nk = 0;
    Template *tp;
    setline(fs, s->h.pos);
    if (ext) {
        base = fs->freereg;
        treg = exprany(fs, s->target);
    } else {
        tkc_Local *l = s->b.local;
        if (!(l->flags & TKC_LF_MODULE) || fs->prev != NULL || fs->inl != NULL) {
            treg = fs->freereg;
            reserve(fs, 1);
            addactive(fs, l, treg);
        }
        treg = l->reg;
        base = fs->freereg;
        /* The type table's template: a slot for every field it gets. */
        for (i = 0; i < s->nmem; i++)
            nk += 2;
        nk += 8 + (cls && parent ? (uint32_t)(sizeof metanames / sizeof metanames[0]) : 0);
        tp = tkc_new(fs->C, Template);
        tp->n = 0;
        tp->keys = (tkc_Name **)tkc_arena(fs->C, nk * sizeof(tkc_Name *));
        tp->vals = (KVal *)tkc_arena(fs->C, nk * sizeof(KVal));
        addkey(fs, tp, cname(fs, "__index"));
        for (i = 0; i < s->nmem; i++) {
            tkc_Member *m = &s->mems[i];
            const char *mf = metafield(m);
            switch (m->kind) {
            case TKC_MFUNC: case TKC_MOP:
                addkey(fs, tp, m->name);
                break;
            case TKC_MPROP:
                if (m->flags & TKC_MF_STATIC)
                    addkey(fs, tp, m->name);
                break;
            case TKC_MCASE:
                if (caseslots)
                    addkey(fs, tp, m->name);
                break;
            case TKC_MINIT:
                addkey(fs, tp, cname(fs, "__init"));
                break;
            case TKC_MDEINIT:
                addkey(fs, tp, cname(fs, "__deinit"));
                break;
            case TKC_MSUBSCRIPT:
                addkey(fs, tp, cname(fs, "__get"));
                if (m->f2)
                    addkey(fs, tp, cname(fs, "__newindex"));
                break;
            default:
                break;
            }
            if (mf)
                addkey(fs, tp, cname(fs, mf));
        }
        if (s->fill)
            addkey(fs, tp, cname(fs, "__fill"));
        if (t->needfields)
            addkey(fs, tp, cname(fs, "__fields"));
        if (parent) {
            addkey(fs, tp, cname(fs, "__super"));
            for (i = 0; i < sizeof metanames / sizeof metanames[0]; i++)
                if (inherits(t, metanames[i]))
                    addkey(fs, tp, cname(fs, metanames[i]));
        }
        if (s->ctor || parent) {
            /* T's own metatable: the constructor, and the parent
               (docs/language/types.md). */
            meta = fs->freereg;
            reserve(fs, 1);
            emit2(fs, TK_ABC(TK_OP_TNEW, meta, 2, 0), 0);
            emit2(fs, TK_ABC(TK_OP_TOBJ, treg, meta, 0), emptytemplate(fs));
        } else {
            /* Sized for its fields: made once, with no constant to load. */
            int lg = 0;
            while ((1u << lg) < tp->n)
                lg++;
            emit2(fs, TK_ABC(TK_OP_TNEW, treg, lg + 1, 0), 0);
        }
    }
    if (t->needfields) {
        /* __fields: the stored properties, which stores into instances
           keep out of __newindex (docs/language/types.md). */
        Template *ft = tkc_new(fs->C, Template);
        KVal fv;
        int r = fs->freereg;
        ft->n = t->nfields;
        ft->keys = (tkc_Name **)tkc_arena(fs->C, (t->nfields ? t->nfields : 1) * sizeof(tkc_Name *));
        ft->vals = (KVal *)tkc_arena(fs->C, (t->nfields ? t->nfields : 1) * sizeof(KVal));
        for (i = 0; i < t->nfields; i++) {
            ft->keys[i] = t->fields[i]->name;
            stringindex(fs, ft->keys[i]);
            memset(&ft->vals[i], 0, sizeof(KVal));
            ft->vals[i].kind = TK_KTRUE;
        }
        memset(&fv, 0, sizeof fv);
        fv.kind = TK_KTEMPLATE;
        fv.t = ft;
        reserve(fs, 1);
        loadk(fs, &fv, r);
        setfield(fs, r, treg, cname(fs, "__fields"));
        fs->freereg = r;
    }
    if (meta >= 0) {
        if (s->ctor)
            closureinto(fs, s->ctor, meta, cname(fs, "__call"), NULL);
        if (parent) {
            pr = exprany(fs, parent);
            setfield(fs, pr, meta, cname(fs, "__index"));
            setfield(fs, pr, treg, cname(fs, "__super"));
        }
    }
    if (!ext || s->index) {
        tkc_Name *idx = cname(fs, "__index");
        if (s->index && !t->hassub && pr >= 0) {
            /* A parent from elsewhere: its subscript, if it has one. */
            int r = fs->freereg;
            JL plain, done;
            reserve(fs, 1);
            getfield(fs, r, pr, cname(fs, "__get"));
            plain = addjump(fs, NOJUMP, emitad(fs, TK_OP_JNIL, r, 0));
            emitad(fs, TK_OP_CLOSURE, r, (int)function(fs, s->index));
            done = jump(fs);
            patchhere(fs, plain);
            emitabc(fs, TK_OP_MOV, r, treg, 0);
            patchhere(fs, done);
            setfield(fs, r, treg, idx);
            fs->freereg = r;
        } else if (s->index) {
            closureinto(fs, s->index, treg, idx, NULL);
        } else {
            setfield(fs, treg, treg, idx);
        }
    }
    for (i = 0; i < s->nmem; i++) {
        tkc_Member *m = &s->mems[i];
        setline(fs, m->pos);
        switch (m->kind) {
        case TKC_MFUNC: case TKC_MOP:
            closureinto(fs, m->f, treg, m->name, metafield(m));
            break;
        case TKC_MINIT:
            closureinto(fs, m->f, treg, cname(fs, "__init"), NULL);
            break;
        case TKC_MSUBSCRIPT:
            closureinto(fs, m->f, treg, cname(fs, "__get"), NULL);
            if (m->f2)
                closureinto(fs, m->f2, treg, cname(fs, "__newindex"), NULL);
            break;
        case TKC_MDEINIT:
            closureinto(fs, m->f, treg, cname(fs, "__deinit"), NULL);
            break;
        case TKC_MCASE:
            /* The case in the type table, for access through the type as a
               value (docs/language/types.md): its constructor, or its value. */
            if (!caseslots) {
                break;
            } else if (m->f) {
                closureinto(fs, m->f, treg, m->name, NULL);
            } else {
                int r = fs->freereg;
                KVal v;
                if (m->value) {
                    r = exprany(fs, m->value);
                } else {
                    memset(&v, 0, sizeof v);
                    v.kind = TK_KSTRING;
                    v.s = m->name;
                    reserve(fs, 1);
                    loadk(fs, &v, r);
                }
                setfield(fs, r, treg, m->name);
                fs->freereg = base;
            }
            break;
        default:
            break;
        }
    }
    if (s->fill)
        closureinto(fs, s->fill, treg, cname(fs, "__fill"), NULL);
    if (pr >= 0) {
        /* The parent's metamethods this class does not declare. */
        for (i = 0; i < sizeof metanames / sizeof metanames[0]; i++) {
            int r;
            if (!inherits(t, metanames[i]))
                continue;
            r = fs->freereg;
            reserve(fs, 1);
            getfield(fs, r, pr, cname(fs, metanames[i]));
            setfield(fs, r, treg, cname(fs, metanames[i]));
            fs->freereg = r;
        }
    }
    for (i = 0; i < s->nmem; i++) {
        tkc_Member *m = &s->mems[i];
        if (m->kind == TKC_MPROP && (m->flags & TKC_MF_STATIC) && m->value) {
            int r = fs->freereg;
            setline(fs, m->pos);
            r = exprany(fs, m->value);
            setfield(fs, r, treg, m->name);
            fs->freereg = base;
        }
    }
    fs->freereg = base;
}

/* The REPL's mode (docs/toolchain/repl.md): a top-level declaration's local is
   also stored in the global of its name, read as any reference reads it
   (a constant, or a box), and reported. */
static void replglobal(FS *fs, tkc_Local *l)
{
    tkc_EName e;
    int r = fs->freereg;
    if (l == NULL || !(l->flags & TKC_LF_MODULE))
        return;
    if (!(l->flags & TKC_LF_GLOBAL)) {
        memset(&e, 0, sizeof e);
        e.h.kind = TKC_ENAME;
        e.h.res = TKC_RLOCAL;
        e.h.pos = l->pos;
        e.name = l->name;
        e.local = l;
        reserve(fs, 1);
        if ((l->flags & TKC_LF_IMPORT) && l->value.import) {
            tkc_SImport *import = l->value.import;
            e.h.pos = import->h.pos;
            e.name = import->root->name;
            e.local = import->root;
            if (import->module) {
                tkc_EField field;
                memset(&field, 0, sizeof field);
                field.h.kind = TKC_EFIELD;
                field.h.pos = import->b.pos;
                field.obj = &e.h;
                field.name = import->b.name;
                exprto(fs, &field.h, r);
            } else {
                exprto(fs, &e.h, r);
            }
        } else {
            exprto(fs, &e.h, r);
        }
        setglobal(fs, l->name, r);
        fs->freereg = r;
    } else {
        setglobal(fs, l->name, l->reg);
    }
    if (fs->g->declared)
        fs->g->declared(fs->g->declaredud, l->name->data, (l->flags & (TKC_LF_TYPE | TKC_LF_IMPORT)) != 0);
}

static void replglobals(FS *fs, tkc_Node *s)
{
    uint32_t i;
    switch (s->kind) {
    case TKC_SLOCAL: {
        tkc_SLocal *x = (tkc_SLocal *)(void *)s;
        for (i = 0; i < x->nt; i++)
            replglobal(fs, x->targets[i].local);
        break;
    }
    case TKC_SFUNC:
        if (((tkc_SFunc *)(void *)s)->npath == 1)
            replglobal(fs, ((tkc_SFunc *)(void *)s)->b.local);
        break;
    case TKC_STYPE:
        if (s->op != TKC_TPROTOCOL && s->op != TKC_TEXTENSION)
            replglobal(fs, ((tkc_SType *)(void *)s)->b.local);
        break;
    case TKC_SIMPORT: {
        tkc_SImport *x = (tkc_SImport *)(void *)s;
        if (x->module) {
            char *name = (char *)tkc_arena(fs->C, x->module->len + 1);
            name[0] = '@';
            memcpy(name + 1, x->module->data, x->module->len);
            setglobal(fs, tkc_intern(fs->C, name, x->module->len + 1), x->root->reg);
            if (fs->g->declared) {
                char *selection = (char *)tkc_arena(fs->C, x->module->len + x->b.name->len + 2);
                memcpy(selection, x->module->data, x->module->len);
                selection[x->module->len] = '.';
                memcpy(selection + x->module->len + 1, x->b.name->data, x->b.name->len + 1);
                fs->g->declared(fs->g->declaredud, selection, 1);
            }
        } else
            replglobal(fs, x->b.local);
        break;
    }
    default:
        break;
    }
}

static void stmt_(FS *fs, tkc_Node *s);

static void stmt(FS *fs, tkc_Node *s)
{
    stmt_(fs, s);
    if (tkc_unlikely(fs->g->repl) && fs->prev == NULL && fs->inl == NULL)
        replglobals(fs, s);
}

static void stmt_(FS *fs, tkc_Node *s)
{
    int base = fs->freereg;
    if (fs->g->coverage && s->kind != TKC_SBLOCK) {
        setline(fs, s->pos);
        coverage(fs, 1);
    }
    switch (s->kind) {
    case TKC_SLOCAL:
        localstmt(fs, (tkc_SLocal *)(void *)s);
        return;
    case TKC_SASSIGN:
        assign(fs, (tkc_SAssign *)(void *)s);
        break;
    case TKC_SEXPR: {
        tkc_Node *e = ((tkc_SExpr *)(void *)s)->e;
        setline(fs, s->pos);
        if (iscallish(e)) {
            multi(fs, e, base, 0);
        } else if (e->kind == TKC_ECALL && ischain(e)) {
            /* a?.m(x) as a statement: no result to make nil. */
            JL exit = fs->optexit, direct = fs->optdirect;
            fs->optexit = fs->optdirect = NOJUMP;
            fs->inopt = 1;
            multi(fs, e, base, 0);
            fs->inopt = 0;
            patchhere(fs, concatjumps(fs, fs->optexit, fs->optdirect));
            fs->optexit = exit;
            fs->optdirect = direct;
        } else {
            exprnext(fs, e);
        }
        break;
    }
    case TKC_SRETURN:
        retstmt(fs, (tkc_EList *)(void *)s);
        break;
    case TKC_SBREAK: case TKC_SCONTINUE: {
        Block *b = loopblock(fs, s->kind == TKC_SBREAK);
        setline(fs, s->pos);
        if (b == NULL)
            ERR(fs, s->pos, "break outside a loop or switch");
        exitto(fs, b->trydepth, b->base);
        if (s->kind == TKC_SBREAK)
            b->breaks = concatjumps(fs, b->breaks, jump(fs));
        else
            b->continues = concatjumps(fs, b->continues, jump(fs));
        break;
    }
    case TKC_STHROW: {
        int r;
        setline(fs, s->pos);
        r = exprany(fs, ((tkc_SExpr *)(void *)s)->e);
        emitabc(fs, TK_OP_THROW, r, 0, 0);
        break;
    }
    case TKC_SIF:
        ifstmt(fs, (tkc_SIf *)(void *)s);
        break;
    case TKC_SGUARD: {
        /* The bindings stay in scope after the guard; its else block
           runs when a condition fails, and leaves (docs/language/control-flow.md). */
        tkc_SIf *x = (tkc_SIf *)(void *)s;
        JL fail = NOJUMP, ok;
        Block b;
        setline(fs, s->pos);
        conds(fs, x->conds, x->n, &fail);
        if (fail == NOJUMP)
            return;
        ok = jump(fs);
        patchhere(fs, fail);
        enterblock(fs, &b, 0);
        block(fs, x->body);
        leaveblock(fs);
        patchhere(fs, ok);
        return;
    }
    case TKC_SWHILE:
        whilestmt(fs, (tkc_SIf *)(void *)s);
        break;
    case TKC_SREPEAT:
        repeatstmt(fs, (tkc_SRepeat *)(void *)s);
        break;
    case TKC_SFOR:
        forstmt(fs, (tkc_SFor *)(void *)s);
        break;
    case TKC_SSWITCH:
        switchstmt(fs, (tkc_SSwitch *)(void *)s);
        break;
    case TKC_SDO:
        dostmt(fs, (tkc_SDo *)(void *)s);
        break;
    case TKC_SFUNC:
        funcstmt(fs, (tkc_SFunc *)(void *)s);
        return;
    case TKC_STYPE:
        if (s->op == TKC_TPROTOCOL)
            return;
        typedecl(fs, (tkc_SType *)(void *)s);
        return;
    case TKC_SIMPORT: {
        /* Named, selective and string-path imports initialize their shared
           root with require (docs/language/modules.md). */
        tkc_SImport *x = (tkc_SImport *)(void *)s;
        tkc_Local *l = x->root;
        int r = fs->freereg;
        KVal v;
        if (!x->first)
            break;
        setline(fs, s->pos);
        reserve(fs, 2);
        getglobal(fs, cname(fs, "require"), r);
        memset(&v, 0, sizeof v);
        v.kind = TK_KSTRING;
        v.s = x->path ? x->path : x->module ? x->module : x->b.name;
        if (fs->g->importpath) {
            const char *mapped = fs->g->importpath(fs->g->importpathud, v.s->data);
            if (mapped != NULL)
                v.s = tkc_intern(fs->C, mapped, strlen(mapped));
        }
        loadk(fs, &v, r + 1);
        emitabc(fs, TK_OP_CALL, r, 2, 2);
        emitabc(fs, TK_OP_MOV, l->reg, r, 0);
        break;
    }
    case TKC_SBLOCK: {
        Block b;
        enterblock(fs, &b, 0);
        block(fs, s);
        leaveblock(fs);
        break;
    }
    default:
        ERR(fs, s->pos, "unexpected statement");
    }
    fs->freereg = base;
}

static void block(FS *fs, tkc_Node *b)
{
    tkc_EList *l = (tkc_EList *)(void *)b;
    uint32_t i;
    for (i = 0; i < l->n; i++)
        stmt(fs, l->items[i]);
}

/* ---- Functions. ---- */

static int lastisreturn(const tkc_Node *body)
{
    const tkc_EList *l = (const tkc_EList *)(const void *)body;
    return l->n > 0 && l->items[l->n - 1]->kind == TKC_SRETURN;
}

/* Whether a break may be inside: one in a switch case leaves the switch. */
static int hasbreak(const tkc_Node *n)
{
    uint32_t i;
    if (n == NULL)
        return 0;
    switch (n->kind) {
    case TKC_SBREAK:
        return 1;
    case TKC_SRETURN: case TKC_STHROW: case TKC_SEXPR: case TKC_SLOCAL: case TKC_SASSIGN: case TKC_SCONTINUE:
        return 0;
    case TKC_SBLOCK: {
        const tkc_EList *l = (const tkc_EList *)(const void *)n;
        for (i = 0; i < l->n; i++)
            if (hasbreak(l->items[i]))
                return 1;
        return 0;
    }
    case TKC_SIF: {
        const tkc_SIf *x = (const tkc_SIf *)(const void *)n;
        return hasbreak(x->body) || hasbreak(x->orelse);
    }
    default:
        /* Anything else may hold one. */
        return 1;
    }
}

/* Whether a statement never goes on past its end: every way through it
   returns or throws. */
static int alwaysreturns(const tkc_Node *n)
{
    uint32_t i;
    if (n == NULL)
        return 0;
    switch (n->kind) {
    case TKC_SRETURN: case TKC_STHROW:
        return 1;
    case TKC_SBLOCK: {
        const tkc_EList *l = (const tkc_EList *)(const void *)n;
        return l->n > 0 && alwaysreturns(l->items[l->n - 1]);
    }
    case TKC_SIF: {
        const tkc_SIf *x = (const tkc_SIf *)(const void *)n;
        return alwaysreturns(x->body) && alwaysreturns(x->orelse);
    }
    case TKC_SSWITCH: {
        const tkc_SSwitch *x = (const tkc_SSwitch *)(const void *)n;
        for (i = 0; i < x->ncase; i++)
            if (!alwaysreturns(x->cases[i].body) || hasbreak(x->cases[i].body))
                return 0;
        return alwaysreturns(x->dflt) && !hasbreak(x->dflt);
    }
    default:
        return 0;
    }
}

/* Upvalue descriptors and the index map: let constants are folded, so they
   are not captured. */
static void upvalues(FS *fs, uint8_t *info)
{
    tkc_Func *f = fs->f;
    uint32_t i;
    int n = 0;
    fs->upmap = (int16_t *)tkc_arena(fs->C, (f->nupvals ? f->nupvals : 1) * sizeof(int16_t));
    for (i = 0; i < f->nupvals; i++) {
        tkc_Local *l = f->upvals[i];
        if (l->flags & TKC_LF_CONST) {
            fs->upmap[i] = -1;
            continue;
        }
        fs->upmap[i] = (int16_t)n;
        {
            int32_t v = lookupvar(fs->prev, l);
            tki_assert_c(v != NOVAR);
            if (v >= 0) {
                info[2 * n] = tkc_boxed(l) ? TK_UPREF : TK_UPVAL;
                info[2 * n + 1] = (uint8_t)v;
            } else {
                info[2 * n] = TK_UPUP;
                info[2 * n + 1] = (uint8_t)VUP(v);
            }
        }
        n++;
    }
    fs->nupvals = (uint8_t)n;
}

static void writek(FS *fs, tkc_Buf *b, const KVal *v)
{
    tkc_C *C = fs->C;
    uint64_t bits;
    putbyte(C, b, v->kind);
    switch (v->kind) {
    case TK_KNUMBER:
        memcpy(&bits, &v->n, 8);
        putu64(C, b, bits);
        break;
    case TK_KINTEGER:
        putu64(C, b, (uint64_t)v->i);
        break;
    case TK_KSTRING:
        tkc_bufvarint(C, b, v->s->sidx - 1);
        break;
    case TK_KVECTOR: {
        int j;
        uint32_t w;
        for (j = 0; j < 3; j++) {
            uint8_t tmp[4];
            memcpy(&w, &v->u.v[j], 4);
            tmp[0] = (uint8_t)w;
            tmp[1] = (uint8_t)(w >> 8);
            tmp[2] = (uint8_t)(w >> 16);
            tmp[3] = (uint8_t)(w >> 24);
            tkc_bufput(C, b, tmp, 4);
        }
        break;
    }
    case TK_KIMPORT: {
        int j;
        tkc_bufvarint(C, b, v->npath);
        for (j = 0; j < v->npath; j++)
            tkc_bufvarint(C, b, v->u.path[j]->sidx - 1);
        break;
    }
    case TK_KJUMPS: {
        uint32_t i;
        tkc_bufvarint(C, b, v->jm->n);
        for (i = 0; i < v->jm->n; i++) {
            int32_t off = (int32_t)v->jm->target[i] - (int32_t)(v->jm->pc + 1);
            writek(fs, b, &v->jm->keys[i]);
            tkc_bufvarint(C, b, ((uint32_t)off << 1) ^ (uint32_t)(off >> 31));
        }
        break;
    }
    case TK_KTEMPLATE: {
        uint32_t i;
        tkc_bufvarint(C, b, v->t->n);
        for (i = 0; i < v->t->n; i++) {
            tkc_bufvarint(C, b, v->t->keys[i]->sidx - 1);
            writek(fs, b, &v->t->vals[i]);
        }
        break;
    }
    default:
        break;
    }
}

/* Serializes a finished function (docs/internals/bytecode-format.md) and returns its index. */
/* A function a call can bind by label: a parameter with a default value
   is followed by a labeled one (docs/language/functions.md#argument-labels).
   Its name then lists its labels, Swift's way: text(_:style:width:). */
static tkc_Name *labelname(FS *fs, const tkc_Func *f)
{
    uint32_t i, n, pfx;
    int def = 0, named = 0;
    char *buf;
    if (f->name == NULL || (f->flags & (TKC_FF_VARARG | TKC_FF_PACK | TKC_FF_CLOSURE)))
        return NULL;
    pfx = fs->g->strip ? 0 : (uint32_t)f->name->len;
    n = pfx + 2;
    for (i = 0; i < f->nparams; i++) {
        const tkc_Param *pa = &f->params[i];
        if (def && pa->label)
            named = 1;
        if (pa->def || (pa->flags & TKC_PF_DEFAULT))
            def = 1;
        n += (pa->label ? (uint32_t)pa->label->len : 1) + 1;
    }
    if (!named)
        return NULL;
    buf = (char *)tkc_arena(fs->C, n);
    if (pfx)
        memcpy(buf, f->name->data, pfx);
    n = pfx;
    buf[n++] = '(';
    for (i = 0; i < f->nparams; i++) {
        const tkc_Name *l = f->params[i].label;
        if (l) {
            memcpy(buf + n, l->data, l->len);
            n += (uint32_t)l->len;
        } else {
            buf[n++] = '_';
        }
        buf[n++] = ':';
    }
    buf[n++] = ')';
    return tkc_intern(fs->C, buf, n);
}

static uint32_t writeproto(FS *fs, const uint8_t *upinfo)
{
    tkc_Gen *g = fs->g;
    tkc_C *C = fs->C;
    tkc_Buf *b = &g->protos;
    uint32_t i, j, line, col, prev;
    uint8_t flags = 0;
    tkc_Func *f = fs->f;
    tkc_Name *name = labelname(fs, f);
    if (name)
        flags |= TK_PF_NAMED;
    else if (!g->strip)
        name = f->name;
    if (fs->nsites)
        flags |= TK_PF_LABELS;
    if (f->flags & (TKC_FF_VARARG | TKC_FF_PACK))
        flags |= TK_PF_VARARG;
    if (fs->hastry)
        flags |= TK_PF_HASTRY;
    if (f->flags & TKC_FF_ASYNC)
        flags |= TK_PF_ASYNC;
    if (fs->prev == NULL && fs->exports)
        flags |= TK_PF_EXPORTS;
    if (!g->strip && g->debuglevel >= 2)
        flags |= TK_PF_DEBUG;
    putbyte(C, b, fs->maxregs);
    /* A named variadic parameter is packed from the varargs, not passed. */
    putbyte(C, b, f->nparams - ((f->flags & TKC_FF_PACK) ? 1 : 0));
    putbyte(C, b, flags);
    putbyte(C, b, fs->nupvals);
    tkc_bufput(C, b, upinfo, 2 * (size_t)fs->nupvals);
    tkc_bufvarint(C, b, fs->ncode);
    for (i = 0; i < fs->ncode; i++) {
        uint8_t w[4];
        uint32_t x = fs->code[i];
        w[0] = (uint8_t)x;
        w[1] = (uint8_t)(x >> 8);
        w[2] = (uint8_t)(x >> 16);
        w[3] = (uint8_t)(x >> 24);
        tkc_bufput(C, b, w, 4);
    }
    tkc_bufvarint(C, b, fs->nk);
    for (i = 0; i < fs->nk; i++)
        writek(fs, b, &fs->k[i]);
    tkc_bufvarint(C, b, fs->nchild);
    for (i = 0; i < fs->nchild; i++)
        tkc_bufvarint(C, b, fs->child[i]);
    if (flags & TK_PF_LABELS) {
        /* Call labels (docs/internals/bytecode-format.md). */
        tkc_bufvarint(C, b, fs->nsites);
        prev = 0;
        for (i = 0; i < fs->nsites; i++) {
            const CallSite *st = &fs->sites[i];
            uint32_t n = 0;
            for (j = 0; j < st->c->n; j++)
                if (st->c->labels[j])
                    n = j + 1;
            tkc_bufvarint(C, b, st->pc - prev);
            tkc_bufvarint(C, b, n << 1 | (st->skip != 0));
            for (j = 0; j < n; j++) {
                tkc_Name *l = st->c->labels[j];
                if (l)
                    stringindex(fs, l);
                tkc_bufvarint(C, b, l ? l->sidx : 0);
            }
            prev = st->pc;
        }
    }
    if (name)
        stringindex(fs, name);
    tkc_bufvarint(C, b, name ? name->sidx : 0);
    if (g->strip) {
        tkc_bufvarint(C, b, 0); /* linedefined */
        tkc_bufvarint(C, b, 0); /* nlineinfo */
    } else {
        tkc_where(C, f->pos, &line, &col);
        tkc_bufvarint(C, b, line);
        /* Line deltas per instruction, zigzag; 0xFF escapes to a varint. The
           loader gives the second word of an instruction its first's line. */
        {
            static const uint8_t oplen[TK_NOPCODES] = {
#define TK_OPLEN(name, words) words,
                TK_OPCODES(TK_OPLEN)
#undef TK_OPLEN
            };
            tkc_Buf *dp = &g->lines;
#define d (*dp)
            d.n = 0;
            prev = line;
            for (i = 0; i < fs->ncode; i += oplen[TK_OP(fs->code[i])]) {
                int32_t delta = (int32_t)fs->lines[i] - (int32_t)prev;
                uint32_t z = ((uint32_t)delta << 1) ^ (uint32_t)(delta >> 31);
                if (z < 0xFF) {
                    putbyte(C, &d, (int)z);
                } else {
                    putbyte(C, &d, 0xFF);
                    tkc_bufvarint(C, &d, z);
                }
                prev = fs->lines[i];
            }
            tkc_bufvarint(C, b, (uint32_t)d.n);
            tkc_bufput(C, b, d.p, d.n);
#undef d
        }
    }
    /* Debug level 2: the locals by start, then a name per upvalue. */
    if (!(flags & TK_PF_DEBUG))
        return g->nprotos++;
    tkc_bufvarint(C, b, fs->nlocs);
    for (i = 0; i < fs->nlocs; i++) {
        LocRec *r = &fs->locs[i];
        if (r->end == NOEND)
            r->end = fs->ncode;
        stringindex(fs, r->name);
        tkc_bufvarint(C, b, r->name->sidx);
        tkc_bufvarint(C, b, (uint32_t)r->reg);
        tkc_bufvarint(C, b, r->start);
        tkc_bufvarint(C, b, r->end - r->start);
    }
    tkc_bufvarint(C, b, fs->nupvals);
    for (i = 0; i < f->nupvals; i++) {
        if (fs->upmap[i] < 0)
            continue;
        if (f->upvals[i]->name)
            stringindex(fs, f->upvals[i]->name);
        tkc_bufvarint(C, b, f->upvals[i]->name ? f->upvals[i]->name->sidx : 0);
    }
    return g->nprotos++;
}

static void freefs(FS *fs)
{
    tkc_C *C = fs->C;
    fs->g->cur = fs->prev;
    tkc_realloc(C, fs->code, fs->codecap * sizeof(uint32_t), 0);
    tkc_realloc(C, fs->lines, fs->linescap * sizeof(uint32_t), 0);
    tkc_realloc(C, fs->k, fs->kcap * sizeof(KVal), 0);
    tkc_realloc(C, fs->khash, fs->khcap * sizeof(uint32_t), 0);
    tkc_realloc(C, fs->child, fs->childcap * sizeof(uint32_t), 0);
    tkc_realloc(C, fs->jumps, fs->jumpcap * sizeof(Jump), 0);
    tkc_realloc(C, fs->active, fs->activecap * sizeof(tkc_Local *), 0);
    tkc_realloc(C, fs->sealed, fs->sealedcap * sizeof(tkc_Local *), 0);
    tkc_realloc(C, fs->locs, fs->loccap * sizeof(LocRec), 0);
    tkc_realloc(C, fs->sites, fs->sitecap * sizeof(CallSite), 0);
    {
        FS *prev = fs->prev;
        tkc_Gen *g = fs->g;
        memset(fs, 0, sizeof *fs);
        fs->prev = prev;
        fs->g = g;
    }
}

void tkc_genfree(tkc_C *C, tkc_Gen *g)
{
    while (g->cur)
        freefs((FS *)g->cur);
    if (g->lines.p)
        tkc_realloc(C, g->lines.p, g->lines.cap, 0);
    g->lines.p = NULL;
}

static void addchild(FS *fs, uint32_t idx)
{
    if (fs->nchild >= TK_MAXD)
        tkc_error(fs->C, fs->f->pos, "too many nested functions");
    if (fs->nchild == fs->childcap)
        fs->child = (uint32_t *)grow(fs, fs->child, &fs->childcap, fs->nchild + 1, sizeof(uint32_t));
    fs->child[fs->nchild++] = idx;
}

/* Registers for the main chunk's module locals, in declaration order
   (docs/language/variables.md). */
static void modulelocals(FS *fs)
{
    tkc_EList *body = (tkc_EList *)(void *)fs->f->body;
    uint32_t i, j;
    int early = 0, first = fs->freereg;
    for (i = 0; i < body->n; i++) {
        tkc_Node *s = body->items[i];
        tkc_Local *ls[64];
        uint32_t n = 0;
        if (s->kind == TKC_SLOCAL) {
            tkc_SLocal *x = (tkc_SLocal *)(void *)s;
            for (j = 0; j < x->nt; j++) {
                tkc_Local *l = x->targets[j].local;
                if (l && (l->flags & TKC_LF_MODULE) && !(l->flags & TKC_LF_CONST)) {
                    early |= (l->flags & TKC_LF_EARLY) != 0;
                    addactive(fs, l, fs->freereg);
                    reserve(fs, 1);
                }
            }
        } else if (s->kind == TKC_SFUNC && ((tkc_SFunc *)(void *)s)->npath == 1) {
            ls[n++] = ((tkc_SFunc *)(void *)s)->b.local;
        } else if (s->kind == TKC_STYPE && s->op != TKC_TPROTOCOL && s->op != TKC_TEXTENSION) {
            ls[n++] = ((tkc_SType *)(void *)s)->b.local;
        } else if (s->kind == TKC_SIMPORT) {
            tkc_SImport *x = (tkc_SImport *)(void *)s;
            if (x->first)
                ls[n++] = x->root;
        }
        for (j = 0; j < n; j++) {
            early |= (ls[j]->flags & TKC_LF_EARLY) != 0;
            addactive(fs, ls[j], fs->freereg);
            reserve(fs, 1);
        }
    }
    /* A function may read one before its declaration runs: it must be
       nil, not a stale register. */
    if (early && fs->freereg > first)
        emitabc(fs, TK_OP_KNIL, first, fs->freereg - first - 1, 0);
}

static uint32_t function(FS *parent, tkc_Func *f)
{
    /* In the arena, so tkc_genfree can still reach it after an error. */
    FS *fsp = tkc_new(parent->C, FS);
#define fs (*fsp)
    /* Two bytes per upvalue, in the arena beside upmap: on the stack it
       would cost every level of nested functions. */
    uint8_t *upinfo = (uint8_t *)tkc_arena(parent->C, 2 * (size_t)(f->nupvals ? f->nupvals : 1));
    uint32_t i, idx;
    memset(fsp, 0, sizeof *fsp);
    fs.prev = parent;
    fs.g = parent ? parent->g : NULL;
    fsp->C = parent->C;
    fs.f = f;
    fs.tryqfail = NOJUMP;
    fsp->g->cur = fsp;
    setline(&fs, f->pos);
    upvalues(&fs, upinfo);
    for (i = 0; i < f->nparams; i++) {
        reserve(&fs, 1);
        declare(&fs, f->params[i].b.local, (int)i);
    }
    /* A named variadic parameter is the last one: its register gets a table
       of the varargs (docs/language/functions.md). */
    if (f->flags & TKC_FF_PACK)
        emitabc(&fs, TK_OP_VARPACK, (int)f->nparams - 1, 0, 0);
    /* Default values: one nil test each (docs/language/functions.md). */
    for (i = 0; i < f->nparams; i++) {
        tkc_Param *pa = &f->params[i];
        if (pa->def && pa->def->kind != TKC_ENIL) {
            JL skip = addjump(&fs, NOJUMP, emitad(&fs, TK_OP_JNNIL, (int)i, 0));
            exprto(&fs, pa->def, (int)i);
            patchhere(&fs, skip);
        }
    }
    block(&fs, f->body);
    /* No return after a body every way through returns from. */
    if (!lastisreturn(f->body) && !alwaysreturns(f->body)) {
        setline(&fs, f->pos);
        emitabc(&fs, TK_OP_RET, 0, 1, 0);
    }
    if (fs.maxregs < 1)
        fs.maxregs = 1;
    idx = writeproto(&fs, upinfo);
    freefs(&fs);
    addchild(parent, idx);
    return parent->nchild - 1;
#undef fs
}

/* Generates every function of a resolved chunk into g (docs/internals/bytecode-format.md) and
   returns the main prototype's index. */
/* The locals a module-level declaration makes public, into ls. */
static uint32_t publicof(tkc_Node *s, tkc_Local **ls, uint32_t cap)
{
    uint32_t j, m = 0;
    if (!(s->flags & TKC_NF_PUBLIC))
        return 0;
    if (s->kind == TKC_SLOCAL) {
        tkc_SLocal *x = (tkc_SLocal *)(void *)s;
        for (j = 0; j < x->nt && m < cap; j++)
            if (x->targets[j].local)
                ls[m++] = x->targets[j].local;
    } else if (s->kind == TKC_SFUNC) {
        ls[m++] = ((tkc_SFunc *)(void *)s)->b.local;
    } else if (s->kind == TKC_STYPE && s->op != TKC_TPROTOCOL && s->op != TKC_TEXTENSION) {
        ls[m++] = ((tkc_SType *)(void *)s)->b.local;
    }
    return m;
}

/* The public names of a module, its table (docs/language/modules.md): made once,
   when the module has run, and returned. Returns 0 when it declares
   none. */
static int exports(FS *fs)
{
    tkc_EList *body = (tkc_EList *)(void *)fs->f->body;
    tkc_Local *ls[64];
    Template *tp;
    KVal tv;
    uint32_t i, j, n = 0, m, k;
    int t;
    for (i = 0; i < body->n; i++)
        n += publicof(body->items[i], ls, 64);
    if (n == 0)
        return 0;
    fs->exports = 1;
    tp = tkc_new(fs->C, Template);
    tp->n = 0;
    tp->keys = (tkc_Name **)tkc_arena(fs->C, n * sizeof(tkc_Name *));
    tp->vals = (KVal *)tkc_arena(fs->C, n * sizeof(KVal));
    for (i = 0; i < body->n; i++) {
        m = publicof(body->items[i], ls, 64);
        for (j = 0; j < m; j++) {
            KVal *v = &tp->vals[tp->n];
            tp->keys[tp->n++] = ls[j]->name;
            stringindex(fs, ls[j]->name);
            memset(v, 0, sizeof(KVal));
            v->kind = TK_KNIL;
            if ((ls[j]->flags & TKC_LF_CONST) && constant(fs, ls[j]->value.konst, v) && v->kind == TK_KSTRING)
                stringindex(fs, v->s);
        }
    }
    memset(&tv, 0, sizeof tv);
    tv.kind = TK_KTEMPLATE;
    tv.t = tp;
    k = addk(fs, &tv);
    if (k > TK_MAXD)
        ERR(fs, fs->f->pos, "too many constants in one function");
    t = fs->freereg;
    reserve(fs, 1);
    emitad(fs, TK_OP_TCLONE, t, (int)k);
    for (i = 0; i < body->n; i++) {
        m = publicof(body->items[i], ls, 64);
        for (j = 0; j < m; j++)
            if (!(ls[j]->flags & TKC_LF_CONST))
                setfield(fs, ls[j]->reg, t, ls[j]->name);
    }
    emitabc(fs, TK_OP_RET, t, 2, 0);
    return 1;
}

uint32_t tkc_codegen(tkc_C *C, tkc_Gen *g, tkc_Func *main)
{
    FS *fsp = tkc_new(C, FS);
#define fs (*fsp)
    uint32_t idx;
    memset(fsp, 0, sizeof *fsp);
    fs.g = g;
    fs.C = C;
    fs.f = main;
    fs.tryqfail = NOJUMP;
    fs.upmap = NULL;
    g->cur = fsp;
    setline(&fs, main->pos);
    modulelocals(&fs);
    block(&fs, main->body);
    if (!lastisreturn(main->body) && !alwaysreturns(main->body)) {
        sealmodule(&fs);
        if (!exports(&fs))
            emitabc(&fs, TK_OP_RET, 0, 1, 0);
    }
    if (fs.maxregs < 1)
        fs.maxregs = 1;
    idx = writeproto(&fs, NULL);
    freefs(&fs);
    return idx;
#undef fs
}

#endif
