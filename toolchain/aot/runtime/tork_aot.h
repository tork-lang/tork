/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork AOT runtime support header (Tork -> TIR -> C99).
** Included by generated AOT C99 modules and linked with libtork_aot.a + libtork.a.
*/
#ifndef TORK_AOT_H
#define TORK_AOT_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "tork.h"
#include "tork_lib.h"

#ifdef TORK_AOT_INLINE_VM
#include "tk_func.h"
#include "tk_gc.h"
#include "tk_mem.h"
#include "tk_state.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Static module metadata emitted by emit_c99.c ---- */

typedef struct tka_StrDesc {
    const char *data;
    uint32_t len;
} tka_StrDesc;

enum {
    TKA_KNIL = 0,
    TKA_KFALSE,
    TKA_KTRUE,
    TKA_KNUMBER,
    TKA_KINTEGER,
    TKA_KVECTOR,
    TKA_KSTRING,
    TKA_KTEMPLATE,
    TKA_KIMPORT,
    TKA_KJUMPS
};

typedef struct tka_SimpleKDesc {
    uint8_t kind;
    uint64_t num_bits;
    int64_t i64;
    uint32_t vec_bits[3];
    uint32_t str_idx;
} tka_SimpleKDesc;

typedef struct tka_TmplFieldDesc {
    uint32_t key_str;
    tka_SimpleKDesc val;
} tka_TmplFieldDesc;

typedef struct tka_JumpEntryDesc {
    tka_SimpleKDesc key;
    int32_t target_bb;
} tka_JumpEntryDesc;

typedef struct tka_KDesc {
    uint8_t kind;
    uint64_t num_bits;
    int64_t i64;
    uint32_t vec_bits[3];
    uint32_t str_idx;
    const tka_TmplFieldDesc *tmpl_fields;
    uint32_t tmpl_nfields;
    uint32_t imp_names[3];
    uint8_t imp_n;
    const tka_JumpEntryDesc *jump_entries;
    uint32_t jump_nentries;
} tka_KDesc;

typedef struct tka_CallLabelDesc {
    uint8_t has_recv;
    uint8_t nlabels;
    const uint32_t *labels; /* string index + 1 (0 = unlabeled) */
} tka_CallLabelDesc;

typedef struct tka_UpvalDesc {
    uint8_t kind; /* 0=UPREF, 1=UPVAL, 2=UPUP */
    uint8_t idx;
} tka_UpvalDesc;

typedef struct tka_ProtoDesc {
    const char *name; /* includes "(label:_:)" suffix when TK_PF_NAMED, or NULL */
    tk_CFunction entry;
    tk_Continuation cont;
    uint8_t maxregs;
    uint8_t nparams;
    uint8_t flags;
    uint8_t nupvals;
    uint32_t linedefined;
    uint32_t ncaches;
    int32_t ctor_tmpl_k;
    const tka_UpvalDesc *upvals;
    const tka_KDesc *consts;
    uint32_t nconsts;
    const uint32_t *children;
    uint32_t nchildren;
    const tka_CallLabelDesc *call_labels;
    uint32_t ncall_labels;
} tka_ProtoDesc;

typedef struct tka_ModuleDesc {
    const char *chunkname;
    const tka_StrDesc *strings;
    uint32_t nstrings;
    const tka_ProtoDesc *protos;
    uint32_t nprotos;
    uint32_t main_proto;
} tka_ModuleDesc;

/* ---- Per-state module runtime state (anchored in registry) ---- */

typedef struct tka_ProtoState tka_ProtoState;
typedef struct tka_ModState tka_ModState;

#ifdef TORK_AOT_INLINE_VM

struct tka_ProtoState {
    const tka_ProtoDesc *desc;
    tka_ModState *mod;
    tk_Value *k;
    uint32_t nk;
    uint16_t *caches;
    uint32_t ncaches;
    tki_Import *imports;
    uint32_t nimports;
    tki_JumpMap **jumps;
    uint32_t njumps;
};

struct tka_ModState {
    const tka_ModuleDesc *desc;
    tki_String **strings;
    uint32_t nstrings;
    tka_ProtoState *protos;
    uint32_t nprotos;
    uint64_t struct_mt_mask;
    const tki_Obj *std_str_format;
};

typedef struct tka_TryCtx {
    int state;        /* yield resume state (when !is_catch) or catch target bb (when is_catch) */
    int status;       /* continuation status (TK_OK or error status) */
    int is_catch;     /* 1 when re-entering at catch block bb_id = state */
    int handler_bb;   /* currently active TRY catch block (-1 = none) */
    uint8_t try_reg;  /* register to receive caught error */
    int result;       /* return value from body (-1 = yield, >=0 = nret) */
} tka_TryCtx;

typedef int (*tka_TryBodyFn)(tk_State *L, tka_ProtoState *ps, tka_TryCtx *ctx);

/* ---- Module initialization & entrypoints ---- */

int tka_init_module(tk_State *L, const tka_ModuleDesc *desc);
int tka_init_module_env(tk_State *L, const tka_ModuleDesc *desc, int env_idx);
void tka_openrequire(tk_State *L);
int tka_run_protected(tk_State *L, tka_TryBodyFn body, tka_ProtoState *ps,
                      int init_state, int init_status, uint32_t frame_top);

/* ---- Out-of-line runtime helpers (tork_aot_rt.c) ---- */

TKI_COLD tk_Value *tka_enter(tk_State *L, uint8_t nparams, uint8_t maxregs, int is_vararg, uint32_t linedef, uint32_t npath);
int tka_return(tk_State *L, uint8_t a, uint8_t b, int close_uv);
void tka_closure(tk_State *L, tka_ProtoState *ps, uint32_t child_idx, uint8_t a);
void tka_gget(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx, uint32_t cslot);
void tka_gset(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx, uint32_t cslot);
void tka_gpath(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx);
void tka_tnew(tk_State *L, uint8_t a, uint8_t b, uint8_t c, uint32_t narr);
void tka_tclone(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx, int readonly);
void tka_tobj(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint8_t c, uint32_t kidx);
TKI_COLD void tka_tget_slow(tk_State *L, uint8_t a, uint8_t b, uint8_t c);
TKI_COLD void tka_tset_slow(tk_State *L, uint8_t a, uint8_t b, uint8_t c);
TKI_COLD void tka_tgetn_slow(tk_State *L, uint8_t a, uint8_t b, uint8_t c);
TKI_COLD tk_Value tka_val_tgetn_slow(tk_State *L, const tk_Value *rb, uint32_t c);
TKI_COLD void tka_tsetn_slow(tk_State *L, uint8_t a, uint8_t b, uint8_t c);
TKI_COLD void tka_tgetf_slow(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint32_t kidx, uint32_t cslot);
TKI_COLD void tka_tsetf_slow(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint32_t kidx, uint32_t cslot);
void tka_tfill(tk_State *L, uint8_t a, uint8_t b, uint8_t c, uint32_t start, uint32_t frame_top);
void tka_self(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint32_t kidx, uint32_t cslot);
int tka_builtin(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint8_t c, uint32_t word1);
int tka_call(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint8_t c,
             int32_t label_idx, int in_try, uint8_t try_reg, uint32_t frame_top);
void tka_vararg(tk_State *L, uint8_t a, uint8_t b, uint32_t npath);
void tka_varpack(tk_State *L, uint8_t a, uint32_t npath);
TKI_COLD void tka_arith_slow(tk_State *L, uint8_t a, const tk_Value *rb, const tk_Value *rc, int event);
TKI_COLD int tka_eq_slow(tk_State *L, const tk_Value *ra, const tk_Value *rb);
TKI_COLD int tka_lt_slow(tk_State *L, const tk_Value *ra, const tk_Value *rb);
TKI_COLD int tka_le_slow(tk_State *L, const tk_Value *ra, const tk_Value *rb);
TKI_COLD void tka_len_slow(tk_State *L, uint8_t a, uint8_t b);
void tka_cat(tk_State *L, uint8_t a, uint8_t b, uint8_t c, uint32_t frame_top);
void tka_icat(tk_State *L, uint8_t a, uint8_t b, uint8_t c, uint32_t frame_top);
TKI_COLD void tka_unwrap_err(tk_State *L);
int32_t tka_jtable(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx);
int tka_nforprep(tk_State *L, uint8_t a, int excl);
int tka_rforprep(tk_State *L, uint8_t a, int excl);
void tka_aforprep(tk_State *L, uint8_t a, int is_enum);
TKI_COLD int tka_aforloop_slow(tk_State *L, uint8_t a, int is_enum, uint32_t frame_top);
TKI_COLD void tka_path_box(tk_State *L, tk_Value *s, const tk_Value *v);
TKI_COLD void tka_path_put_slow(tk_State *L, uint32_t site);
void tka_gforprep(tk_State *L, uint8_t a);
int tka_gforloop(tk_State *L, uint8_t a, uint32_t frame_top);
TKI_COLD void tka_throw(tk_State *L, uint8_t a, uint32_t frame_top);
TKI_COLD int tka_interrupt_slow(tk_State *L);
TKI_COLD void tka_stack_overflow(tk_State *L, uint32_t line);
TKI_COLD void tka_divzero_err(tk_State *L);
TKI_COLD void tka_intoverflow_err(tk_State *L);

