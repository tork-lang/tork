/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Math battery host API (docs/batteries/math.md). */
#ifndef TORK_MATH_H
#define TORK_MATH_H

#include "tork.h"

/* Vector4, Quaternion and Matrix are userdata with the tags
   TORK_MATH_UTAG, +1 and +2; a host that uses those tags itself moves them
   by defining this consistently when building the battery and host. */
#ifndef TORK_MATH_UTAG
#define TORK_MATH_UTAG 100
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the Math module loader; no global or module is initialized. */
void tork_open_math(tk_State *L);

#ifdef __cplusplus
}
#endif

#endif
