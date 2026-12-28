/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Stacks, frames, calls, errors and coroutines
** (docs/internals/threads.md, docs/internals/instructions.md).
**
** A Tork-to-Tork call never recurses in C: tki_precall pushes the frame and
** the interpreter continues in the same loop. C recursion happens only when
** C calls in (tki_call) and for metamethods.
**
** A yield returns through the C levels instead of jumping over them: the C
** function that yields returns -1, tki_precall reports it, the interpreter
** loop returns, and each C level between the yield and tk_resume must be
** one that allows it (baseccalls counts them: only pcall and xpcall do).
** The frames stay on the thread. A resume continues them from the top: a C
** frame through its continuation, Tork frames in the interpreter. An error
** after a resume, with no C level left to catch it, goes to the innermost
** TRY handler or yieldable pcall frame on the thread.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tk_func.h"
#include "tk_gc.h"
#include "tk_mem.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"

/* ---- Protected regions. ---- */

int tki_protect(tk_State *L, tki_PFunc f, void *ud)
{
    tki_Jmp j;
    j.prev = L->jmp;
    j.status = TK_OK;
    L->jmp = &j;
    if (TKI_SETJMP(j.buf) == 0)
        f(L, ud);
    L->jmp = j.prev;
    return j.status;
}

void tki_throw(tk_State *L, int status)
{
    if (L->jmp) {
        L->jmp->status = status;
        TKI_LONGJMP(L->jmp->buf, 1);
    }
    if (L->g->cb.panic)
        L->g->cb.panic(L, status);
    abort();
}

/* docs/internals/threads.md: nothing is pushed; the error value is nil. */
TKI_COLD void tk_abort(tk_State *L)
{
    tki_throw(L, TK_ERRABORT);
}

TKI_COLD void tk_rethrow(tk_State *L, int status)
{
    tki_assert(status == TK_ERRRUN || status == TK_ERRSYNTAX || status == TK_ERRMEM ||
               status == TK_ERRERR || status == TK_ERRABORT);
    tki_throw(L, status);
}

/* ---- Stack. ---- */

#define INITFRAMES 8
#define MAXFRAMES 20000

static void setstack(tk_State *L, tk_Value *ns, uint32_t n)
{
    tk_Value *old = L->stack;
    L->top = ns + (L->top - old);
    L->stack = ns;
    L->stacksize = n;
    L->stacklast = ns + n - TKI_EXTRASTACK;
    tki_rebaseupvals(L, old);
}

/* The stack and frames of T, n values; allocated by L, which raises on
   failure (T may be a new thread without a protected region). */
void tki_initstack(tk_State *L, tk_State *T, uint32_t n)
{
    uint32_t i;
    tk_Value *s = (tk_Value *)tki_alloc(L, n * sizeof(tk_Value), T->memcat);
    for (i = 0; i < n; i++)
        tki_setnil(&s[i]);
    T->stack = T->top = s;
    T->stacksize = n;
    T->stacklast = s + n - TKI_EXTRASTACK;
    T->frames = (tki_Frame *)tki_alloc(L, INITFRAMES * sizeof(tki_Frame), T->memcat);
    T->frameslast = T->frames + INITFRAMES - 1;
    T->ci = T->frames;
    memset(T->ci, 0, sizeof *T->ci);
    T->ci->nresults = TK_MULTRET;
    T->ci->top = TK_MINSTACK;
}

void tki_freestack(tk_State *L)
{
    tki_Global *g = L->g;
    tki_free(g, L->stack, L->stacksize * sizeof(tk_Value), L->memcat);
    if (L->frames)
        tki_free(g, L->frames, (size_t)(L->frameslast - L->frames + 1) * sizeof(tki_Frame), L->memcat);
    tki_free(g, L->handlers, L->hcap * sizeof(tki_Handler), L->memcat);
    L->stack = L->top = NULL;
    L->frames = L->ci = NULL;
    L->handlers = NULL;
}

