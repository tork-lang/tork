/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** System battery (docs/batteries/system.md): processes, pipes, the environment,
** command-line arguments and process exit. File I/O lives in IO (tork_io.h).
*/
#ifndef TORK_SYSTEM_H
#define TORK_SYSTEM_H

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the module System, loaded on its first import (docs/batteries/README.md). */
void tork_open_system(tk_State *L);
/* Sets CommandLine.arguments: argv[0] is the program. */
void tork_system_setarguments(tk_State *L, int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif
