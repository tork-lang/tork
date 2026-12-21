/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Prototypes, closures and upvalue boxes (docs/internals/instructions.md).
*/
#ifndef TK_FUNC_H
#define TK_FUNC_H

#include "tk_state.h"

tki_Proto *tki_newproto(tk_State *L);
void tki_freeproto(tki_Global *g, tki_Proto *p);

tki_LClosure *tki_newlclosure(tk_State *L, tki_Proto *p, tki_Table *env);
tki_CClosure *tki_newcclosure(tk_State *L, tk_CFunction f, const char *name, int nup);

/* The open box for a stack slot, created if needed. */
tki_Upval *tki_findupval(tk_State *L, tk_Value *slot);

/* Points open boxes at a moved stack. */
void tki_rebaseupvals(tk_State *L, tk_Value *oldstack);

/* p's debugging record, made with nloc locals and nup upvalue names (0 or
   p->nupvals) if it has none. */
tki_ProtoDebug *tki_protodebug(tk_State *L, tki_Proto *p, uint32_t nloc, uint32_t nup);

/* A prototype's debugop byte: the opcode under a BREAK, and whether a
   breakpoint is set there (rather than single-stepping, docs/embedding/c-api.md). */
#define TKI_OPMASK 0x7F
#define TKI_BREAKBIT 0x80
TKI_STATIC_ASSERT(TK_NOPCODES <= TKI_OPMASK + 1);

/* The real opcode of the word at pc: the one under a breakpoint. */
#define tki_realop(p, pc) \
    ((p)->dbg && (p)->dbg->ops ? (int)((p)->dbg->ops[pc] & TKI_OPMASK) : TK_OP((p)->code[pc]))

/* tk_debug.c: patches or restores BREAK over p's instructions for
   single-stepping, keeping its breakpoints. */
void tki_stepproto(tk_State *L, tki_Proto *p, int on);

/* The line of the instruction word at pc in p (docs/internals/bytecode-format.md). */
int tki_getline(const tki_Proto *p, uint32_t pc);

#endif
