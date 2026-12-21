/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Foundation battery (docs/batteries/foundation.md): collections,
** Data, Date, Duration, UUID, Path, JSON, formatters and Result. A pure
** battery.
*/
#ifndef TORK_FOUNDATION_H
#define TORK_FOUNDATION_H

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the module Foundation, loaded on its first import (docs/batteries/README.md). */
void tork_open_foundation(tk_State *L);

#ifdef __cplusplus
}
#endif

#endif
