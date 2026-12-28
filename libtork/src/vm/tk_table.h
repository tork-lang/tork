/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tables (docs/internals/tables.md).
**
** Getters return a pointer to the value, or to tki_nilvalue when the key is
** absent. Setters return the slot to store into, creating the key if needed;
** the caller checks the read-only flag, rejects nil and NaN keys, and writes
** the value. Any setter clears the table's metamethod-absent bits, since the
** store may add a metamethod.
*/
#ifndef TK_TABLE_H
#define TK_TABLE_H

#include "tk_state.h"

extern const tk_Value tki_nilvalue;
extern const tki_Node tki_dummynode;

/* Hash parts up to 2^TKI_SMALLLG nodes keep their free cursor in the table;
   larger node arrays have an 8-byte prefix for it (docs/internals/tables.md). */
#define TKI_SMALLLG 15
#define TKI_NODEPREFIX(lg) ((lg) > TKI_SMALLLG ? 8u : 0u)

#define tki_isdummy(t) ((t)->nodes == (tki_Node *)&tki_dummynode)
#define tki_nodecap(t) (tki_isdummy(t) ? 0u : 1u << (t)->lgcap)
/* Internal array capacity: normally t->asize; an opaque frozen record (task
   handle) hides its internal slots by setting asize = 0 with array != NULL and
   keeping the slot count in acount, so script/API reads see an empty table
   while GC and free still trace and release array[0..acount-1]. */
#define tki_arrayslots(t) ((t)->asize ? (t)->asize : (t)->acount)

tki_Table *tki_newtable(tk_State *L, uint32_t narray, uint32_t nhash);
tki_Table *tki_clonetable(tk_State *L, const tki_Table *src);
tki_Table *tki_copystruct(tk_State *L, const tki_Table *src);
void tki_ownstructs(tk_State *L, tki_Table *t);
void tki_freetable(tki_Global *g, tki_Table *t); /* frees the parts, not the object */
void tki_resize(tk_State *L, tki_Table *t, uint32_t nasize, uint32_t nhash);
/* Empties t, keeping its parts' sizes. */
void tki_cleartable(tki_Table *t);

const tk_Value *tki_tgetint(const tki_Table *t, int64_t k);
const tk_Value *tki_tgetstrchain(const tki_Table *t, const tki_String *k, uint32_t i);
const tk_Value *tki_tgetnumslow(const tki_Table *t, double k);
const tk_Value *tki_tget(const tki_Table *t, const tk_Value *k);

tk_Value *tki_tsetnum(tk_State *L, tki_Table *t, double k);
tk_Value *tki_tsetint(tk_State *L, tki_Table *t, int64_t k);
tk_Value *tki_tsetstr(tk_State *L, tki_Table *t, tki_String *k);
tk_Value *tki_tset(tk_State *L, tki_Table *t, const tk_Value *k);

/* `next`: on entry *key is the previous key (nil to start). Returns 1 and
   sets key and value, 0 at the end, -1 when the key is not in the table. */
int tki_next(const tki_Table *t, tk_Value *key, tk_Value *val);
int tki_rawiter(const tki_Table *t, uint32_t i, tk_Value *key, tk_Value *val);

/* `#t`: n with t[n] non-nil and t[n + 1] nil (docs/internals/tables.md); in slots,
   array[n - 1] non-nil and array[n] nil. The hint
   check is inline; tki_lenslow searches and corrects the hint. */
size_t tki_lenslow(tki_Table *t);

static inline size_t tki_len(tki_Table *t)
{
    uint32_t n = t->acount;
    if (tki_likely(n < t->asize) && tki_isnil(&t->array[n]) && (n == 0 || !tki_isnil(&t->array[n - 1])))
        return n;
    return tki_lenslow(t);
}

/* Metamethod lookup through the absent bits (docs/internals/tables.md). */
const tk_Value *tki_gettm(tki_Global *g, tki_Table *mt, int event);
#define tki_fasttm(g, mt, e) \
    ((mt) == NULL || ((mt)->flags & (1u << ((e) + 2))) ? NULL : tki_gettm(g, mt, e))

/* Whole-number keys 1...asize live in the array part, key k in slot k - 1
   (docs/language/values.md); *i is the slot. The range check comes first, so the
   conversion is always defined; it also rejects NaN. */
static inline int tki_arrayindex(double k, uint32_t asize, uint32_t *i)
{
    if (k >= 1 && k <= (double)asize) {
        uint32_t u = (uint32_t)k;
        if ((double)u == k) {
            *i = u - 1;
            return 1;
        }
    }
    return 0;
}

/* String keys: the main position is checked inline, the chain out of line. */
static inline const tk_Value *tki_tgetstr(const tki_Table *t, const tki_String *k)
{
    uint32_t i = k->hash & ((1u << t->lgcap) - 1);
    const tki_Node *n = &t->nodes[i];
    if (tki_likely(n->key.u.obj == (const struct tki_Obj *)k && tki_keytag(&n->key) == TKI_TSTRING))
        return &n->val;
    return tki_tgetstrchain(t, k, i);
}

static inline const tk_Value *tki_tgetnum(const tki_Table *t, double k)
{
    uint32_t i;
    if (tki_likely(tki_arrayindex(k, t->asize, &i)))
        return &t->array[i];
    return tki_tgetnumslow(t, k);
}

#endif