/* ---- Unboxed scalar, Vector, Int, Math & fast-index helpers ---- */

#ifndef TKA_VEC3_DEFINED
#define TKA_VEC3_DEFINED
typedef struct tka_Vec3 {
    float x, y, z;
} tka_Vec3;
#endif

static inline tka_Vec3 tka_v3_make(float x, float y, float z)
{
    tka_Vec3 v; v.x = x; v.y = y; v.z = z; return v;
}
static inline tka_Vec3 tka_v3_from(const tk_Value *v)
{
    return tka_v3_make(v->u.vec[0], v->u.vec[1], v->x.vz);
}
static inline void tka_v3_box(tk_Value *dst, tka_Vec3 v)
{
    tki_setvec(dst, v.x, v.y, v.z);
}
static inline tka_Vec3 tka_v3_add(tka_Vec3 a, tka_Vec3 b) { return tka_v3_make(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline tka_Vec3 tka_v3_sub(tka_Vec3 a, tka_Vec3 b) { return tka_v3_make(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline tka_Vec3 tka_v3_mul(tka_Vec3 a, tka_Vec3 b) { return tka_v3_make(a.x * b.x, a.y * b.y, a.z * b.z); }
static inline tka_Vec3 tka_v3_div(tka_Vec3 a, tka_Vec3 b) { return tka_v3_make(a.x / b.x, a.y / b.y, a.z / b.z); }
static inline tka_Vec3 tka_v3_idiv(tka_Vec3 a, tka_Vec3 b) {
    return tka_v3_make((float)floor((double)a.x / (double)b.x),
                       (float)floor((double)a.y / (double)b.y),
                       (float)floor((double)a.z / (double)b.z));
}
static inline tka_Vec3 tka_v3_neg(tka_Vec3 a) { return tka_v3_make(-a.x, -a.y, -a.z); }
static inline tka_Vec3 tka_v3_muls(tka_Vec3 a, double s) { float f = (float)s; return tka_v3_make(a.x * f, a.y * f, a.z * f); }
static inline tka_Vec3 tka_v3_divs(tka_Vec3 a, double s) { float f = (float)s; return tka_v3_make(a.x / f, a.y / f, a.z / f); }
static inline tka_Vec3 tka_v3_idivs(tka_Vec3 a, double s) {
    float f = (float)s;
    return tka_v3_make((float)floor((double)a.x / (double)f),
                       (float)floor((double)a.y / (double)f),
                       (float)floor((double)a.z / (double)f));
}
static inline tka_Vec3 tka_v3_rdivs(double s, tka_Vec3 b) { float f = (float)s; return tka_v3_make(f / b.x, f / b.y, f / b.z); }
static inline int tka_v3_eq(tka_Vec3 a, tka_Vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

/* Well-defined two's-complement Int64 arithmetic (zero C UB under UBSan). */
static inline int64_t tka_iadd(int64_t x, int64_t y) { return (int64_t)((uint64_t)x + (uint64_t)y); }
static inline int64_t tka_isub(int64_t x, int64_t y) { return (int64_t)((uint64_t)x - (uint64_t)y); }
static inline int64_t tka_imul(int64_t x, int64_t y) { return (int64_t)((uint64_t)x * (uint64_t)y); }
static inline int64_t tka_ineg(int64_t x) { return (int64_t)(0ULL - (uint64_t)x); }
static inline int64_t tka_idiv64(tk_State *L, int64_t x, int64_t y)
{
    if (tki_unlikely(y == 0)) tka_divzero_err(L);
    if (tki_unlikely(y == -1 && x == INT64_MIN)) tka_intoverflow_err(L);
    return x / y;
}
static inline int64_t tka_ifloordiv64(tk_State *L, int64_t x, int64_t y)
{
    int64_t q;
    if (tki_unlikely(y == 0)) tka_divzero_err(L);
    if (tki_unlikely(y == -1 && x == INT64_MIN)) tka_intoverflow_err(L);
    q = x / y;
    if (x % y != 0 && (x < 0) != (y < 0))
        q--;
    return q;
}
static inline int64_t tka_imod64(tk_State *L, int64_t x, int64_t y)
{
    int64_t r;
    if (tki_unlikely(y == 0)) tka_divzero_err(L);
    if (tki_unlikely(y == -1 && x == INT64_MIN)) return 0;
    r = x % y;
    if (r != 0 && (x < 0) != (y < 0))
        r += y;
    return r;
}

static inline double tka_fmod(double x, double y) { return x - floor(x / y) * y; }
static inline double tka_fpow(double x, double y) { return y == 2.0 ? x * x : pow(x, y); }
static inline double tka_fmin2(double x, double y) { return y < x ? y : x; }
static inline double tka_fmax2(double x, double y) { return y > x ? y : x; }
static inline double tka_fclamped(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}
static inline double tka_fsign(double x) {
    return x > 0.0 ? 1.0 : (x < 0.0 ? -1.0 : x);
}

/* Fast table array indexing with an already-unboxed double index. */
static inline void tka_tget_didx(tk_State *L, tki_Global *g, tk_Value **basep,
                                 uint8_t a, uint8_t b, double idx)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    if (tki_likely(rb->tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(rb);
        uint32_t ai;
        if (tki_likely(tki_arrayindex(idx, t->asize, &ai))) {
            const tk_Value *v = &t->array[ai];
            if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
                base[a] = *v;
                return;
            }
        }
    }
    {
        tk_Value k;
        tki_setnum(&k, idx);
        tki_gettable(L, rb, &k, L->ci->base + a);
        *basep = L->stack + L->ci->base;
    }
}

static inline void tka_tset_didx(tk_State *L, tki_Global *g, tk_Value **basep,
                                 uint8_t a, uint8_t b, double idx)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    if (tki_likely(rb->tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(rb);
        uint32_t ai;
        if (tki_likely(tki_arrayindex(idx, t->asize, &ai) &&
                       !tki_isnil(&t->array[ai]) && !(t->flags & TKI_TF_READONLY))) {
            t->array[ai] = base[a];
            tki_barriert(g, t, &base[a]);
            return;
        }
    }
    {
        tk_Value k;
        tki_setnum(&k, idx);
        tki_settable(L, rb, &k, base + a);
        *basep = L->stack + L->ci->base;
    }
}

/* Mixed unboxed-double + boxed-tk_Value arithmetic (e.g. A(i,j) * u[j+1]). */
static inline void tka_mul_dn(tk_State *L, tk_Value **basep, uint8_t a, double x, uint8_t c)
{
    tk_Value *base = *basep;
    tk_Value *rc = base + c;
    if (tki_likely(rc->tag == TKI_TNUMBER)) {
        tki_setnum(base + a, x * rc->u.num);
        return;
    }
    {
        tk_Value lx;
        tki_setnum(&lx, x);
        tka_arith_slow(L, a, &lx, rc, TKI_TM_MUL);
        *basep = L->stack + L->ci->base;
    }
}

static inline void tka_add_dn(tk_State *L, tk_Value **basep, uint8_t a, double x, uint8_t c)
{
    tk_Value *base = *basep;
    tk_Value *rc = base + c;
    if (tki_likely(rc->tag == TKI_TNUMBER)) {
        tki_setnum(base + a, x + rc->u.num);
        return;
    }
    {
        tk_Value lx;
        tki_setnum(&lx, x);
        tka_arith_slow(L, a, &lx, rc, TKI_TM_ADD);
        *basep = L->stack + L->ci->base;
    }
}

/* ---- Inline hot-path helpers ---- */

static inline tka_ProtoState *tka_pstate(tk_State *L, uint32_t proto_id)
{
    tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
    tka_ModState *ms = (tka_ModState *)cl->up[cl->nupvals - 1].u.ptr;
    return &ms->protos[proto_id];
}

static inline tk_Value *tka_enter_fixed(tk_State *L, uint8_t nparams, uint8_t maxregs, uint32_t linedef)
{
    tki_Frame *ci = L->ci;
    uint32_t fi = ci->func;
    tk_Value *args = L->stack + fi + 1;
    int nargs = (int)(L->top - args);
    if (tki_likely(L->stacklast - args > (ptrdiff_t)maxregs + 6 && nargs == (int)nparams)) {
        tk_Value *base = args + 2;
        int i;
        for (i = (int)nparams - 1; i >= 0; i--)
            base[i] = args[i];
        for (i = (int)nparams; i < (int)maxregs; i++)
            tki_setnil(base + i);
        tki_setint(args + 0, 0);
        tki_setint(args + 1, (int64_t)linedef);
        ci->base = fi + 3u;
        ci->top = fi + 3u + (uint32_t)maxregs;
        L->top = L->stack + ci->top;
        return base;
    }
    return tka_enter(L, nparams, maxregs, 0, linedef, 0);
}

static inline int tka_return_fast(tk_State *L, tk_Value *base, uint8_t a, uint8_t b, int close_uv)
{
    int nret = b > 0 ? (int)b - 1 : (int)(L->top - (base + a));
    if (nret < 0)
        nret = 0;
    if (close_uv && tki_unlikely(L->openupval != NULL) && L->openupval->v >= base)
        tki_closeupvals(L, base);
    L->top = base + a + nret;
    return nret;
}

static inline int tka_call_fast(tk_State *L, tka_ProtoState *ps, tk_Value **basep,
                                uint8_t a, uint8_t b, uint8_t c, uint32_t frame_top,
                                int yield_id)
{
    tk_Value *base = *basep;
    tk_Value *ra = base + a;
    if (tki_likely(ra->tag == TKI_TFUNCTION && tki_clv(ra)->isc &&
                   L->ci < L->frameslast && (L->ci - L->frames) < 12000)) {
        tki_CClosure *ccl = (tki_CClosure *)tki_clv(ra);
        uint32_t nargs = (uint32_t)b - 1u;
        int nres = (int)c - 1;
        if (tki_likely(L->stacklast - (ra + 1u + nargs) > TK_MINSTACK)) {
            uint32_t caller_ci_idx = (uint32_t)(L->ci - L->frames);
            uint32_t fi = (uint32_t)(ra - L->stack);
            tki_Frame *ci = ++L->ci;
            int n;
            ci->func = fi;
            ci->base = fi + 1u;
            ci->top = fi + 1u + nargs + TK_MINSTACK;
            ci->nresults = (int16_t)nres;
            ci->flags = 0;
            ci->u.pc = NULL;
            L->top = ra + 1u + nargs;
            n = ccl->f(L);
            if (tki_likely(n >= 0)) {
                tk_Value *dst = L->stack + fi;
                tk_Value *src = L->top - n;
                L->ci--;
                if (nres == 1) {
                    dst[0] = n > 0 ? src[0] : tki_nilvalue;
                } else if (nres > 1) {
                    int k;
                    for (k = 0; k < nres; k++)
                        dst[k] = k < n ? src[k] : tki_nilvalue;
                }
                L->top = L->stack + L->ci->top;
                *basep = L->stack + L->ci->base;
                return 0;
            }
            /* Yielded: record caller's yield_id before unwinding. */
            tki_setint(L->stack + L->frames[caller_ci_idx].func + 1u, (int64_t)yield_id);
            return -1;
        }
    }
    tki_setint(L->stack + L->ci->func + 1u, (int64_t)yield_id);
    {
        int r = tka_call(L, ps, a, b, c, -1, 0, 0U, frame_top);
        if (tki_likely(r >= 0)) {
            L->top = L->stack + L->ci->top;
            *basep = L->stack + L->ci->base;
        }
        return r;
    }
}

static inline int tka_get_state(tk_State *L)
{
    return (int)L->stack[L->ci->func + 1].u.i64;
}

static inline void tka_set_state(tk_State *L, int st)
{
    tki_setint(L->stack + L->ci->func + 1, (int64_t)st);
}

static inline void tka_set_line(tk_State *L, uint32_t line)
{
    tki_setint(L->stack + L->ci->func + 2, (int64_t)line);
}

static inline void tka_gccheck(tk_State *L)
{
    tki_Global *g = L->g;
    if (tki_unlikely(g->totalbytes >= g->gcthreshold) && !g->gcstopped)
        tki_gcstep(L);
}

static inline void tka_uget(tki_CClosure *cl, tk_Value *base, uint8_t a, uint8_t b)
{
    const tk_Value *u = &cl->up[b];
    if (u->tag == TKI_TUPVAL)
        u = ((tki_Upval *)(void *)u->u.obj)->v;
    base[a] = *u;
}

static inline void tka_uset(tki_Global *g, tki_CClosure *cl, tk_Value *base, uint8_t a, uint8_t b)
{
    tki_Upval *uv = (tki_Upval *)(void *)cl->up[b].u.obj;
    tk_Value *ra = base + a;
    *uv->v = *ra;
    tki_barrierv(g, &uv->h, ra);
}

static inline void tka_uclose(tk_State *L, tk_Value *base, uint8_t a)
{
    tki_closeupvals(L, base + a);
}

static inline void tka_tget(tk_State *L, tki_Global *g, tk_Value **basep, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b, *rc = base + c;
    if (tki_likely(rb->tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(rb);
        const tk_Value *v;
        uint32_t ai;
        if (tki_likely(rc->tag == TKI_TNUMBER && tki_arrayindex(rc->u.num, t->asize, &ai)))
            v = &t->array[ai];
        else
            v = tki_tget(t, rc);
        if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
            base[a] = *v;
            return;
        }
    }
    tka_tget_slow(L, a, b, c);
    *basep = L->stack + L->ci->base;
}

static inline void tka_tset(tk_State *L, tki_Global *g, tk_Value **basep, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b, *rc = base + c;
    if (tki_likely(rb->tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(rb);
        uint32_t ai;
        if (tki_likely(rc->tag == TKI_TNUMBER && tki_arrayindex(rc->u.num, t->asize, &ai) &&
                       !(t->flags & TKI_TF_READONLY))) {
            if (tki_likely(!tki_isnil(&t->array[ai]))) {
                t->array[ai] = base[a];
                tki_barriert(g, t, &base[a]);
                return;
            }
            if (t->meta == NULL && !tki_isnil(&base[a])) {
                t->array[ai] = base[a];
                if (ai == t->acount)
                    t->acount = ai + 1u;
                tki_barriert(g, t, &base[a]);
                return;
            }
        }
    }
    tka_tset_slow(L, a, b, c);
    *basep = L->stack + L->ci->base;
}

static inline tk_Value tka_val_tgetn(tk_State *L, const tk_Value *rb, uint32_t c)
{
    if (tki_likely(rb->tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(rb);
        const tk_Value *v;
        if (c < t->asize) {
            v = &t->array[c];
        } else if (tki_likely(t->lgcap == 0 && tki_isnil(&t->nodes[0].val) && t->meta == NULL)) {
            return tki_nilvalue;
        } else {
            v = tki_tgetnum(t, (double)c + 1.0);
        }
        if (tki_likely(!tki_isnil(v)) || tki_fasttm(L->g, t->meta, TKI_TM_INDEX) == NULL)
            return *v;
    }
    return tka_val_tgetn_slow(L, rb, c);
}

static inline tk_Value tka_val_tnew(tk_State *L, uint32_t narr, uint32_t nhash)
{
    tk_Value v;
    tki_Table *t = tki_newtable(L, narr, nhash);
    tki_settab(&v, t);
    return v;
}

static inline void tka_tgetn(tk_State *L, tki_Global *g, tk_Value **basep, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    if (tki_likely(rb->tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(rb);
        uint32_t n = (uint32_t)c;
        const tk_Value *v = n < t->asize ? &t->array[n] : tki_tgetnum(t, (double)n + 1);
        if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
            base[a] = *v;
            return;
        }
    }
    tka_tgetn_slow(L, a, b, c);
    *basep = L->stack + L->ci->base;
}

static inline void tka_tsetn(tk_State *L, tki_Global *g, tk_Value **basep, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    if (tki_likely(rb->tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(rb);
        uint32_t n = (uint32_t)c;
        if (tki_likely(n < t->asize && !tki_isnil(&t->array[n]) && !(t->flags & TKI_TF_READONLY))) {
            t->array[n] = base[a];
            tki_barriert(g, t, &base[a]);
            return;
        }
    }
    tka_tsetn_slow(L, a, b, c);
    *basep = L->stack + L->ci->base;
}

static inline int tka_veccomponent(const tk_Value *v, const tk_Value *k, tk_Value *res)
{
    if (k->tag == TKI_TSTRING && tki_strv(k)->len == 1) {
        unsigned c = (unsigned)((tki_strdata(tki_strv(k))[0] | ' ') - 'x');
        if (c < 3) {
            tki_setnum(res, c == 2 ? v->x.vz : v->u.vec[c]);
            return 1;
        }
    }
    return 0;
}

static inline const tk_Value *tka_arraynext(const tki_Table *t, int64_t i)
{
    if ((uint64_t)i < t->asize)
        return &t->array[i];
    return tki_isdummy(t) ? &tki_nilvalue : tki_tgetnum(t, (double)i + 1);
}

static inline int tka_isa(tki_Global *g, tk_Value *base, uint8_t b, uint8_t c)
{
    const tk_Value *rb = base + b, *rc = base + c;
    tki_Table *m, *t;
    int loop;
    if (rc->tag != TKI_TTABLE || rb->tag != TKI_TTABLE)
        return 0;
    t = tki_tabv(rc);
    m = tki_tabv(rb)->meta;
    for (loop = 0; m && loop < 100; loop++) {
        const tk_Value *up;
        if (m == t)
            return 1;
        if (m->meta == NULL)
            return 0;
        up = tki_tgetstr(m->meta, g->tmname[TKI_TM_INDEX]);
        m = up->tag == TKI_TTABLE ? tki_tabv(up) : NULL;
    }
    return 0;
}

static inline void tka_tgetf(tk_State *L, tki_Global *g, tka_ProtoState *ps, tk_Value **basep,
                             const tk_Value *k, uint16_t *caches,
                             uint8_t a, uint8_t b, uint32_t kidx, uint32_t cslot)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    const tk_Value *key = &k[kidx];
    if (tki_likely(rb->tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(rb);
        const tki_Node *n = &t->nodes[caches[cslot] & ((1u << t->lgcap) - 1)];
        const tk_Value *v;
        if (tki_likely(n->key.u.obj == key->u.obj && tki_keytag(&n->key) == TKI_TSTRING)) {
            v = &n->val;
        } else {
            v = tki_tgetstr(t, (const tki_String *)(const void *)key->u.obj);
            if (!tki_isnil(v)) {
                uint32_t ni = (uint32_t)((const tki_Node *)(const void *)v - t->nodes);
                if (ni <= 0xFFFFu)
                    caches[cslot] = (uint16_t)ni;
            }
        }
        if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
            base[a] = *v;
            return;
        }
    } else if (rb->tag == TKI_TVECTOR && tka_veccomponent(rb, key, base + a)) {
        return;
    }
    tka_tgetf_slow(L, ps, a, b, kidx, cslot);
    *basep = L->stack + L->ci->base;
}

static inline void tka_tsetf(tk_State *L, tki_Global *g, tka_ProtoState *ps, tk_Value **basep,
                             const tk_Value *k, uint16_t *caches,
                             uint8_t a, uint8_t b, uint32_t kidx, uint32_t cslot)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    const tk_Value *key = &k[kidx];
    if (tki_likely(rb->tag == TKI_TTABLE && base[a].tag != TKI_TFUNCTION)) {
        tki_Table *t = tki_tabv(rb);
        const tki_Node *n = &t->nodes[caches[cslot] & ((1u << t->lgcap) - 1)];
        if (tki_likely(n->key.u.obj == key->u.obj && tki_keytag(&n->key) == TKI_TSTRING &&
                       !tki_isnil(&n->val) && !(t->flags & TKI_TF_READONLY))) {
            *(tk_Value *)&n->val = base[a];
            tki_barriert(g, t, &base[a]);
            return;
        }
    }
    tka_tsetf_slow(L, ps, a, b, kidx, cslot);
    *basep = L->stack + L->ci->base;
}

static inline void tka_tseal(tk_Value *base, uint8_t a)
{
    if (base[a].tag == TKI_TTABLE)
        tki_tabv(base + a)->flags |= TKI_TF_READONLY;
}

#define TKA_DEF_ARITH(NAME, EV, EXPR) \
static inline void tka_##NAME(tk_State *L, tk_Value **basep, uint8_t a, uint8_t b, uint8_t c) \
{ \
    tk_Value *base = *basep; \
    tk_Value *rb = base + b, *rc = base + c; \
    if (tki_likely(rb->tag == TKI_TNUMBER && rc->tag == TKI_TNUMBER)) { \
        double x = rb->u.num, y = rc->u.num; \
        tki_setnum(base + a, EXPR); \
        return; \
    } \
    tka_arith_slow(L, a, rb, rc, EV); \
    *basep = L->stack + L->ci->base; \
} \
static inline void tka_##NAME##k(tk_State *L, const tk_Value *k, tk_Value **basep, uint8_t a, uint8_t b, uint8_t c) \
{ \
    tk_Value *base = *basep; \
    tk_Value *rb = base + b; \
    const tk_Value *kc = &k[c]; \
    if (tki_likely(rb->tag == TKI_TNUMBER)) { \
        double x = rb->u.num, y = kc->u.num; \
        tki_setnum(base + a, EXPR); \
        return; \
    } \
    tka_arith_slow(L, a, rb, kc, EV); \
    *basep = L->stack + L->ci->base; \
}

TKA_DEF_ARITH(add, TKI_TM_ADD, x + y)
TKA_DEF_ARITH(sub, TKI_TM_SUB, x - y)
TKA_DEF_ARITH(mul, TKI_TM_MUL, x * y)
TKA_DEF_ARITH(div, TKI_TM_DIV, x / y)
TKA_DEF_ARITH(mod, TKI_TM_MOD, x - floor(x / y) * y)
TKA_DEF_ARITH(pow, TKI_TM_POW, y == 2.0 ? x * x : pow(x, y))
TKA_DEF_ARITH(idiv, TKI_TM_IDIV, floor(x / y))
#undef TKA_DEF_ARITH

static inline void tka_rsubk(tk_State *L, const tk_Value *k, tk_Value **basep, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    const tk_Value *kc = &k[c];
    if (tki_likely(rb->tag == TKI_TNUMBER)) {
        tki_setnum(base + a, kc->u.num - rb->u.num);
        return;
    }
    tka_arith_slow(L, a, kc, rb, TKI_TM_SUB);
    *basep = L->stack + L->ci->base;
}

static inline void tka_rdivk(tk_State *L, const tk_Value *k, tk_Value **basep, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    const tk_Value *kc = &k[c];
    if (tki_likely(rb->tag == TKI_TNUMBER)) {
        tki_setnum(base + a, kc->u.num / rb->u.num);
        return;
    }
    tka_arith_slow(L, a, kc, rb, TKI_TM_DIV);
    *basep = L->stack + L->ci->base;
}

static inline void tka_neg(tk_State *L, tk_Value **basep, uint8_t a, uint8_t b)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    if (tki_likely(rb->tag == TKI_TNUMBER)) {
        tki_setnum(base + a, -rb->u.num);
        return;
    }
    tka_arith_slow(L, a, rb, rb, TKI_TM_UNM);
    *basep = L->stack + L->ci->base;
}

static inline void tka_len(tk_State *L, tki_Global *g, tk_Value **basep, uint8_t a, uint8_t b)
{
    tk_Value *base = *basep;
    tk_Value *rb = base + b;
    if (rb->tag == TKI_TTABLE && tki_fasttm(g, tki_tabv(rb)->meta, TKI_TM_LEN) == NULL) {
        tki_setnum(base + a, (double)tki_len(tki_tabv(rb)));
        return;
    }
    if (rb->tag == TKI_TSTRING) {
        tki_setnum(base + a, (double)tki_strv(rb)->len);
        return;
    }
    tka_len_slow(L, a, b);
    *basep = L->stack + L->ci->base;
}

static inline int tka_eq(tk_State *L, tk_Value **basep, uint8_t a, uint8_t b)
{
    tk_Value *base = *basep;
    tk_Value *ra = base + a, *rb = base + b;
    if (tki_likely(ra->tag == rb->tag && ra->tag == TKI_TNUMBER))
        return ra->u.num == rb->u.num;
    if (ra->tag != rb->tag)
        return 0;
    if ((ra->tag == TKI_TTABLE || ra->tag == TKI_TUSERDATA) && ra->u.obj != rb->u.obj) {
        int r = tka_eq_slow(L, ra, rb);
        *basep = L->stack + L->ci->base;
        return r;
    }
    return tki_rawequal(ra, rb);
}

static inline int tka_lt(tk_State *L, tk_Value **basep, uint8_t a, uint8_t b)
{
    tk_Value *base = *basep;
    tk_Value *ra = base + a, *rb = base + b;
    if (tki_likely(ra->tag == TKI_TNUMBER && rb->tag == TKI_TNUMBER))
        return ra->u.num < rb->u.num;
    {
        int r = tka_lt_slow(L, ra, rb);
        *basep = L->stack + L->ci->base;
        return r;
    }
}

static inline int tka_le(tk_State *L, tk_Value **basep, uint8_t a, uint8_t b)
{
    tk_Value *base = *basep;
    tk_Value *ra = base + a, *rb = base + b;
    if (tki_likely(ra->tag == TKI_TNUMBER && rb->tag == TKI_TNUMBER))
        return ra->u.num <= rb->u.num;
    {
        int r = tka_le_slow(L, ra, rb);
        *basep = L->stack + L->ci->base;
        return r;
    }
}

static inline int tka_eqk(const tk_Value *k, tk_Value *base, uint8_t a, uint32_t kidx)
{
    return tki_rawequal(base + a, &k[kidx]);
}

static inline int tka_nforloop(tk_Value *base, uint8_t a, int excl)
{
    tk_Value *ra = base + a;
    double st = ra[2].u.num, x = ra[0].u.num + st, lim = ra[1].u.num;
    ra[0].u.num = x;
    return excl ? (st > 0 ? x < lim : x > lim) : (st > 0 ? x <= lim : x >= lim);
}

static inline int tka_rforloop(tk_Value *base, uint8_t a)
{
    tk_Value *ra = base + a;
    double x = ra[0].u.num + 1.0;
    ra[0].u.num = x;
    return x <= ra[1].u.num;
}

static inline int tka_rforloopx(tk_Value *base, uint8_t a)
{
    tk_Value *ra = base + a;
    double x = ra[0].u.num + 1.0;
    ra[0].u.num = x;
    return x < ra[1].u.num;
}

/* Around the load of an element that is then written through (tka_path_box):
   open before it, with the container and the key; box after it, with the
   element; put after the write. */
static inline void tka_path_open(tk_State *L, uint32_t site, const tk_Value *t, const tk_Value *key)
{
    tk_Value *s = L->stack + L->ci->func + 3u + 4u * site;
    if (tki_unlikely(t->tag == TKI_TUSERDATA)) {
        s[0] = *t;
        s[1] = *key;
    } else {
        tki_setnil(s);
    }
}

static inline void tka_path_loaded(tk_State *L, uint32_t site, tk_Value **basep, uint8_t a)
{
    tk_Value *s = L->stack + L->ci->func + 3u + 4u * site;
    if (tki_unlikely(s->tag == TKI_TUSERDATA)) {
        tka_path_box(L, s, *basep + a);
        *basep = L->stack + L->ci->base;
    }
}

static inline void tka_path_put(tk_State *L, uint32_t site, tk_Value **basep)
{
    if (tki_unlikely(L->stack[L->ci->func + 3u + 4u * site].tag == TKI_TUSERDATA)) {
        tka_path_put_slow(L, site);
        *basep = L->stack + L->ci->base;
    }
}

TKI_COLD void tka_copy_slow(tk_State *L, tk_Value *v);

/* Gives v, a stack slot, a struct of its own when it holds one
   (docs/language/types.md#struct). */
static inline void tka_copy_at(tk_State *L, tk_Value *v)
{
    if (tki_unlikely(tki_valisstruct(v)))
        tka_copy_slow(L, v);
}

static inline void tka_copy(tk_State *L, tk_Value **basep, uint8_t a)
{
    if (tki_unlikely(tki_valisstruct(*basep + a))) {
        tka_copy_slow(L, *basep + a);
        *basep = L->stack + L->ci->base;
    }
}

static inline int tka_aforloop(tk_State *L, tk_Value **basep, uint8_t a, int is_enum, uint32_t frame_top)
{
    tk_Value *ra = *basep + a;
    if (tki_likely(ra->tag == TKI_TTABLE)) {
        int64_t idx = ra[2].u.i64;
        const tk_Value *v = tka_arraynext(tki_tabv(ra), idx);
        if (!tki_isnil(v)) {
            ra[2].u.i64 = idx + 1;
            if (is_enum) {
                tki_setnum(ra + 3, (double)idx + 1.0);
                ra[4] = *v;
            } else {
                ra[3] = *v;
            }
            tka_copy(L, basep, (uint8_t)(a + (is_enum ? 4 : 3)));
            return 1;
        }
        return 0;
    }
    {
        int r = tka_aforloop_slow(L, a, is_enum, frame_top);
        *basep = L->stack + L->ci->base;
        return r;
    }
}

#define TKA_PACKED_MAGIC  0x544B5041u /* 'TKPA' */
#define TKA_HASH_DOUBLE   0x444F5542u /* 'DOUB' */
#define TKA_HASH_INT      0x494E5436u /* 'INT6' */

typedef void (*tka_StructBoxFn)(tk_State *L, const void *elem);
typedef int  (*tka_StructUnboxFn)(tk_State *L, int idx, void *out_elem);

typedef struct tka_PackedOps {
    const char *name;
    uint32_t elem_size;
    uint32_t type_hash;
    tka_StructBoxFn box_elem;
    tka_StructUnboxFn unbox_elem;
} tka_PackedOps;

extern const tka_PackedOps tka_packed_double_ops;
extern const tka_PackedOps tka_packed_int_ops;

typedef struct tka_PackedArr {
    uint32_t magic;
    uint32_t type_hash;
    uint32_t elem_size;
    uint32_t len;
    uint32_t cap;
    void *data;
    const tka_PackedOps *ops;
} tka_PackedArr;

#if defined(__GNUC__) || defined(__clang__)
#define TKA_NORETURN __attribute__((noreturn))
#else
#define TKA_NORETURN
#endif

tka_PackedArr *tka_packed_new(tk_State *L, uint8_t dst_reg, const tka_PackedOps *ops);
tka_PackedArr *tka_packed_new_at(tk_State *L, size_t abs_slot, const tka_PackedOps *ops);
tka_PackedArr *tka_packed_new_filled_d(tk_State *L, uint8_t dst_reg, double val, double count);
tka_PackedArr *tka_packed_new_filled_i(tk_State *L, uint8_t dst_reg, int64_t val, double count);
tka_PackedArr *tka_packed_new_filled_d_at(tk_State *L, size_t abs_slot, double val, double count);
tka_PackedArr *tka_packed_new_filled_i_at(tk_State *L, size_t abs_slot, int64_t val, double count);
void tka_packed_grow(tk_State *L, tka_PackedArr *pa, uint64_t need);
/* Makes room for an element past the end, with zeroed elements before it. */
TKI_COLD void tka_packed_extend(tk_State *L, tka_PackedArr *pa, int64_t idx, int zero_based, uint32_t line);
void tka_reg_struct_mt(tk_State *L, const void *key, const tk_Value *mt);
void tka_set_struct_mt(tk_State *L, const void *key);
/* Errors on a cold path. A function without a frame of its own passes the
   line, which goes to the frame it was called from; 0 leaves that line. */
TKA_NORETURN void tka_index_err(tk_State *L, double idx, uint32_t line);
TKA_NORETURN void tka_packed_bounds_err(tk_State *L, double idx, uint32_t len, uint32_t line);
TKA_NORETURN void tka_sort_order_err(tk_State *L);
void tka_packed_poplast_err(tk_State *L, uint32_t line);
void tka_packed_sort_d(tk_State *L, tka_PackedArr *pa);
void tka_packed_sort_i(tka_PackedArr *pa);

static inline tka_PackedArr *tka_packed_check(const tk_Value *v, uint32_t type_hash)
{
    if (tki_likely(v->tag == TKI_TUSERDATA)) {
        const tki_Udata *u = tki_udv(v);
        if (tki_likely(tki_udlen(u) >= sizeof(tka_PackedArr))) {
            tka_PackedArr *pa = (tka_PackedArr *)tki_uddata(u);
            if (tki_likely(pa->magic == TKA_PACKED_MAGIC && pa->type_hash == type_hash))
                return pa;
        }
    }
    return NULL;
}

static inline void tka_packed_append(tk_State *L, tka_PackedArr *pa, const void *elem)
{
    if (tki_unlikely(pa->len == pa->cap))
        tka_packed_grow(L, pa, (uint64_t)pa->len + 1u);
    memcpy((uint8_t *)pa->data + (size_t)pa->len * pa->elem_size, elem, pa->elem_size);
    pa->len++;
}

static inline void tka_packed_append_d(tk_State *L, tka_PackedArr *pa, double val)
{
    if (tki_unlikely(pa->len == pa->cap))
        tka_packed_grow(L, pa, (uint64_t)pa->len + 1u);
    ((double *)pa->data)[pa->len++] = val;
}

static inline void tka_packed_append_i(tk_State *L, tka_PackedArr *pa, int64_t val)
{
    if (tki_unlikely(pa->len == pa->cap))
        tka_packed_grow(L, pa, (uint64_t)pa->len + 1u);
    ((int64_t *)pa->data)[pa->len++] = val;
}

/* Integer recursion (tir_intrec.c): whole numbers a Double holds exactly, and
   the result that means one was left. */
#define TKA_EXACT 9007199254740992LL
#define TKA_INEXACT INT64_MIN

static inline int tka_exact(int64_t v)
{
    return (uint64_t)v + (uint64_t)TKA_EXACT <= 2u * (uint64_t)TKA_EXACT;
}

static inline int tka_exact_d(double x)
{
    return x >= -(double)TKA_EXACT && x <= (double)TKA_EXACT && (double)(int64_t)x == x && (x != 0.0 || !signbit(x));
}

/* A zero with a sign, as Double products can have, is not exact either. */
static inline int64_t tka_exact_mul(int64_t a, int64_t b)
{
    double d = (double)a * (double)b;
    if (tki_unlikely(d < -(double)TKA_EXACT || d > (double)TKA_EXACT || (d == 0.0 && (a < 0 || b < 0))))
        return TKA_INEXACT;
    return a * b;
}

/* A number as a C int, like tkL_checkinteger does it, but defined for any d. */
static inline int tka_cint(double d)
{
    return d > -2147483649.0 && d < 2147483648.0 ? (int)d : d == d && fabs(d) < 9.2e18 ? (int)(uint32_t)(int64_t)d : 0;
}

/* Where a loop whose bounds checks moved in front of it has to stop. */
typedef struct tka_LoopEnd {
    double idx;     /* the first index that is out of bounds */
    uint32_t len;
    uint32_t line;  /* of the read; 0: the loop runs to its own end */
} tka_LoopEnd;

void tka_loop_end(tk_State *L, tka_LoopEnd *e, int64_t from, int64_t *to, int64_t add, uint32_t len, uint32_t line);
void tka_loop_end0(tk_State *L, tka_LoopEnd *e, int64_t from, int64_t *to, uint32_t len, uint32_t line);
TKA_NORETURN void tka_loop_end_err(tk_State *L, const tka_LoopEnd *e);

/* Whether pa has an element at idx, counted from 1. */
static inline int tka_packed_has(const tka_PackedArr *pa, double idx)
{
    return idx >= 1.0 && idx <= (double)pa->len && (double)(uint32_t)idx == idx;
}

static inline size_t tka_packed_idx(tk_State *L, const tka_PackedArr *pa, double idx, uint32_t line)
{
    int64_t ii = (int64_t)idx;
    if (tki_unlikely(idx < 1.0 || (double)ii != idx || (uint64_t)(ii - 1) >= (uint64_t)pa->len))
        tka_packed_bounds_err(L, idx, pa->len, line);
    return (size_t)(ii - 1);
}

static inline size_t tka_packed_idx_i64(tk_State *L, const tka_PackedArr *pa, int64_t idx1, uint32_t line)
{
    if (tki_unlikely((uint64_t)(idx1 - 1) >= (uint64_t)pa->len))
        tka_packed_bounds_err(L, (double)idx1, pa->len, line);
    return (size_t)(idx1 - 1);
}

static inline size_t tka_packed_idx0(tk_State *L, const tka_PackedArr *pa, double idx, uint32_t line)
{
    int64_t ii = (int64_t)idx;
    if (tki_unlikely(idx < 0.0 || (double)ii != idx || (uint64_t)ii >= (uint64_t)pa->len))
        tka_packed_bounds_err(L, idx, pa->len, line);
    return (size_t)ii;
}

static inline size_t tka_packed_idx0_i64(tk_State *L, const tka_PackedArr *pa, int64_t idx0, uint32_t line)
{
    if (tki_unlikely((uint64_t)idx0 >= (uint64_t)pa->len))
        tka_packed_bounds_err(L, (double)idx0, pa->len, line);
    return (size_t)idx0;
}

/* A key from a Double: a fraction or a number no array can hold is an error. */
static inline int64_t tka_index(tk_State *L, double idx, uint32_t line)
{
    if (tki_unlikely(!(idx >= -9007199254740992.0 && idx <= 9007199254740992.0) || (double)(int64_t)idx != idx))
        tka_index_err(L, idx, line);
    return (int64_t)idx;
}

static inline void tka_packed_set_grow_d(tk_State *L, tka_PackedArr *pa, int64_t idx1, double val, uint32_t line)
{
    if (tki_likely((uint64_t)(idx1 - 1) < (uint64_t)pa->len))
        ((double *)pa->data)[idx1 - 1] = val;
    else if (tki_likely(idx1 == (int64_t)pa->len + 1))
        tka_packed_append_d(L, pa, val);
    else {
        tka_packed_extend(L, pa, idx1, 0, line);
        ((double *)pa->data)[idx1 - 1] = val;
    }
}

static inline void tka_packed_set_grow0_d(tk_State *L, tka_PackedArr *pa, int64_t idx0, double val, uint32_t line)
{
    if (tki_likely((uint64_t)(idx0) < (uint64_t)pa->len))
        ((double *)pa->data)[idx0] = val;
    else if (tki_likely(idx0 == (int64_t)pa->len))
        tka_packed_append_d(L, pa, val);
    else {
        tka_packed_extend(L, pa, idx0, 1, line);
        ((double *)pa->data)[idx0] = val;
    }
}

static inline void tka_packed_set_grow_i(tk_State *L, tka_PackedArr *pa, int64_t idx1, int64_t val, uint32_t line)
{
    if (tki_likely((uint64_t)(idx1 - 1) < (uint64_t)pa->len))
        ((int64_t *)pa->data)[idx1 - 1] = val;
    else if (tki_likely(idx1 == (int64_t)pa->len + 1))
        tka_packed_append_i(L, pa, val);
    else {
        tka_packed_extend(L, pa, idx1, 0, line);
        ((int64_t *)pa->data)[idx1 - 1] = val;
    }
}

static inline void tka_packed_set_grow0_i(tk_State *L, tka_PackedArr *pa, int64_t idx0, int64_t val, uint32_t line)
{
    if (tki_likely((uint64_t)(idx0) < (uint64_t)pa->len))
        ((int64_t *)pa->data)[idx0] = val;
    else if (tki_likely(idx0 == (int64_t)pa->len))
        tka_packed_append_i(L, pa, val);
    else {
        tka_packed_extend(L, pa, idx0, 1, line);
        ((int64_t *)pa->data)[idx0] = val;
    }
}

static inline void tka_packed_set_grow_struct(tk_State *L, tka_PackedArr *pa, int64_t idx1, const void *elem, uint32_t line)
{
    size_t esz = pa->elem_size;
    if (tki_likely((uint64_t)(idx1 - 1) < (uint64_t)pa->len))
        memmove((uint8_t *)pa->data + (size_t)(idx1 - 1) * esz, elem, esz);
    else if (tki_likely(idx1 == (int64_t)pa->len + 1))
        tka_packed_append(L, pa, elem);
    else {
        tka_packed_extend(L, pa, idx1, 0, line);
        memcpy((uint8_t *)pa->data + (size_t)(idx1 - 1) * esz, elem, esz);
    }
}

static inline int64_t tka_imod_pos(int64_t x, int64_t y)
{
    int64_t r = x % y;
    return r < 0 ? r + y : r;
}

static inline size_t tka_packed_idx_u(tk_State *L, const tka_PackedArr *pa, uint32_t idx1, uint32_t line)
{
    if (tki_unlikely(idx1 == 0u || idx1 > pa->len))
        tka_packed_bounds_err(L, (double)idx1, pa->len, line);
    return (size_t)(idx1 - 1u);
}

static inline void *tka_packed_at(tk_State *L, tka_PackedArr *pa, double idx)
{
    uint32_t i = (uint32_t)((int64_t)idx - 1);
    if (tki_unlikely(idx < 1.0 || i >= pa->len || (double)(i + 1u) != idx))
        tka_packed_bounds_err(L, idx, pa->len, 0);
    return (uint8_t *)pa->data + (size_t)i * pa->elem_size;
}

static inline void *tka_packed_at_u(tk_State *L, tka_PackedArr *pa, uint32_t idx1)
{
    uint32_t i = idx1 - 1u;
    if (tki_unlikely(idx1 == 0u || i >= pa->len))
        tka_packed_bounds_err(L, (double)idx1, pa->len, 0);
    return (uint8_t *)pa->data + (size_t)i * pa->elem_size;
}

static inline void tka_packed_clear(tka_PackedArr *pa)
{
    pa->len = 0;
}

static inline void *tka_packed_poplast_at(tk_State *L, tka_PackedArr *pa, uint32_t line)
{
    if (tki_unlikely(pa->len == 0))
        tka_packed_poplast_err(L, line);
    pa->len--;
    return (uint8_t *)pa->data + (size_t)pa->len * pa->elem_size;
}

static inline void *tka_packed_poplast(tk_State *L, tka_PackedArr *pa)
{
    return tka_packed_poplast_at(L, pa, 0);
}

/* ---- Non-escaping packed string array (tka_PackedStrArr) & loop StrBuf ---- */

#define TKA_STRARR_MAGIC 0x544B5341u /* 'TKSA' */

typedef struct tka_StrSpan {
    uint64_t prefix;
    uint32_t off;  /* UINT32_MAX = nil hole */
    uint32_t len;
} tka_StrSpan;

typedef struct tka_PackedStrArr {
    uint32_t magic;
    uint32_t len;
    uint32_t cap;
    tka_StrSpan *spans;
    char *buf;
    size_t blen;
    size_t bcap;
    size_t live;   /* bytes of buf that spans use */
    uint8_t ordered;
} tka_PackedStrArr;

typedef struct tka_StrBuf {
    char *data;
    size_t len;
    size_t cap;
    uint8_t root_reg;
    char inline_buf[4096];
} tka_StrBuf;

int tka_fmt_i64(char *dst, int64_t v);
int tka_fmt_fixed(char *dst, size_t cap, double d, int prec);

tka_PackedStrArr *tka_strarr_new(tk_State *L, uint8_t dst_reg);
void tka_strarr_buf_grow(tk_State *L, tka_PackedStrArr *sa, size_t extra);
void tka_strarr_commit(tk_State *L, tka_PackedStrArr *sa, int64_t idx1, uint32_t off, uint32_t len);
void tka_strarr_set_str(tk_State *L, tka_PackedStrArr *sa, int64_t idx1, const tk_Value *v);
void tka_strarr_set_cat(tk_State *L, tka_PackedStrArr *sa, int64_t idx1, uint8_t b, uint8_t c, uint32_t frame_top);
void tka_strarr_get(tk_State *L, const tka_PackedStrArr *sa, int64_t idx1, tk_Value *dst);
double tka_strarr_elem_len(tk_State *L, const tka_PackedStrArr *sa, int64_t idx1);
void tka_strarr_joined(tk_State *L, const tka_PackedStrArr *sa, const tk_Value *sepv, tk_Value *dst);
void tka_strarr_sort(tka_PackedStrArr *sa);

static inline tka_PackedStrArr *tka_strarr_check(const tk_Value *v)
{
    if (tki_likely(v->tag == TKI_TUSERDATA)) {
        const tki_Udata *u = tki_udv(v);
        if (tki_likely(tki_udlen(u) >= sizeof(tka_PackedStrArr))) {
            tka_PackedStrArr *sa = (tka_PackedStrArr *)tki_uddata(u);
            if (tki_likely(sa->magic == TKA_STRARR_MAGIC))
                return sa;
        }
    }
    return NULL;
}

static inline void tka_strarr_buf_lit(tk_State *L, tka_PackedStrArr *sa, const char *s, size_t n)
{
    if (tki_unlikely(sa->bcap - sa->blen < n))
        tka_strarr_buf_grow(L, sa, n);
    memcpy(sa->buf + sa->blen, s, n);
    sa->blen += n;
}

static inline void tka_strarr_buf_i64(tk_State *L, tka_PackedStrArr *sa, int64_t v)
{
    if (tki_unlikely(sa->bcap - sa->blen < 32u))
        tka_strarr_buf_grow(L, sa, 32u);
    sa->blen += (size_t)tka_fmt_i64(sa->buf + sa->blen, v);
}

static inline void tka_strarr_buf_fixed(tk_State *L, tka_PackedStrArr *sa, double d, int prec)
{
    if (tki_unlikely(sa->bcap - sa->blen < 64u))
        tka_strarr_buf_grow(L, sa, 64u);
    sa->blen += (size_t)tka_fmt_fixed(sa->buf + sa->blen, sa->bcap - sa->blen, d, prec);
}

void tka_strbuf_grow(tk_State *L, tka_StrBuf *sb, size_t extra);
int tka_strbuf_append_val(tk_State *L, tka_StrBuf *sb, const tk_Value *v);
void tka_strbuf_finish(tk_State *L, tka_StrBuf *sb, tk_Value *dst);

static inline int tka_strbuf_init(tk_State *L, tka_StrBuf *sb, uint8_t root_reg, const tk_Value *init)
{
    sb->data = sb->inline_buf;
    sb->len = 0;
    sb->cap = sizeof(sb->inline_buf);
    sb->root_reg = root_reg;
    if (tki_likely(init->tag == TKI_TSTRING)) {
        const tki_String *s = tki_strv(init);
        if (tki_unlikely(s->len > sb->cap))
            tka_strbuf_grow(L, sb, s->len);
        memcpy(sb->data, tki_strdata(s), s->len);
        sb->len = s->len;
        return 1;
    }
    return 0;
}

static inline void tka_strbuf_append_byte(tk_State *L, tka_StrBuf *sb, unsigned char ch)
{
    if (tki_unlikely(sb->len >= sb->cap))
        tka_strbuf_grow(L, sb, 1u);
    sb->data[sb->len++] = (char)ch;
}

static inline void tka_strbuf_append_lit(tk_State *L, tka_StrBuf *sb, const char *s, size_t n)
{
    if (tki_unlikely(sb->cap - sb->len < n))
        tka_strbuf_grow(L, sb, n);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
}

static inline void tka_strbuf_append_i64(tk_State *L, tka_StrBuf *sb, int64_t v)
{
    if (tki_unlikely(sb->cap - sb->len < 32u))
        tka_strbuf_grow(L, sb, 32u);
    sb->len += (size_t)tka_fmt_i64(sb->data + sb->len, v);
}

static inline void tka_strbuf_append_fixed(tk_State *L, tka_StrBuf *sb, double d, int prec)
{
    if (tki_unlikely(sb->cap - sb->len < 64u))
        tka_strbuf_grow(L, sb, 64u);
    sb->len += (size_t)tka_fmt_fixed(sb->data + sb->len, sb->cap - sb->len, d, prec);
}

/* ---- Specialized non-escaping open-addressing hash maps (tka_NumMap & tka_StrMap) ---- */

#define TKA_NUMMAP_MAGIC 0x544B4E4Du /* 'TKNM' */
#define TKA_STRMAP_MAGIC 0x544B534Du /* 'TKSM' */
#define TKA_NMAP_EMPTY   0x7FF8000000000001ULL
#define TKA_NMAP_TOMB    0x7FF8000000000002ULL
#define TKA_SMAP_TOMB    ((tki_String *)(uintptr_t)1)

typedef struct tka_NumMapEnt {
    uint64_t kbits;
    double val;
} tka_NumMapEnt;

typedef struct tka_NumMap {
    uint32_t magic;
    uint32_t mask;
    uint32_t count;
    uint32_t used;
    tka_NumMapEnt *entries;
} tka_NumMap;

typedef struct tka_StrMapEnt {
    tki_String *key;
    double val;
} tka_StrMapEnt;

typedef struct tka_StrMap {
    uint32_t magic;
    uint32_t mask;
    uint32_t count;
    uint32_t used;
    tka_StrMapEnt *entries;
    tki_Table *anchor; /* also stored in userdata->meta so generational GC marks live keys */
    uint32_t anchor_len;
} tka_StrMap;

tka_NumMap *tka_nummap_new(tk_State *L, uint8_t dst_reg);
void tka_nummap_grow(tk_State *L, tka_NumMap *m);
TKA_NORETURN void tka_map_nan_err(tk_State *L);
TKA_NORETURN void tka_map_nil_err(tk_State *L);

tka_StrMap *tka_strmap_new(tk_State *L, uint8_t dst_reg);
void tka_strmap_grow(tk_State *L, tka_StrMap *m);
void tka_strmap_anchor_grow(tk_State *L, tka_StrMap *m, tki_String *k);

static inline tka_NumMap *tka_nummap_check(const tk_Value *v)
{
    if (tki_likely(v->tag == TKI_TUSERDATA)) {
        const tki_Udata *u = tki_udv(v);
        if (tki_likely(tki_udlen(u) >= sizeof(tka_NumMap))) {
            tka_NumMap *m = (tka_NumMap *)tki_uddata(u);
            if (tki_likely(m->magic == TKA_NUMMAP_MAGIC))
                return m;
        }
    }
    return NULL;
}

static inline tka_StrMap *tka_strmap_check(const tk_Value *v)
{
    if (tki_likely(v->tag == TKI_TUSERDATA)) {
        const tki_Udata *u = tki_udv(v);
        if (tki_likely(tki_udlen(u) >= sizeof(tka_StrMap))) {
            tka_StrMap *m = (tka_StrMap *)tki_uddata(u);
            if (tki_likely(m->magic == TKA_STRMAP_MAGIC))
                return m;
        }
    }
    return NULL;
}

static inline uint32_t tka_nummap_hash(double k, uint64_t *out_kb)
{
    uint64_t x;
    k += 0.0; /* normalize -0.0 to +0.0 */
    memcpy(&x, &k, 8);
    *out_kb = x;
    x ^= x >> 32;
    x *= 0xD6E8FEB86659FD93ULL;
    x ^= x >> 32;
    return (uint32_t)x;
}

static inline void tka_nummap_get_val(const tka_NumMap *m, double k, tk_Value *dst)
{
    uint64_t kb;
    uint32_t mask, idx;
    const tka_NumMapEnt *ents;
    if (tki_unlikely(k != k || !m || m->count == 0)) {
        tki_setnil(dst);
        return;
    }
    mask = m->mask;
    ents = m->entries;
    idx = tka_nummap_hash(k, &kb) & mask;
    for (;;) {
        uint64_t ek = ents[idx].kbits;
        if (ek == kb) {
            tki_setnum(dst, ents[idx].val);
            return;
        }
        if (ek == TKA_NMAP_EMPTY) {
            tki_setnil(dst);
            return;
        }
        idx = (idx + 1u) & mask;
    }
}

static inline void tka_nummap_set(tk_State *L, tka_NumMap *m, double k, double v)
{
    uint64_t kb;
    uint32_t mask, idx;
    tka_NumMapEnt *ents, *tomb = NULL;
    if (tki_unlikely(k != k))
        tka_map_nan_err(L);
    if (tki_unlikely(!m->entries || (m->used + 1u) * 3u >= (m->mask + 1u) * 2u))
        tka_nummap_grow(L, m);
    mask = m->mask;
    ents = m->entries;
    idx = tka_nummap_hash(k, &kb) & mask;
    for (;;) {
        tka_NumMapEnt *e = &ents[idx];
        uint64_t ek = e->kbits;
        if (ek == kb) {
            e->val = v;
            return;
        }
        if (ek == TKA_NMAP_EMPTY) {
            if (tomb) {
                tomb->kbits = kb;
                tomb->val = v;
            } else {
                e->kbits = kb;
                e->val = v;
                m->used++;
            }
            m->count++;
            return;
        }
        if (ek == TKA_NMAP_TOMB && !tomb)
            tomb = e;
        idx = (idx + 1u) & mask;
    }
}

static inline void tka_nummap_del(tka_NumMap *m, double k)
{
    uint64_t kb;
    uint32_t mask, idx;
    tka_NumMapEnt *ents;
    if (tki_unlikely(k != k || !m || m->count == 0))
        return;
    mask = m->mask;
    ents = m->entries;
    idx = tka_nummap_hash(k, &kb) & mask;
    for (;;) {
        uint64_t ek = ents[idx].kbits;
        if (ek == kb) {
            ents[idx].kbits = TKA_NMAP_TOMB;
            m->count--;
            return;
        }
        if (ek == TKA_NMAP_EMPTY)
            return;
        idx = (idx + 1u) & mask;
    }
}

static inline void tka_strmap_get_val(const tka_StrMap *m, const tk_Value *rk, tk_Value *dst)
{
    const tki_String *k;
    uint32_t mask, idx;
    const tka_StrMapEnt *ents;
    if (tki_unlikely(rk->tag != TKI_TSTRING || !m || m->count == 0)) {
        tki_setnil(dst);
        return;
    }
    k = tki_strv(rk);
    mask = m->mask;
    ents = m->entries;
    idx = k->hash & mask;
    for (;;) {
        const tki_String *ek = ents[idx].key;
        if (ek == k) {
            tki_setnum(dst, ents[idx].val);
            return;
        }
        if (ek == NULL) {
            tki_setnil(dst);
            return;
        }
        idx = (idx + 1u) & mask;
    }
}

static inline void tka_strmap_set(tk_State *L, tka_StrMap *m, const tk_Value *rk, double v)
{
    tki_String *k;
    uint32_t mask, idx;
    tka_StrMapEnt *ents, *tomb = NULL;
    if (tki_unlikely(rk->tag != TKI_TSTRING))
        tka_map_nil_err(L);
    k = tki_strv(rk);
    if (tki_unlikely(!m->entries || (m->used + 1u) * 3u >= (m->mask + 1u) * 2u))
        tka_strmap_grow(L, m);
    mask = m->mask;
    ents = m->entries;
    idx = k->hash & mask;
    for (;;) {
        tka_StrMapEnt *e = &ents[idx];
        tki_String *ek = e->key;
        if (ek == k) {
            e->val = v;
            return;
        }
        if (ek == NULL) {
            if (tomb) {
                tomb->key = k;
                tomb->val = v;
            } else {
                e->key = k;
                e->val = v;
                m->used++;
            }
            m->count++;
            if (tki_likely(m->anchor_len < m->anchor->asize)) {
                tki_setstr(&m->anchor->array[m->anchor_len++], k);
                tki_barrierobj(L->g, &m->anchor->h, &k->h);
            } else {
                tka_strmap_anchor_grow(L, m, k);
            }
            return;
        }
        if (ek == TKA_SMAP_TOMB && !tomb)
            tomb = e;
        idx = (idx + 1u) & mask;
    }
}

static inline void tka_strmap_del(tka_StrMap *m, const tk_Value *rk)
{
    const tki_String *k;
    uint32_t mask, idx;
    tka_StrMapEnt *ents;
    if (tki_unlikely(rk->tag != TKI_TSTRING || !m || m->count == 0))
        return;
    k = tki_strv(rk);
    mask = m->mask;
    ents = m->entries;
    idx = k->hash & mask;
    for (;;) {
        tki_String *ek = ents[idx].key;
        if (ek == k) {
            ents[idx].key = TKA_SMAP_TOMB;
            m->count--;
            return;
        }
        if (ek == NULL)
            return;
        idx = (idx + 1u) & mask;
    }
}

#else

/* Public-header-only forward declaration for external consumers. */
#ifndef TKA_VEC3_DEFINED
#define TKA_VEC3_DEFINED
typedef struct tka_Vec3 {
    float x, y, z;
} tka_Vec3;
#endif

int tka_init_module(tk_State *L, const tka_ModuleDesc *desc);
int tka_init_module_env(tk_State *L, const tka_ModuleDesc *desc, int env_idx);
void tka_openrequire(tk_State *L);

#endif /* TORK_AOT_INLINE_VM */

#ifdef __cplusplus
}
#endif

#endif