void tki_growstack(tk_State *L, int n)
{
    uint32_t used = (uint32_t)(L->top - L->stack), size = L->stacksize * 2, need, i;
    tk_Value *ns;
    if (n < 0 || (uint32_t)n > TKI_MAXSTACK + TKI_EXTRASTACK || used > TKI_MAXSTACK + TKI_EXTRASTACK - (uint32_t)n) {
        size = TKI_MAXSTACK + TKI_EXTRASTACK + 1;
    } else {
        need = used + (uint32_t)n + TKI_EXTRASTACK;
        if (size < need)
            size = need;
    }
    if (size > TKI_MAXSTACK + TKI_EXTRASTACK) {
        if (L->stacksize > TKI_MAXSTACK + TKI_EXTRASTACK)
            tki_throw(L, TK_ERRERR); /* overflow while handling overflow */
        size = TKI_MAXSTACK + 2 * TKI_EXTRASTACK + 200;
        ns = (tk_Value *)tki_realloc(L, L->stack, L->stacksize * sizeof(tk_Value), size * sizeof(tk_Value), L->memcat);
        for (i = L->stacksize; i < size; i++)
            tki_setnil(&ns[i]);
        setstack(L, ns, size);
        tki_runerror(L, "stack overflow");
    }
    ns = (tk_Value *)tki_realloc(L, L->stack, L->stacksize * sizeof(tk_Value), size * sizeof(tk_Value), L->memcat);
    for (i = L->stacksize; i < size; i++)
        tki_setnil(&ns[i]);
    setstack(L, ns, size);
}

tki_Frame *tki_growframes(tk_State *L)
{
    size_t n = (size_t)(L->frameslast - L->frames) + 1, idx = (size_t)(L->ci - L->frames);
    tki_Frame *nf;
    if (n >= MAXFRAMES) {
        if (n > MAXFRAMES)
            tki_throw(L, TK_ERRERR);
        nf = (tki_Frame *)tki_realloc(L, L->frames, n * sizeof(tki_Frame), (n + 200) * sizeof(tki_Frame), L->memcat);
        L->frames = nf;
        L->frameslast = nf + n + 199;
        L->ci = nf + idx;
        tki_runerror(L, "stack overflow");
    }
    nf = (tki_Frame *)tki_realloc(L, L->frames, n * sizeof(tki_Frame), 2 * n * sizeof(tki_Frame), L->memcat);
    L->frames = nf;
    L->frameslast = nf + 2 * n - 1;
    L->ci = nf + idx;
    return L->ci;
}

/* ---- Calls. ---- */

/* Inserts the value's __call metamethod below it, so it becomes the first
   argument. */
static tk_Value *trycall(tk_State *L, tk_Value *func)
{
    const tk_Value *tm = tki_gettmbyobj(L, func, TKI_TM_CALL);
    tk_Value *p;
    uint32_t fi = tki_stackidx(L, func);
    if (tm == NULL || tm->tag != TKI_TFUNCTION)
        tki_typeerror(L, func, "call");
    tki_checkstack(L, 1);
    func = L->stack + fi;
    for (p = L->top; p > func; p--)
        p[0] = p[-1];
    L->top++;
    *func = *tm;
    return func;
}

/* A method SELF left for a userdata with __namecall: the metamethod, or
   the host's direct namecall trampoline (docs/embedding/c-api.md), with the name
   set now, so a method call among the arguments has not changed it. */
static void namecall(tk_State *L, tk_Value *func)
{
    tki_Global *g = L->g;
    const tk_Value *self = func + 1;
    tki_Udata *u = tki_udv(self);
    const tk_Value *nc = u->meta ? tki_fasttm(g, u->meta, TKI_TM_NAMECALL) : NULL;
    tki_Proto *p = ((tki_LClosure *)tki_clv(L->stack + L->ci->func))->p;
    L->namecall = tki_strv(func);
    if (g->tags && g->tags->udaccess && tki_udtag(u) < TK_UTAG_LIMIT && g->tags->udaccess[tki_udtag(u)].namecall) {
        g->ncword = p->code + func->x.ltag;
        tki_setobj(func, g->tags->ncdirect, TKI_TFUNCTION);
    } else if (nc && nc->tag == TKI_TFUNCTION) {
        *func = *nc;
    } else {
        tki_setnil(func);
        tki_typeerror(L, func, "call");
    }
}

/* The parameter a call's argument goes to (docs/language/functions.md#argument-labels):
   the one whose label in the callee's list s (Swift's spelling, after the
   "(": "_:style:width:)") is l (a length, then the bytes), or with l NULL
   or matching none, the first without a label from *u on. TKI_NOSLOT when
   there is none. */
