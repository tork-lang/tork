/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Math battery: scalar operations and random streams (docs/batteries/math.md).
*/
#include <math.h>
#include <string.h>

#include "tork_lib.h"
#include "math_internal.h"

#ifndef TORK_NO_LIB_MATH

#define PI 3.14159265358979323846

static int m_abs(tk_State *L) { tk_pushnumber(L, fabs(tkL_checknumber(L, 1))); return 1; }
static int m_acos(tk_State *L) { tk_pushnumber(L, acos(tkL_checknumber(L, 1))); return 1; }
static int m_asin(tk_State *L) { tk_pushnumber(L, asin(tkL_checknumber(L, 1))); return 1; }
static int m_atan(tk_State *L) { tk_pushnumber(L, atan(tkL_checknumber(L, 1))); return 1; }
static int m_ceil(tk_State *L) { tk_pushnumber(L, ceil(tkL_checknumber(L, 1))); return 1; }
static int m_cos(tk_State *L) { tk_pushnumber(L, cos(tkL_checknumber(L, 1))); return 1; }
static int m_cosh(tk_State *L) { tk_pushnumber(L, cosh(tkL_checknumber(L, 1))); return 1; }
static int m_deg(tk_State *L) { tk_pushnumber(L, tkL_checknumber(L, 1) / (PI / 180.0)); return 1; }
static int m_exp(tk_State *L) { tk_pushnumber(L, exp(tkL_checknumber(L, 1))); return 1; }
static int m_floor(tk_State *L) { tk_pushnumber(L, floor(tkL_checknumber(L, 1))); return 1; }
static int m_log10(tk_State *L) { tk_pushnumber(L, log10(tkL_checknumber(L, 1))); return 1; }
static int m_log2(tk_State *L) { tk_pushnumber(L, log2(tkL_checknumber(L, 1))); return 1; }
static int m_cbrt(tk_State *L) { tk_pushnumber(L, cbrt(tkL_checknumber(L, 1))); return 1; }
static int m_trunc(tk_State *L) { tk_pushnumber(L, trunc(tkL_checknumber(L, 1))); return 1; }
static int m_hypot(tk_State *L)
{
    double x = tkL_checknumber(L, 1);
    tk_pushnumber(L, hypot(x, tkL_checknumber(L, 2)));
    return 1;
}
static int m_isapprox(tk_State *L)
{
    double a = tkL_checknumber(L, 1);
    double b = tkL_checknumber(L, 2);
    double tol = tkL_optnumber(L, 3, 1e-9);
    tk_pushboolean(L, fabs(a - b) <= tol);
    return 1;
}
static int m_rad(tk_State *L) { tk_pushnumber(L, tkL_checknumber(L, 1) * (PI / 180.0)); return 1; }
static int m_round(tk_State *L) { tk_pushnumber(L, round(tkL_checknumber(L, 1))); return 1; }
static int m_sin(tk_State *L) { tk_pushnumber(L, sin(tkL_checknumber(L, 1))); return 1; }
static int m_sinh(tk_State *L) { tk_pushnumber(L, sinh(tkL_checknumber(L, 1))); return 1; }
static int m_sqrt(tk_State *L) { tk_pushnumber(L, sqrt(tkL_checknumber(L, 1))); return 1; }
static int m_tan(tk_State *L) { tk_pushnumber(L, tan(tkL_checknumber(L, 1))); return 1; }
static int m_tanh(tk_State *L) { tk_pushnumber(L, tanh(tkL_checknumber(L, 1))); return 1; }
static int m_sign(tk_State *L) { tk_pushnumber(L, tkm_sign(tkL_checknumber(L, 1))); return 1; }
static int m_isnan(tk_State *L) { tk_pushboolean(L, isnan(tkL_checknumber(L, 1))); return 1; }
static int m_isinf(tk_State *L) { tk_pushboolean(L, isinf(tkL_checknumber(L, 1))); return 1; }
static int m_isfinite(tk_State *L) { tk_pushboolean(L, isfinite(tkL_checknumber(L, 1))); return 1; }

