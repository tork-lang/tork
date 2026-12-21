/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Logging battery (docs/batteries/logging.md): loggers with levels, metadata and
** pluggable handlers, after swift-log. A pure battery.
*/
#ifndef TORK_LOGGING_H
#define TORK_LOGGING_H

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the module Logging, loaded on its first import (docs/batteries/README.md). */
void tork_open_logging(tk_State *L);

#ifdef __cplusplus
}
#endif

#endif