TKI_NOINLINE TKI_COLD static int paramof(const char *s, const uint8_t *l, int *u)
{
    int pass, j;
    for (pass = l == NULL; pass < 2; pass++) {
        const char *q = s;
        for (j = 0; *q && *q != ')' && j < TKI_NOSLOT; j++) {
            size_t n = strcspn(q, ":)");
            const char *e = q + n;
            if (n == 1 && *q == '_')
                n = 0;
            if (pass ? n == 0 && j >= *u : n == *l && memcmp(q, l + 1, n) == 0) {
                if (pass)
                    *u = j + 1;
                return j;
            }
            q = e + (*e == ':');
        }
    }
    return TKI_NOSLOT;
}

/* Matches a call's labels (from e) with its callee's list, name: puts each
   argument's parameter in slot, one with no parameter after the parameters
   (docs/embedding/c-api.md#host-functions-with-labels), and caches them in e
   when they fit. Returns 0 when name lists no labels, else 1, plus 2 when the
   places only grow (the arguments keep their order, with nothing dropped). */
TKI_NOINLINE TKI_COLD static int matchlabels(tki_Calls *calls, tki_Call *e, const char *name, const void *id,
                                             int key, int nargs, int skip, uint8_t *slot)
{
    const uint8_t *q = (const uint8_t *)calls + (e->lab & 0x7FFFFFFFu);
    const char *s = strchr(name, '('), *p;
    int nl = *q++, u = 0, i, grows = 1, extra = 0;
    if (s == NULL)
        return 0;
    for (p = s + 1; *p && *p != ')'; p++)
        extra += *p == ':';
    skip += (int)(e->lab >> 31);
    for (i = 0; i < nargs; i++) {
        const uint8_t *lb = NULL;
        if (i >= skip && i - skip < nl) {
            if (*q)
                lb = q;
            q += 1 + *q;
        }
        slot[i] = (uint8_t)paramof(s + 1, lb, &u);
        if (slot[i] == TKI_NOSLOT && extra < TKI_NOSLOT)
            slot[i] = (uint8_t)extra++;
        if (slot[i] == TKI_NOSLOT || (i > 0 && slot[i] <= slot[i - 1]))
            grows = 0;
    }
    if (nargs <= 6) {
        e->callee = id;
        e->key = (uint8_t)(key | grows << 2);
        e->nargs = (uint8_t)nargs;
        memcpy(e->slot, slot, (size_t)nargs);
    }
    return 1 | grows << 1;
}

/* Binds a call's arguments by label when the callee, at fi, takes them so
   and the caller is a Tork frame at the CALL of that callee whose labels it
   recorded (docs/internals/instructions.md#calls-with-labels). shift is 1
   when __call added the first argument, -1 for a __namecall. Returns the
   argument count; the stack may move. */
TKI_NOINLINE static int bindlabels(tk_State *L, uint32_t fi, int nargs, int shift)
{
    tk_Value *func = L->stack + fi, *a;
    tki_Closure *cl = tki_clv(func);
    tki_Frame *ci = L->ci;
    const tki_Proto *cp;
    const char *name;
    const void *id;
    tki_Calls *calls;
    tki_Call *e;
    uint8_t buf[256];
    const uint8_t *slot = buf;
    uint32_t off, lo, hi;
    int i, j, n = 0, key, grows, room;
    if (cl->isc) {
        tki_CClosure *c = (tki_CClosure *)cl;
        if (c->pad == 0)
            c->pad = c->name && strchr(c->name, '(') ? TKI_CL_LABELS : TKI_CL_INORDER;
        if (c->pad != TKI_CL_LABELS)
            return nargs;
        id = name = c->name;
    } else {
        const tki_Proto *p = ((tki_LClosure *)cl)->p;
        if (p->name == NULL)
            return nargs;
        name = tki_strdata(p->name);
        id = (const void *)(uintptr_t)p->id;
    }
    if (shift < 0 || !(ci->flags & TKI_FR_TORK))
        return nargs;
    cp = ((tki_LClosure *)tki_clv(L->stack + ci->func))->p;
    if (!(cp->flags & TK_PF_LABELS) || ci->u.pc <= cp->code || L->stack + ci->base + TK_A(ci->u.pc[-1]) != func)
        return nargs;
    calls = cp->calls;
    off = (uint32_t)(ci->u.pc - cp->code);
    lo = 0;
    hi = calls->n;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (calls->e[mid].pc < off)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == calls->n || calls->e[lo].pc != off)
        return nargs;
    e = &calls->e[lo];
    key = cl->isc | shift << 1;
    if (e->callee == id && (e->key & 3) == key && e->nargs == nargs) {
        slot = e->slot;
        grows = e->key >> 2;
    } else {
        int r;
        if (nargs > 256)
            tki_runerror(L, "too many arguments in labeled call");
        r = matchlabels(calls, e, name, id, key, nargs, shift, buf);
        if (r == 0)
            return nargs;
        grows = r >> 1;
    }
    if (nargs == 0)
        return 0;
    a = L->stack + fi + 1;
    if (grows) {
        /* In order: each moves up to its place, from the last; nil fills
           the places left out. */
        n = slot[nargs - 1] + 1;
        if (n == nargs)
            return nargs;
        L->top = func + 1 + nargs;
        tki_checkstack(L, n);
        a = L->stack + fi + 1;
        for (i = n - 1, j = nargs - 1; i >= 0; i--) {
            if (j >= 0 && slot[j] == i)
                a[i] = a[j--];
            else
                tki_setnil(&a[i]);
        }
        return n;
    }
    for (i = 0; i < nargs; i++)
        if (slot[i] != TKI_NOSLOT && slot[i] >= n)
            n = slot[i] + 1;
    room = n > nargs ? n : nargs;
    L->top = func + 1 + nargs;
    tki_checkstack(L, room + nargs);
    a = L->stack + fi + 1;
    for (i = 0; i < nargs; i++)
        a[room + i] = a[i];
    for (i = 0; i < n; i++)
        tki_setnil(&a[i]);
    for (i = 0; i < nargs; i++)
        if (slot[i] != TKI_NOSLOT)
            a[slot[i]] = a[room + i];
    return n;
}

