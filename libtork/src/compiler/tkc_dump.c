/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Debug dump of a resolved AST (docs/internals/compiler.md), for tests and `tork ast`.
** One line per statement, nested blocks indented. Names print as x#3 (a
** local, numbered by declaration), x#3^0 (an upvalue, with its index) or
** @x (a global). Closures print as (fn N) and follow their statement.
*/
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "tkc_ast.h"
#include "tkc_lex.h"

#ifndef TORK_NO_COMPILER

#define MAXPEND 64

typedef struct D {
    tkc_C *C;
    int nfn;                    /* closures numbered so far */
    int npend;
    const tkc_Func *pend[MAXPEND];
    int pendid[MAXPEND];
} D;

static void dfunc(D *d, const tkc_Func *f, const char *what, int indent);
static void dblock(D *d, const tkc_Node *b, int indent);

static void out(D *d, const char *fmt, ...) TKC_PRINTF(2, 3);
static void out(D *d, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    int n, i;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof tmp - 1)
        n = (int)sizeof tmp - 1;
    for (i = 0; i < n; i++)
        tkc_putc(d->C, tmp[i]);
}

static void puts_(D *d, const char *s)
{
    while (*s)
        tkc_putc(d->C, *s++);
}

static void indent(D *d, int n)
{
    while (n-- > 0)
        puts_(d, "  ");
}

static void dstr(D *d, const tkc_Name *s)
{
    uint32_t i;
    tkc_putc(d->C, '"');
    for (i = 0; i < s->len; i++) {
        unsigned char c = (unsigned char)s->data[i];
        if (c == '"' || c == '\\')
            out(d, "\\%c", c);
        else if (c == '\n')
            puts_(d, "\\n");
        else if (c == '\t')
            puts_(d, "\\t");
        else if (c < 32 || c >= 127)
            out(d, "\\x%02X", c);
        else
            tkc_putc(d->C, (char)c);
    }
    tkc_putc(d->C, '"');
}

static void dnum(D *d, double n)
{
    char buf[40];
    snprintf(buf, sizeof buf, "%.14g", n);
    if (strtod(buf, NULL) != n)
        snprintf(buf, sizeof buf, "%.17g", n);
    puts_(d, buf);
}

static void dlocal(D *d, const tkc_Local *l)
{
    if (l == NULL)
        puts_(d, "_");
    else
        out(d, "%s#%u", l->name->data, (unsigned)l->id);
}

static void dbind(D *d, const tkc_Bind *b)
{
    if (b->local)
        dlocal(d, b->local);
    else
        puts_(d, b->name ? b->name->data : "_");
}

static const char *const binspell[] = {
    "=", "+", "-", "*", "/", "~/", "%", "^", "..", "==", "!=", "<", "<=", ">",
    ">=", "&&", "||", "??"
};
static const char *const unspell[] = {"neg", "not", "len", "try", "try?", "await", "force", "copy"};
static const char *const callspell[] = {"plain", "method", "ctor", "super", "case"};
static const char *const btypes[] = {
    "Nil", "Bool", "Double", "Int", "Vector", "LightUserdata", "String", "Table",
    "Function", "Userdata", "Buffer", "Thread"
};

static void dexpr(D *d, const tkc_Node *e);

static void dlist(D *d, tkc_Node *const *v, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        tkc_putc(d->C, ' ');
        dexpr(d, v[i]);
    }
}

static void dtype(D *d, const tkc_Node *t)
{
    const tkc_EType *et = (const tkc_EType *)(const void *)t;
    if (et->h.op)
        puts_(d, btypes[et->h.op - 1]);
    else
        dexpr(d, et->path);
}

