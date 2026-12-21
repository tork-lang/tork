/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Interned strings, hashing, the scratch buffer (docs/internals/strings.md).
*/
#ifndef TK_STRING_H
#define TK_STRING_H

#include "tk_state.h"

/* Seeded multiply-rotate hash over every byte (docs/internals/strings.md). */
uint32_t tki_hash(uint64_t seed, const char *s, size_t len);

/* The interned string with these bytes, created if needed. */
tki_String *tki_newlstr(tk_State *L, const char *s, size_t len);
#define tki_newstr(L, s) tki_newlstr(L, s, strlen(s))

/* The bucket of hash h. An upper bucket already moved down by a shrink in
   progress maps to its lower half. */
static inline tki_String **tki_strbucket(tki_StrTab *st, uint32_t h)
{
    uint32_t b = h & st->mask;
    if (tki_unlikely(b - st->half < st->merged))
        b -= st->half;
    return &st->buckets[b];
}

void tki_strtinit(tk_State *L);
void tki_strtresize(tk_State *L, uint32_t nbuckets);
void tki_strtfree(tki_Global *g);
/* Moves up to n upper buckets down, for a shrink in progress; returns 1
   when none is left to move (the table is then half its size, unless the
   smaller array could not be had). */
int tki_strtshrinkstep(tki_Global *g, uint32_t n);

/* A string built in place: tki_strbegin makes an object of len bytes for
   the caller to fill, tki_strend interns it and returns the string to use
   (an equal string already interned, if any). No collector step may run
   in between. For long strings, where a copy through the scratch buffer
   would cost most. */
tki_String *tki_strbegin(tk_State *L, size_t len);
tki_String *tki_strend(tk_State *L, tki_String *ts);

/* Scratch buffer: append with tki_sbreserve, then intern once. */
char *tki_sbreserve(tk_State *L, size_t n);
#define tki_sbadvance(g, n) ((g)->sbuflen += (n))
tki_String *tki_sbfinish(tk_State *L);

/* Numbers as text and text as numbers. buf needs
   TKI_MAXNUM2STR bytes; the result is 0-terminated, its length returned. */
#define TKI_MAXNUM2STR 48
int tki_num2str(char *buf, double d);
int tki_int2str(char *buf, int64_t v);
int tki_str2num(const char *s, double *out);

#endif