int tki_bindcall(tk_State *L, tk_Value *func, int nargs)
{
    uint32_t fi = tki_stackidx(L, func);
    int maxregs = ((tki_LClosure *)tki_clv(func))->p->maxregs;
    nargs = bindlabels(L, fi, nargs, 0);
    func = L->stack + fi;
    if (L->stacklast - func <= (ptrdiff_t)maxregs + 1) {
        L->top = func + 1 + nargs;
        tki_growstack(L, maxregs + 1);
    }
    if (L->ci == L->frameslast)
        tki_growframes(L);
    return nargs;
}

int tki_precall(tk_State *L, tk_Value *func, int nargs, int nresults)
{
    tki_Frame *ci;
    int shift = 0;
    if (tki_unlikely(func->tag != TKI_TFUNCTION)) {
        if (func->tag == TKI_TNAMECALL) {
            namecall(L, func);
            shift = -1;
        } else {
            func = trycall(L, func);
            nargs++;
            shift = 1;
        }
    }
    if (tki_unlikely(tki_clv(func)->isc ? tki_clv(func)->pad != TKI_CL_INORDER
                                        : (((tki_LClosure *)tki_clv(func))->p->flags & TK_PF_NAMED) != 0)) {
        uint32_t at = tki_stackidx(L, func);
        nargs = bindlabels(L, at, nargs, shift);
        func = L->stack + at;
    }
    if (!tki_clv(func)->isc) {
        tki_Proto *p = ((tki_LClosure *)tki_clv(func))->p;
        tk_Value *base = func + 1, *args = func + 1;
        uint32_t fi = tki_stackidx(L, func);
        int i;
        if (tki_unlikely(L->stacklast - func <= (ptrdiff_t)p->maxregs + nargs + 1)) {
            L->top = func + 1 + nargs;
            tki_growstack(L, p->maxregs + nargs + 1);
            func = L->stack + fi;
            base = args = func + 1;
        }
        if (p->flags & TK_PF_VARARG) {
            /* The fixed parameters move above the arguments; the extra
               arguments stay below the new base (docs/internals/threads.md). */
            base = args + nargs;
            for (i = 0; i < p->nparams && i < nargs; i++) {
                base[i] = args[i];
                tki_setnil(&args[i]);
            }
            for (; i < p->nparams; i++)
                tki_setnil(&base[i]);
            if (nargs < p->nparams)
                base = args + nargs; /* no varargs */
        } else {
            for (i = nargs; i < p->nparams; i++)
                tki_setnil(&args[i]);
        }
        ci = L->ci == L->frameslast ? tki_growframes(L) : L->ci;
        ci++;
        ci->func = fi;
        ci->base = tki_stackidx(L, base);
        ci->top = ci->base + p->maxregs;
        ci->nresults = (int16_t)nresults;
        ci->flags = TKI_FR_TORK;
        ci->u.pc = p->code;
        L->ci = ci;
        L->top = L->stack + ci->top;
        return TKI_PCR_TORK;
    } else {
        tki_CClosure *cl = (tki_CClosure *)tki_clv(func);
        uint32_t fi = tki_stackidx(L, func);
        int n;
        L->top = func + 1 + nargs;
        tki_checkstack(L, TK_MINSTACK);
        ci = L->ci == L->frameslast ? tki_growframes(L) : L->ci;
        ci++;
        ci->func = fi;
        ci->base = fi + 1;
        ci->top = tki_stackidx(L, L->top) + TK_MINSTACK;
        ci->nresults = (int16_t)nresults;
        ci->flags = 0;
        ci->u.pc = NULL;
        L->ci = ci;
        n = cl->f(L);
        if (n < 0)
            return TKI_PCR_YIELD;
        tki_poscall(L, L->top - n, n);
        return TKI_PCR_C;
    }
}

