/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Inspect battery (docs/batteries/inspect.md): readable representations,
** by dump and describe. A pure battery.
*/
#ifndef TORK_INSPECT_H
#define TORK_INSPECT_H

#include <stddef.h>

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the module Inspect, loaded on its first import (docs/batteries/README.md). */
void tork_open_inspect(tk_State *L);
/* The values at first..last written as Inspect writes them, joined by
   ", ": pushes the string and returns it. */
const char *tork_inspect_describe(tk_State *L, int first, int last, size_t *len);

#ifdef __cplusplus
}
#endif

#endif
