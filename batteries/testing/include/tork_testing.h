/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Testing battery (docs/batteries/testing.md): test declarations, expectations,
** fixtures and benchmarks, used by `tork test`. A pure battery.
*/
#ifndef TORK_TESTING_H
#define TORK_TESTING_H

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the module Testing, loaded on its first import (docs/batteries/README.md). */
void tork_open_testing(tk_State *L);

/* A host's allocation counter: start begins counting the bytes L
   allocates, stop ends it and returns them. With one set, benchmarks also
   report the bytes allocated per iteration, from one extra untimed batch
   (docs/batteries/testing.md, docs/toolchain/test.md). The counter must outlive L. */
typedef struct tork_AllocCounter {
    void (*start)(tk_State *L);
    double (*stop)(tk_State *L);
} tork_AllocCounter;
void tork_testing_setcounter(tk_State *L, const tork_AllocCounter *counter);

#ifdef __cplusplus
}
#endif

#endif
