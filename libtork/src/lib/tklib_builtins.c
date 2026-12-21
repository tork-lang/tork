/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The register-based versions of library functions (docs/internals/instructions.md),
** called by BUILTIN on the argument registers. Each handles only plain
** numbers and strings and returns -1 for anything else, so the C function
** runs and gives the error or the conversion; both compute with the
** helpers of tklib_builtins.h, so results are identical.
*/
#include <math.h>

#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tk_vm.h"
#include "tklib_builtins.h"

#define ISNUM(v) ((v)->tag == TKI_TNUMBER)

#ifndef TORK_NO_LIB_STRING

/* string.byte with a position: one byte, or none past the end. */
static int fast_byte(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    tki_String *s;
    int64_t i, j;
    (void)L;
    (void)nres;
    if (na < 1 || na > 2 || a[0].tag != TKI_TSTRING || (na == 2 && !ISNUM(&a[1])))
        return -1;
    s = tki_strv(&a[0]);
    if (na == 2) {
        double d = a[1].u.num;
        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0))
            return -1;
        i = (int64_t)d;
        if ((double)i != d)
            return -1;
    } else {
        i = 1;
    }
    i = j = tki_spos(i, s->len);
    if (i < 1)
        i = 1;
    if (j > (int64_t)s->len)
        j = s->len;
    if (i > j)
        return 0;
    tki_setnum(res, (unsigned char)tki_strdata(s)[i - 1]);
    return 1;
}

static int fast_char(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    char buf[8];
    int i;
    (void)nres;
    if (na > 8)
        return -1;
    for (i = 0; i < na; i++) {
        double d;
        if (!ISNUM(&a[i]))
            return -1;
        d = a[i].u.num;
        if (!(d >= 0 && d < 256) || (double)(int)d != d)
            return -1;
        buf[i] = (char)(int)d;
    }
    tki_setstr(res, tki_newlstr(L, buf, (size_t)na));
    return 1;
}

#endif

/* ---- Type values (docs/library/README.md#type-values): Int(x), Double(x),
   String(x) and Int.exactly(x). Anything the fast version does not convert
   in place (a string to parse, a value with __tostring, an error) goes to
   the C function. ---- */

/* Whether d is in Int's range: -2^63 <= d < 2^63, so NaN is not. */
#define INTRANGE(d) ((d) >= -9223372036854775808.0 && (d) < 9223372036854775808.0)

#ifndef TORK_NO_LIB_INTEGER
static int fast_int(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    (void)L;
    (void)nres;
    if (na != 1)
        return -1;
    if (a[0].tag == TKI_TINTEGER) {
        *res = a[0];
        return 1;
    }
    if (!ISNUM(&a[0]) || !INTRANGE(a[0].u.num))
        return -1;
    tki_setint(res, (int64_t)a[0].u.num);
    return 1;
}

static int fast_exactly(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    double d;
    (void)L;
    (void)nres;
    if (na != 1 || !ISNUM(&a[0]))
        return -1;
    d = a[0].u.num;
    if (INTRANGE(d) && (double)(int64_t)d == d)
        tki_setint(res, (int64_t)d);
    else
        tki_setnil(res);
    return 1;
}
#endif

static int fast_double(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    (void)L;
    (void)nres;
    if (na != 1)
        return -1;
    if (ISNUM(&a[0]))
        *res = a[0];
    else if (a[0].tag == TKI_TINTEGER)
        tki_setnum(res, (double)a[0].u.i64);
    else
        return -1;
    return 1;
}

static int fast_tostring(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    char buf[TKI_MAXNUM2STR];
    int n;
    (void)nres;
    if (na != 1)
        return -1;
    switch (a[0].tag) {
    case TKI_TSTRING:
        *res = a[0];
        return 1;
    case TKI_TNUMBER:
        n = tki_num2str(buf, a[0].u.num);
        break;
    case TKI_TINTEGER:
        n = tki_int2str(buf, a[0].u.i64);
        break;
    default:
        return -1;
    }
    tki_setstr(res, tki_newlstr(L, buf, (size_t)n));
    return 1;
}

#if !defined(TORK_NO_LIB_BIT32) || !defined(TORK_NO_LIB_VECTOR)
/* At least min arguments, every one a number (Bit32 and Vector). */
static int allnum(const tk_Value *a, int na, int min)
{
    int i;
    if (na < min)
        return 0;
    for (i = 0; i < na; i++)
        if (!ISNUM(&a[i]))
            return 0;
    return 1;
}
#endif