static void dexpr(D *d, const tkc_Node *e)
{
    switch (e->kind) {
    case TKC_ENIL: puts_(d, "nil"); break;
    case TKC_ETRUE: puts_(d, "true"); break;
    case TKC_EFALSE: puts_(d, "false"); break;
    case TKC_EVARARG: puts_(d, "..."); break;
    case TKC_ENUMBER: dnum(d, ((const tkc_ENumber *)(const void *)e)->n); break;
    case TKC_EINTEGER: out(d, "%lldi", (long long)((const tkc_EInteger *)(const void *)e)->i); break;
    case TKC_ESTRING: dstr(d, ((const tkc_EString *)(const void *)e)->s); break;
    case TKC_EINTERP: {
        const tkc_EList *l = (const tkc_EList *)(const void *)e;
        puts_(d, "(interp");
        dlist(d, l->items, l->n);
        puts_(d, ")");
        break;
    }
    case TKC_ENAME: {
        const tkc_EName *n = (const tkc_EName *)(const void *)e;
        if (n->h.res == TKC_RGLOBAL)
            out(d, "@%s", n->name->data);
        else if (n->h.res == TKC_RUPVAL)
            out(d, "%s#%u^%u", n->name->data, (unsigned)n->local->id, (unsigned)n->upidx);
        else if (n->local)
            dlocal(d, n->local);
        else
            out(d, "?%s", n->name->data);
        break;
    }
    case TKC_EFIELD: {
        const tkc_EField *f = (const tkc_EField *)(const void *)e;
        puts_(d, (f->h.flags & TKC_NF_OPT) ? "(?. " : "(. ");
        dexpr(d, f->obj);
        out(d, " %s)", f->name->data);
        break;
    }
    case TKC_ESUPER:
        out(d, "(super %s)", ((const tkc_EField *)(const void *)e)->name->data);
        break;
    case TKC_EMEMBER:
        out(d, ".%s", ((const tkc_EField *)(const void *)e)->name->data);
        break;
    case TKC_EINDEX: {
        const tkc_EIndex *x = (const tkc_EIndex *)(const void *)e;
        puts_(d, "([] ");
        dexpr(d, x->obj);
        tkc_putc(d->C, ' ');
        dexpr(d, x->key);
        puts_(d, ")");
        break;
    }
    case TKC_ECALL: {
        const tkc_ECall *c = (const tkc_ECall *)(const void *)e;
        uint32_t i;
        out(d, "(call.%s ", callspell[c->h.res]);
        dexpr(d, c->fn);
        for (i = 0; i < c->n; i++) {
            tkc_putc(d->C, ' ');
            if (c->labels && c->labels[i])
                out(d, "%s: ", c->labels[i]->data);
            dexpr(d, c->args[i]);
        }
        puts_(d, ")");
        break;
    }
    case TKC_EUNARY: {
        const tkc_EUnary *u = (const tkc_EUnary *)(const void *)e;
        out(d, "(%s ", unspell[u->h.op]);
        dexpr(d, u->e);
        puts_(d, ")");
        break;
    }
    case TKC_EBINARY: {
        const tkc_EBinary *b = (const tkc_EBinary *)(const void *)e;
        out(d, "(%s ", binspell[b->h.op]);
        dexpr(d, b->l);
        tkc_putc(d->C, ' ');
        dexpr(d, b->r);
        puts_(d, ")");
        break;
    }
    case TKC_EIS: {
        const tkc_EIs *is = (const tkc_EIs *)(const void *)e;
        puts_(d, "(is ");
        dexpr(d, is->e);
        tkc_putc(d->C, ' ');
        dtype(d, is->type);
        puts_(d, ")");
        break;
    }
    case TKC_EPAREN: {
        const tkc_EUnary *u = (const tkc_EUnary *)(const void *)e;
        puts_(d, (u->h.flags & TKC_NF_CAST) ? "(as " : "(paren ");
        dexpr(d, u->e);
        puts_(d, ")");
        break;
    }
    case TKC_ETUPLE: {
        const tkc_EList *l = (const tkc_EList *)(const void *)e;
        puts_(d, "(tuple");
        dlist(d, l->items, l->n);
        puts_(d, ")");
        break;
    }
    case TKC_ETERNARY: {
        const tkc_ETernary *t = (const tkc_ETernary *)(const void *)e;
        puts_(d, "(? ");
        dexpr(d, t->c);
        tkc_putc(d->C, ' ');
        dexpr(d, t->a);
        tkc_putc(d->C, ' ');
        dexpr(d, t->b);
        puts_(d, ")");
        break;
    }
    case TKC_EARRAY: {
        const tkc_EList *l = (const tkc_EList *)(const void *)e;
        puts_(d, "(array");
        dlist(d, l->items, l->n);
        puts_(d, ")");
        break;
    }
    case TKC_ETABLE: {
        const tkc_ETable *t = (const tkc_ETable *)(const void *)e;
        uint32_t i;
        puts_(d, "(table");
        for (i = 0; i < t->n; i++) {
            tkc_putc(d->C, ' ');
            if (t->keys[i]->flags & TKC_NF_FIELDKEY)
                puts_(d, ((const tkc_EString *)(const void *)t->keys[i])->s->data);
            else
                dexpr(d, t->keys[i]);
            puts_(d, ": ");
            dexpr(d, t->vals[i]);
        }
        puts_(d, ")");
        break;
    }
    case TKC_EFUNC: {
        int id = ++d->nfn;
        if (d->npend < MAXPEND) {
            d->pend[d->npend] = ((const tkc_EFunc *)(const void *)e)->f;
            d->pendid[d->npend++] = id;
        }
        out(d, "(fn %d)", id);
        break;
    }
    default:
        out(d, "<kind %d>", e->kind);
        break;
    }
}

