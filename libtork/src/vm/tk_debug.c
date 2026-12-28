/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Debug information (docs/internals/instructions.md, docs/internals/bytecode-format.md): chunk names for messages, the
** disassembler used by tests and the toolchain, and the debugging API
** (docs/embedding/c-api.md).
*/
#include <stdio.h>

#include "tk_debug.h"
#include "tk_func.h"
#include "tk_gc.h"
#include "tk_mem.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"

void tki_chunkid(char *out, const tki_String *source)
{
    tki_chunkidz(out, source ? tki_strdata(source) : "?", source ? source->len : 1);
}

int tki_aotline(const tk_State *L, const tki_Frame *ci)
{
    const tk_Value *line = L->stack + ci->func + 2;
    if (tki_clv(L->stack + ci->func)->isc != TKI_AOT)
        return 0;
    if (ci->base <= ci->func + 2)
        return (int)ci->u.line;
    return line->tag == TKI_TINTEGER ? (int)line->u.i64 : 0;
}

void tki_chunkidz(char *out, const char *s, size_t len)
{
    if (*s == '=' || *s == '@') {
        s++;
        len--;
        if (len >= TKI_IDSIZE) {
            if (s[-1] == '@') {
                /* Keep the end of a long file name. */
                memcpy(out, "...", 3);
                memcpy(out + 3, s + len - (TKI_IDSIZE - 4), TKI_IDSIZE - 4);
                out[TKI_IDSIZE - 1] = 0;
                return;
            }
            len = TKI_IDSIZE - 1;
        }
        memcpy(out, s, len);
        out[len] = 0;
    } else {
        size_t n = 0, max = TKI_IDSIZE - 15;
        const char *nl = memchr(s, '\n', len);
        int cut = 0;
        if (nl) {
            len = (size_t)(nl - s);
            cut = 1;
        }
        if (len > max) {
            len = max;
            cut = 1;
        }
        memcpy(out, "[string \"", 9);
        n = 9;
        memcpy(out + n, s, len);
        n += len;
        if (cut) {
            memcpy(out + n, "...", 3);
            n += 3;
        }
        memcpy(out + n, "\"]", 3);
    }
}

/* ---- Disassembler. ---- */

const uint8_t tki_oplen[TK_NOPCODES] = {
#define TK_OPLEN(name, words) words,
    TK_OPCODES(TK_OPLEN)
#undef TK_OPLEN
};

TKI_NOINLINE static const tk_Value *stackval(tk_State *L, int idx)
{
    tk_Value *base = L->stack + L->ci->base;
    if (idx > 0)
        return (ptrdiff_t)idx <= L->top - base ? base + idx - 1 : &tki_nilvalue;
    if (idx < 0 && idx > TK_REGISTRYINDEX)
        return L->top + idx >= base ? L->top + idx : &tki_nilvalue;
    return &tki_nilvalue;
}

#if TORK_PROFILE_FP == 0 && !defined(TORK_NO_DISASM)

static const char *const opnames[TK_NOPCODES] = {
#define TK_OPNAME(name, words) #name,
    TK_OPCODES(TK_OPNAME)
#undef TK_OPNAME
};

typedef struct Out {
    tk_State *L;
} Out;

static void put(tk_State *L, const char *s, size_t n)
{
    memcpy(tki_sbreserve(L, n), s, n);
    tki_sbadvance(L->g, n);
}

static void putf(tk_State *L, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    put(L, buf, n < 0 ? 0 : (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
}

TKI_COLD static void putconst(tk_State *L, const tk_Value *v)
{
    char buf[TKI_MAXNUM2STR];
    switch (v->tag) {
    case TKI_TNIL:
        put(L, "nil", 3);
        break;
    case TKI_TBOOLEAN:
        putf(L, "%s", v->u.b ? "true" : "false");
        break;
    case TKI_TNUMBER:
        tki_num2str(buf, v->u.num);
        putf(L, "%s", buf);
        break;
    case TKI_TINTEGER:
        tki_int2str(buf, v->u.i64);
        putf(L, "%si", buf);
        break;
    case TKI_TSTRING: {
        const tki_String *s = tki_strv(v);
        uint32_t i;
        put(L, "\"", 1);
        for (i = 0; i < s->len; i++) {
            unsigned char c = (unsigned char)tki_strdata(s)[i];
            if (c == '"' || c == '\\')
                putf(L, "\\%c", c);
            else if (c < 32 || c > 126)
                putf(L, "\\x%02X", c);
            else
                put(L, (const char *)&c, 1);
        }
        put(L, "\"", 1);
        break;
    }
    case TKI_TVECTOR: {
        char b2[TKI_MAXNUM2STR], b3[TKI_MAXNUM2STR];
        tki_num2str(buf, v->u.vec[0]);
        tki_num2str(b2, v->u.vec[1]);
        tki_num2str(b3, v->x.vz);
        putf(L, "vector(%s, %s, %s)", buf, b2, b3);
        break;
    }
    case TKI_TTABLE: {
        /* A template: its keys and constant values. */
        const tki_Table *t = tki_tabv(v);
        uint32_t i, cap = tki_nodecap(t);
        int first = 1;
        put(L, "[", 1);
        for (i = 0; i < cap; i++) {
            const tki_Node *n = &t->nodes[i];
            tk_Value key;
            if (tki_keytag(&n->key) == TKI_TNIL)
                continue;
            if (!first)
                put(L, ", ", 2);
            first = 0;
            key.u = n->key.u;
            key.x = n->key.x;
            key.tag = (uint8_t)tki_keytag(&n->key);
            putconst(L, &key);
            put(L, ": ", 2);
            putconst(L, &n->val);
        }
        put(L, first ? ":]" : "]", first ? 2 : 1);
        break;
    }
    default:
        put(L, "?", 1);
        break;
    }
}

TKI_NOINLINE TKI_COLD static void putk(tk_State *L, const tki_Proto *p, uint32_t k)
{
    if (k < p->nk)
        putconst(L, &p->k[k]);
    else
        putf(L, "k%u?", (unsigned)k);
}

TKI_COLD static void disproto(tk_State *L, const tki_Proto *p, int depth)
{
    uint32_t pc = 0, j;
    int lastline = -1;
    putf(L, "%*sfunction %s (line %u, %d params%s, %d regs, %d upvalues)\n", depth * 2, "",
         p->name ? tki_strdata(p->name) : "<anonymous>", (unsigned)p->linedefined, p->nparams,
         (p->flags & TK_PF_VARARG) ? ", vararg" : "", p->maxregs, p->nupvals);
    for (j = 0; j < p->nupvals; j++)
        putf(L, "%*s  upvalue %u: %s %d\n", depth * 2, "", (unsigned)j,
             p->upinfo[2 * j] == TK_UPREF ? "ref" : p->upinfo[2 * j] == TK_UPVAL ? "val" : "up",
             p->upinfo[2 * j + 1]);
    while (pc < p->ncode) {
        uint32_t i = p->code[pc], w = 0;
        int op = tki_realop(p, pc), line = tki_getline(p, pc);
        if (op >= TK_NOPCODES) {
            putf(L, "%*s  ?? %08X\n", depth * 2, "", (unsigned)i);
            pc++;
            continue;
        }
        if (tki_oplen[op] == 2) {
            if (pc + 1 >= p->ncode) {
                putf(L, "%*s  ?? %08X\n", depth * 2, "", (unsigned)i);
                break;
            }
            w = p->code[pc + 1];
        }
        if (line != lastline)
            putf(L, "%*s  %4u [%d] %s", depth * 2, "", (unsigned)pc, line, opnames[op]);
        else
            putf(L, "%*s  %4u     %s", depth * 2, "", (unsigned)pc, opnames[op]);
        lastline = line;
        switch (op) {
        case TK_OP_NOP: case TK_OP_ENDTRY:
            break;
        case TK_OP_UCLOSE: case TK_OP_THROW: case TK_OP_VARPACK: case TK_OP_TSEAL:
            putf(L, " %d", TK_A(i));
            break;
        case TK_OP_KNUM: case TK_OP_JT: case TK_OP_JF: case TK_OP_JNIL: case TK_OP_JNNIL:
            putf(L, " %d %d", TK_A(i), TK_SD(i));
            if (op != TK_OP_KNUM)
                putf(L, " ; to %u", (unsigned)(pc + 1 + TK_SD(i)));
            break;
        case TK_OP_NFORPREP: case TK_OP_NFORLOOP: case TK_OP_AFORPREP: case TK_OP_AFORLOOP:
        case TK_OP_RFORPREP: {
            int d = TK_SD(i), off = (d - (d & 1)) / 2;
            putf(L, " %d %d%s ; to %u", TK_A(i), off,
                 (d & 1) ? (op == TK_OP_AFORPREP || op == TK_OP_AFORLOOP ? " enum" : " excl") : "",
                 (unsigned)(pc + 1 + off));
            break;
        }
        case TK_OP_GFORPREP: case TK_OP_GFORLOOP: case TK_OP_TRY: case TK_OP_RFORLOOP: case TK_OP_RFORLOOPX:
            putf(L, " %d %d ; to %u", TK_A(i), TK_SD(i), (unsigned)(pc + 1 + TK_SD(i)));
            break;
        case TK_OP_KCONST: case TK_OP_TCLONE: case TK_OP_TCLONER:
            putf(L, " %d ", TK_A(i));
            putk(L, p, TK_D(i));
            break;
        case TK_OP_GPATH: {
            uint32_t k = TK_D(i);
            putf(L, " %d ", TK_A(i));
            if (k < p->nk && p->k[k].tag == TKI_TLIGHTUD && p->k[k].u.ptr) {
                const tki_Import *im = (const tki_Import *)p->k[k].u.ptr;
                int n;
                for (n = 0; n < im->n; n++)
                    putf(L, "%s%s", n ? "." : "", tki_strdata(im->name[n]));
            } else {
                putf(L, "k%u?", (unsigned)k);
            }
            break;
        }
        case TK_OP_TOBJ:
            putf(L, " %d %d ", TK_A(i), TK_B(i));
            putk(L, p, w);
            break;
        case TK_OP_JTABLE:
            putf(L, " %d k%d", TK_A(i), TK_D(i));
            break;
        case TK_OP_UNWRAP:
            putf(L, " %d", TK_A(i));
            break;
        case TK_OP_KCONSTX:
            putf(L, " %d ", TK_A(i));
            putk(L, p, w);
            break;
        case TK_OP_CLOSURE:
            putf(L, " %d %d", TK_A(i), TK_D(i));
            break;
        case TK_OP_JMP: case TK_OP_LOOP:
            putf(L, " %d ; to %u", (int)TK_E(i), (unsigned)(pc + 1 + TK_E(i)));
            break;
        case TK_OP_GGET: case TK_OP_GSET:
            putf(L, " %d ", TK_A(i));
            putk(L, p, TK_KEY(w));
            break;
        case TK_OP_TGETF: case TK_OP_TGETFC: case TK_OP_TSETF: case TK_OP_SELF:
            putf(L, " %d %d ", TK_A(i), TK_B(i));
            putk(L, p, TK_KEY(w));
            break;
        case TK_OP_TNEW:
            putf(L, " %d %d %u%s", TK_A(i), TK_B(i), (unsigned)w, TK_C(i) ? " readonly" : "");
            break;
        case TK_OP_BUILTIN: {
            static const char *const bnames[TK_NBUILTINS] = {
#define TK_BINAME(id, lib, name) lib "." name,
                TK_BUILTINS(TK_BINAME)
#undef TK_BINAME
            };
            putf(L, " %d %d %d %s%s", TK_A(i), TK_B(i), TK_C(i), TK_BIID(w) < TK_NBUILTINS ? bnames[TK_BIID(w)] : "?",
                 (w & TK_BIANY) ? " any" : "");
            break;
        }
        case TK_OP_TFILL:
            putf(L, " %d %d %d %u", TK_A(i), TK_B(i), TK_C(i), (unsigned)w);
            break;
        case TK_OP_JEQ: case TK_OP_JNE: case TK_OP_JLT: case TK_OP_JLE: case TK_OP_JNLT: case TK_OP_JNLE:
            putf(L, " %d %d ; to %u", TK_A(i), TK_B(i), (unsigned)(pc + 2 + (int32_t)w));
            break;
        case TK_OP_JEQK: case TK_OP_JNEK:
            putf(L, " %d ", TK_A(i));
            putk(L, p, TK_KEY(w));
            putf(L, " ; to %u", (unsigned)(pc + 2 + TK_KOFF(w)));
            break;
        case TK_OP_ADDK: case TK_OP_SUBK: case TK_OP_MULK: case TK_OP_DIVK: case TK_OP_MODK:
        case TK_OP_POWK: case TK_OP_IDIVK: case TK_OP_RSUBK: case TK_OP_RDIVK:
            putf(L, " %d %d ", TK_A(i), TK_B(i));
            putk(L, p, TK_C(i));
            break;
        case TK_OP_MOV: case TK_OP_COPY: case TK_OP_KNIL: case TK_OP_UGET: case TK_OP_USET: case TK_OP_RET:
        case TK_OP_VARARG: case TK_OP_NEG: case TK_OP_NOT: case TK_OP_LEN:
            putf(L, " %d %d", TK_A(i), TK_B(i));
            break;
        default:
            putf(L, " %d %d %d", TK_A(i), TK_B(i), TK_C(i));
            break;
        }
        put(L, "\n", 1);
        pc += tki_oplen[op];
    }
    for (j = 0; j < p->nchild; j++)
        disproto(L, p->child[j], depth + 1);
}

TKI_COLD void tki_pushdisasm(tk_State *L, const tki_Proto *p)
{
    tki_checkstack(L, 1);
    disproto(L, p, 0);
    tki_setstr(L->top, tki_sbfinish(L));
    L->top++;
}

#else

TKI_COLD void tki_pushdisasm(tk_State *L, const tki_Proto *p)
{
    (void)p;
    tki_checkstack(L, 1);
    tki_setstr(L->top, tki_newlstr(L, "", 0));
    L->top++;
}

#endif

/* ---- The debugging API (docs/embedding/c-api.md). ---- */

TKI_COLD int tk_getinfo(tk_State *L, int level, const char *what, tk_Debug *ar)
{
    tki_Frame *ci = NULL;
    const tk_Value *fv;
    tki_Closure *cl;
    if (level < 0) {
        fv = L->top + level;
        if (fv < L->stack + L->ci->base || fv->tag != TKI_TFUNCTION)
            return 0;
    } else {
        if (level >= L->ci - L->frames)
            return 0;
        ci = L->ci - level;
        fv = L->stack + ci->func;
    }
    cl = tki_clv(fv);
    for (; *what; what++) {
        switch (*what) {
        case 's':
            if (cl->isc == TKI_AOT) {
                L->g->aotinfo((const tki_CClosure *)cl, ar);
                ar->what = "Tork";
                tki_chunkidz(ar->ssbuf, ar->source, strlen(ar->source));
            } else if (cl->isc) {
                ar->source = "=[C]";
                ar->what = "C";
                ar->linedefined = -1;
                strcpy(ar->ssbuf, "[C]");
            } else {
                const tki_Proto *p = ((tki_LClosure *)cl)->p;
                ar->source = p->source ? tki_strdata(p->source) : "=?";
                ar->what = "Tork";
                ar->linedefined = (int)p->linedefined;
                tki_chunkid(ar->ssbuf, p->source);
            }
            ar->short_src = ar->ssbuf;
            break;
        case 'l':
            ar->currentline = -1;
            if (!cl->isc && ci && (ci->flags & TKI_FR_TORK)) {
                const tki_Proto *p = ((tki_LClosure *)cl)->p;
                uint32_t pc = (uint32_t)(ci->u.pc - p->code);
                ar->currentline = tki_getline(p, pc ? pc - 1 : 0);
            } else if (ci && tki_aotline(L, ci) > 0) {
                ar->currentline = tki_aotline(L, ci);
            }
            break;
        case 'n':
            ar->name = cl->isc ? ((tki_CClosure *)cl)->name
                               : ((tki_LClosure *)cl)->p->name ? tki_strdata(((tki_LClosure *)cl)->p->name) : NULL;
            break;
        case 'a':
            ar->nparams = cl->isc ? 0 : ((tki_LClosure *)cl)->p->nparams;
            ar->isvararg = (char)(cl->isc || (((tki_LClosure *)cl)->p->flags & TK_PF_VARARG));
            if (cl->isc == TKI_AOT)
                L->g->aotinfo((const tki_CClosure *)cl, ar);
            break;
        case 'u':
            ar->nupvals = cl->nupvals;
            break;
        case 'p':
            ar->protoid = cl->isc ? 0 : (int)((tki_LClosure *)cl)->p->id;
            ar->bytecodeid = cl->isc ? -1 : (int)((tki_LClosure *)cl)->p->bcid;
            break;
        case 'f': {
            tk_Value fval = *fv;
            tki_checkstack(L, 1);
            tki_threadbarrier(L);
            *L->top++ = fval;
            break;
        }
        default:
            return 0;
        }
    }
    return 1;
}

int tk_usesexport(tk_State *L, int idx)
{
    const tk_Value *v = stackval(L, idx);
    const tki_Closure *cl;
    if (v->tag != TKI_TFUNCTION)
        return 0;
    cl = tki_clv(v);
    return !cl->isc && (((const tki_LClosure *)cl)->p->flags & TK_PF_EXPORTS) != 0;
}

TKI_COLD void tk_disasm(tk_State *L, int idx)
{
    const tk_Value *v = stackval(L, idx);
    const tki_Closure *cl = v->tag == TKI_TFUNCTION ? tki_clv(v) : NULL;
    if (cl == NULL || cl->isc)
        tki_runerror(L, "tk_disasm needs a Tork function");
    tki_pushdisasm(L, ((const tki_LClosure *)cl)->p);
}

/* ---- Debugging (docs/embedding/c-api.md). ---- */

int tk_stackdepth(tk_State *L)
{
    return (int)(L->ci - L->frames);
}

/* The Tork frame at level, or NULL. */
static tki_Frame *torkframe(tk_State *L, int level)
{
    tki_Frame *ci;
    if (level < 0 || level >= L->ci - L->frames)
        return NULL;
    ci = L->ci - level;
    return ci->flags & TKI_FR_TORK ? ci : NULL;
}

static const tki_Proto *frameproto(tk_State *L, const tki_Frame *ci)
{
    return ((const tki_LClosure *)tki_clv(L->stack + ci->func))->p;
}

TKI_COLD int tk_getargument(tk_State *L, int level, int n)
{
    tki_Frame *ci = torkframe(L, level);
    const tki_Proto *p;
    tk_Value v;
    if (ci == NULL || n < 1)
        return 0;
    p = frameproto(L, ci);
    if (n <= p->nparams)
        v = L->stack[ci->base + (uint32_t)n - 1];
    else if ((p->flags & TK_PF_VARARG) && (uint32_t)n < ci->base - ci->func)
        v = L->stack[ci->func + (uint32_t)n]; /* the arguments stay below the base */
    else
        return 0;
    tki_checkstack(L, 1);
    tki_threadbarrier(L);
    *L->top++ = v;
    return 1;
}

/* Local n of the frame, in scope at its instruction. */
static const tki_LocVar *findlocal(tk_State *L, tki_Frame *ci, int n)
{
    const tki_Proto *p = frameproto(L, ci);
    uint32_t pc = ci->u.pc ? (uint32_t)(ci->u.pc - p->code) : 0, i;
    if (pc > 0)
        pc--; /* the instruction being run */
    for (i = 0; p->dbg && i < p->dbg->nlocvars; i++)
        if (pc >= p->dbg->locvars[i].startpc && pc < p->dbg->locvars[i].endpc && --n == 0)
            return &p->dbg->locvars[i];
    return NULL;
}

TKI_COLD const char *tk_getlocal(tk_State *L, int level, int n)
{
    tki_Frame *ci = torkframe(L, level);
    const tki_LocVar *v = ci && n >= 1 ? findlocal(L, ci, n) : NULL;
    if (v == NULL)
        return NULL;
    tki_checkstack(L, 1);
    tki_threadbarrier(L);
    *L->top++ = L->stack[ci->base + v->reg];
    return tki_strdata(v->name);
}

TKI_COLD const char *tk_setlocal(tk_State *L, int level, int n)
{
    tki_Frame *ci = torkframe(L, level);
    const tki_LocVar *v = ci && n >= 1 ? findlocal(L, ci, n) : NULL;
    if (v) {
        tki_threadbarrier(L);
        L->stack[ci->base + v->reg] = L->top[-1];
    }
    L->top--;
    return v ? tki_strdata(v->name) : NULL;
}

/* Upvalue n of the function at funcindex: where its value is, the object
   to take the barrier for a store, and its name. */
TKI_COLD static const char *upvalue(tk_State *L, int funcindex, int n, tk_Value **val, tki_Obj **owner)
{
    const tk_Value *f = stackval(L, funcindex);
    tki_Closure *cl;
    if (f->tag != TKI_TFUNCTION)
        return NULL;
    cl = tki_clv(f);
    if (n < 1 || n > cl->nupvals)
        return NULL;
    if (cl->isc) {
        *val = &((tki_CClosure *)cl)->up[n - 1];
        *owner = &cl->h;
        return "";
    } else {
        tki_LClosure *lc = (tki_LClosure *)cl;
        tk_Value *u = &lc->up[n - 1];
        if (u->tag == TKI_TUPVAL) {
            tki_Upval *uv = (tki_Upval *)(void *)u->u.obj;
            *val = uv->v;
            *owner = &uv->h;
        } else {
            *val = u;
            *owner = &cl->h;
        }
        tki_String **names = lc->p->dbg ? lc->p->dbg->upnames : NULL;
        return names && names[n - 1] ? tki_strdata(names[n - 1]) : "";
    }
}

const char *tk_getupvalue(tk_State *L, int funcindex, int n)
{
    tk_Value *v;
    tki_Obj *o;
    const char *name = upvalue(L, funcindex, n, &v, &o);
    if (name) {
        tk_Value x = *v;
        tki_checkstack(L, 1);
        tki_threadbarrier(L);
        *L->top++ = x;
    }
    return name;
}

/* The Tork closure at idx, or NULL for any other value or a bad index. */
static tki_LClosure *tclosure(tk_State *L, int idx)
{
    int top = tk_gettop(L);
    const tk_Value *f;
    if (idx == 0 || idx > top || idx < -top)
        return NULL;
    f = idx > 0 ? L->stack + L->ci->base + idx - 1 : L->top + idx;
    return f->tag == TKI_TFUNCTION && !tki_clv(f)->isc ? (tki_LClosure *)tki_clv(f) : NULL;
}

/* Upvalue n of the Tork function at funcindex when it is a shared cell,
   else NULL. */
static tk_Value *sharedcell(tk_State *L, int funcindex, int n, tki_LClosure **owner)
{
    tki_LClosure *lc = tclosure(L, funcindex);
    if (lc == NULL || n < 1 || n > lc->nupvals || lc->up[n - 1].tag != TKI_TUPVAL)
        return NULL;
    *owner = lc;
    return &lc->up[n - 1];
}

const void *tk_upvalueid(tk_State *L, int funcindex, int n)
{
    tki_LClosure *owner;
    tk_Value *u = sharedcell(L, funcindex, n, &owner);
    return u ? (const void *)u->u.obj : NULL;
}

int tk_upvaluejoin(tk_State *L, int f1, int n1, int f2, int n2)
{
    tki_LClosure *owner, *other;
    tk_Value *to = sharedcell(L, f1, n1, &owner), *from = sharedcell(L, f2, n2, &other);
    if (to == NULL || from == NULL)
        return 0;
    *to = *from;
    tki_barrierv(L->g, &owner->h, to);
    return 1;
}

const char *tk_setupvalue(tk_State *L, int funcindex, int n)
{
    tk_Value *v;
    tki_Obj *o;
    const char *name = upvalue(L, funcindex, n, &v, &o);
    if (name) {
        *v = L->top[-1];
        if (o->kind == TKI_TUPVAL && tki_upisopen((tki_Upval *)(void *)o))
            tki_threadbarrier(((tki_Upval *)(void *)o)->u.open.thread);
        else
            tki_barrierv(L->g, o, v);
    }
    L->top--;
    return name;
}

/* Runs a hook with the thread stopped at its current instruction: the
   frame's limit leaves the hook TK_MINSTACK slots above the top, and a
   yield or break the thread was in stays (docs/embedding/c-api.md). */
TKI_COLD void tki_callhook(tk_State *L, tk_Hook hook, void *userdata)
{
    tki_Frame *ci = L->ci;
    uint32_t top = tki_stackidx(L, L->top), citop = ci->top, base = ci->base;
    int status = L->status;
    tk_Debug ar;
    if (status == TK_YIELD || status == TK_BREAK) {
        L->status = TK_OK;
        if (status == TK_YIELD && !(ci->flags & TKI_FR_TORK))
            ci->base = L->ybase; /* the C frame as it was before yielding */
    }
    tki_checkstack(L, TK_MINSTACK);
    ci = L->ci;
    ci->top = tki_stackidx(L, L->top) + TK_MINSTACK;
    memset(&ar, 0, sizeof ar);
    ar.currentline = -1;
    if (ci->flags & TKI_FR_TORK) {
        const tki_Proto *p = frameproto(L, ci);
        uint32_t pc = (uint32_t)(ci->u.pc - p->code);
        ar.currentline = tki_getline(p, pc ? pc - 1 : 0);
    }
    ar.userdata = userdata;
    hook(L, &ar);
    ci = L->ci;
    ci->top = citop;
    L->top = L->stack + top;
    if (status == TK_YIELD && L->status != TK_YIELD) {
        L->status = TK_YIELD;
        ci->base = base;
    } else if (status == TK_BREAK) {
        L->status = TK_BREAK;
    }
}

void tk_callhook(tk_State *L, tk_Hook hook, void *userdata)
{
    tki_callhook(L, hook, userdata);
}

int tk_break(tk_State *L)
{
    if (L->nccalls > L->baseccalls)
        tki_runerror(L, "attempt to break across metamethod/C-call boundary");
    if (!(L->ci->flags & TKI_FR_TORK)) {
        /* A C function stops as a yield of no values does. */
        L->ybase = L->ci->base;
        L->ci->base = tki_stackidx(L, L->top);
    }
    L->status = TK_BREAK;
    return -1;
}

/* The opcodes under p's words, made on the first breakpoint or step. */
TKI_COLD static void debugops(tk_State *L, tki_Proto *p)
{
    tki_ProtoDebug *d = tki_protodebug(L, p, 0, 0);
    uint32_t j;
    if (d->ops)
        return;
    d->ops = (uint8_t *)tki_alloc(L, p->ncode, p->h.memcat);
    memset(d->ops, 0, p->ncode);
    for (j = 0; j < p->ncode; j += tki_oplen[TK_OP(p->code[j])])
        d->ops[j] = (uint8_t)TK_OP(p->code[j]);
}

/* The opcode byte of the word at pc: BREAK over a breakpoint, or over
   everything while a thread steps, else the real one. */
static void setop(tki_Global *g, tki_Proto *p, uint32_t pc)
{
    int d = p->dbg->ops[pc];
    int op = (d & TKI_BREAKBIT) || g->nstepping ? TK_OP_BREAK : d & TKI_OPMASK;
    p->code[pc] = TK_SETOP(p->code[pc], op);
}

void tki_stepproto(tk_State *L, tki_Proto *p, int on)
{
    uint32_t pc;
    if (on)
        debugops(L, p);
    else if (p->dbg == NULL || p->dbg->ops == NULL)
        return;
    for (pc = 0; pc < p->ncode; pc += tki_oplen[tki_realop(p, pc)])
        setop(L->g, p, pc);
}

void tk_singlestep(tk_State *L, int enabled)
{
    tki_Global *g = L->g;
    if (L->singlestep == (enabled != 0))
        return;
    L->singlestep = (uint8_t)(enabled != 0);
    if (enabled ? g->nstepping++ == 0 : --g->nstepping == 0)
        tki_stepall(L, enabled);
}

/* The prototype of the Tork function at idx. */
static tki_Proto *protoat(tk_State *L, int idx)
{
    const tk_Value *f = stackval(L, idx);
    if (f->tag != TKI_TFUNCTION || tki_clv(f)->isc)
        tki_runerror(L, "expected a Tork function");
    return ((tki_LClosure *)tki_clv(f))->p;
}

/* The first line at or after line with an instruction in p or its
   children; -1 for none. */
static int nextline(const tki_Proto *p, int line)
{
    int best = -1;
    uint32_t pc, i;
    for (pc = 0; pc < p->ncode; pc += tki_oplen[tki_realop(p, pc)]) {
        int l = tki_getline(p, pc);
        if (l >= line && (best < 0 || l < best))
            best = l;
    }
    for (i = 0; i < p->nchild; i++) {
        int l = nextline(p->child[i], line);
        if (l >= 0 && (best < 0 || l < best))
            best = l;
    }
    return best;
}

TKI_COLD static void setbreak(tk_State *L, tki_Proto *p, int line, int enabled)
{
    uint32_t pc, i;
    for (pc = 0; pc < p->ncode; pc += tki_oplen[tki_realop(p, pc)]) {
        if (tki_getline(p, pc) != line)
            continue;
        debugops(L, p);
        if (enabled)
            p->dbg->ops[pc] |= TKI_BREAKBIT;
        else
            p->dbg->ops[pc] &= (uint8_t)~TKI_BREAKBIT;
        setop(L->g, p, pc);
    }
    for (i = 0; i < p->nchild; i++)
        setbreak(L, p->child[i], line, enabled);
}

TKI_COLD int tk_breakpoint(tk_State *L, int funcindex, int line, int enabled)
{
    tki_Proto *p = protoat(L, funcindex);
    int target = nextline(p, line);
    if (target >= 0)
        setbreak(L, p, target, enabled);
    return target;
}

int tk_atbreakpoint(tk_State *L)
{
    tki_Frame *ci = L->ci;
    const tki_Proto *p;
    if (ci <= L->frames || !(ci->flags & TKI_FR_TORK) || ci->u.pc == NULL)
        return 0;
    p = frameproto(L, ci);
    return p->dbg && p->dbg->ops && ci->u.pc > p->code &&
           (p->dbg->ops[ci->u.pc - 1 - p->code] & TKI_BREAKBIT) != 0;
}

TKI_COLD const char *tk_debugtrace(tk_State *L)
{
    int depth = tk_stackdepth(L), level, n = 0;
    tk_Debug ar;
    tk_checkstack(L, 48);
    for (level = 0; tk_getinfo(L, level, "sln", &ar); level++) {
        int hasloc = 0;
        tk_pushfstring(L, "%s", ar.source ? ar.short_src : "");
        if (ar.currentline > 0) {
            tk_pushfstring(L, ":%d", ar.currentline);
            hasloc = 1;
        } else if (level < L->ci - L->frames && ((L->ci - level)->flags & TKI_FR_TORK)) {
            const tki_Frame *ci = L->ci - level;
            const tki_Proto *p = frameproto(L, ci);
            if (p->nlineinfo == 0 && p->linedefined == 0) {
                uint32_t pc = (uint32_t)(ci->u.pc - p->code);
                tk_pushfstring(L, "#%u+%u", (unsigned)p->bcid, (unsigned)(pc ? pc - 1 : 0));
                hasloc = 1;
            }
        }
        tk_pushfstring(L, "%s%s\n", ar.name ? " function " : "", ar.name ? ar.name : "");
        n += hasloc ? 3 : 2;
        /* Long traces keep the first and the last ten frames. */
        if (depth > 20 && level == 9) {
            tk_pushfstring(L, "... (+%d frames)\n", depth - 20);
            n++;
            level = depth - 11;
        }
        if (n >= 40) {
            tk_concat(L, n);
            n = 1;
        }
    }
    tk_concat(L, n);
    return tk_tostring(L, -1);
}

static int maxline(const tki_Proto *p)
{
    int best = -1;
    uint32_t pc, i;
    for (pc = 0; pc < p->ncode; pc += tki_oplen[tki_realop(p, pc)]) {
        int l = tki_getline(p, pc);
        if (l > best)
            best = l;
    }
    for (i = 0; i < p->nchild; i++) {
        int l = maxline(p->child[i]);
        if (l > best)
            best = l;
    }
    return best;
}

static void coverage(const tki_Proto *p, int depth, int *hits, size_t size, void *ctx, tk_Coverage cb)
{
    uint32_t pc, i;
    for (i = 0; i < size; i++)
        hits[i] = -1;
    for (pc = 0; pc < p->ncode; pc += tki_oplen[tki_realop(p, pc)]) {
        if (tki_realop(p, pc) == TK_OP_COVERAGE) {
            int l = tki_getline(p, pc), h = TK_E(p->code[pc]);
            if (l >= 0 && (size_t)l < size && hits[l] < h)
                hits[l] = h;
        }
    }
    cb(ctx, p->name ? tki_strdata(p->name) : NULL, (int)p->linedefined, depth, hits, size);
    for (i = 0; i < p->nchild; i++)
        coverage(p->child[i], depth + 1, hits, size, ctx, cb);
}

TKI_COLD void tk_getcoverage(tk_State *L, int funcindex, void *ctx, tk_Coverage cb)
{
    tki_Proto *p = protoat(L, funcindex);
    int ml = maxline(p);
    size_t size;
    int *hits;
    if (ml < 0 || (size_t)ml >= SIZE_MAX / sizeof(int) - 1)
        return;
    size = (size_t)ml + 1;
    hits = (int *)tki_alloc(L, size * sizeof(int), L->memcat);
    coverage(p, 0, hits, size, ctx, cb);
    tki_free(L->g, hits, size * sizeof(int), L->memcat);
}

TKI_COLD void tk_clonefunction(tk_State *L, int idx)
{
    const tk_Value *f = stackval(L, idx);
    tki_LClosure *src, *cl;
    int i;
    if (f->tag != TKI_TFUNCTION || tki_clv(f)->isc)
        tki_runerror(L, "expected a Tork function");
    tki_gccheck(L);
    f = stackval(L, idx);
    src = (tki_LClosure *)tki_clv(f);
    cl = tki_newlclosure(L, src->p, src->env);
    for (i = 0; i < src->nupvals; i++)
        cl->up[i] = src->up[i];
    tki_checkstack(L, 1);
    tki_setobj(L->top, cl, TKI_TFUNCTION);
    tki_threadbarrier(L);
    L->top++;
}
