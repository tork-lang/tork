/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Foundation's native parts, shared between its C files. Every function
** here is called from Tork as N.f(...), a method call, so argument 1 is the
** native table (or the receiver).
*/
#ifndef TORK_FOUNDATION_NATIVE_H
#define TORK_FOUNDATION_NATIVE_H

#include "tork.h"
#include "tork_lib.h"

/* Pushes JSON.null. */
void tkf_pushnull(tk_State *L);
/* Throws a JSONError with the message on top of the stack. */
void tkf_jsonerror(tk_State *L);

int tkf_decode(tk_State *L);
int tkf_encode(tk_State *L);

#endif
