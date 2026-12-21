/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The integer library (docs/library/README.md): what the integer operators
** (docs/language/values.md) do not cover: rem, the unsigned forms, clamp,
** bit operations and shifts on the callable type value Int
** (docs/library/README.md#type-values), which converts.
*/
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "tork_lib.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_INTEGER

static int64_t checki(tk_State *L, int arg)
{
    int ok;
    int64_t v = tk_tointegerx(L, arg, &ok);
    if (!ok)
        tkL_typeerror(L, arg, "integer");
    return v;
}

static int64_t opti(tk_State *L, int arg, int64_t def)
{
    return tk_type(L, arg) <= TK_TNIL ? def : checki(L, arg);
}

static int pushi(tk_State *L, int64_t v)
{
    tk_pushinteger(L, v);
    return 1;
}

static int pushb(tk_State *L, int b)
{
    tk_pushboolean(L, b);
    return 1;
}

static uint64_t checku(tk_State *L, int arg) { return (uint64_t)checki(L, arg); }

/* Int.exactly(x), Int(exactly: x): the integer equal to the number x, or
   nil. */
static int i_exactly(tk_State *L)
{
    double x = tkL_checknumber(L, 1);
    if (x >= -9223372036854775808.0 && x < 9223372036854775808.0 && (double)(int64_t)x == x)
        return pushi(L, (int64_t)x);
    tk_pushnil(L);
    return 1;
}

/* Int(s), Int(s, radix: b): nil when s is not an integer. */
static int fromstring(tk_State *L)
{
    size_t len;
    const char *s = tkL_checklstring(L, 1, &len);
    int base = tkL_optint(L, 2, 10);
    char *end;
    int64_t v;
    tkL_argcheck(L, 2 <= base && base <= 36, 2, "radix out of range");
    errno = 0;
    if (base == 10) {
        v = (int64_t)strtoll(s, &end, 10);
        if (end != s && (*end == 'x' || *end == 'X')) {
            errno = 0;
            v = (int64_t)strtoull(s, &end, 16);
        }
    } else {
        v = (int64_t)strtoull(s, &end, base);
    }
    if (errno == 0 && end != s) {
        while ((size_t)(end - s) < len && isspace((unsigned char)*end))
            end++;
        if ((size_t)(end - s) == len)
            return pushi(L, v);
    }
    tk_pushnil(L);
    return 1;
}


/* rem has the sign of the dividend; % on integers has the divisor's
   (docs/language/values.md). */
static int i_rem(tk_State *L)
{
    int64_t a = checki(L, 1), b = checki(L, 2);
    if (b == 0)
        tkL_error(L, "division by zero");
    return pushi(L, a == INT64_MIN && b == -1 ? 0 : a % b);
}

static int i_udiv(tk_State *L)
{
    uint64_t a = checku(L, 1), b = checku(L, 2);
    if (b == 0)
        tkL_error(L, "division by zero");
    return pushi(L, (int64_t)(a / b));
}

static int i_urem(tk_State *L)
{
    uint64_t a = checku(L, 1), b = checku(L, 2);
    if (b == 0)
        tkL_error(L, "division by zero");
    return pushi(L, (int64_t)(a % b));
}

static int i_clamp(tk_State *L)
{
    int64_t a = checki(L, 1), lo = checki(L, 2), hi = checki(L, 3);
    tkL_argcheck(L, lo <= hi, 3, "max must be greater than or equal to min");
    return pushi(L, a < lo ? lo : a > hi ? hi : a);
}

/* band, bor, bxor and btest over every argument. */
static uint64_t fold(tk_State *L, int op)
{
    int n = tk_gettop(L), i;
    uint64_t r = op == 0 ? ~(uint64_t)0 : 0;
    for (i = 1; i <= n; i++) {
        uint64_t x = checku(L, i);
        r = op == 0 ? r & x : op == 1 ? r | x : r ^ x;
    }
    return r;
}

static int i_band(tk_State *L) { return pushi(L, (int64_t)fold(L, 0)); }
static int i_bor(tk_State *L) { return pushi(L, (int64_t)fold(L, 1)); }
static int i_bxor(tk_State *L) { return pushi(L, (int64_t)fold(L, 2)); }
static int i_btest(tk_State *L) { return pushb(L, fold(L, 0) != 0); }
static int i_bnot(tk_State *L) { return pushi(L, (int64_t)~checku(L, 1)); }

#define COMPARE(fname, type, op) \
    static int fname(tk_State *L) \
    { \
        type a = (type)checki(L, 1); \
        return pushb(L, a op (type)checki(L, 2)); \
    }

COMPARE(i_ult, uint64_t, <)
COMPARE(i_ule, uint64_t, <=)
COMPARE(i_ugt, uint64_t, >)
COMPARE(i_uge, uint64_t, >=)

/* Logical shifts; a negative count shifts the other way, and 64 or more
   clears the value. */
static uint64_t shl(uint64_t n, int64_t i)
{
    if (i < -63 || i > 63)
        return 0;
    return i < 0 ? n >> -i : n << i;
}

static int i_lshift(tk_State *L)
{
    uint64_t n = checku(L, 1);
    return pushi(L, (int64_t)shl(n, checki(L, 2)));
}

static int i_rshift(tk_State *L)
{
    uint64_t n = checku(L, 1);
    int64_t i = checki(L, 2);
    return pushi(L, (int64_t)(i < -63 || i > 63 ? 0 : i < 0 ? n << -i : n >> i));
}

static int i_arshift(tk_State *L)
{
    int64_t n = checki(L, 1), i = checki(L, 2);
    if (i >= -63 && i <= 63) {
        if (i < 0)
            return pushi(L, (int64_t)((uint64_t)n << -i));
        /* Right shift that copies the sign bit, without relying on the
           compiler's signed shift. */
        return pushi(L, n < 0 ? (int64_t)~(~(uint64_t)n >> i) : (int64_t)((uint64_t)n >> i));
    }
    return pushi(L, i < -63 ? 0 : n < 0 ? -1 : 0);
}

static int i_lrotate(tk_State *L)
{
    uint64_t n = checku(L, 1);
    unsigned s = (unsigned)(checku(L, 2) % 64);
    return pushi(L, (int64_t)(s ? (n << s) | (n >> (64 - s)) : n));
}

static int i_rrotate(tk_State *L)
{
    uint64_t n = checku(L, 1);
    unsigned s = (unsigned)(checku(L, 2) % 64);
    return pushi(L, (int64_t)(s ? (n >> s) | (n << (64 - s)) : n));
}

static uint64_t mask64(int64_t w) { return ~(uint64_t)0 >> (64 - w); }

static int i_extract(tk_State *L)
{
    uint64_t n = checku(L, 1);
    int64_t f = checki(L, 2), w = opti(L, 3, 1);
    tkL_argcheck(L, 0 <= f, 2, "field cannot be negative");
    tkL_argcheck(L, 0 < w, 3, "width must be positive");
    if (f > 63 || w > 64 - f)
        tkL_error(L, "trying to access non-existent bits");
    return pushi(L, (int64_t)((n >> f) & mask64(w)));
}

static int i_replace(tk_State *L)
{
    uint64_t n = checku(L, 1), r = checku(L, 2), m;
    int64_t f = checki(L, 3), w = opti(L, 4, 1);
    tkL_argcheck(L, 0 <= f, 3, "field cannot be negative");
    tkL_argcheck(L, 0 < w, 4, "width must be positive");
    if (f > 63 || w > 64 - f)
        tkL_error(L, "trying to access non-existent bits");
    m = mask64(w);
    return pushi(L, (int64_t)((n & ~(m << f)) | ((r & m) << f)));
}

static int i_countlz(tk_State *L)
{
    uint64_t n = checku(L, 1);
    int c = 0;
    if (n == 0)
        return pushi(L, 64);
    while (!(n >> 63)) {
        n <<= 1;
        c++;
    }
    return pushi(L, c);
}

static int i_popcount(tk_State *L)
{
    uint64_t n = checku(L, 1);
    int c = 0;
    while (n) {
        n &= n - 1;
        c++;
    }
    return pushi(L, c);
}

static int i_countrz(tk_State *L)
{
    uint64_t n = checku(L, 1);
    int c = 0;
    if (n == 0)
        return pushi(L, 64);
    while (!(n & 1)) {
        n >>= 1;
        c++;
    }
    return pushi(L, c);
}

/* Int(x): a number truncated toward zero, a string parsed, an Int
   unchanged. The type value's table comes first. */
static int t_int(tk_State *L)
{
    tk_remove(L, 1);
    switch (tk_type(L, 1)) {
    case TK_TINTEGER:
        tk_settop(L, 1);
        return 1;
    case TK_TSTRING:
        return fromstring(L);
    case TK_TNUMBER: {
        double x = tk_tonumber(L, 1);
        if (!(x >= -9223372036854775808.0 && x < 9223372036854775808.0)) {
            char buf[64];
            snprintf(buf, sizeof buf, "%.17g", x);
            tkL_error(L, "cannot convert %s to Int", buf);
        }
        return pushi(L, (int64_t)x);
    }
    default:
        tkL_typeerror(L, 1, "number, string or Int");
        return 0;
    }
}

static int i_bswap(tk_State *L)
{
    uint64_t a = checku(L, 1), r = 0;
    int i;
    for (i = 0; i < 8; i++)
        r = (r << 8) | ((a >> (8 * i)) & 0xFF);
    return pushi(L, (int64_t)r);
}

static const tkL_Reg intlib[] = {
    {"arithmeticShiftedRight", i_arshift}, {"bitAnd", i_band}, {"bitNot", i_bnot},
    {"bitOr", i_bor}, {"bitXor", i_bxor}, {"bits", i_extract}, {"byteSwapped", i_bswap},
    {"clamped", i_clamp}, {"hasCommonBits", i_btest}, {"leadingZeroBitCount", i_countlz},
    {"nonzeroBitCount", i_popcount}, {"remainder", i_rem}, {"replacingBits", i_replace},
    {"rotatedLeft", i_lrotate}, {"rotatedRight", i_rrotate}, {"shiftedLeft", i_lshift},
    {"shiftedRight", i_rshift}, {"trailingZeroBitCount", i_countrz},
    {"unsignedDivide", i_udiv}, {"unsignedGreater", i_ugt}, {"unsignedGreaterOrEqual", i_uge},
    {"unsignedLess", i_ult}, {"unsignedLessOrEqual", i_ule}, {"unsignedRemainder", i_urem},
    {NULL, NULL}
};

int tk_openinteger(tk_State *L)
{
    tki_typevalue(L, "Int", t_int);
    tkL_register(L, NULL, intlib);
    tk_pushcfunction(L, i_exactly, "exactly");
    tk_setfield(L, -2, "exactly");
    tk_pushinteger(L, INT64_MAX);
    tk_setfield(L, -2, "max");
    tk_pushinteger(L, INT64_MIN);
    tk_setfield(L, -2, "min");
    tki_registerbuiltins(L, "Int");
    tk_pop(L, 1);
    return 0;
}

#endif
