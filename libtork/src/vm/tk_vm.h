/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The interpreter and the semantics of every operation (docs/internals/instructions.md),
** (docs/language/README.md): metamethods, coercions and error
** messages.
**
** Operations that may call a metamethod can move the stack, so they take
** and return values by stack offset or copy them first.
*/
#ifndef TK_VM_H
#define TK_VM_H

#include "tk_state.h"
#include "tk_opcodes.h"

/* Runs the Tork frame on top until it returns to the frame below, or until
   a call yields. */
void tki_execute(tk_State *L);
/* The same for frames from entry (a fresh frame) up to the top: resumes
   the Tork frames of a coroutine. */
void tki_executefrom(tk_State *L, uint32_t entry);

/* Unseen ancestors' defaults use existing frozen constructor templates.
   Keep that layout before exposing or replacing a type's metatable. */
void tki_classdefaults(tk_State *L, tki_Table *object, tki_Table *type);
void tki_keepclasslayout(tk_State *L, tki_Table *type, tki_Table *target);

/* Type names, as typeof gives them: a table or userdata may name itself with
   __type in its metatable. */
extern const char *const tki_typenames[TKI_NTAGS];
const char *tki_objtypename(tk_State *L, const tk_Value *v);
tki_Table *tki_getmetatable(tki_Global *g, const tk_Value *v);
const tk_Value *tki_gettmbyobj(tk_State *L, const tk_Value *v, int event);

/* Errors with the runtime's messages. */
TKI_NORETURN void tki_typeerror(tk_State *L, const tk_Value *v, const char *op);
TKI_NORETURN void tki_indexerror(tk_State *L, const tk_Value *t, const tk_Value *k);

/* t[k] into *res and t[k] = v, with __index and __newindex. The arguments
   are copied before any call, so they may point into the stack; res is a
   stack offset. */
void tki_gettable(tk_State *L, const tk_Value *t, const tk_Value *k, uint32_t res);
void tki_settable(tk_State *L, const tk_Value *t, const tk_Value *k, const tk_Value *v);
/* rawset with the checks of a store: read-only tables, nil and NaN keys. */
void tki_rawset(tk_State *L, tki_Table *t, const tk_Value *k, const tk_Value *v);

int tki_rawequal(const tk_Value *a, const tk_Value *b);
int tki_equal(tk_State *L, const tk_Value *a, const tk_Value *b);
int tki_lessthan(tk_State *L, const tk_Value *a, const tk_Value *b);
int tki_lessequal(tk_State *L, const tk_Value *a, const tk_Value *b);

/* Arithmetic with string coercion, vectors and metamethods; op is
   TKI_TM_ADD.. TKI_TM_UNM. res is a stack offset. */
void tki_arith(tk_State *L, uint32_t res, const tk_Value *a, const tk_Value *b, int op);
/* #v into the stack offset res. */
void tki_objlen(tk_State *L, uint32_t res, const tk_Value *v);
/* Concatenates the n values on top of the stack into one, left on top. */
void tki_concat(tk_State *L, int n);

/* A number in place as its string; 0 when v is not a number. */
int tki_tostringinplace(tk_State *L, tk_Value *v);
/* tostring() of any value, with __tostring and __name; the result is on top. */
void tki_tostringany(tk_State *L, const tk_Value *v);
/* A number from a value: numbers as they are, strings converted. */
int tki_tonumber(const tk_Value *v, double *n);

#endif