void tki_poscall(tk_State *L, tk_Value *first, int n)
{
    tki_Frame *ci = L->ci;
    tk_Value *res = L->stack + ci->func;
    int wanted = ci->nresults, i;
    L->ci = ci - 1;
    if (wanted == TK_MULTRET) {
        for (i = 0; i < n; i++)
            res[i] = first[i];
        L->top = res + n;
    } else {
        for (i = 0; i < wanted && i < n; i++)
            res[i] = first[i];
        for (; i < wanted; i++)
            tki_setnil(&res[i]);
        L->top = res + wanted;
    }
}

void tki_call(tk_State *L, tk_Value *func, int nresults)
{
    if (++L->nccalls >= TKI_MAXCCALLS) {
        if (L->nccalls == TKI_MAXCCALLS)
            tki_runerror(L, "C stack overflow");
        else if (L->nccalls >= TKI_MAXCCALLS + (TKI_MAXCCALLS >> 3))
            tki_throw(L, TK_ERRERR);
    }
    if (tki_precall(L, func, (int)(L->top - func - 1), nresults) == TKI_PCR_TORK) {
        L->ci->flags |= TKI_FR_FRESH;
        tki_execute(L);
    }
    /* A yield leaves the frames in place; the caller sees L->status. */
    L->nccalls--;
}

void tki_calldirect(tk_State *L, tk_Value *func, int nargs, int nresults, int (*fn)(tk_State *L, void *ud), void *ud)
{
    uint32_t fi = tki_stackidx(L, func);
    tki_Frame *ci;
    int n;
    if (++L->nccalls >= TKI_MAXCCALLS)
        tki_runerror(L, "C stack overflow");
    L->top = func + 1 + nargs;
    tki_checkstack(L, TK_MINSTACK);
    ci = L->ci == L->frameslast ? tki_growframes(L) : L->ci;
    ci++;
    ci->func = fi;
    ci->base = fi + 1;
    ci->top = tki_stackidx(L, L->top) + TK_MINSTACK;
    ci->nresults = (int16_t)nresults;
    ci->flags = 0;
    ci->u.pc = NULL;
    L->ci = ci;
    n = fn(L, ud);
    tki_poscall(L, L->top - n, n);
    L->nccalls--;
}

/* ---- Interrupts (docs/embedding/sandbox.md). ---- */

static int interruptcall(tk_State *L)
{
    L->g->cb.interrupt(L, -1);
    return tki_suspended(L) ? -1 : 0;
}

static int interruptcont(tk_State *L, int status)
{
    (void)L;
    (void)status;
    return 0;
}

/* The callback runs as a C function called by the interrupted frame, so it
   can use the API, raise with the frame's position, or yield. */
void tki_interrupt(tk_State *L)
{
    tki_Global *g = L->g;
    sig_atomic_t req = tki_inttake(g);
    tk_Value *f;
    /* Finalizers a collection queued (docs/internals/gc.md). */
    if (g->npend > g->pendhead && !g->finrunning)
        (void)tki_runfinalizers(L, 0);
    if (!(req & TKI_INT_HOST) || g->cb.interrupt == NULL)
        return;
    if (g->interruptcl == NULL) {
        g->interruptcl = tki_newcclosure(L, interruptcall, "interrupt", 0);
        g->interruptcl->cont = interruptcont;
    }
    tki_checkstack(L, 1);
    f = L->top;
    tki_setobj(f, g->interruptcl, TKI_TFUNCTION);
    L->top++;
    /* TK_MULTRET keeps the caller's L->top intact across a yield/resume
       (such as before a CALL with B == 0). */
    (void)tki_precall(L, f, 0, TK_MULTRET);
}