#ifndef TORK_NO_LIB_BIT32

/* ---- bit32: every argument a number. ---- */

#define U(i) tki_tou32(a[i].u.num)
#define I(i) tki_toint(a[i].u.num)
#define BITFN(fname, min, expr) \
    static int fname(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na) \
    { \
        (void)L; \
        (void)nres; \
        if (!allnum(a, na, min)) \
            return -1; \
        tki_setnum(res, (double)(expr)); \
        return 1; \
    }

static uint32_t fold(const tk_Value *a, int na, int op)
{
    uint32_t r = op == 0 ? 0xFFFFFFFFu : 0;
    int i;
    for (i = 0; i < na; i++)
        r = op == 0 ? r & U(i) : op == 1 ? r | U(i) : r ^ U(i);
    return r;
}

BITFN(fast_band, 0, fold(a, na, 0))
BITFN(fast_bor, 0, fold(a, na, 1))
BITFN(fast_bxor, 0, fold(a, na, 2))
BITFN(fast_bnot, 1, ~U(0))
BITFN(fast_lshift, 2, tki_bshift(U(0), I(1)))
BITFN(fast_rshift, 2, tki_bshift(U(0), I(1) == (-2147483647 - 1) ? 2147483647 : -I(1)))
BITFN(fast_arshift, 2, tki_barshift(U(0), I(1)))
BITFN(fast_lrotate, 2, tki_brot(U(0), I(1)))
BITFN(fast_rrotate, 2, tki_brot(U(0), -(I(1) & 31)))
BITFN(fast_countlz, 1, tki_bcountlz(U(0)))
BITFN(fast_countrz, 1, tki_bcountrz(U(0)))
BITFN(fast_byteswap, 1, tki_bswap32(U(0)))

static int fast_btest(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    (void)L;
    (void)nres;
    if (!allnum(a, na, 0))
        return -1;
    tki_setbool(res, fold(a, na, 0) != 0);
    return 1;
}

/* extract and replace with a valid field; anything else goes to the C
   function for its error. */
static int bitfield(const tk_Value *a, int na, int farg, int *f, int *w)
{
    if (!allnum(a, na, farg + 1) || na > farg + 2)
        return 0;
    *f = I(farg);
    *w = na > farg + 1 ? I(farg + 1) : 1;
    return 0 <= *f && *f < 32 && 0 < *w && *w <= 32 - *f;
}

static int fast_extract(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    int f, w;
    (void)L;
    (void)nres;
    if (!bitfield(a, na, 1, &f, &w))
        return -1;
    tki_setnum(res, (double)((U(0) >> f) & tki_bmask(w)));
    return 1;
}

static int fast_replace(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    int f, w;
    uint32_t m;
    (void)L;
    (void)nres;
    if (!bitfield(a, na, 2, &f, &w))
        return -1;
    m = tki_bmask(w);
    tki_setnum(res, (double)((U(0) & ~(m << f)) | ((U(1) & m) << f)));
    return 1;
}

#undef U
#undef I

#endif

#ifndef TORK_NO_LIB_VECTOR

/* ---- vector: every argument a vector (a number where the C function
   takes one). ---- */

#define ISVEC(v) ((v)->tag == TKI_TVECTOR)

static void getvec(const tk_Value *v, float *f)
{
    f[0] = v->u.vec[0];
    f[1] = v->u.vec[1];
    f[2] = v->x.vz;
}

static int allvec(const tk_Value *a, int na, int min, int max)
{
    int i;
    if (na < min || na > max)
        return 0;
    for (i = 0; i < na; i++)
        if (!ISVEC(&a[i]))
            return 0;
    return 1;
}

#define VECMAP(fname, f) \
    static int fname(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na) \
    { \
        float v[3]; \
        (void)L; \
        (void)nres; \
        if (!allvec(a, na, 1, 1)) \
            return -1; \
        getvec(&a[0], v); \
        tki_setvec(res, f(v[0]), f(v[1]), f(v[2])); \
        return 1; \
    }

VECMAP(fast_vabs, fabsf)
VECMAP(fast_vceil, ceilf)
VECMAP(fast_vfloor, floorf)
VECMAP(fast_vsign, tki_vsignf)

static int fast_vcreate(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    (void)L;
    (void)nres;
    if (na < 2 || na > 3 || !allnum(a, na, 2))
        return -1;
    tki_setvec(res, (float)a[0].u.num, (float)a[1].u.num, na == 3 ? (float)a[2].u.num : 0.0f);
    return 1;
}