static int m_atan2(tk_State *L)
{
    double y = tkL_checknumber(L, 1);
    tk_pushnumber(L, atan2(y, tkL_checknumber(L, 2)));
    return 1;
}

static int m_fmod(tk_State *L)
{
    double x = tkL_checknumber(L, 1);
    tk_pushnumber(L, fmod(x, tkL_checknumber(L, 2)));
    return 1;
}

static int m_modf(tk_State *L)
{
    double ip, fp = modf(tkL_checknumber(L, 1), &ip);
    tk_pushnumber(L, ip);
    tk_pushnumber(L, fp);
    return 2;
}

static int m_frexp(tk_State *L)
{
    int e;
    double m = frexp(tkL_checknumber(L, 1), &e);
    tk_pushnumber(L, m);
    tk_pushnumber(L, e);
    return 2;
}

static int m_ldexp(tk_State *L)
{
    double x = tkL_checknumber(L, 1);
    tk_pushnumber(L, ldexp(x, tkL_checkint(L, 2)));
    return 1;
}

static int m_log(tk_State *L)
{
    double x = tkL_checknumber(L, 1);
    if (tk_isnone(L, 2) || tk_isnil(L, 2))
        tk_pushnumber(L, log(x));
    else
        tk_pushnumber(L, tkm_logbase(x, tkL_checknumber(L, 2)));
    return 1;
}

static int m_min(tk_State *L)
{
    int n = tk_gettop(L), i;
    double r = tkL_checknumber(L, 1);
    for (i = 2; i <= n; i++) {
        double d = tkL_checknumber(L, i);
        if (d < r)
            r = d;
    }
    tk_pushnumber(L, r);
    return 1;
}

static int m_max(tk_State *L)
{
    int n = tk_gettop(L), i;
    double r = tkL_checknumber(L, 1);
    for (i = 2; i <= n; i++) {
        double d = tkL_checknumber(L, i);
        if (d > r)
            r = d;
    }
    tk_pushnumber(L, r);
    return 1;
}

static int m_clamp(tk_State *L)
{
    double v = tkL_checknumber(L, 1), lo = tkL_checknumber(L, 2), hi = tkL_checknumber(L, 3);
    tkL_argcheck(L, lo <= hi, 3, "max must be greater than or equal to min");
    tk_pushnumber(L, tkm_clamp(v, lo, hi));
    return 1;
}

static int m_map(tk_State *L)
{
    double x = tkL_checknumber(L, 1), a = tkL_checknumber(L, 2), b = tkL_checknumber(L, 3);
    double c = tkL_checknumber(L, 4), d = tkL_checknumber(L, 5);
    tk_pushnumber(L, tkm_map(x, a, b, c, d));
    return 1;
}

static int m_lerp(tk_State *L)
{
    double a = tkL_checknumber(L, 1), b = tkL_checknumber(L, 2), t = tkL_checknumber(L, 3);
    tk_pushnumber(L, tkm_lerp(a, b, t));
    return 1;
}

/* ---- Random numbers: the PCG32 generator with a fixed increment, so a
   seed always gives the same stream. ---- */

static uint32_t pcg32(uint64_t *state)
{
    uint64_t old = *state;
    uint32_t x = (uint32_t)(((old >> 18) ^ old) >> 27), rot = (uint32_t)(old >> 59);
    *state = old * 6364136223846793005ull + 105u;
    return (x >> rot) | (x << ((0u - rot) & 31));
}

static void tkm_seed(uint64_t *state, uint64_t seed)
{
    *state = 0;
    (void)pcg32(state);
    *state += seed;
    (void)pcg32(state);
}

