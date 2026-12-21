/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The bit32 library (docs/library/README.md): 32-bit operations and their
** messages. Every function also has a BUILTIN version; both compute with
** the helpers of tklib_builtins.h.
*/
#include "tork_lib.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_BIT32

static uint32_t checku32(tk_State *L, int arg)
{
    return tki_tou32(tkL_checknumber(L, arg));
}

static int pushu32(tk_State *L, uint32_t v)
{
    tk_pushnumber(L, (double)v);
    return 1;
}

static uint32_t andall(tk_State *L)
{
    int n = tk_gettop(L), i;
    uint32_t r = 0xFFFFFFFFu;
    for (i = 1; i <= n; i++)
        r &= checku32(L, i);
    return r;
}

static int b_band(tk_State *L) { return pushu32(L, andall(L)); }

static int b_btest(tk_State *L)
{
    tk_pushboolean(L, andall(L) != 0);
    return 1;
}

static int b_bor(tk_State *L)
{
    int n = tk_gettop(L), i;
    uint32_t r = 0;
    for (i = 1; i <= n; i++)
        r |= checku32(L, i);
    return pushu32(L, r);
}

static int b_bxor(tk_State *L)
{
    int n = tk_gettop(L), i;
    uint32_t r = 0;
    for (i = 1; i <= n; i++)
        r ^= checku32(L, i);
    return pushu32(L, r);
}

static int b_bnot(tk_State *L) { return pushu32(L, ~checku32(L, 1)); }

static int b_lshift(tk_State *L)
{
    uint32_t r = checku32(L, 1);
    return pushu32(L, tki_bshift(r, tkL_checkint(L, 2)));
}

static int b_rshift(tk_State *L)
{
    uint32_t r = checku32(L, 1);
    int i = tkL_checkint(L, 2);
    return pushu32(L, tki_bshift(r, i == (-2147483647 - 1) ? 2147483647 : -i));
}

static int b_arshift(tk_State *L)
{
    uint32_t r = checku32(L, 1);
    return pushu32(L, tki_barshift(r, tkL_checkint(L, 2)));
}

static int b_lrotate(tk_State *L)
{
    uint32_t r = checku32(L, 1);
    return pushu32(L, tki_brot(r, tkL_checkint(L, 2)));
}

static int b_rrotate(tk_State *L)
{
    uint32_t r = checku32(L, 1);
    return pushu32(L, tki_brot(r, -(tkL_checkint(L, 2) & 31)));
}

/* The field and width arguments from farg, checked. */
static int fieldargs(tk_State *L, int farg, int *width)
{
    int f = tkL_checkint(L, farg), w = tkL_optint(L, farg + 1, 1);
    tkL_argcheck(L, 0 <= f, farg, "field cannot be negative");
    tkL_argcheck(L, 0 < w, farg + 1, "width must be positive");
    if (f >= 32 || w > 32 - f)
        tkL_error(L, "trying to access non-existent bits");
    *width = w;
    return f;
}

static int b_extract(tk_State *L)
{
    uint32_t r = checku32(L, 1);
    int w, f = fieldargs(L, 2, &w);
    return pushu32(L, (r >> f) & tki_bmask(w));
}

static int b_replace(tk_State *L)
{
    uint32_t r = checku32(L, 1), v = checku32(L, 2), m;
    int w, f = fieldargs(L, 3, &w);
    m = tki_bmask(w);
    return pushu32(L, (r & ~(m << f)) | ((v & m) << f));
}

static int b_countlz(tk_State *L) { return pushu32(L, tki_bcountlz(checku32(L, 1))); }
static int b_countrz(tk_State *L) { return pushu32(L, tki_bcountrz(checku32(L, 1))); }
static int b_popcount(tk_State *L)
{
    uint32_t n = checku32(L, 1);
    uint32_t c = 0;
    while (n) {
        n &= n - 1;
        c++;
    }
    return pushu32(L, c);
}

static int b_byteswap(tk_State *L) { return pushu32(L, tki_bswap32(checku32(L, 1))); }

static const tkL_Reg bitlib[] = {
    {"arithmeticShiftedRight", b_arshift},
    {"bitAnd", b_band},
    {"bitNot", b_bnot},
    {"bitOr", b_bor},
    {"hasCommonBits", b_btest},
    {"bitXor", b_bxor},
    {"byteSwapped", b_byteswap},
    {"leadingZeroBitCount", b_countlz},
    {"nonzeroBitCount", b_popcount},
    {"trailingZeroBitCount", b_countrz},
    {"bits", b_extract},
    {"rotatedLeft", b_lrotate},
    {"shiftedLeft", b_lshift},
    {"replacingBits", b_replace},
    {"rotatedRight", b_rrotate},
    {"shiftedRight", b_rshift},
    {NULL, NULL}
};

int tk_openbit32(tk_State *L)
{
    tk_createtable(L, 0, 16);
    tkL_register(L, NULL, bitlib);
    tki_registerbuiltins(L, "Bit32");
    tk_setglobal(L, "Bit32");
    return 0;
}

#endif