static int fast_vmagnitude(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    float v[3];
    (void)L;
    (void)nres;
    if (!allvec(a, na, 1, 1))
        return -1;
    getvec(&a[0], v);
    tki_setnum(res, sqrtf(tki_vdot(v, v)));
    return 1;
}

static int fast_vnormalize(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    float v[3], r[3];
    (void)L;
    (void)nres;
    if (!allvec(a, na, 1, 1))
        return -1;
    getvec(&a[0], v);
    tki_vnormalize(r, v);
    tki_setvec(res, r[0], r[1], r[2]);
    return 1;
}

static int fast_vcross(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    float x[3], y[3], r[3];
    (void)L;
    (void)nres;
    if (!allvec(a, na, 2, 2))
        return -1;
    getvec(&a[0], x);
    getvec(&a[1], y);
    tki_vcross(r, x, y);
    tki_setvec(res, r[0], r[1], r[2]);
    return 1;
}

static int fast_vdot(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    float x[3], y[3];
    (void)L;
    (void)nres;
    if (!allvec(a, na, 2, 2))
        return -1;
    getvec(&a[0], x);
    getvec(&a[1], y);
    tki_setnum(res, tki_vdot(x, y));
    return 1;
}

static int fast_vclamp(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    float v[3], lo[3], hi[3];
    (void)L;
    (void)nres;
    if (!allvec(a, na, 3, 3))
        return -1;
    getvec(&a[0], v);
    getvec(&a[1], lo);
    getvec(&a[2], hi);
    if (!(lo[0] <= hi[0] && lo[1] <= hi[1] && lo[2] <= hi[2]))
        return -1;
    tki_setvec(res, tki_vclampf(v[0], lo[0], hi[0]), tki_vclampf(v[1], lo[1], hi[1]), tki_vclampf(v[2], lo[2], hi[2]));
    return 1;
}

static int vminmax(tk_Value *res, const tk_Value *a, int na, int max)
{
    float r[3], b[3];
    int i, c;
    if (!allvec(a, na, 1, 255))
        return -1;
    getvec(&a[0], r);
    for (i = 1; i < na; i++) {
        getvec(&a[i], b);
        for (c = 0; c < 3; c++)
            if (max ? b[c] > r[c] : b[c] < r[c])
                r[c] = b[c];
    }
    tki_setvec(res, r[0], r[1], r[2]);
    return 1;
}

static int fast_vmin(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    (void)L;
    (void)nres;
    return vminmax(res, a, na, 0);
}

static int fast_vmax(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    (void)L;
    (void)nres;
    return vminmax(res, a, na, 1);
}

static int fast_vlerp(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na)
{
    float x[3], y[3], t;
    (void)L;
    (void)nres;
    if (na != 3 || !ISVEC(&a[0]) || !ISVEC(&a[1]) || !ISNUM(&a[2]))
        return -1;
    getvec(&a[0], x);
    getvec(&a[1], y);
    t = (float)a[2].u.num;
    tki_setvec(res, tki_vlerpf(x[0], y[0], t), tki_vlerpf(x[1], y[1], t), tki_vlerpf(x[2], y[2], t));
    return 1;
}

#endif

#ifndef TORK_NO_LIB_BUFFER

/* ---- buffer: a buffer, an integral offset in bounds, and a number to
   write. ---- */

static int bufargs(const tk_Value *a, int na, int want, size_t size, char **p)
{
    double o;
    tki_Buffer *b;
    if (na != want || a[0].tag != TKI_TBUFFER || !ISNUM(&a[1]) || (want == 3 && !ISNUM(&a[2])))
        return 0;
    o = a[1].u.num;
    b = tki_bufv(&a[0]);
    if (!(o >= -2147483648.0 && o < 2147483648.0) || (double)(int)o != o || tki_bufout((int)o, b->len, size))
        return 0;
    *p = tki_bufdata(b) + (int)o;
    return 1;
}

#define BUFREAD(fname, T) \
    static int fname(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na) \
    { \
        char *p; \
        T v; \
        (void)L; \
        (void)nres; \
        if (!bufargs(a, na, 2, sizeof(T), &p)) \
            return -1; \
        memcpy(&v, p, sizeof(T)); \
        tki_setnum(res, (double)v); \
        return 1; \
    }