/* Registry-owned default stream; no VM state or platform calls. */
static const char random_key = 0;
static uint64_t *randomstate(tk_State *L)
{
    uint64_t *state;
    if (tk_rawgetp(L, TK_REGISTRYINDEX, (void *)&random_key) == TK_TNIL) {
        uint64_t seed = tk_encodepointer(L, (uintptr_t)tk_mainthread(L)) ^ UINT64_C(0x9E3779B97F4A7C15);
        seed = (seed ^ (seed >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
        seed = (seed ^ (seed >> 27)) * UINT64_C(0x94D049BB133111EB);
        seed ^= seed >> 31;
        tk_pop(L, 1);
        state = (uint64_t *)tk_newuserdata(L, sizeof *state);
        tkm_seed(state, seed);
        tk_pushvalue(L, -1);
        tk_rawsetp(L, TK_REGISTRYINDEX, (void *)&random_key);
    } else state = (uint64_t *)tk_touserdata(L, -1);
    tk_pop(L, 1);
    return state;
}

/* Explicit xoshiro256** streams, relocated from Foundation. */
#define RANDOM "Math.RandomGenerator"

typedef struct Gen {
    uint64_t s[4];
} Gen;

static uint64_t rotl(uint64_t x, int k)
{
    return (x << k) | (x >> (64 - k));
}

static uint64_t next(Gen *g)
{
    uint64_t r = rotl(g->s[1] * 5, 7) * 9, t = g->s[1] << 17;
    g->s[2] ^= g->s[0];
    g->s[3] ^= g->s[1];
    g->s[1] ^= g->s[2];
    g->s[0] ^= g->s[3];
    g->s[2] ^= t;
    g->s[3] = rotl(g->s[3], 45);
    return r;
}

static uint64_t splitmix(uint64_t *x)
{
    uint64_t z = (*x += 0x9E3779B97F4A7C15u);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}

static Gen *newgen(tk_State *L, uint64_t seed)
{
    Gen *g = (Gen *)tk_newuserdata(L, sizeof(Gen));
    int i;
    for (i = 0; i < 4; i++)
        g->s[i] = splitmix(&seed);
    tkL_getmetatable(L, RANDOM);
    tk_setmetatable(L, -2);
    return g;
}

/* Only explicitly constructed isolated generators are accepted. */
static Gen *gen(tk_State *L)
{
    return (Gen *)tkL_checkudata(L, 1, RANDOM);
}

/* A uniform integer in [0, range), range >= 1. */
static uint64_t below(Gen *g, uint64_t range)
{
    uint64_t limit = (uint64_t)0 - ((uint64_t)0 - range) % range, r;
    if (range == 0)
        return next(g);
    do
        r = next(g);
    while (limit != 0 && r >= limit);
    return r % range;
}

static int rint_(tk_State *L)
{
    Gen *g = gen(L);
    double lo = tkL_checknumber(L, 2), hi = tkL_checknumber(L, 3);
    tkL_argcheck(L, isfinite(lo) && lo >= -9223372036854775808.0 && lo < 9223372036854775808.0 && floor(lo) == lo,
                 2, "representable whole number expected");
    tkL_argcheck(L, isfinite(hi) && hi >= -9223372036854775808.0 && hi < 9223372036854775808.0 && floor(hi) == hi,
                 3, "representable whole number expected");
    tkL_argcheck(L, lo <= hi, 3, "interval is empty");
    tkL_argcheck(L, hi - lo < 9007199254740992.0, 3, "interval too large");
    tk_pushnumber(L, lo + (double)below(g, (uint64_t)(hi - lo) + 1));
    return 1;
}

static int rdouble(tk_State *L)
{
    Gen *g = gen(L);
    double lo = tkL_optnumber(L, 2, 0), hi = tkL_optnumber(L, 3, 1);
    double u = (double)(next(g) >> 11) * (1.0 / 9007199254740992.0);
    tk_pushnumber(L, lo + u * (hi - lo));
    return 1;
}

static int rbool(tk_State *L)
{
    tk_pushboolean(L, (int)(next(gen(L)) >> 63));
    return 1;
}

static int rnew(tk_State *L)
{
    double seed;
    uint64_t bits;
    tk_remove(L, 1);
    seed = tkL_checknumber(L, 1);
    memcpy(&bits, &seed, sizeof bits);
    newgen(L, bits);
    return 1;
}

static void pushrandomtype(tk_State *L)
{
    static const tkL_Reg methods[] = {
        {"wholeNumber", rint_}, {"double", rdouble}, {"bool", rbool}, {NULL, NULL}
    };
    if (tkL_getmetatable(L, RANDOM) == TK_TNIL) {
        tk_pop(L, 1);
        tk_createtable(L, 0, 2);
        tk_createtable(L, 0, 3);
        tkL_register(L, NULL, methods);
        tk_freeze(L, -1); tk_setfield(L, -2, "__index");
        tk_pushstring(L, "RandomGenerator"); tk_setfield(L, -2, "__type");
        tk_freeze(L, -1);
        tk_pushvalue(L, -1); tk_setfield(L, TK_REGISTRYINDEX, RANDOM);
    }
    tk_pop(L, 1);
    tk_createtable(L, 0, 0);
    tk_createtable(L, 0, 1);
    tk_pushcfunction(L, rnew, "Math.RandomGenerator"); tk_setfield(L, -2, "__call");
    tk_freeze(L, -1); tk_setmetatable(L, -2); tk_freeze(L, -1);
}

/* Collection draws share the exact mapping used by Math.random(n).
   A zero count validates a supplied generator without consuming a draw. */
static int randomindex(tk_State *L, int arg, int count)
{
    Gen *g = tk_isnoneornil(L, arg) ? NULL : (Gen *)tkL_checkudata(L, arg, RANDOM);
    if (!count) return 0;
    return g ? (int)below(g, (uint64_t)count) + 1
             : 1 + (int)(((uint64_t)(unsigned)count * pcg32(randomstate(L))) >> 32);
}

static int m_random(tk_State *L)
{
    uint64_t *st = randomstate(L);
    switch (tk_gettop(L)) {
    case 0: {
        uint32_t lo = pcg32(st), hi = pcg32(st);
        tk_pushnumber(L, ldexp((double)(lo | (uint64_t)hi << 32), -64));
        break;
    }
    case 1: {
        int m = tkL_checkint(L, 1);
        tkL_argcheck(L, m >= 1, 1, "interval is empty");
        tk_pushnumber(L, (double)(1 + (int)(((uint64_t)(uint32_t)m * pcg32(st)) >> 32)));
        break;
    }
    case 2: {
        int l = tkL_checkint(L, 1), u = tkL_checkint(L, 2);
        uint32_t span;
        tkL_argcheck(L, l <= u, 2, "interval is empty");
        span = (uint32_t)u - (uint32_t)l;
        tkL_argcheck(L, span < 0xFFFFFFFFu, 2, "interval is too large");
        tk_pushnumber(L, (double)l + (double)(((uint64_t)(span + 1) * pcg32(st)) >> 32));
        break;
    }
    default:
        tkL_error(L, "wrong number of arguments");
    }
    return 1;
}

static int m_randomseed(tk_State *L)
{
    tkm_seed(randomstate(L), (uint64_t)(int64_t)tkL_checkint(L, 1));
    return 0;
}

/* ---- Noise: Ken Perlin's improved noise, in single precision. ---- */

/* Perlin's permutation of 0..255, with its first entry repeated at the end
   so p[i + 1] is defined for i = 255. */
static const unsigned char perm[257] = {
    151, 160, 137, 91, 90, 15, 131, 13, 201, 95, 96, 53, 194, 233, 7, 225, 140, 36, 103, 30, 69, 142,
    8, 99, 37, 240, 21, 10, 23, 190, 6, 148, 247, 120, 234, 75, 0, 26, 197, 62, 94, 252, 219, 203,
    117, 35, 11, 32, 57, 177, 33, 88, 237, 149, 56, 87, 174, 20, 125, 136, 171, 168, 68, 175, 74, 165,
    71, 134, 139, 48, 27, 166, 77, 146, 158, 231, 83, 111, 229, 122, 60, 211, 133, 230, 220, 105, 92,
    41, 55, 46, 245, 40, 244, 102, 143, 54, 65, 25, 63, 161, 1, 216, 80, 73, 209, 76, 132, 187, 208,
    89, 18, 169, 200, 196, 135, 130, 116, 188, 159, 86, 164, 100, 109, 198, 173, 186, 3, 64, 52, 217,
    226, 250, 124, 123, 5, 202, 38, 147, 118, 126, 255, 82, 85, 212, 207, 206, 59, 227, 47, 16, 58,
    17, 182, 189, 28, 42, 223, 183, 170, 213, 119, 248, 152, 2, 44, 154, 163, 70, 221, 153, 101, 155,
    167, 43, 172, 9, 129, 22, 39, 253, 19, 98, 108, 110, 79, 113, 224, 232, 178, 185, 112, 104, 218,
    246, 97, 228, 251, 34, 242, 193, 238, 210, 144, 12, 191, 179, 162, 241, 81, 51, 145, 235, 249, 14,
    239, 107, 49, 192, 214, 31, 181, 199, 106, 157, 184, 84, 204, 176, 115, 121, 50, 45, 127, 4, 150,
    254, 138, 236, 205, 93, 222, 114, 67, 29, 24, 72, 243, 141, 128, 195, 78, 66, 215, 61, 156, 180,
    151
};

/* The gradient for a hash: Perlin's twelve cube-edge directions, with four
   repeated to make sixteen, as his reference selects them from the low four
   bits. Computed as g.x * x + g.y * y + g.z * z. */
static float grad(int hash, float x, float y, float z)
{
    static const signed char g[16][3] = {
        {1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0}, {1, 0, 1}, {-1, 0, 1}, {1, 0, -1}, {-1, 0, -1},
        {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1}, {1, 1, 0}, {0, -1, 1}, {-1, 1, 0}, {0, -1, -1}
    };
    const signed char *v = g[hash & 15];
    return (float)v[0] * x + (float)v[1] * y + (float)v[2] * z;
}

static float fade(float t) { return t * t * t * (t * (t * 6 - 15) + 10); }
static float mix(float t, float a, float b) { return a + t * (b - a); }

static int perlinidx(float f)
{
    float m = fmodf(f, 256.0f);
    if (m < 0.0f)
        m += 256.0f;
    return (int)m & 255;
}

static float perlin(float x, float y, float z)
{
    float fx, fy, fz, xf, yf, zf, u, v, w;
    int xi, yi, zi, a, aa, ab, b, ba, bb;
    float x1, x2, x3, x4;
    if (!isfinite(x) || !isfinite(y) || !isfinite(z))
        return NAN;
    fx = floorf(x);
    fy = floorf(y);
    fz = floorf(z);
    xi = perlinidx(fx);
    yi = perlinidx(fy);
    zi = perlinidx(fz);
    xf = x - fx;
    yf = y - fy;
    zf = z - fz;
    u = fade(xf);
    v = fade(yf);
    w = fade(zf);
    a = (perm[xi] + yi) & 255;
    aa = (perm[a] + zi) & 255;
    ab = (perm[a + 1] + zi) & 255;
    b = (perm[xi + 1] + yi) & 255;
    ba = (perm[b] + zi) & 255;
    bb = (perm[b + 1] + zi) & 255;
    x1 = mix(u, grad(perm[aa], xf, yf, zf), grad(perm[ba], xf - 1, yf, zf));
    x2 = mix(u, grad(perm[ab], xf, yf - 1, zf), grad(perm[bb], xf - 1, yf - 1, zf));
    x3 = mix(u, grad(perm[aa + 1], xf, yf, zf - 1), grad(perm[ba + 1], xf - 1, yf, zf - 1));
    x4 = mix(u, grad(perm[ab + 1], xf, yf - 1, zf - 1), grad(perm[bb + 1], xf - 1, yf - 1, zf - 1));
    return mix(w, mix(v, x1, x2), mix(v, x3, x4));
}

static int m_noise(tk_State *L)
{
    int ok[3], i;
    double c[3];
    for (i = 0; i < 3; i++) {
        c[i] = tk_tonumberx(L, i + 1, &ok[i]);
        if (!ok[i] && (i == 0 || !(tk_isnone(L, i + 1) || tk_isnil(L, i + 1))))
            tkL_typeerror(L, i + 1, "number");
    }
    tk_pushnumber(L, perlin((float)c[0], (float)c[1], (float)c[2]));
    return 1;
}

/* Raw contiguous sequence operations: the same Fisher-Yates order and draws. */
static int sequencelen(tk_State *L, int table)
{
    int n = 0;
    tkL_checktype(L, table, TK_TTABLE);
    while (n < 0x7FFFFFFF) {
        int type = tk_rawgeti(L, table, n + 1);
        tk_pop(L, 1);
        if (type == TK_TNIL) break;
        n++;
    }
    return n;
}

static void shuffle(tk_State *L, int table, int n)
{
    int i;
    (void)randomindex(L, 2, 0);
    for (i = n; i > 1; i--) {
        int j = randomindex(L, 2, i);
        tk_rawgeti(L, table, i); tk_rawgeti(L, table, j);
        tk_rawseti(L, table, i); tk_rawseti(L, table, j);
    }
}

static int m_shuffle(tk_State *L)
{
    tkL_checktype(L, 1, TK_TTABLE);
    if (tk_getreadonly(L, 1)) tkL_error(L, "attempt to modify a readonly table");
    shuffle(L, 1, sequencelen(L, 1));
    return 0;
}

static int m_shuffled(tk_State *L)
{
    int i, n = sequencelen(L, 1);
    tk_settop(L, 2);
    tk_createtable(L, n, 0);
    for (i = 1; i <= n; i++) {
        tk_rawgeti(L, 1, i); tk_rawseti(L, 3, i);
    }
    shuffle(L, 3, n);
    return 1;
}

static int m_randomelement(tk_State *L)
{
    int n = sequencelen(L, 1), i = randomindex(L, 2, n);
    if (n) tk_rawgeti(L, 1, i);
    else tk_pushnil(L);
    return 1;
}

static const tkL_Reg mathlib[] = {
    {"abs", m_abs}, {"acos", m_acos}, {"asin", m_asin}, {"atan", m_atan}, {"atan2", m_atan2},
    {"cbrt", m_cbrt}, {"ceil", m_ceil}, {"clamped", m_clamp}, {"cos", m_cos}, {"cosh", m_cosh},
    {"degrees", m_deg}, {"exp", m_exp}, {"floor", m_floor}, {"fractionAndExponent", m_frexp},
    {"hypot", m_hypot}, {"integerAndFraction", m_modf}, {"isApproximatelyEqual", m_isapprox},
    {"isFinite", m_isfinite}, {"isInfinite", m_isinf}, {"isNaN", m_isnan}, {"lerp", m_lerp},
    {"log", m_log}, {"log10", m_log10}, {"log2", m_log2}, {"map", m_map},
    {"max", m_max}, {"min", m_min}, {"noise", m_noise}, {"radians", m_rad},
    {"random", m_random}, {"round", m_round}, {"scale", m_ldexp}, {"seedRandom", m_randomseed},
    {"sign", m_sign}, {"sin", m_sin}, {"sinh", m_sinh}, {"sqrt", m_sqrt}, {"tan", m_tan},
    {"tanh", m_tanh}, {"trunc", m_trunc}, {"truncatingRemainder", m_fmod},
    {"shuffle", m_shuffle}, {"shuffled", m_shuffled}, {"randomElement", m_randomelement},
    {NULL, NULL}
};

static int load(tk_State *L)
{
    static const struct {
        const char *name;
        double v;
    } consts[] = {
        {"pi", PI}, {"infinity", HUGE_VAL}, {"e", 2.71828182845904523536},
        {"phi", 1.61803398874989484820}, {"sqrt2", 1.41421356237309504880},
        {"tau", 6.28318530717958647692}
    };
    size_t i;
    (void)randomstate(L);
    tk_createtable(L, 0, 54);
    tkL_register(L, NULL, mathlib);
    for (i = 0; i < sizeof consts / sizeof consts[0]; i++) {
        tk_pushnumber(L, consts[i].v);
        tk_setfield(L, -2, consts[i].name);
    }
    tk_pushnumber(L, (double)NAN);
    tk_setfield(L, -2, "nan");
    pushrandomtype(L);
    tk_setfield(L, -2, "RandomGenerator");
    tkm_openadvanced(L);
    return 1;
}

#else
static int load(tk_State *L)
{
    tkL_error(L, "Math battery is disabled");
    return 0;
}
#endif

void tork_open_math(tk_State *L)
{
    tkL_registermodule(L, "Math", load);
}