/* Ends a statement line and prints the closures it contains. */
static void endline(D *d, int ind, int base)
{
    int i, n = d->npend;
    tkc_putc(d->C, '\n');
    for (i = base; i < n; i++) {
        char what[16];
        snprintf(what, sizeof what, "fn %d", d->pendid[i]);
        dfunc(d, d->pend[i], what, ind + 1);
    }
    d->npend = base;
}

static void dconds(D *d, const tkc_Cond *c, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (i)
            puts_(d, ",");
        tkc_putc(d->C, ' ');
        if (c[i].bind) {
            puts_(d, "let ");
            dbind(d, c[i].bind);
            puts_(d, " = ");
        }
        dexpr(d, c[i].e);
    }
}

static const char *const forspell[] = {"range", "stride", "array", "enumerated", "generic"};

static void dmember(D *d, const tkc_Member *m, int ind)
{
    static const char *const kinds[] = {"prop", "func", "init", "deinit", "op", "subscript", "case"};
    int base = d->npend;
    indent(d, ind);
    out(d, "%s%s%s %s", (m->flags & TKC_MF_STATIC) ? "static " : "",
        (m->flags & TKC_MF_LET) ? "let " : "", kinds[m->kind], m->name->data);
    if (m->kind == TKC_MCASE && m->nassoc)
        out(d, " (%u)", (unsigned)m->nassoc);
    if (m->value) {
        puts_(d, " = ");
        dexpr(d, m->value);
    }
    endline(d, ind, base);
    /* A case's constructor is resolver-made, and its locals are not numbered
       in dumps (rsynth), so it is not printed. */
    if (m->f && m->kind != TKC_MCASE)
        dfunc(d, m->f, m->kind == TKC_MSUBSCRIPT ? "get" : "body", ind + 1);
    if (m->f2)
        dfunc(d, m->f2, "set", ind + 1);
}