/* ---- Coroutines (docs/internals/threads.md). ---- */

int tk_yield(tk_State *L, int nresults)
{
    tki_Frame *ci = L->ci;
    if (L->nccalls > L->baseccalls)
        tki_runerror(L, "attempt to yield across metamethod/C-call boundary");
    /* The frame shows only the yielded values until the resume. */
    L->ybase = ci->base;
    ci->base = tki_stackidx(L, L->top - nresults);
    L->status = TK_YIELD;
    return -1;
}

/* Pops a finished C frame with its n results on top, as the interpreter
   does after a call. */
static void finishc(tk_State *L, int n)
{
    int wanted = L->ci->nresults;
    tki_poscall(L, L->top - n, n);
    if (wanted != TK_MULTRET && (L->ci->flags & TKI_FR_TORK))
        L->top = L->stack + L->ci->top;
}

/* Continues the frames above the base: C frames through their
   continuations, Tork frames in the interpreter from the fresh frame they
   were entered at. Stops at a yield. */
static void unroll(tk_State *L)
{
    while (L->status == TK_OK && L->ci > L->frames) {
        tki_Frame *ci = L->ci;
        if (ci->flags & TKI_FR_TORK) {
            uint32_t entry = (uint32_t)(ci - L->frames);
            while (!(L->frames[entry].flags & TKI_FR_FRESH))
                entry--;
            tki_executefrom(L, entry);
        } else {
            tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + ci->func);
            int n;
            /* The continuation runs unprotected, as plain C code would. */
            ci->flags &= (uint8_t)~TKI_FR_HANDLE;
            n = cl->cont ? cl->cont(L, TK_OK) : (int)(L->top - (L->stack + ci->base));
            if (n < 0)
                break;
            finishc(L, n);
        }
    }
}

static void resume(tk_State *L, void *ud)
{
    tk_Value *first = (tk_Value *)ud;
    if (L->status == TK_OK) {
        /* Start: the function is below the arguments. */
        tk_Value *func = first - 1;
        if (func < L->stack + L->ci->base)
            tki_runerror(L, "cannot resume dead coroutine");
        switch (tki_precall(L, func, (int)(L->top - first), TK_MULTRET)) {
        case TKI_PCR_TORK:
            L->ci->flags |= TKI_FR_FRESH;
            break;
        default:
            return;
        }
    } else if (L->ci->flags & TKI_FR_TORK) {
        /* After a break in a Tork frame: the instruction it stopped at runs
           again (its breakpoint's or step's hook first). */
        L->status = TK_OK;
        L->ci->u.pc--;
        L->top = L->stack + L->ci->top;
    } else {
        /* After a yield or a C function's break: the arguments are the
           results of the C function, unless it continues itself. */
        tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
        L->status = TK_OK;
        L->ci->base = L->ybase;
        if (cl->cont == NULL)
            finishc(L, (int)(L->top - first));
    }
    unroll(L);
}

/* The innermost place that catches an error raised after a resume: the
   frame index of a TRY handler or of a yieldable pcall frame, whichever is
   deeper; -1 when there is none. *ishandle tells which. */
static int findcatcher(tk_State *L, int *ishandle)
{
    int f = (int)(L->ci - L->frames), h = L->nhandlers ? (int)L->handlers[L->nhandlers - 1].frame : -1;
    for (; f > h && f > 0; f--) {
        if (L->frames[f].flags & TKI_FR_HANDLE) {
            *ishandle = 1;
            return f;
        }
    }
    *ishandle = 0;
    return h;
}

typedef struct Catch {
    int frame, ishandle, status;
} Catch;

static void callerrfunc(tk_State *L, void *ud)
{
    tk_Value *h = L->stack + *(uint32_t *)ud;
    L->top[0] = L->top[-1];
    L->top[-1] = *h;
    L->top++;
    tki_call(L, L->top - 2, 1);
}

