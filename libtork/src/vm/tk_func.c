/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Prototypes, closures and upvalue boxes (docs/internals/instructions.md).
*/
#include "tk_func.h"
#include "tk_debug.h"
#include "tk_gc.h"
#include "tk_mem.h"

tki_Proto *tki_newproto(tk_State *L)
{
    tki_Proto *p = (tki_Proto *)tki_newobj(L, sizeof(tki_Proto), TKI_TPROTO);
    memset((char *)p + sizeof(tki_Obj), 0, sizeof(tki_Proto) - sizeof(tki_Obj));
    return p;
}

void tki_freeproto(tki_Global *g, tki_Proto *p)
{
    if (p->blocksize)
        tki_free(g, p->code, p->blocksize, p->h.memcat);
    if (p->dbg) {
        if (p->dbg->ops)
            tki_free(g, p->dbg->ops, p->ncode, p->h.memcat);
        tki_free(g, p->dbg, p->dbg->size, p->h.memcat);
    }
}

tki_ProtoDebug *tki_protodebug(tk_State *L, tki_Proto *p, uint32_t nloc, uint32_t nup)
{
    size_t locsz, upsz, size;
    tki_ProtoDebug *d;
    uint32_t i;
    if (p->dbg)
        return p->dbg;
    if ((size_t)nloc > (size_t)0xFFFFFFFFu / sizeof(tki_LocVar) ||
        (size_t)nup > (size_t)0xFFFFFFFFu / sizeof(tki_String *))
        tki_throw(L, TK_ERRMEM);
    locsz = (size_t)nloc * sizeof(tki_LocVar);
    upsz = (size_t)nup * sizeof(tki_String *);
    if (locsz > (size_t)0xFFFFFFFFu - sizeof(tki_ProtoDebug) ||
        upsz > (size_t)0xFFFFFFFFu - sizeof(tki_ProtoDebug) - locsz)
        tki_throw(L, TK_ERRMEM);
    size = sizeof(tki_ProtoDebug) + locsz + upsz;
    d = (tki_ProtoDebug *)tki_alloc(L, size, p->h.memcat);
    d->ops = NULL;
    d->nlocvars = nloc;
    d->size = (uint32_t)size;
    d->locvars = nloc ? (tki_LocVar *)(void *)(d + 1) : NULL;
    d->upnames = nup ? (tki_String **)(void *)((char *)(d + 1) + (size_t)nloc * sizeof(tki_LocVar)) : NULL;
    for (i = 0; i < nloc; i++)
        d->locvars[i].name = NULL;
    for (i = 0; i < nup; i++)
        d->upnames[i] = NULL;
    p->dbg = d;
    return d;
}

tki_LClosure *tki_newlclosure(tk_State *L, tki_Proto *p, tki_Table *env)
{
    tki_LClosure *cl = (tki_LClosure *)tki_newobj(L, tki_lclsize(p->nupvals), TKI_TFUNCTION);
    int i;
    cl->isc = 0;
    cl->nupvals = p->nupvals;
    cl->pad = 0;
    cl->env = env;
    cl->p = p;
    for (i = 0; i < p->nupvals; i++)
        tki_setnil(&cl->up[i]);
    return cl;
}

tki_CClosure *tki_newcclosure(tk_State *L, tk_CFunction f, const char *name, int nup)
{
    tki_CClosure *cl = (tki_CClosure *)tki_newobj(L, tki_cclsize(nup), TKI_TFUNCTION);
    int i;
    cl->isc = 1;
    cl->nupvals = (uint8_t)nup;
    cl->pad = 0;
    cl->env = L->gt;
    cl->f = f;
    cl->cont = NULL;
    cl->name = name;
    for (i = 0; i < nup; i++)
        tki_setnil(&cl->up[i]);
    return cl;
}

