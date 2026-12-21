/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
#ifndef TORK_MATH_INTERNAL_H
#define TORK_MATH_INTERNAL_H
#include <math.h>
#include "tork_lib.h"
#include "tork_math.h"
void tkm_openadvanced(tk_State *L);
static inline double tkm_sign(double v) { return v != v ? v : v > 0.0 ? 1.0 : v < 0.0 ? -1.0 : 0.0; }

static inline double tkm_clamp(double v, double lo, double hi)
{
    double r = v < lo ? lo : v;
    return r > hi ? hi : r;
}

static inline double tkm_map(double x, double a, double b, double c, double d)
{
    return c + (x - a) * (d - c) / (b - a);
}

static inline double tkm_lerp(double a, double b, double t) { return t == 1.0 ? b : a + (b - a) * t; }

static inline double tkm_logbase(double x, double base)
{
    if (base == 2.0)
        return log2(x);
    if (base == 10.0)
        return log10(x);
    return log(x) / log(base);
}


#endif
