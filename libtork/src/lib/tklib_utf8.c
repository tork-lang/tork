/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** UTF-8 (docs/library/README.md): String(unicodeScalars:), s.byteOffset(
** ofCharacter:) and String.characterPattern; 1-based byte positions.
** Encoding rejects code points past U+10FFFF.
*/
#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_UTF8

#define MAXCODE 0x10FFFF
#define iscont(p) ((*(const unsigned char *)(p) & 0xC0) == 0x80)

/* A position where a negative n means len + n + 1; before the start is 0. */
static int upos(int pos, size_t len)
{
    if (pos >= 0)
        return pos;
    if ((size_t)0 - (size_t)pos > len)
        return 0;
    return (int)len + pos + 1;
}

/* The UTF-8 bytes of code, at the end of buf[8]; returns how many. */
static int encode(char *buf, unsigned code)
{
    int n = 1;
    if (code < 0x80) {
        buf[7] = (char)code;
        return 1;
    }
    {
        unsigned room = 0x3F; /* what still fits in the first byte */
        do {
            buf[8 - n++] = (char)(0x80 | (code & 0x3F));
            code >>= 6;
            room >>= 1;
        } while (code > room);
        buf[8 - n] = (char)((~room << 1) | code);
    }
    return n;
}

static int u_char(tk_State *L)
{
    int n = tk_gettop(L), i;
    size_t used = 0;
    char buf[8], *p;
    tki_gccheck(L);
    /* Four bytes at most per code point; the scratch buffer advances only
       at the end, so an argument error leaves it empty. */
    p = tki_sbreserve(L, (size_t)n * 4);
    for (i = 1; i <= n; i++) {
        int code = tkL_checkint(L, i), k;
        tkL_argcheck(L, 0 <= code && code <= MAXCODE && (code < 0xD800 || code > 0xDFFF), i, "value out of range");
        k = encode(buf, (unsigned)code);
        memcpy(p + used, buf + 8 - k, (size_t)k);
        used += (size_t)k;
    }
    tki_sbadvance(L->g, used);
    tki_setstr(L->top, tki_sbfinish(L));
    L->top++;
    return 1;
}

/* offset(s, n, i): where the n-th character counted from position i
   starts; n = 0 finds the start of the character holding byte i. */
static int u_offset(tk_State *L)
{
    size_t len;
    const char *s = tkL_checklstring(L, 1, &len);
    int n = tkL_checkint(L, 2);
    int i = upos(tkL_optint(L, 3, n >= 0 ? 1 : (int)len + 1), len);
    tkL_argcheck(L, 1 <= i && --i <= (int)len, 3, "position out of range");
    if (n == 0) {
        while (i > 0 && iscont(s + i))
            i--;
    } else {
        if (iscont(s + i))
            tkL_error(L, "initial position is a continuation byte");
        if (n < 0) {
            for (; n < 0 && i > 0; n++) {
                do
                    i--;
                while (i > 0 && iscont(s + i));
            }
        } else {
            for (n--; n > 0 && i < (int)len; n--) {
                do
                    i++;
                while (iscont(s + i));
            }
        }
    }
    if (n == 0)
        tk_pushnumber(L, i + 1);
    else
        tk_pushnil(L);
    return 1;
}

int tk_openutf8(tk_State *L)
{
    static const char pattern[] = "[\0-\x7F\xC2-\xF4][\x80-\xBF]*";
    tki_typevalue(L, "String", NULL);
    tk_pushlstring(L, pattern, sizeof pattern - 1);
    tk_setfield(L, -2, "characterPattern");
    tk_pushcfunction(L, u_char, "unicodeScalars");
    tk_setfield(L, -2, "unicodeScalars");
    tk_pop(L, 1);
    tki_methodtable(L, TK_TSTRING);
    tk_pushcfunction(L, u_offset, "byteOffset");
    tk_setfield(L, -2, "byteOffset");
    tk_pop(L, 1);
    return 0;
}

#endif