/* b.writeInt8(v, at: o): the value before the offset. */
#define BUFWRITE(fname, T, conv) \
    static int fname(tk_State *L, tk_Value *res, int nres, const tk_Value *a, int na) \
    { \
        tk_Value at[2]; \
        char *p; \
        T v; \
        (void)L; \
        (void)res; \
        (void)nres; \
        if (na != 3 || !ISNUM(&a[1])) \
            return -1; \
        at[0] = a[0]; \
        at[1] = a[2]; \
        if (!bufargs(at, 2, 2, sizeof(T), &p)) \
            return -1; \
        v = (T)conv(a[1].u.num); \
        memcpy(p, &v, sizeof(T)); \
        return 0; \
    }

#define ASNUMBER(d) (d)
BUFREAD(fast_readi8, int8_t)
BUFREAD(fast_readu8, uint8_t)
BUFREAD(fast_readi16, int16_t)
BUFREAD(fast_readu16, uint16_t)
BUFREAD(fast_readi32, int32_t)
BUFREAD(fast_readu32, uint32_t)
BUFREAD(fast_readf32, float)
BUFREAD(fast_readf64, double)
BUFWRITE(fast_writei8, int8_t, tki_tou32)
BUFWRITE(fast_writeu8, uint8_t, tki_tou32)
BUFWRITE(fast_writei16, int16_t, tki_tou32)
BUFWRITE(fast_writeu16, uint16_t, tki_tou32)
BUFWRITE(fast_writei32, int32_t, tki_tou32)
BUFWRITE(fast_writeu32, uint32_t, tki_tou32)
BUFWRITE(fast_writef32, float, ASNUMBER)
BUFWRITE(fast_writef64, double, ASNUMBER)

#endif

/* A left-out library (TORK_NO_LIB_<NAME>) has no fast versions: its
   functions are never registered, so the table entries are never read. */
#ifdef TORK_NO_LIB_STRING
#define STRING(f) NULL
#else
#define STRING(f) f
#endif
#ifdef TORK_NO_LIB_BIT32
#define BIT32(f) NULL
#else
#define BIT32(f) f
#endif
#ifdef TORK_NO_LIB_VECTOR
#define VECTOR(f) NULL
#else
#define VECTOR(f) f
#endif
#ifdef TORK_NO_LIB_BUFFER
#define BUFFER(f) NULL
#else
#define BUFFER(f) f
#endif

static const struct {
    const char *lib, *name;
    tki_Builtin fast;
} fasts[TK_NBUILTINS] = {
#define FAST_STRING_BYTE STRING(fast_byte)
#define FAST_STRING_CHAR STRING(fast_char)
#define FAST_BIT32_ARSHIFT BIT32(fast_arshift)
#define FAST_BIT32_BAND BIT32(fast_band)
#define FAST_BIT32_BNOT BIT32(fast_bnot)
#define FAST_BIT32_BOR BIT32(fast_bor)
#define FAST_BIT32_BTEST BIT32(fast_btest)
#define FAST_BIT32_BXOR BIT32(fast_bxor)
#define FAST_BIT32_BYTESWAP BIT32(fast_byteswap)
#define FAST_BIT32_COUNTLZ BIT32(fast_countlz)
#define FAST_BIT32_COUNTRZ BIT32(fast_countrz)
#define FAST_BIT32_EXTRACT BIT32(fast_extract)
#define FAST_BIT32_LROTATE BIT32(fast_lrotate)
#define FAST_BIT32_LSHIFT BIT32(fast_lshift)
#define FAST_BIT32_REPLACE BIT32(fast_replace)
#define FAST_BIT32_RROTATE BIT32(fast_rrotate)
#define FAST_BIT32_RSHIFT BIT32(fast_rshift)
#define FAST_VECTOR_ABS VECTOR(fast_vabs)
#define FAST_VECTOR_CEIL VECTOR(fast_vceil)
#define FAST_VECTOR_CLAMP VECTOR(fast_vclamp)
#define FAST_VECTOR_CREATE VECTOR(fast_vcreate)
#define FAST_VECTOR_CROSS VECTOR(fast_vcross)
#define FAST_VECTOR_DOT VECTOR(fast_vdot)
#define FAST_VECTOR_FLOOR VECTOR(fast_vfloor)
#define FAST_VECTOR_LERP VECTOR(fast_vlerp)
#define FAST_VECTOR_MAGNITUDE VECTOR(fast_vmagnitude)
#define FAST_VECTOR_MAX VECTOR(fast_vmax)
#define FAST_VECTOR_MIN VECTOR(fast_vmin)
#define FAST_VECTOR_NORMALIZE VECTOR(fast_vnormalize)
#define FAST_VECTOR_SIGN VECTOR(fast_vsign)
#define FAST_BUFFER_READI8 BUFFER(fast_readi8)
#define FAST_BUFFER_READU8 BUFFER(fast_readu8)
#define FAST_BUFFER_READI16 BUFFER(fast_readi16)
#define FAST_BUFFER_READU16 BUFFER(fast_readu16)
#define FAST_BUFFER_READI32 BUFFER(fast_readi32)
#define FAST_BUFFER_READU32 BUFFER(fast_readu32)
#define FAST_BUFFER_READF32 BUFFER(fast_readf32)
#define FAST_BUFFER_READF64 BUFFER(fast_readf64)
#define FAST_BUFFER_WRITEI8 BUFFER(fast_writei8)
#define FAST_BUFFER_WRITEU8 BUFFER(fast_writeu8)
#define FAST_BUFFER_WRITEI16 BUFFER(fast_writei16)
#define FAST_BUFFER_WRITEU16 BUFFER(fast_writeu16)
#define FAST_BUFFER_WRITEI32 BUFFER(fast_writei32)
#define FAST_BUFFER_WRITEU32 BUFFER(fast_writeu32)
#define FAST_BUFFER_WRITEF32 BUFFER(fast_writef32)
#define FAST_BUFFER_WRITEF64 BUFFER(fast_writef64)
#ifdef TORK_NO_LIB_INTEGER
#define FAST_TYPE_INT NULL
#define FAST_INT_EXACTLY NULL
#else
#define FAST_TYPE_INT fast_int
#define FAST_INT_EXACTLY fast_exactly
#endif
#define FAST_TYPE_DOUBLE fast_double
#define FAST_TYPE_STRING fast_tostring
#define TK_BIFAST(id, lib, name) {lib, name, FAST_##id},
    TK_BUILTINS(TK_BIFAST)
#undef TK_BIFAST
};

