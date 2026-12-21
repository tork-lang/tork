/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** What a library function and its BUILTIN fast version share
** (docs/internals/instructions.md): the computations, so both give identical results, and the
** registration of the fast versions.
*/
#ifndef TKLIB_BUILTINS_H
#define TKLIB_BUILTINS_H

#include <math.h>

#include "tk_state.h"

/* A string position: a negative n means len + n + 1, so
   -1 is the last byte; one before the start is 0. */
static inline int64_t tki_spos(int64_t pos, int64_t len)
{
    if (pos < 0)
        pos += len + 1;
    return pos >= 0 ? pos : 0;
}

/* ---- bit32: 32-bit unsigned operations on numbers. ---- */

/* A number as a 64-bit integer: truncated; out of range and NaN saturate
   as on arm64, where C's cast is undefined. */
static inline int64_t tki_toi64(double d)
{
    if (d != d)
        return 0;
    if (d >= 9223372036854775808.0)
        return INT64_MAX;
    if (d < -9223372036854775808.0)
        return INT64_MIN;
    return (int64_t)d;
}

/* A number as bit32 reads it: through a 64-bit integer, so negative
   numbers wrap. */
static inline uint32_t tki_tou32(double d)
{
    return (uint32_t)tki_toi64(d);
}

/* An int argument as tkL_checkint reads it: truncated, saturated. */
static inline int tki_toint(double d)
{
    return d >= -2147483648.0 && d < 2147483648.0 ? (int)d
         : d >= 2147483648.0 ? 2147483647
         : d < 0 ? (-2147483647 - 1) : 0;
}

/* Left by i, or right by -i; 32 or more bits clear the value. */
static inline uint32_t tki_bshift(uint32_t r, int i)
{
    if (i < 0)
        return i <= -32 ? 0 : r >> -i;
    return i >= 32 ? 0 : r << i;
}

static inline uint32_t tki_barshift(uint32_t r, int i)
{
    if (i < 0 || !(r & 0x80000000u))
        return tki_bshift(r, i == (-2147483647 - 1) ? 2147483647 : -i);
    return i >= 32 ? 0xFFFFFFFFu : (r >> i) | ~(0xFFFFFFFFu >> i);
}

static inline uint32_t tki_brot(uint32_t r, int i)
{
    i &= 31;
    return i ? (r << i) | (r >> (32 - i)) : r;
}

static inline uint32_t tki_bmask(int w) { return w >= 32 ? 0xFFFFFFFFu : (1u << w) - 1; }

static inline uint32_t tki_bcountlz(uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    return v ? (uint32_t)__builtin_clz(v) : 32;
#else
    uint32_t n = 0;
    if (v == 0)
        return 32;
    while (!(v & 0x80000000u)) {
        v <<= 1;
        n++;
    }
    return n;
#endif
}

static inline uint32_t tki_bcountrz(uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    return v ? (uint32_t)__builtin_ctz(v) : 32;
#else
    uint32_t n = 0;
    if (v == 0)
        return 32;
    while (!(v & 1u)) {
        v >>= 1;
        n++;
    }
    return n;
#endif
}

static inline uint32_t tki_bswap32(uint32_t v)
{
    return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

/* ---- vector: three floats, computed in single precision. ---- */

static inline float tki_vsignf(float v) { return v > 0.0f ? 1.0f : v < 0.0f ? -1.0f : 0.0f; }

static inline float tki_vclampf(float v, float lo, float hi)
{
    float r = v < lo ? lo : v;
    return r > hi ? hi : r;
}

static inline float tki_vlerpf(float a, float b, float t) { return t == 1.0f ? b : a + (b - a) * t; }

static inline float tki_vdot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static inline void tki_vcross(float *r, const float *a, const float *b)
{
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
}

static inline void tki_vnormalize(float *r, const float *v)
{
    float inv = 1.0f / sqrtf(tki_vdot(v, v));
    r[0] = v[0] * inv;
    r[1] = v[1] * inv;
    r[2] = v[2] * inv;
}

/* The angle from a to b, signed by axis when one is given. */
static inline double tki_vangle(const float *a, const float *b, const float *axis)
{
    float c[3];
    double angle;
    tki_vcross(c, a, b);
    angle = atan2(sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]), (double)tki_vdot(a, b));
    if (axis && tki_vdot(c, axis) < 0.0f)
        angle = -angle;
    return angle;
}

/* ---- buffer: offsets checked through an unsigned view, so
   a negative offset is out of bounds too. ---- */

static inline int tki_bufout(int offset, size_t len, size_t size)
{
    return (uint64_t)(unsigned)offset + size > (uint64_t)len;
}

/* Records the fast versions of the library's builtins, with the C
   functions in the library table on top of the stack. */
void tki_registerbuiltins(tk_State *L, const char *lib);

/* Pushes the global type value name, a table made on first use, and sets
   its __call to init (a C function that receives the table first) when init
   is not NULL. */
void tki_typevalue(tk_State *L, const char *name, tk_CFunction init);

/* Pushes the method table of TK_TSTRING or TK_TBUFFER values, made on first
   use. */
void tki_methodtable(tk_State *L, int type);

#endif
