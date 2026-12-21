/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Concurrency battery host entry point (docs/batteries/concurrency.md).
*/
#ifndef TORK_CONCURRENCY_H
#define TORK_CONCURRENCY_H

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the module loader. Base, table and Task are required on import. */
void tork_open_concurrency(tk_State *L);

#ifdef __cplusplus
}
#endif

#endif