static void dstmt(D *d, const tkc_Node *s, int ind)
{
    int base = d->npend;
    uint32_t i;
    indent(d, ind);
    if (s->flags & TKC_NF_PUBLIC)
        puts_(d, "public ");
    switch (s->kind) {
    case TKC_SLOCAL: {
        const tkc_SLocal *x = (const tkc_SLocal *)(const void *)s;
        puts_(d, (x->h.op & TKC_BIND_ASYNC) ? "async let" : (x->h.op & TKC_BIND_LET) ? "let" : "var");
        for (i = 0; i < x->nt; i++) {
            tkc_putc(d->C, ' ');
            dbind(d, &x->targets[i]);
        }
        if (x->nv) {
            puts_(d, " =");
            dlist(d, x->vals, x->nv);
        }
        if (x->nt == 1 && x->targets[0].local && (x->targets[0].local->flags & TKC_LF_CONST))
            puts_(d, " [const]");
        break;
    }
    case TKC_SASSIGN: {
        const tkc_SAssign *x = (const tkc_SAssign *)(const void *)s;
        puts_(d, "set");
        dlist(d, x->targets, x->nt);
        out(d, " %s%s", x->h.op ? binspell[x->h.op] : "", "=");
        dlist(d, x->vals, x->nv);
        break;
    }
    case TKC_SEXPR:
        dexpr(d, ((const tkc_SExpr *)(const void *)s)->e);
        break;
    case TKC_STHROW:
        puts_(d, "throw ");
        dexpr(d, ((const tkc_SExpr *)(const void *)s)->e);
        break;
    case TKC_SRETURN: {
        const tkc_EList *l = (const tkc_EList *)(const void *)s;
        puts_(d, "return");
        dlist(d, l->items, l->n);
        break;
    }
    case TKC_SBREAK: puts_(d, "break"); break;
    case TKC_SCONTINUE: puts_(d, "continue"); break;
    case TKC_SIF: case TKC_SGUARD: case TKC_SWHILE: {
        const tkc_SIf *x = (const tkc_SIf *)(const void *)s;
        puts_(d, s->kind == TKC_SIF ? "if" : s->kind == TKC_SGUARD ? "guard" : "while");
        dconds(d, x->conds, x->n);
        endline(d, ind, base);
        if (s->kind == TKC_SGUARD) {
            indent(d, ind);
            puts_(d, "else\n");
        }
        dblock(d, x->body, ind + 1);
        if (x->orelse) {
            indent(d, ind);
            puts_(d, "else\n");
            if (x->orelse->kind == TKC_SIF)
                dstmt(d, x->orelse, ind + 1);
            else
                dblock(d, x->orelse, ind + 1);
        }
        return;
    }
    case TKC_SREPEAT: {
        const tkc_SRepeat *x = (const tkc_SRepeat *)(const void *)s;
        puts_(d, "repeat\n");
        dblock(d, x->body, ind + 1);
        indent(d, ind);
        puts_(d, "while ");
        dexpr(d, x->cond);
        break;
    }
    case TKC_SFOR: {
        const tkc_SFor *x = (const tkc_SFor *)(const void *)s;
        puts_(d, "for");
        for (i = 0; i < x->nvars; i++) {
            tkc_putc(d->C, ' ');
            dbind(d, &x->vars[i]);
        }
        out(d, " in %s%s ", forspell[x->h.op], (x->h.flags & TKC_NF_EXCL) ? " excl" : "");
        dexpr(d, x->a);
        if (x->b) {
            tkc_putc(d->C, ' ');
            dexpr(d, x->b);
        }
        if (x->c) {
            tkc_putc(d->C, ' ');
            dexpr(d, x->c);
        }
        endline(d, ind, base);
        dblock(d, x->body, ind + 1);
        return;
    }
    case TKC_SSWITCH: {
        const tkc_SSwitch *x = (const tkc_SSwitch *)(const void *)s;
        puts_(d, "switch ");
        dexpr(d, x->subj);
        endline(d, ind, base);
        for (i = 0; i < x->ncase; i++) {
            const tkc_Case *c = &x->cases[i];
            uint32_t j, k;
            base = d->npend;
            indent(d, ind);
            puts_(d, "case");
            for (j = 0; j < c->npat; j++) {
                const tkc_Pat *pt = &c->pats[j];
                puts_(d, j ? ", " : " ");
                switch (pt->kind) {
                case TKC_PEXPR: dexpr(d, pt->a); break;
                case TKC_PRANGE:
                    dexpr(d, pt->a);
                    puts_(d, (pt->flags & TKC_NF_EXCL) ? " ..< " : " ... ");
                    dexpr(d, pt->b);
                    break;
                case TKC_PLET: puts_(d, "let "); dbind(d, &pt->bind); break;
                case TKC_PIS: puts_(d, "is "); dtype(d, pt->a); break;
                case TKC_PCASE:
                    out(d, ".%s", pt->name->data);
                    if (pt->binds) {
                        puts_(d, "(");
                        for (k = 0; k < pt->nbind; k++) {
                            const tkc_PatBind *pb = &pt->binds[k];
                            if (k)
                                puts_(d, ", ");
                            if (pb->kind == TKC_PBLET) {
                                puts_(d, "let ");
                                dbind(d, &pb->b);
                            } else if (pb->kind == TKC_PBWILD) {
                                puts_(d, "_");
                            } else {
                                dexpr(d, pb->e);
                            }
                        }
                        puts_(d, ")");
                    }
                    break;
                }
            }
            if (c->where) {
                puts_(d, " where ");
                dexpr(d, c->where);
            }
            endline(d, ind, base);
            dblock(d, c->body, ind + 1);
        }
        if (x->dflt) {
            indent(d, ind);
            puts_(d, "default\n");
            dblock(d, x->dflt, ind + 1);
        }
        return;
    }
    case TKC_SDO: {
        const tkc_SDo *x = (const tkc_SDo *)(const void *)s;
        puts_(d, "do\n");
        dblock(d, x->body, ind + 1);
        for (i = 0; i < x->ncatch; i++) {
            const tkc_Catch *c = &x->catches[i];
            base = d->npend;
            indent(d, ind);
            puts_(d, "catch ");
            dbind(d, &c->bind);
            if (c->type) {
                puts_(d, " as ");
                dtype(d, c->type);
            }
            endline(d, ind, base);
            dblock(d, c->body, ind + 1);
        }
        return;
    }
    case TKC_SFUNC: {
        const tkc_SFunc *x = (const tkc_SFunc *)(const void *)s;
        puts_(d, "func ");
        if (x->npath == 1)
            dbind(d, &x->b);
        else
            dexpr(d, x->target);
        endline(d, ind, base);
        dfunc(d, x->f, "body", ind + 1);
        return;
    }
    case TKC_STYPE: {
        static const char *const kinds[] = {"class", "enum", "extension", "protocol"};
        const tkc_SType *x = (const tkc_SType *)(const void *)s;
        const tkc_TypeInfo *t = x->info;
        out(d, "%s ", x->h.op == TKC_TCLASS && x->is_value ? "struct" : kinds[x->h.op]);
        dbind(d, &x->b);
        if (t && t->parent)
            out(d, " parent %s", t->parent->name->data);
        else if (t && t->parentexpr) {
            puts_(d, " parent ");
            dexpr(d, t->parentexpr);
        }
        if (t && t->nfields) {
            puts_(d, " fields");
            for (i = 0; i < t->nfields; i++)
                out(d, " %s", t->fields[i]->name->data);
        }
        endline(d, ind, base);
        for (i = 0; i < x->nmem; i++)
            dmember(d, &x->mems[i], ind + 1);
        return;
    }
    case TKC_SIMPORT: {
        const tkc_SImport *x = (const tkc_SImport *)(const void *)s;
        puts_(d, "import ");
        if (x->module)
            out(d, "%s.", x->module->data);
        dbind(d, &x->b);
        if (x->path) {
            tkc_putc(d->C, ' ');
            dstr(d, x->path);
        }
        break;
    }
    default:
        out(d, "<kind %d>", s->kind);
        break;
    }
    endline(d, ind, base);
}