/* Unwinds to the catcher and continues there. */
static void handle(tk_State *L, void *ud)
{
    Catch *c = (Catch *)ud;
    tki_Frame *ci = L->frames + c->frame;
    int status = c->status;
    tk_Value err;
    L->status = TK_OK;
    L->nccalls = L->baseccalls;
    if (!c->ishandle) {
        tki_Handler *h = &L->handlers[--L->nhandlers];
        err = tki_errvalue(L, status);
        tki_closeupvals(L, L->stack + ci->base + h->reg);
        L->ci = ci;
        L->stack[ci->base + h->reg] = err;
        ci->u.pc = h->pc;
        L->top = L->stack + ci->top;
    } else {
        tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + ci->func);
        uint32_t slot = ci->base + ci->callslot;
        int n;
        if (status == TK_ERRRUN)
            err = L->top[-1];
        else
            err = tki_errvalue(L, status);
        if (ci->u.errfunc) {
            /* The message handler runs before the frames unwind, as in
               tk_pcall. */
            uint32_t hs = ci->u.errfunc - 1;
            int e;
            tki_checkstack(L, 2);
            *L->top++ = err;
            e = tki_protect(L, callerrfunc, &hs);
            if (e == TK_ERRABORT)
                tki_throw(L, e); /* do not resume the script's pcall continuation */
            /* The handler changes the value, not the status
               (docs/internals/threads.md). */
            if (e == TK_OK)
                err = L->top[-1];
            else {
                if (!(status == TK_ERRMEM && e == TK_ERRMEM))
                    status = TK_ERRERR;
                err = tki_errvalue(L, status);
            }
            ci = L->frames + c->frame;
        }
        while (L->nhandlers && L->handlers[L->nhandlers - 1].frame > (uint32_t)c->frame)
            L->nhandlers--;
        tki_closeupvals(L, L->stack + slot);
        L->ci = ci;
        ci->flags &= (uint8_t)~TKI_FR_HANDLE;
        L->stack[slot] = err;
        L->top = L->stack + slot + 1;
        n = cl->cont(L, status);
        if (n < 0)
            return;
        finishc(L, n);
    }
    unroll(L);
}

/* After a yield: the C function that yielded raises the value on top. */
static void resumeerr(tk_State *L, void *ud)
{
    (void)ud;
    L->status = TK_OK;
    L->ci->base = L->ybase;
    tki_errorv(L);
}

static void pushmessage(tk_State *L, void *ud)
{
    tki_checkstack(L, 1);
    tki_setstr(L->top, tki_newstr(L, (const char *)ud));
    L->top++;
}

/* A resume refused before it starts: the message on top, made under the
   thread's own protection, as it is not running; out of memory leaves the
   preallocated message instead. */
static int refuse(tk_State *L, const char *msg)
{
    int status = tki_protect(L, pushmessage, (void *)msg);
    if (status == TK_OK)
        return TK_ERRRUN;
    if (L->top >= L->stack + L->stacksize)
        L->top = L->stack + L->stacksize - 1;
    *L->top++ = tki_errvalue(L, status);
    return status;
}

static int doresume(tk_State *L, tk_State *from, int nargs, tki_PFunc f)
{
    uint16_t base;
    int status;
    if (!tki_suspended(L) && (L->status != TK_OK || L->ci != L->frames)) {
        ptrdiff_t avail = L->top - L->stack;
        L->top -= nargs <= avail ? nargs : (int)avail;
        return refuse(L, "cannot resume non-suspended coroutine");
    }
    L->nccalls = from ? from->nccalls : 0;
    if (L->nccalls >= TKI_MAXCCALLS) {
        ptrdiff_t avail = L->top - L->stack;
        L->top -= nargs <= avail ? nargs : (int)avail;
        return refuse(L, "C stack overflow");
    }
    base = L->baseccalls = ++L->nccalls;
    L->active = 1;
    tki_threadbarrier(L);
    if (L->g->cb.preresume)
        L->g->cb.preresume(L);
    status = tki_protect(L, f, L->top - nargs);
    while (status != TK_OK && status != TK_ERRABORT) {
        Catch c;
        c.frame = findcatcher(L, &c.ishandle);
        if (c.frame <= 0)
            break;
        if (L->g->cb.debugprotectederror) {
            /* The error is caught on this thread: the debugger may stop it
               where it failed, before the frames unwind. */
            L->nccalls = L->baseccalls = base;
            L->g->cb.debugprotectederror(L);
            if (L->status == TK_BREAK) {
                status = TK_OK;
                break;
            }
        }
        c.status = status;
        L->baseccalls = base;
        status = tki_protect(L, handle, &c);
    }
    L->nccalls = (uint16_t)(base - 1);
    L->baseccalls = L->nccalls;
    L->active = 0;
    if (status != TK_OK) {
        /* The coroutine is dead; its error is on top of its stack. */
        tk_Value err = tki_errvalue(L, status);
        L->status = (uint8_t)status;
        if (L->top >= L->stack + L->stacksize)
            L->top = L->stack + L->stacksize - 1;
        *L->top++ = err;
        L->ci->top = tki_stackidx(L, L->top);
    }
    if (L->g->cb.postresume)
        L->g->cb.postresume(L);
    return L->status;
}

