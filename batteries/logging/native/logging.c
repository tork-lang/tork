/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Logging battery, registration (docs/batteries/README.md). Everything else is
** Tork code (logging.tork).
*/
#include "tork.h"
#include "tork_lib.h"
#include "tork_logging.h"

void tork_logging_run(tk_State *L);

static int load(tk_State *L)
{
    tk_createtable(L, 0, 8); /* the module */
    tk_createtable(L, 0, 0); /* no native functions */
    tork_logging_run(L);
    tk_pop(L, 1);
    return 1;
}

void tork_open_logging(tk_State *L)
{
    tkL_registermodule(L, "Logging", load);
}