static void dblock(D *d, const tkc_Node *b, int ind)
{
    const tkc_EList *l = (const tkc_EList *)(const void *)b;
    uint32_t i;
    for (i = 0; i < l->n; i++)
        dstmt(d, l->items[i], ind);
}

static void dfunc(D *d, const tkc_Func *f, const char *what, int ind)
{
    static const struct { int flag; const char *name; } flags[] = {
        {TKC_FF_VARARG, "vararg"}, {TKC_FF_PACK, "pack"}, {TKC_FF_ASYNC, "async"},
        {TKC_FF_METHOD, "method"}, {TKC_FF_STATIC, "static"},
        {TKC_FF_EXPRBODY, "expr"}, {TKC_FF_TASKBODY, "task"}
    };
    uint32_t i;
    indent(d, ind);
    puts_(d, what);
    for (i = 0; i < sizeof flags / sizeof flags[0]; i++)
        if (f->flags & flags[i].flag)
            out(d, " %s", flags[i].name);
    if (f->nparams) {
        puts_(d, " params");
        for (i = 0; i < f->nparams; i++) {
            tkc_putc(d->C, ' ');
            dbind(d, &f->params[i].b);
        }
    }
    if (f->nupvals) {
        puts_(d, " upvals");
        for (i = 0; i < f->nupvals; i++) {
            tkc_putc(d->C, ' ');
            dlocal(d, f->upvals[i]);
        }
    }
    tkc_putc(d->C, '\n');
    for (i = 0; i < f->nparams; i++)
        if (f->params[i].def) {
            int base = d->npend;
            indent(d, ind + 1);
            puts_(d, "default ");
            dbind(d, &f->params[i].b);
            puts_(d, " = ");
            dexpr(d, f->params[i].def);
            endline(d, ind + 1, base);
        }
    dblock(d, f->body, ind + 1);
}

void tkc_dump(tkc_C *C, const tkc_Func *f)
{
    D d;
    jmp_buf jb;
    jmp_buf *volatile prev = C->jmp;
    memset(&d, 0, sizeof d);
    d.C = C;
    C->buflen = 0;
    if (prev == NULL) {
        C->jmp = &jb;
        if (TKC_SETJMP(jb) != 0) {
            C->jmp = NULL;
            return;
        }
    }
    dfunc(&d, f, "main", 0);
    C->jmp = prev;
}

#endif