void tki_registerbuiltins(tk_State *L, const char *lib)
{
    tki_Global *g = L->g;
    int id;
    for (id = 0; id < TK_NBUILTINS; id++) {
        if (strcmp(fasts[id].lib, lib) != 0)
            continue;
        /* A type value comes with its library (Int with integer), so the
           ones not opened yet are skipped and registered when they are. */
        if (tk_getfield(L, -1, fasts[id].name) != ((TK_BIISTYPE(id) || id == TK_BI_VECTOR_CREATE) ? TK_TTABLE : TK_TFUNCTION)) {
            tki_assert(*lib == 0);
            tk_pop(L, 1);
            continue;
        }
        g->builtins[id].obj = L->top[-1].u.obj;
        g->builtins[id].tag = L->top[-1].tag;
        /* Fixed, not a root (docs/internals/gc.md): the fast path compares its
           address, so it is never freed and reused. Once unreachable it is
           never dereferenced again. */
        tki_fix(g->builtins[id].obj);
        g->builtins[id].fast = fasts[id].fast;
        tk_pop(L, 1);
    }
}

/* The global type value name (docs/library/README.md#type-values): a table
   whose __call runs init, made by the first library that needs it, so
   several add members (String gets format from string, unicodeScalars from
   utf8). Pushes it. */
void tki_typevalue(tk_State *L, const char *name, tk_CFunction init)
{
    if (tk_getglobal(L, name) != TK_TTABLE) {
        tk_pop(L, 1);
        tk_createtable(L, 0, 4);
        tk_createtable(L, 0, 1);
        tk_setmetatable(L, -2);
        tk_pushvalue(L, -1);
        tk_setglobal(L, name);
    }
    if (init) {
        tk_getmetatable(L, -1);
        tk_pushcfunction(L, init, name);
        tk_setfield(L, -2, "__call");
        tk_pop(L, 1);
        tk_pushvalue(L, TK_GLOBALSINDEX);
        tki_registerbuiltins(L, "");
        tk_pop(L, 1);
    }
}

/* The method table of strings or buffers (docs/library/README.md): the
   __index table of the type's metatable, made on first use. Pushes it. */
void tki_methodtable(tk_State *L, int type)
{
    if (type == TK_TSTRING)
        tk_pushstring(L, "");
    else
        (void)tk_newbuffer(L, 0);
    if (!tk_getmetatable(L, -1)) {
        tk_createtable(L, 0, 1);
        tk_createtable(L, 0, 32);
        tk_setfield(L, -2, "__index");
        tk_pushvalue(L, -1);
        tk_setmetatable(L, -3);
    }
    tk_getfield(L, -1, "__index");
    tk_replace(L, -3);
    tk_pop(L, 1);
}
