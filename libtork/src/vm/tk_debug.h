/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Debug information and the disassembler (docs/internals/instructions.md, docs/internals/bytecode-format.md).
*/
#ifndef TK_DEBUG_H
#define TK_DEBUG_H

#include "tk_state.h"
#include "tk_opcodes.h"

/* Words per opcode. */
extern const uint8_t tki_oplen[TK_NOPCODES];

/* Pushes a listing of p and its children as a string. */
void tki_pushdisasm(tk_State *L, const tki_Proto *p);

#endif