tki_Upval *tki_findupval(tk_State *L, tk_Value *slot)
{
    tki_Upval **pp = &L->openupval, *uv;
    while ((uv = *pp) != NULL && uv->v >= slot) {
        if (uv->v == slot)
            return uv;
        pp = &uv->u.open.next;
    }
    uv = (tki_Upval *)tki_newobj(L, sizeof(tki_Upval), TKI_TUPVAL);
    uv->pad = 0;
    uv->v = slot;
    uv->u.open.next = *pp;
    uv->u.open.thread = L;
    *pp = uv;
    return uv;
}

void tki_closeupvals(tk_State *L, tk_Value *level)
{
    tki_Upval *uv;
    while ((uv = L->openupval) != NULL && uv->v >= level) {
        L->openupval = uv->u.open.next;
        uv->u.value = *uv->v;
        uv->v = &uv->u.value;
        tki_barrierv(L->g, &uv->h, &uv->u.value);
    }
}

void tki_rebaseupvals(tk_State *L, tk_Value *oldstack)
{
    tki_Upval *uv;
    for (uv = L->openupval; uv; uv = uv->u.open.next)
        uv->v = L->stack + (uv->v - oldstack);
}

/* Line deltas are zigzag bytes, one per instruction; 0xFF escapes to a
   varint. abslines holds, for every 256 words, the first instruction that
   starts there, its line and the offset of its delta. It is built on the
   first lookup, so loading never pays for it; the deltas are checked
   against their bounds then. */
static const uint8_t *nextdelta(const uint8_t *d, const uint8_t *e, int *line)
{
    uint32_t z;
    int shift = 0;
    if (d >= e)
        return NULL;
    z = *d++;
    if (z == 0xFF) {
        z = 0;
        do {
            if (d >= e || shift > 28)
                return NULL;
            z |= (uint32_t)(*d & 0x7F) << shift;
            shift += 7;
        } while (*d++ & 0x80);
    }
    *line = (int)((uint32_t)*line + ((z >> 1) ^ (0u - (z & 1))));
    return d;
}

static int buildlines(const tki_Proto *p)
{
    const uint8_t *d = p->lineinfo, *e = d + p->nlineinfo;
    uint32_t nspans = (p->ncode + 255) >> 8, w = 0, span = 0;
    int line = (int)p->linedefined;
    while (w < p->ncode) {
        uint32_t at = (uint32_t)(d - p->lineinfo), op = (uint32_t)tki_realop(p, w);
        d = nextdelta(d, e, &line);
        if (d == NULL)
            return 0;
        for (; span < nspans && (span << 8) <= w; span++) {
            p->abslines[3 * span] = w;
            p->abslines[3 * span + 1] = (uint32_t)line;
            p->abslines[3 * span + 2] = at;
        }
        w += op < TK_NOPCODES ? tki_oplen[op] : 1;
    }
    for (; span < nspans; span++) {
        p->abslines[3 * span] = p->abslines[3 * span - 3];
        p->abslines[3 * span + 1] = p->abslines[3 * span - 2];
        p->abslines[3 * span + 2] = p->abslines[3 * span - 1];
    }
    return 1;
}

int tki_getline(const tki_Proto *p, uint32_t pc)
{
    uint32_t span, w;
    const uint8_t *d, *e;
    int line, skip = 0;
    if (p->nlineinfo == 0 || pc >= p->ncode)
        return (int)p->linedefined;
    if (p->abslines[0] == TKI_NOLINES && !buildlines(p)) {
        p->abslines[0] = TKI_NOLINES;
        return (int)p->linedefined;
    }
    span = pc >> 8;
    while (span > 0 && p->abslines[3 * span] > pc)
        span--;
    w = p->abslines[3 * span];
    line = (int)p->abslines[3 * span + 1];
    e = p->lineinfo + p->nlineinfo;
    d = nextdelta(p->lineinfo + p->abslines[3 * span + 2], e, &skip);
    for (;;) {
        uint32_t op = (uint32_t)tki_realop(p, w);
        w += op < TK_NOPCODES ? tki_oplen[op] : 1;
        if (pc < w || w >= p->ncode || d == NULL)
            return line;
        d = nextdelta(d, e, &line);
    }
}