int tk_resume(tk_State *L, tk_State *from, int nargs)
{
    return doresume(L, from, nargs, resume);
}

int tki_resumeerror(tk_State *L, tk_State *from)
{
    if (L->status != TK_YIELD) {
        L->top--;
        return refuse(L, "cannot resume non-suspended coroutine");
    }
    return doresume(L, from, 1, resumeerr);
}

void tki_resetthread(tk_State *co)
{
    tk_Value *v;
    tki_closeupvals(co, co->stack);
    co->ci = co->frames;
    memset(co->ci, 0, sizeof *co->ci);
    co->ci->nresults = TK_MULTRET;
    co->ci->top = TK_MINSTACK;
    co->top = co->stack;
    co->status = TK_OK;
    co->nccalls = co->baseccalls = 0;
    co->nhandlers = 0;
    for (v = co->stack; v < co->stack + co->stacksize; v++)
        tki_setnil(v);
}

int tk_status(tk_State *L)
{
    return L->status;
}

int tk_isyieldable(tk_State *L)
{
    return L->nccalls <= L->baseccalls;
}

/* ---- Errors (docs/internals/threads.md). ---- */

void tki_errorv(tk_State *L)
{
    tki_throw(L, TK_ERRRUN);
}

TKI_COLD void tki_where(tk_State *L, tki_Frame *ci, char *buf, size_t n)
{
    buf[0] = 0;
    if (ci > L->frames && (ci->flags & TKI_FR_TORK)) {
        tki_LClosure *cl = (tki_LClosure *)tki_clv(L->stack + ci->func);
        tki_Proto *p = cl->p;
        char id[TKI_IDSIZE];
        uint32_t pc = (uint32_t)(ci->u.pc - p->code);
        tki_chunkid(id, p->source);
        if (p->nlineinfo == 0 && p->linedefined == 0)
            snprintf(buf, n, "%s#%u+%u: ", id, (unsigned)p->bcid, (unsigned)(pc ? pc - 1 : 0));
        else
            snprintf(buf, n, "%s:%d: ", id, tki_getline(p, pc ? pc - 1 : 0));
    } else if (ci > L->frames && tki_aotline(L, ci) > 0) {
        char id[TKI_IDSIZE];
        tk_Debug ar;
        L->g->aotinfo((const tki_CClosure *)tki_clv(L->stack + ci->func), &ar);
        tki_chunkidz(id, ar.source, strlen(ar.source));
        snprintf(buf, n, "%s:%d: ", id, tki_aotline(L, ci));
    }
}

TKI_COLD void tki_runerror(tk_State *L, const char *fmt, ...)
{
    va_list ap;
    char where[TKI_IDSIZE + 24];
    tki_where(L, L->ci, where, sizeof where);
    va_start(ap, fmt);
    tki_pushvfstring(L, fmt, ap);
    va_end(ap);
    if (where[0]) {
        /* Prepend the position to the message on top. */
        tk_Value msg = L->top[-1];
        tki_setstr(L->top - 1, tki_newstr(L, where));
        L->top[0] = msg;
        L->top++;
        tki_concat(L, 2);
    }
    tki_errorv(L);
}

/* The error value of a caught error: the value on top, the preallocated
   message for out of memory, or nil for an abort. */
tk_Value tki_errvalue(tk_State *L, int status)
{
    tk_Value v;
    if (status == TK_ERRABORT)
        tki_setnil(&v);
    else if (status == TK_ERRMEM)
        tki_setstr(&v, L->g->memerr);
    else if (status == TK_ERRERR)
        tki_setstr(&v, L->g->errerr);
    else
        v = L->top[-1];
    return v;
}
