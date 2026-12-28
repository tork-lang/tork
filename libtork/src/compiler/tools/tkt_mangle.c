/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Whole-program symbol, field, and call-label mangling (docs/toolchain/build.md).
** Runs on top of a completed tkt_Checker session (record = 1) and rewrites
** product source buffers in memory before compilation. Built into the tork
** command only, never into libtork.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tkt_check.h"

/* ---- Data structures. ---- */

typedef struct Span {
    int file_idx;
    uint32_t start, end;
    int decl_idx;
} Span;

typedef struct MDecl {
    File *file;
    uint32_t defpos;
    int is_label;           /* 1 for distinct parameter external label (label name: T) */
    uint8_t kind;           /* RK_* */
    uint8_t nominal;        /* 1 if Class/Enum/Protocol, its member, module export, local, or param label */
    uint8_t pinned;
    uint8_t is_param_label; /* 1 if this decl is used as a call argument label */
    int parent;             /* Union-Find parent */
    char *orig;             /* original identifier text */
    char *owner;            /* owning class/enum/protocol name, or NULL */
    char *mangled;          /* assigned mangled identifier (on UF root) */
    const tkc_Func *fn;     /* if this decl is a function/method/init */
    File *fn_file;          /* file owning fn */
    Class *cls;             /* if this decl is a class/enum/protocol */
} MDecl;

typedef struct NameSet {
    char **names;
    size_t n, cap;
} NameSet;

typedef struct MangleCtx {
    K *k;
    File **files;
    int nfiles;
    MDecl *decls;
    int ndecls, capdecls;
    Span *spans;
    int nspans, capspans;
    NameSet dyn_names;      /* field names accessed dynamically on Any/unknown */
    NameSet dyn_where;      /* first location per dyn_name for strict error */
    NameSet shape_names;    /* field names appearing in anonymous structural shapes */
    NameSet used_names;     /* all unreplaced identifiers & keywords (collision avoidance) */
    const tkt_MangleOpt *opt;
    Class *cur_cls;         /* enclosing class/enum during AST walk (for TKC_ESUPER) */
    Class *cur_ret_cls;     /* enclosing function's return enum/class type (for return .case) */
    int oom;
} MangleCtx;

static char *xstrdup(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1);
    if (p) {
        if (n)
            memcpy(p, s, n);
        p[n] = 0;
    }
    return p;
}

static int nameset_has(const NameSet *ns, const char *s, size_t len)
{
    size_t i;
    for (i = 0; i < ns->n; i++)
        if (strlen(ns->names[i]) == len && memcmp(ns->names[i], s, len) == 0)
            return 1;
    return 0;
}

static int nameset_add(NameSet *ns, const char *s, size_t len)
{
    char *cp;
    if (nameset_has(ns, s, len))
        return 0;
    if (ns->n == ns->cap) {
        size_t nc = ns->cap ? ns->cap * 2 : 32;
        char **np = (char **)realloc(ns->names, nc * sizeof(char *));
        if (np == NULL)
            return -1;
        ns->names = np;
        ns->cap = nc;
    }
    cp = xstrdup(s, len);
    if (cp == NULL)
        return -1;
    ns->names[ns->n++] = cp;
    return 1;
}

static void nameset_free(NameSet *ns)
{
    size_t i;
    for (i = 0; i < ns->n; i++)
        free(ns->names[i]);
    free(ns->names);
    ns->names = NULL;
    ns->n = ns->cap = 0;
}

static int file_index(const MangleCtx *mc, const File *f)
{
    int i;
    const char *fc;
    size_t fl;
    if (f == NULL)
        return -1;
    for (i = 0; i < mc->nfiles; i++)
        if (mc->files[i] == f)
            return i;
    /* A package library target's file may also be loaded by check_module under a
       shorter relative chunk name (e.g. "Sources/Combat/combat.tork" vs "@/.../Sources/Combat/combat.tork").
       Match by path suffix + identical source bytes so cross-target refs canonicalize cleanly. */
    if (!f->chunk || !f->src)
        return -1;
    fc = f->chunk[0] == '@' ? f->chunk + 1 : f->chunk;
    if (f->library) {
        const char *sl = strchr(fc, '/');
        if (sl)
            fc = sl + 1;
    }
    fl = strlen(fc);
    for (i = 0; i < mc->nfiles; i++) {
        const File *mf = mc->files[i];
        const char *mc_path;
        size_t ml;
        if (mf->len != f->len || !mf->chunk || !mf->src)
            continue;
        mc_path = mf->chunk[0] == '@' ? mf->chunk + 1 : mf->chunk;
        ml = strlen(mc_path);
        if ((ml == fl && memcmp(mc_path, fc, fl) == 0) ||
            (ml > fl && mc_path[ml - fl - 1] == '/' && memcmp(mc_path + ml - fl, fc, fl) == 0)) {
            if (memcmp(mf->src, f->src, f->len) == 0)
                return i;
        }
    }
    return -1;
}

static int uf_find(MangleCtx *mc, int a)
{
    while (mc->decls[a].parent != a) {
        mc->decls[a].parent = mc->decls[mc->decls[a].parent].parent;
        a = mc->decls[a].parent;
    }
    return a;
}

static void uf_union(MangleCtx *mc, int a, int b)
{
    if (a < 0 || b < 0)
        return;
    a = uf_find(mc, a);
    b = uf_find(mc, b);
    if (a == b)
        return;
    mc->decls[b].parent = a;
    mc->decls[a].pinned |= mc->decls[b].pinned;
    mc->decls[a].nominal |= mc->decls[b].nominal;
    mc->decls[a].is_param_label |= mc->decls[b].is_param_label;
    if (mc->decls[a].fn == NULL && mc->decls[b].fn != NULL) {
        mc->decls[a].fn = mc->decls[b].fn;
        mc->decls[a].fn_file = mc->decls[b].fn_file;
    }
    if (mc->decls[a].cls == NULL && mc->decls[b].cls != NULL)
        mc->decls[a].cls = mc->decls[b].cls;
}

static int find_or_add_decl(MangleCtx *mc, File *f, uint32_t defpos, int is_label)
{
    int i;
    MDecl *d;
    for (i = 0; i < mc->ndecls; i++)
        if (mc->decls[i].file == f && mc->decls[i].defpos == defpos && mc->decls[i].is_label == is_label)
            return i;
    if (mc->ndecls == mc->capdecls) {
        int nc = mc->capdecls ? mc->capdecls * 2 : 64;
        MDecl *np = (MDecl *)realloc(mc->decls, (size_t)nc * sizeof *np);
        if (np == NULL) {
            mc->oom = 1;
            return -1;
        }
        mc->decls = np;
        mc->capdecls = nc;
    }
    i = mc->ndecls++;
    d = &mc->decls[i];
    memset(d, 0, sizeof *d);
    d->file = f;
    d->defpos = defpos;
    d->is_label = is_label;
    d->parent = i;
    return i;
}

static int find_decl(const MangleCtx *mc, const File *f, uint32_t defpos, int is_label)
{
    int i, fi = file_index(mc, f);
    const File *cf = fi >= 0 ? mc->files[fi] : f;
    for (i = 0; i < mc->ndecls; i++)
        if (mc->decls[i].file == cf && mc->decls[i].defpos == defpos && mc->decls[i].is_label == is_label)
            return i;
    return -1;
}

static void add_span(MangleCtx *mc, int fidx, uint32_t start, uint32_t end, int didx)
{
    int i;
    if (fidx < 0 || didx < 0 || end <= start)
        return;
    for (i = 0; i < mc->nspans; i++)
        if (mc->spans[i].file_idx == fidx && mc->spans[i].start == start && mc->spans[i].end == end) {
            if (mc->spans[i].decl_idx != didx)
                uf_union(mc, mc->spans[i].decl_idx, didx);
            return;
        }
    if (mc->nspans == mc->capspans) {
        int nc = mc->capspans ? mc->capspans * 2 : 128;
        Span *np = (Span *)realloc(mc->spans, (size_t)nc * sizeof *np);
        if (np == NULL) {
            mc->oom = 1;
            return;
        }
        mc->spans = np;
        mc->capspans = nc;
    }
    mc->spans[mc->nspans].file_idx = fidx;
    mc->spans[mc->nspans].start = start;
    mc->spans[mc->nspans].end = end;
    mc->spans[mc->nspans].decl_idx = didx;
    mc->nspans++;
}

/* ---- Reserved words & metamethods. ---- */

static int is_reserved_name(const char *s)
{
    static const char *const res[] = {
        "_", "self", "super", "init", "deinit", "main", "new",
        "and", "as", "async", "await", "break", "case", "catch", "class",
        "continue", "default", "defer", "do", "else", "enum", "extension",
        "false", "for", "func", "guard", "if", "import", "in", "is", "let",
        "nil", "not", "or", "override", "private", "protocol", "public",
        "repeat", "return", "static", "struct", "subscript", "switch", "throw", "throws",
        "true", "try", "typealias", "var", "while", "where", "type", "Any",
        "Unknown", "Never", "Void", "Bool", "Double", "Int", "String", "Vector",
        "Buffer", "Table", "Function", "Thread", "Userdata", NULL
    };
    int i;
    if (s == NULL || s[0] == 0)
        return 1;
    /* All Tork metamethods and hidden class runtime keys start with "__". */
    if (s[0] == '_' && s[1] == '_')
        return 1;
    for (i = 0; res[i]; i++)
        if (strcmp(s, res[i]) == 0)
            return 1;
    return 0;
}

static int matches_keep(const tkt_MangleOpt *opt, const char *orig, const char *owner)
{
    int i;
    if (opt == NULL || opt->keep == NULL || orig == NULL)
        return 0;
    for (i = 0; opt->keep[i]; i++) {
        const char *pat = opt->keep[i];
        const char *dot = strchr(pat, '.');
        if (dot) {
            if (owner != NULL) {
                size_t ol = (size_t)(dot - pat);
                if (strlen(owner) == ol && memcmp(owner, pat, ol) == 0 && strcmp(orig, dot + 1) == 0)
                    return 1;
            }
        } else if (strcmp(orig, pat) == 0) {
            return 1;
        }
    }
    return 0;
}

static int is_entry_chunk(const tkt_MangleOpt *opt, const char *chunk)
{
    int i;
    if (!opt || !opt->keep_exports || !opt->entry_chunks || !chunk)
        return 0;
    for (i = 0; opt->entry_chunks[i]; i++)
        if (strcmp(opt->entry_chunks[i], chunk) == 0)
            return 1;
    return 0;
}

/* ---- AST helpers for functions, classes, and labeled calls. ---- */

static const Ref *find_ref_for_callee(const File *f, const tkc_Node *fn)
{
    uint32_t i, best = (uint32_t)-1;
    if (fn->kind == TKC_ENAME) {
        const tkc_EName *n = (const tkc_EName *)(const void *)fn;
        for (i = 0; i < f->nref; i++)
            if (f->refs[i].pos == n->h.pos && f->refs[i].end == n->h.pos + n->name->len)
                return &f->refs[i];
    } else if (fn->kind == TKC_EFIELD || fn->kind == TKC_ESUPER || fn->kind == TKC_EMEMBER) {
        const tkc_EField *fe = (const tkc_EField *)(const void *)fn;
        /* The member's own name ref is the rightmost RK_FIELD/RK_LOCAL ref at or after fe->h.pos
           whose text matches fe->name. */
        uint32_t nlen = (uint32_t)fe->name->len;
        for (i = 0; i < f->nref; i++) {
            const Ref *r = &f->refs[i];
            if (r->pos >= fe->h.pos && r->end - r->pos == nlen &&
                memcmp(f->src + r->pos, fe->name->data, nlen) == 0 &&
                (r->kind == RK_FIELD || r->kind == RK_LOCAL || r->kind == RK_TYPE)) {
                if (best == (uint32_t)-1 || r->pos < f->refs[best].pos)
                    best = i;
            }
        }
        if (best != (uint32_t)-1)
            return &f->refs[best];
    }
    return NULL;
}

/* Finds the token index of a label identifier immediately before `:` preceding arg_pos. */
static int find_call_label_tok(const File *f, uint32_t call_pos, uint32_t arg_pos, const tkc_Name *label)
{
    uint32_t idx = tkt_find(&f->S, arg_pos);
    while (idx > 0 && f->S.items[idx].pos >= call_pos) {
        idx--;
        if (f->S.items[idx].t == TKC_COLON && idx > 0) {
            const tkt_Item *lt = &f->S.items[idx - 1];
            uint32_t llen = lt->end - lt->pos;
            if (llen == label->len && memcmp(f->src + lt->pos, label->data, llen) == 0)
                return (int)(idx - 1);
            return -1;
        }
        if (f->S.items[idx].t == TKC_COMMA || f->S.items[idx].t == TKC_LPAREN)
            return -1;
    }
    return -1;
}

/* Finds the external label token immediately before a parameter's internal name token. */
static int find_name_tok_after(const File *f, uint32_t pos, const char *name, size_t len, int maxskip)
{
    uint32_t idx = tkt_find(&f->S, pos), end = idx + (uint32_t)maxskip;
    if (end > f->S.n)
        end = f->S.n;
    for (; idx < end; idx++) {
        const tkt_Item *it = &f->S.items[idx];
        if (it->t == TKC_NAME && it->end - it->pos == len && memcmp(f->src + it->pos, name, len) == 0)
            return (int)idx;
    }
    return -1;
}

static int span_exists(const MangleCtx *mc, int fidx, uint32_t start, uint32_t end)
{
    int i;
    for (i = 0; i < mc->nspans; i++)
        if (mc->spans[i].file_idx == fidx && mc->spans[i].start == start && mc->spans[i].end == end)
            return 1;
    return 0;
}

static void remove_bogus_decl_span(MangleCtx *mc, int fidx, int didx, const char *want, size_t wlen)
{
    int i = 0;
    const File *f = mc->files[fidx];
    while (i < mc->nspans) {
        if (mc->spans[i].file_idx == fidx && mc->spans[i].decl_idx == didx) {
            uint32_t sl = mc->spans[i].end - mc->spans[i].start;
            if (sl != wlen || memcmp(f->src + mc->spans[i].start, want, wlen) != 0) {
                mc->spans[i] = mc->spans[--mc->nspans];
                continue;
            }
        }
        i++;
    }
}

static int find_param_ext_label_tok(const File *f, uint32_t param_pos, const tkc_Name *label)
{
    uint32_t idx = tkt_find(&f->S, param_pos);
    while (idx > 0) {
        idx--;
        if (f->S.items[idx].t == TKC_COMMENT)
            continue;
        {
            const tkt_Item *lt = &f->S.items[idx];
            uint32_t llen = lt->end - lt->pos;
            if (llen == label->len && memcmp(f->src + lt->pos, label->data, llen) == 0)
                return (int)idx;
        }
        return -1;
    }
    return -1;
}

static void record_func_meta(MangleCtx *mc, File *f, int fidx, const tkc_Func *fn, int decl_idx)
{
    uint32_t i;
    if (decl_idx >= 0) {
        int root = uf_find(mc, decl_idx);
        mc->decls[decl_idx].fn = fn;
        mc->decls[decl_idx].fn_file = f;
        mc->decls[decl_idx].nominal = 1;
        if (mc->decls[root].fn == NULL) {
            mc->decls[root].fn = fn;
            mc->decls[root].fn_file = f;
        }
        mc->decls[root].nominal = 1;
    }
    for (i = 0; i < fn->nparams; i++) {
        const tkc_Param *pa = &fn->params[i];
        int pdecl = find_decl(mc, f, pa->b.pos, 0);
        if (pdecl >= 0)
            mc->decls[pdecl].nominal = 1;
        if (pa->label) {
            if (pa->b.name && pa->label == pa->b.name) {
                if (pdecl >= 0)
                    mc->decls[pdecl].is_param_label = 1;
            } else {
                int tok = find_param_ext_label_tok(f, pa->b.pos, pa->label);
                if (tok >= 0) {
                    const tkt_Item *it = &f->S.items[tok];
                    int ld = find_or_add_decl(mc, f, it->pos, 1);
                    if (ld >= 0) {
                        mc->decls[ld].kind = RK_LOCAL;
                        mc->decls[ld].nominal = 1;
                        mc->decls[ld].is_param_label = 1;
                        if (mc->decls[ld].orig == NULL)
                            mc->decls[ld].orig = xstrdup(pa->label->data, pa->label->len);
                        add_span(mc, fidx, it->pos, it->end, ld);
                    }
                }
            }
        }
    }
}

static void walk_node(MangleCtx *mc, File *f, int fidx, const tkc_Node *n, int pass);

static Class *extract_class(K *k, Ty *t)
{
    if (t == NULL)
        return NULL;
    t = tresolve(k, t);
    if (t->k == K_UNION && t->u.set.n == 2) {
        if (t->u.set.v[0]->k == K_NIL) t = tresolve(k, t->u.set.v[1]);
        else if (t->u.set.v[1]->k == K_NIL) t = tresolve(k, t->u.set.v[0]);
    }
    return t->k == K_CLASS ? t->u.cls.c : NULL;
}

static Class *decl_ret_class(MangleCtx *mc, const File *f, int decl_idx)
{
    uint32_t i;
    if (decl_idx < 0)
        return NULL;
    {
        uint32_t dpos = mc->decls[decl_idx].defpos;
        for (i = 0; i < f->nref; i++) {
            const Ref *r = &f->refs[i];
            if (r->defpos == dpos && (r->flags & RF_DECL) && r->t != NULL) {
                Ty *t = tresolve(mc->k, r->t);
                if (t->k == K_FUNC && t->u.fn && t->u.fn->ret.n > 0)
                    return extract_class(mc->k, t->u.fn->ret.v[0]);
            }
        }
    }
    if (mc->cur_cls) {
        for (i = 0; i < mc->cur_cls->nmem; i++) {
            const Mem *mem = &mc->cur_cls->mems[i];
            if (mem->pos == mc->decls[decl_idx].defpos && mem->t) {
                Ty *t = tresolve(mc->k, mem->t);
                if (t->k == K_FUNC && t->u.fn && t->u.fn->ret.n > 0)
                    return extract_class(mc->k, t->u.fn->ret.v[0]);
            }
        }
    }
    return NULL;
}

static void add_enum_case_span(MangleCtx *mc, File *f, int fidx, Class *ec, uint32_t pos, const tkc_Name *mname)
{
    uint32_t m;
    if (ec == NULL || mname == NULL || file_index(mc, ec->file) < 0)
        return;
    for (m = 0; m < ec->nmem; m++) {
        const Mem *mem = &ec->mems[m];
        if (mem->name && mem->name->len == mname->len &&
            memcmp(mem->name->s, mname->data, mname->len) == 0 && mem->file) {
            int emd = find_decl(mc, mem->file, mem->pos, 0);
            int etok = find_name_tok_after(f, pos, mname->data, mname->len, 4);
            if (emd >= 0 && etok >= 0)
                add_span(mc, fidx, f->S.items[etok].pos, f->S.items[etok].end, emd);
            return;
        }
    }
}

static void resolve_enum_expr(MangleCtx *mc, File *f, int fidx, Class *ec, const tkc_Node *node)
{
    if (ec == NULL || node == NULL)
        return;
    if (node->kind == TKC_EMEMBER) {
        add_enum_case_span(mc, f, fidx, ec, node->pos, ((const tkc_EField *)(const void *)node)->name);
    } else if (node->kind == TKC_ESTRING && !(node->flags & TKC_NF_CASEVAL) &&
               node->pos < f->len && f->src[node->pos] == '.') {
        add_enum_case_span(mc, f, fidx, ec, node->pos, ((const tkc_EString *)(const void *)node)->s);
    } else if (node->kind == TKC_ECALL) {
        const tkc_ECall *c = (const tkc_ECall *)(const void *)node;
        if (c->fn && c->fn->kind == TKC_EMEMBER)
            add_enum_case_span(mc, f, fidx, ec, c->fn->pos, ((const tkc_EField *)(const void *)c->fn)->name);
    } else if (node->kind == TKC_ETERNARY) {
        const tkc_ETernary *t = (const tkc_ETernary *)(const void *)node;
        resolve_enum_expr(mc, f, fidx, ec, t->a);
        resolve_enum_expr(mc, f, fidx, ec, t->b);
    } else if (node->kind == TKC_EPAREN) {
        resolve_enum_expr(mc, f, fidx, ec, ((const tkc_EUnary *)(const void *)node)->e);
    }
}

static void walk_func(MangleCtx *mc, File *f, int fidx, const tkc_Func *fn, int decl_idx, int pass)
{
    uint32_t i;
    Class *saved_ret = mc->cur_ret_cls;
    if (fn == NULL)
        return;
    if (pass == 0)
        record_func_meta(mc, f, fidx, fn, decl_idx);
    else
        mc->cur_ret_cls = decl_ret_class(mc, f, decl_idx);
    for (i = 0; i < fn->nparams; i++)
        if (fn->params[i].def)
            walk_node(mc, f, fidx, fn->params[i].def, pass);
    if (fn->body)
        walk_node(mc, f, fidx, fn->body, pass);
    mc->cur_ret_cls = saved_ret;
}

static int lookup_super_mem(const MangleCtx *mc, const Class *cls, const tkc_Name *name)
{
    const Class *anc;
    uint32_t m;
    if (cls == NULL)
        return -1;
    for (anc = cls->parent; anc; anc = anc->parent) {
        for (m = 0; m < anc->nmem; m++) {
            const Mem *mem = &anc->mems[m];
            if (mem->name && mem->name->len == name->len &&
                memcmp(mem->name->s, name->data, name->len) == 0 && mem->file)
                return find_decl(mc, mem->file, mem->pos, 0);
        }
    }
    return -1;
}

static Class *expr_class_type(MangleCtx *mc, const File *f, const tkc_Node *e)
{
    const Ref *r = find_ref_for_callee(f, e);
    if (r == NULL || r->t == NULL)
        return NULL;
    return extract_class(mc->k, r->t);
}

static int match_fn_param_label(const MangleCtx *mc, File *fn_file, const tkc_Func *fn, const tkc_Name *lbl)
{
    uint32_t pi;
    if (fn == NULL || fn_file == NULL || lbl == NULL)
        return -1;
    for (pi = 0; pi < fn->nparams; pi++) {
        const tkc_Param *pa = &fn->params[pi];
        if (pa->label && pa->label->len == lbl->len &&
            memcmp(pa->label->data, lbl->data, lbl->len) == 0) {
            if (pa->b.name == pa->label)
                return find_decl(mc, fn_file, pa->b.pos, 0);
            {
                int pt = find_param_ext_label_tok(fn_file, pa->b.pos, pa->label);
                if (pt >= 0)
                    return find_decl(mc, fn_file, fn_file->S.items[pt].pos, 1);
            }
            break;
        }
    }
    return -1;
}

static void handle_call_labels(MangleCtx *mc, File *f, int fidx, const tkc_ECall *c)
{
    const Ref *cr = NULL;
    int target_didx = -1;
    const tkc_Func *super_init_fn = NULL;
    File *super_init_file = NULL;
    uint32_t i;
    if (c->h.res == TKC_CCASE)
        return; /* enum case associated-value labels are compile-time only */
    if (c->labels == NULL)
        return;
    if ((c->fn->kind == TKC_ESUPER || c->h.res == TKC_CSUPER) && mc->cur_cls) {
        const tkc_Name *sname = (c->fn->kind == TKC_ESUPER || c->fn->kind == TKC_EFIELD)
                                    ? ((const tkc_EField *)(const void *)c->fn)->name
                                    : NULL;
        if (sname && (strcmp(sname->data, "init") == 0 || strcmp(sname->data, "__init") == 0)) {
            const Class *anc;
            uint32_t m;
            for (anc = mc->cur_cls->parent; anc && !super_init_fn; anc = anc->parent)
                for (m = 0; m < anc->nmem; m++)
                    if (anc->mems[m].kind == M_INIT && anc->mems[m].m && anc->mems[m].m->f && anc->mems[m].file) {
                        super_init_fn = anc->mems[m].m->f;
                        super_init_file = anc->mems[m].file;
                        break;
                    }
        } else if (sname) {
            target_didx = lookup_super_mem(mc, mc->cur_cls, sname);
        }
    } else {
        cr = find_ref_for_callee(f, c->fn);
        if (cr && cr->deffile)
            target_didx = find_decl(mc, cr->deffile, cr->defpos, 0);
    }
    if (target_didx >= 0)
        target_didx = uf_find(mc, target_didx);
    for (i = 0; i < c->n; i++) {
        const tkc_Name *lbl = c->labels[i];
        int tok;
        if (lbl == NULL)
            continue;
        tok = find_call_label_tok(f, c->h.pos, c->args[i]->pos, lbl);
        if (tok < 0) {
            nameset_add(&mc->dyn_names, lbl->data, lbl->len);
            continue;
        }
        {
            int matched = -1;
            MDecl *td = target_didx >= 0 ? &mc->decls[target_didx] : NULL;
            if (super_init_fn != NULL) {
                matched = match_fn_param_label(mc, super_init_file, super_init_fn, lbl);
            } else if (td && td->cls != NULL) {
                /* Class constructor call: check explicit init (own or inherited) first, else memberwise stored props. */
                Class *cls = td->cls, *cur;
                const tkc_Func *initfn = NULL;
                File *initfile = NULL;
                uint32_t m;
                for (cur = cls; cur && !initfn; cur = cur->parent)
                    for (m = 0; m < cur->nmem; m++)
                        if (cur->mems[m].kind == M_INIT && cur->mems[m].m && cur->mems[m].m->f && cur->mems[m].file) {
                            initfn = cur->mems[m].m->f;
                            initfile = cur->mems[m].file;
                            break;
                        }
                if (initfn) {
                    matched = match_fn_param_label(mc, initfile, initfn, lbl);
                } else {
                    for (cur = cls; cur && matched < 0; cur = cur->parent) {
                        for (m = 0; m < cur->nmem; m++) {
                            Mem *mem = &cur->mems[m];
                            if (mem->kind == M_PROP && mem->name && mem->name->len == lbl->len &&
                                memcmp(mem->name->s, lbl->data, lbl->len) == 0 && mem->file) {
                                matched = find_decl(mc, mem->file, mem->pos, 0);
                                break;
                            }
                        }
                    }
                }
            } else if (td && td->fn != NULL) {
                matched = match_fn_param_label(mc, td->fn_file ? td->fn_file : td->file, td->fn, lbl);
            }
            if (matched >= 0) {
                const tkt_Item *it = &f->S.items[tok];
                add_span(mc, fidx, it->pos, it->end, matched);
                /* If the argument is an untyped `.case` literal and the target parameter/property
                   has an enum class type, resolve its span here too. */
                if (td && td->cls) {
                    Class *cur;
                    uint32_t m;
                    Ty *pt = NULL;
                    for (cur = td->cls; cur && !pt; cur = cur->parent)
                        for (m = 0; m < cur->nmem; m++)
                            if (cur->mems[m].file && find_decl(mc, cur->mems[m].file, cur->mems[m].pos, 0) == matched) {
                                pt = cur->mems[m].t;
                                break;
                            }
                    resolve_enum_expr(mc, f, fidx, extract_class(mc->k, pt), c->args[i]);
                } else {
                    const File *mf = mc->decls[matched].file;
                    uint32_t j;
                    if (mf) {
                        for (j = 0; j < mf->nref; j++)
                            if (mf->refs[j].defpos == mc->decls[matched].defpos && (mf->refs[j].flags & RF_DECL) && mf->refs[j].t) {
                                resolve_enum_expr(mc, f, fidx, extract_class(mc->k, mf->refs[j].t), c->args[i]);
                                break;
                            }
                    }
                }
                continue;
            }
        }
        /* Unresolved / external / host labeled call: pin any label or memberwise prop with this name. */
        nameset_add(&mc->dyn_names, lbl->data, lbl->len);
    }
}

static void walk_node(MangleCtx *mc, File *f, int fidx, const tkc_Node *n, int pass)
{
    uint32_t i;
    if (n == NULL)
        return;
    switch (n->kind) {
    case TKC_ESTRING:
    case TKC_ENUMBER:
    case TKC_EINTEGER: {
        if (pass == 1 && (n->flags & TKC_NF_CASEVAL)) {
            const tkc_ECaseVal *cv = (const tkc_ECaseVal *)(const void *)n;
            if (cv->m && cv->m->name) {
                int tok = find_name_tok_after(f, n->pos, cv->m->name->data, cv->m->name->len, 4);
                if (tok >= 0 && !span_exists(mc, fidx, f->S.items[tok].pos, f->S.items[tok].end)) {
                    int md = find_decl(mc, f, cv->m->pos, 0);
                    if (md >= 0)
                        add_span(mc, fidx, f->S.items[tok].pos, f->S.items[tok].end, md);
                }
            }
        } else if (pass == 1 && n->kind == TKC_ESTRING && n->pos < f->len && f->src[n->pos] == '.') {
            /* Untyped implicit `.case` lowered by tkc_resolve to a string node. */
            const tkc_EString *es = (const tkc_EString *)(const void *)n;
            int tok = find_name_tok_after(f, n->pos, es->s->data, es->s->len, 3);
            if (tok < 0 || !span_exists(mc, fidx, f->S.items[tok].pos, f->S.items[tok].end))
                nameset_add(&mc->dyn_names, es->s->data, es->s->len);
        }
        break;
    }
    case TKC_EUNARY:
    case TKC_EPAREN:
        walk_node(mc, f, fidx, ((const tkc_EUnary *)(const void *)n)->e, pass);
        break;
    case TKC_EBINARY: {
        const tkc_EBinary *b = (const tkc_EBinary *)(const void *)n;
        if (pass == 1 && (b->h.op == TKC_BEQ || b->h.op == TKC_BNE)) {
            int side;
            for (side = 0; side < 2; side++) {
                const tkc_Node *memnode = side == 0 ? b->r : b->l;
                const tkc_Node *other = side == 0 ? b->l : b->r;
                const tkc_Name *mname = NULL;
                if (memnode && memnode->kind == TKC_EMEMBER)
                    mname = ((const tkc_EField *)(const void *)memnode)->name;
                else if (memnode && memnode->kind == TKC_ESTRING && !(memnode->flags & TKC_NF_CASEVAL) &&
                         memnode->pos < f->len && f->src[memnode->pos] == '.')
                    mname = ((const tkc_EString *)(const void *)memnode)->s;
                if (mname && other) {
                    Class *cls = expr_class_type(mc, f, other);
                    if (cls && file_index(mc, cls->file) >= 0) {
                        uint32_t m;
                        for (m = 0; m < cls->nmem; m++) {
                            const Mem *mem = &cls->mems[m];
                            if (mem->name && mem->name->len == mname->len &&
                                memcmp(mem->name->s, mname->data, mname->len) == 0 && mem->file) {
                                int md = find_decl(mc, mem->file, mem->pos, 0);
                                int tok = find_name_tok_after(f, memnode->pos, mname->data, mname->len, 3);
                                if (md >= 0 && tok >= 0)
                                    add_span(mc, fidx, f->S.items[tok].pos, f->S.items[tok].end, md);
                                break;
                            }
                        }
                    }
                }
            }
        }
        walk_node(mc, f, fidx, b->l, pass);
        walk_node(mc, f, fidx, b->r, pass);
        break;
    }
    case TKC_ETERNARY: {
        const tkc_ETernary *t = (const tkc_ETernary *)(const void *)n;
        walk_node(mc, f, fidx, t->c, pass);
        walk_node(mc, f, fidx, t->a, pass);
        walk_node(mc, f, fidx, t->b, pass);
        break;
    }
    case TKC_EFIELD:
        walk_node(mc, f, fidx, ((const tkc_EField *)(const void *)n)->obj, pass);
        break;
    case TKC_ESUPER: {
        const tkc_EField *fe = (const tkc_EField *)(const void *)n;
        if (pass == 1 && mc->cur_cls && fe->name && strcmp(fe->name->data, "init") != 0) {
            int md = lookup_super_mem(mc, mc->cur_cls, fe->name);
            int tok = find_name_tok_after(f, fe->h.pos, fe->name->data, fe->name->len, 4);
            if (md >= 0 && tok >= 0)
                add_span(mc, fidx, f->S.items[tok].pos, f->S.items[tok].end, md);
            else
                nameset_add(&mc->dyn_names, fe->name->data, fe->name->len);
        }
        break;
    }
    case TKC_EMEMBER: {
        const tkc_EField *fe = (const tkc_EField *)(const void *)n;
        if (pass == 1) {
            int tok = find_name_tok_after(f, fe->h.pos, fe->name->data, fe->name->len, 3);
            if (tok < 0 || !span_exists(mc, fidx, f->S.items[tok].pos, f->S.items[tok].end))
                nameset_add(&mc->dyn_names, fe->name->data, fe->name->len);
        }
        break;
    }
    case TKC_EINDEX: {
        const tkc_EIndex *ix = (const tkc_EIndex *)(const void *)n;
        walk_node(mc, f, fidx, ix->obj, pass);
        walk_node(mc, f, fidx, ix->key, pass);
        break;
    }
    case TKC_ECALL: {
        const tkc_ECall *c = (const tkc_ECall *)(const void *)n;
        if (pass == 1)
            handle_call_labels(mc, f, fidx, c);
        walk_node(mc, f, fidx, c->fn, pass);
        for (i = 0; i < c->n; i++)
            walk_node(mc, f, fidx, c->args[i], pass);
        break;
    }
    case TKC_ETABLE: {
        const tkc_ETable *t = (const tkc_ETable *)(const void *)n;
        for (i = 0; i < t->n; i++) {
            walk_node(mc, f, fidx, t->keys[i], pass);
            walk_node(mc, f, fidx, t->vals[i], pass);
        }
        break;
    }
    case TKC_EFUNC:
        walk_func(mc, f, fidx, ((const tkc_EFunc *)(const void *)n)->f, -1, pass);
        break;
    case TKC_EINTERP:
    case TKC_ETUPLE:
    case TKC_EARRAY:
    case TKC_SBLOCK:
    case TKC_SRETURN: {
        const tkc_EList *l = (const tkc_EList *)(const void *)n;
        if (pass == 1 && n->kind == TKC_SRETURN && mc->cur_ret_cls) {
            for (i = 0; i < l->n; i++)
                resolve_enum_expr(mc, f, fidx, mc->cur_ret_cls, l->items[i]);
        }
        for (i = 0; i < l->n; i++)
            walk_node(mc, f, fidx, l->items[i], pass);
        break;
    }
    case TKC_EIS:
        walk_node(mc, f, fidx, ((const tkc_EIs *)(const void *)n)->e, pass);
        break;
    case TKC_SLOCAL: {
        const tkc_SLocal *s = (const tkc_SLocal *)(const void *)n;
        if (pass == 0) {
            for (i = 0; i < s->nt; i++) {
                int d = find_decl(mc, f, s->targets[i].pos, 0);
                if (d >= 0) {
                    mc->decls[d].nominal = 1;
                    if (s->vals && i < s->nv && s->vals[i] && s->vals[i]->kind == TKC_EFUNC) {
                        mc->decls[d].fn = ((const tkc_EFunc *)(const void *)s->vals[i])->f;
                        mc->decls[d].fn_file = f;
                    }
                }
            }
        } else {
            for (i = 0; i < s->nt && i < s->nv; i++) {
                uint32_t j;
                for (j = 0; j < f->nref; j++)
                    if (f->refs[j].defpos == s->targets[i].pos && (f->refs[j].flags & RF_DECL) && f->refs[j].t) {
                        resolve_enum_expr(mc, f, fidx, extract_class(mc->k, f->refs[j].t), s->vals[i]);
                        break;
                    }
            }
        }
        for (i = 0; i < s->nv; i++)
            walk_node(mc, f, fidx, s->vals[i], pass);
        break;
    }
    case TKC_SASSIGN: {
        const tkc_SAssign *s = (const tkc_SAssign *)(const void *)n;
        if (pass == 1) {
            for (i = 0; i < s->nt && i < s->nv; i++) {
                const tkc_Node *val = s->vals[i];
                const tkc_Name *mname = NULL;
                if (val && val->kind == TKC_EMEMBER)
                    mname = ((const tkc_EField *)(const void *)val)->name;
                else if (val && val->kind == TKC_ESTRING && !(val->flags & TKC_NF_CASEVAL) &&
                         val->pos < f->len && f->src[val->pos] == '.')
                    mname = ((const tkc_EString *)(const void *)val)->s;
                if (mname && s->targets[i]) {
                    Class *cls = expr_class_type(mc, f, s->targets[i]);
                    if (cls && file_index(mc, cls->file) >= 0) {
                        uint32_t m;
                        for (m = 0; m < cls->nmem; m++) {
                            const Mem *mem = &cls->mems[m];
                            if (mem->name && mem->name->len == mname->len &&
                                memcmp(mem->name->s, mname->data, mname->len) == 0 && mem->file) {
                                int md = find_decl(mc, mem->file, mem->pos, 0);
                                int tok = find_name_tok_after(f, val->pos, mname->data, mname->len, 3);
                                if (md >= 0 && tok >= 0)
                                    add_span(mc, fidx, f->S.items[tok].pos, f->S.items[tok].end, md);
                                break;
                            }
                        }
                    }
                }
            }
        }
        for (i = 0; i < s->nt; i++)
            walk_node(mc, f, fidx, s->targets[i], pass);
        for (i = 0; i < s->nv; i++)
            walk_node(mc, f, fidx, s->vals[i], pass);
        break;
    }
    case TKC_SFUNC: {
        const tkc_SFunc *s = (const tkc_SFunc *)(const void *)n;
        int d = s->npath == 1 ? find_decl(mc, f, s->b.pos, 0) : -1;
        walk_func(mc, f, fidx, s->f, d, pass);
        break;
    }
    case TKC_SIF:
    case TKC_SGUARD:
    case TKC_SWHILE: {
        const tkc_SIf *s = (const tkc_SIf *)(const void *)n;
        for (i = 0; i < s->n; i++) {
            if (pass == 0 && s->conds[i].bind) {
                int d = find_decl(mc, f, s->conds[i].bind->pos, 0);
                if (d >= 0)
                    mc->decls[d].nominal = 1;
            }
            walk_node(mc, f, fidx, s->conds[i].e, pass);
        }
        walk_node(mc, f, fidx, s->body, pass);
        walk_node(mc, f, fidx, s->orelse, pass);
        break;
    }
    case TKC_SREPEAT: {
        const tkc_SRepeat *s = (const tkc_SRepeat *)(const void *)n;
        walk_node(mc, f, fidx, s->body, pass);
        walk_node(mc, f, fidx, s->cond, pass);
        break;
    }
    case TKC_SFOR: {
        const tkc_SFor *s = (const tkc_SFor *)(const void *)n;
        if (pass == 0) {
            for (i = 0; i < s->nvars; i++) {
                int d = find_decl(mc, f, s->vars[i].pos, 0);
                if (d >= 0)
                    mc->decls[d].nominal = 1;
            }
        }
        walk_node(mc, f, fidx, s->a, pass);
        walk_node(mc, f, fidx, s->b, pass);
        walk_node(mc, f, fidx, s->c, pass);
        walk_node(mc, f, fidx, s->body, pass);
        break;
    }
    case TKC_SSWITCH: {
        const tkc_SSwitch *s = (const tkc_SSwitch *)(const void *)n;
        Class *subj_cls = pass == 1 ? expr_class_type(mc, f, s->subj) : NULL;
        walk_node(mc, f, fidx, s->subj, pass);
        for (i = 0; i < s->ncase; i++) {
            uint32_t j;
            for (j = 0; j < s->cases[i].npat; j++) {
                const tkc_Pat *pt = &s->cases[i].pats[j];
                if (pass == 0 && pt->kind == TKC_PLET) {
                    int d = find_decl(mc, f, pt->bind.pos, 0);
                    if (d >= 0)
                        mc->decls[d].nominal = 1;
                }
                if (pass == 0 && pt->kind == TKC_PCASE && pt->binds) {
                    uint32_t k;
                    for (k = 0; k < pt->nbind; k++)
                        if (pt->binds[k].kind == TKC_PBLET) {
                            int d = find_decl(mc, f, pt->binds[k].b.pos, 0);
                            if (d >= 0)
                                mc->decls[d].nominal = 1;
                        }
                }
                if (pass == 1 && subj_cls) {
                    if (pt->kind == TKC_PCASE && pt->name)
                        add_enum_case_span(mc, f, fidx, subj_cls, pt->pos, pt->name);
                    else if (pt->kind == TKC_PEXPR && pt->a)
                        resolve_enum_expr(mc, f, fidx, subj_cls, pt->a);
                }
                walk_node(mc, f, fidx, pt->a, pass);
                walk_node(mc, f, fidx, pt->b, pass);
            }
            walk_node(mc, f, fidx, s->cases[i].where, pass);
            walk_node(mc, f, fidx, s->cases[i].body, pass);
        }
        walk_node(mc, f, fidx, s->dflt, pass);
        break;
    }
    case TKC_SDO: {
        const tkc_SDo *s = (const tkc_SDo *)(const void *)n;
        walk_node(mc, f, fidx, s->body, pass);
        for (i = 0; i < s->ncatch; i++) {
            if (pass == 0 && s->catches[i].bind.name) {
                int d = find_decl(mc, f, s->catches[i].bind.pos, 0);
                if (d >= 0)
                    mc->decls[d].nominal = 1;
            }
            walk_node(mc, f, fidx, s->catches[i].body, pass);
        }
        break;
    }
    case TKC_STHROW:
    case TKC_SEXPR:
        walk_node(mc, f, fidx, ((const tkc_SExpr *)(const void *)n)->e, pass);
        break;
    case TKC_STYPE: {
        const tkc_SType *s = (const tkc_SType *)(const void *)n;
        Class *saved_cls = mc->cur_cls;
        if (f->types) {
            uint32_t b;
            for (b = 0; b <= f->tmask && mc->cur_cls == saved_cls; b++) {
                TypeDef *td;
                for (td = f->types[b]; td; td = td->next)
                    if (td->cls && td->cls->decl == s) {
                        mc->cur_cls = td->cls;
                        break;
                    }
            }
        }
        for (i = 0; i < s->ninh; i++)
            walk_node(mc, f, fidx, s->inherits[i], pass);
        for (i = 0; i < s->nmem; i++) {
            const tkc_Member *m = &s->mems[i];
            int md = find_decl(mc, f, m->pos, 0);
            if (m->value)
                walk_node(mc, f, fidx, m->value, pass);
            if (m->f && m->kind != TKC_MCASE)
                walk_func(mc, f, fidx, m->f, md, pass);
            if (m->f2)
                walk_func(mc, f, fidx, m->f2, -1, pass);
        }
        mc->cur_cls = saved_cls;
        break;
    }
    default:
        break;
    }
}

/* ---- Collision-free short identifier generator. ---- */

static uint64_t mangle_mix(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static void encode_ident(uint32_t idx, const char *alpha, char out[16])
{
    char rev[16];
    int n = 0, i;
    uint32_t v = idx;
    do {
        rev[n++] = alpha[v % 52u];
        v = v / 52u;
    } while (v > 0 && --v < 0xFFFFFFFFu && n < 15);
    for (i = 0; i < n; i++)
        out[i] = rev[n - 1 - i];
    out[n] = 0;
}

/* ---- Span sorting for reverse/forward rewrite. ---- */

typedef struct EditSpan {
    uint32_t start, end;
    const char *text;
} EditSpan;

static int cmp_edit(const void *a, const void *b)
{
    const EditSpan *ea = (const EditSpan *)a, *eb = (const EditSpan *)b;
    if (ea->start != eb->start)
        return ea->start < eb->start ? -1 : 1;
    if (ea->end != eb->end)
        return ea->end < eb->end ? -1 : 1;
    return 0;
}

/* ---- Main entry point. ---- */

int tkt_mangle(tkt_Checker *K, const char *const *chunks, int nchunks, const tkt_MangleOpt *opt,
               tkt_MangleFileCb on_file, tkt_MangleSymCb on_sym, void *ud, char *err, size_t errcap)
{
    MangleCtx mc;
    int i, ok = 0;
    char alpha[53];
    uint32_t gen = 0;
    memset(&mc, 0, sizeof mc);
    mc.k = K;
    mc.opt = opt;
    if (err && errcap)
        err[0] = 0;
    if (K == NULL || nchunks <= 0)
        return 1;
    mc.files = (File **)calloc((size_t)nchunks, sizeof(File *));
    if (mc.files == NULL)
        goto oom;
    for (i = 0; i < nchunks; i++) {
        File *f;
        for (f = K->files; f; f = f->next)
            if (!f->isdefs && !f->dead && f->parsed && strcmp(f->chunk, chunks[i]) == 0)
                break;
        if (f == NULL) {
            if (err && errcap)
                snprintf(err, errcap, "mangle: file '%s' was not checked", chunks[i]);
            goto done;
        }
        mc.files[mc.nfiles++] = f;
    }

    /* 1. Collect all product declarations and references from f->refs. */
    for (i = 0; i < mc.nfiles; i++) {
        File *f = mc.files[i];
        uint32_t j;
        for (j = 0; j < f->nref; j++) {
            const Ref *r = &f->refs[j];
            if (r->end <= r->pos || r->end > f->len)
                continue;
            if (r->deffile != NULL) {
                int dfi = file_index(&mc, r->deffile);
                if (dfi >= 0) {
                    int d = find_or_add_decl(&mc, mc.files[dfi], r->defpos, 0);
                    if (d < 0)
                        goto oom;
                    if (r->flags & RF_DECL) {
                        mc.decls[d].kind = r->kind;
                        if (mc.decls[d].orig == NULL)
                            mc.decls[d].orig = xstrdup(f->src + r->pos, r->end - r->pos);
                    }
                    add_span(&mc, i, r->pos, r->end, d);
                }
            } else if (r->kind == RK_FIELD) {
                /* Dynamic field access on Any/Table/unresolved receiver. */
                size_t nlen = r->end - r->pos;
                if (nameset_add(&mc.dyn_names, f->src + r->pos, nlen) > 0) {
                    char loc[256];
                    unsigned ln = 0, col = 0;
                    tkt_where(&f->S, r->pos, &ln, &col);
                    snprintf(loc, sizeof loc, "%s:%u:%u", f->chunk + (f->chunk[0] == '@' ? 1 : 0), ln, col);
                    nameset_add(&mc.dyn_where, loc, strlen(loc));
                }
            }
        }
    }

    /* 2. Walk declared classes, enums, protocols: mark nominal, unify override/protocol chains. */
    for (i = 0; i < mc.nfiles; i++) {
        File *f = mc.files[i];
        uint32_t b;
        if (f->types == NULL)
            continue;
        for (b = 0; b <= f->tmask; b++) {
            TypeDef *td;
            for (td = f->types[b]; td; td = td->next) {
                Class *c = td->cls;
                uint32_t m;
                int cd;
                if (c == NULL || c->native || c->file != f)
                    continue;
                cd = find_decl(&mc, f, c->pos, 0);
                if (cd >= 0) {
                    mc.decls[cd].nominal = 1;
                    mc.decls[cd].cls = c;
                    if (td->ispublic && is_entry_chunk(opt, f->chunk))
                        mc.decls[cd].pinned = 1;
                }
                /* Record inheritance & protocol conformance type spans (class Sub: Base, Proto). */
                if (c->decl && c->decl->ninh > 0) {
                    uint32_t ii;
                    for (ii = 0; ii < c->decl->ninh; ii++) {
                        const tkc_Node *inh = c->decl->inherits[ii];
                        Class *target = NULL;
                        uint32_t pi;
                        if (inh == NULL)
                            continue;
                        if (ii == 0 && c->parent && !c->parent->native && file_index(&mc, c->parent->file) >= 0)
                            target = c->parent;
                        else {
                            for (pi = 0; pi < c->nproto; pi++) {
                                Class *pr = c->protos[pi];
                                if (pr && !pr->native && file_index(&mc, pr->file) >= 0 && pr->name &&
                                    find_name_tok_after(f, inh->pos, pr->name->s, pr->name->len, 4) >= 0) {
                                    target = pr;
                                    break;
                                }
                            }
                        }
                        if (target && target->name) {
                            int tcd = find_decl(&mc, target->file, target->pos, 0);
                            int tok = find_name_tok_after(f, inh->pos, target->name->s, target->name->len, 4);
                            if (tcd >= 0 && tok >= 0)
                                add_span(&mc, i, f->S.items[tok].pos, f->S.items[tok].end, tcd);
                        }
                    }
                }
                for (m = 0; m < c->nmem; m++) {
                    Mem *mem = &c->mems[m];
                    int md;
                    Class *anc;
                    uint32_t p;
                    if (mem->file != f)
                        continue;
                    md = find_decl(&mc, f, mem->pos, 0);
                    if (md < 0)
                        continue;
                    /* Fix method/static decls where namepos landed on a keyword (e.g. `override func foo`). */
                    if ((mem->kind == M_METHOD || mem->kind == M_STATIC) && mem->name) {
                        int tok = find_name_tok_after(f, mem->pos, mem->name->s, mem->name->len, 6);
                        if (tok >= 0) {
                            remove_bogus_decl_span(&mc, i, md, mem->name->s, mem->name->len);
                            free(mc.decls[md].orig);
                            mc.decls[md].orig = xstrdup(mem->name->s, mem->name->len);
                            add_span(&mc, i, f->S.items[tok].pos, f->S.items[tok].end, md);
                        }
                    }
                    mc.decls[md].nominal = 1;
                    if (mc.decls[md].owner == NULL && c->name)
                        mc.decls[md].owner = xstrdup(c->name->s, c->name->len);
                    if (c->openparent)
                        mc.decls[md].pinned = 1;
                    /* Library product public types keep their public members intact. */
                    if (td->ispublic && is_entry_chunk(opt, f->chunk))
                        mc.decls[md].pinned = 1;
                    /* Unify with parent class members of the same name. */
                    for (anc = c->parent; anc; anc = anc->parent) {
                        uint32_t am;
                        for (am = 0; am < anc->nmem; am++) {
                            if (anc->mems[am].name == mem->name) {
                                if (file_index(&mc, anc->mems[am].file) >= 0) {
                                    int amd = find_decl(&mc, anc->mems[am].file, anc->mems[am].pos, 0);
                                    uf_union(&mc, amd, md);
                                } else {
                                    mc.decls[md].pinned = 1;
                                }
                            }
                        }
                    }
                    /* Unify with conformed protocols. */
                    for (p = 0; p < c->nproto; p++) {
                        Class *pr = c->protos[p];
                        uint32_t pm;
                        if (pr == NULL)
                            continue;
                        for (pm = 0; pm < pr->nmem; pm++) {
                            if (pr->mems[pm].name == mem->name) {
                                if (file_index(&mc, pr->mems[pm].file) >= 0) {
                                    int pmd = find_decl(&mc, pr->mems[pm].file, pr->mems[pm].pos, 0);
                                    uf_union(&mc, pmd, md);
                                } else {
                                    mc.decls[md].pinned = 1;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    /* 3. Walk module exports & imports: unify selective imports, pin bare module names and library exports. */
    for (i = 0; i < mc.nfiles; i++) {
        File *f = mc.files[i];
        Import *im;
        if (f->module && f->module->k == K_TABLE && f->module->u.tab) {
            uint32_t fi;
            Shape *sh = f->module->u.tab;
            int keep_pub = is_entry_chunk(opt, f->chunk);
            for (fi = 0; fi < sh->n; fi++) {
                Field *fld = &sh->f[fi];
                if (fld->file == f) {
                    int fd = find_decl(&mc, f, fld->pos, 0);
                    if (fd >= 0) {
                        mc.decls[fd].nominal = 1;
                        if (keep_pub)
                            mc.decls[fd].pinned = 1;
                    }
                }
            }
        }
        for (im = f->imports; im; im = im->next) {
            const tkc_SImport *si = im->decl;
            int id = find_decl(&mc, f, si->b.pos, 0);
            if (id < 0)
                continue;
            mc.decls[id].nominal = 1;
            if (si->path == NULL && si->module == NULL) {
                /* Bare `import Name`: keep Name so require("Name") / --strip matches it. */
                mc.decls[id].pinned = 1;
            } else if (si->module != NULL) {
                /* Selective `import Mod.Member`: unify local alias with exported decl. */
                int linked = 0;
                if (im->module && im->module->k == K_TABLE && im->module->u.tab) {
                    uint32_t fi;
                    Shape *sh = im->module->u.tab;
                    for (fi = 0; fi < sh->n; fi++) {
                        if (sh->f[fi].name && sh->f[fi].name->len == si->b.name->len &&
                            memcmp(sh->f[fi].name->s, si->b.name->data, si->b.name->len) == 0) {
                            if (file_index(&mc, sh->f[fi].file) >= 0) {
                                int ed = find_decl(&mc, sh->f[fi].file, sh->f[fi].pos, 0);
                                uf_union(&mc, ed, id);
                                linked = 1;
                            }
                            break;
                        }
                    }
                }
                if (!linked)
                    mc.decls[id].pinned = 1;
            }
        }
    }

    /* 4. Two AST passes: pass 0 collects functions/locals/param labels; unify override param labels;
          pass 1 links call-site labels, super calls, and implicit enum members. */
    for (i = 0; i < mc.nfiles; i++)
        walk_func(&mc, mc.files[i], i, mc.files[i]->S.main, -1, 0);
    for (i = 0; i < mc.nfiles; i++) {
        File *f = mc.files[i];
        uint32_t b;
        if (f->types == NULL)
            continue;
        for (b = 0; b <= f->tmask; b++) {
            TypeDef *td;
            for (td = f->types[b]; td; td = td->next) {
                Class *c = td->cls;
                uint32_t m;
                if (c == NULL || c->native || c->file != f)
                    continue;
                for (m = 0; m < c->nmem; m++) {
                    Mem *mem = &c->mems[m];
                    Class *anc;
                    if (mem->file != f || !mem->m || !mem->m->f)
                        continue;
                    for (anc = c->parent; anc; anc = anc->parent) {
                        uint32_t am;
                        for (am = 0; am < anc->nmem; am++) {
                            Mem *amem = &anc->mems[am];
                            uint32_t pi;
                            if (amem->name != mem->name || !amem->m || !amem->m->f || !amem->file)
                                continue;
                            for (pi = 0; pi < mem->m->f->nparams && pi < amem->m->f->nparams; pi++) {
                                const tkc_Param *p1 = &mem->m->f->params[pi];
                                const tkc_Param *p2 = &amem->m->f->params[pi];
                                int d1 = -1, d2 = -1;
                                if (!p1->label || !p2->label)
                                    continue;
                                if (p1->b.name == p1->label)
                                    d1 = find_decl(&mc, f, p1->b.pos, 0);
                                else {
                                    int t1 = find_param_ext_label_tok(f, p1->b.pos, p1->label);
                                    if (t1 >= 0) d1 = find_decl(&mc, f, f->S.items[t1].pos, 1);
                                }
                                if (p2->b.name == p2->label)
                                    d2 = find_decl(&mc, amem->file, p2->b.pos, 0);
                                else {
                                    int t2 = find_param_ext_label_tok(amem->file, p2->b.pos, p2->label);
                                    if (t2 >= 0) d2 = find_decl(&mc, amem->file, amem->file->S.items[t2].pos, 1);
                                }
                                if (d1 >= 0 && d2 >= 0)
                                    uf_union(&mc, d2, d1);
                            }
                        }
                    }
                }
            }
        }
    }
    for (i = 0; i < mc.nfiles; i++)
        walk_func(&mc, mc.files[i], i, mc.files[i]->S.main, -1, 1);
    if (mc.oom)
        goto oom;

    /* 5. Pin non-nominal declarations (e.g., anonymous table literal keys / structural shapes),
          reserved names, --keep-symbols entries, and dynamic Any-boundary names. */
    for (i = 0; i < mc.ndecls; i++) {
        MDecl *d = &mc.decls[i];
        if (!d->nominal && d->kind == RK_FIELD && d->orig != NULL)
            nameset_add(&mc.shape_names, d->orig, strlen(d->orig));
    }
    for (i = 0; i < mc.ndecls; i++) {
        MDecl *d = &mc.decls[i];
        int root = uf_find(&mc, i);
        if (!d->nominal || d->orig == NULL || is_reserved_name(d->orig) || matches_keep(opt, d->orig, d->owner)) {
            mc.decls[root].pinned = 1;
            continue;
        }
        if (d->kind == RK_FIELD && nameset_has(&mc.shape_names, d->orig, strlen(d->orig))) {
            mc.decls[root].pinned = 1;
            continue;
        }
        if ((d->kind == RK_FIELD || d->is_param_label) && nameset_has(&mc.dyn_names, d->orig, strlen(d->orig))) {
            if (opt && opt->strict) {
                size_t k;
                const char *where = "";
                for (k = 0; k < mc.dyn_names.n; k++)
                    if (strcmp(mc.dyn_names.names[k], d->orig) == 0 && k < mc.dyn_where.n) {
                        where = mc.dyn_where.names[k];
                        break;
                    }
                if (err && errcap)
                    snprintf(err, errcap,
                             "mangle strict: unresolved dynamic boundary for '%s'%s%s (add to --keep-symbols or type receiver)",
                             d->orig, where[0] ? " at " : "", where);
                goto done;
            }
            mc.decls[root].pinned = 1;
        }
    }

    /* 6. Collect every unreplaced identifier token across all product files into used_names
          so mangled identifiers can NEVER collide with any keyword, global, stdlib member, or kept name. */
    for (i = 0; i < mc.nfiles; i++) {
        File *f = mc.files[i];
        uint32_t t;
        for (t = 0; t < f->S.n; t++) {
            const tkt_Item *it = &f->S.items[t];
            int replaced = 0, s;
            if (it->t != TKC_NAME && !(it->t >= TKC_FIRSTKW && it->t <= TKC_LASTKW))
                continue;
            for (s = 0; s < mc.nspans; s++) {
                if (mc.spans[s].file_idx == i && mc.spans[s].start == it->pos && mc.spans[s].end == it->end) {
                    int root = uf_find(&mc, mc.spans[s].decl_idx);
                    if (!mc.decls[root].pinned)
                        replaced = 1;
                    break;
                }
            }
            if (!replaced && it->end > it->pos)
                nameset_add(&mc.used_names, f->src + it->pos, it->end - it->pos);
        }
    }

    /* 7. Assign collision-free short mangled names to every unpinned equivalence-class root. */
    {
        int c;
        for (c = 0; c < 26; c++) {
            alpha[c] = (char)('a' + c);
            alpha[26 + c] = (char)('A' + c);
        }
        alpha[52] = 0;
        if (opt && opt->seed != 0) {
            uint64_t st = opt->seed;
            for (c = 52; c > 1; c--) {
                int j = (int)(mangle_mix(&st) % (uint64_t)c);
                char tmp = alpha[c - 1];
                alpha[c - 1] = alpha[j];
                alpha[j] = tmp;
            }
        }
    }
    for (i = 0; i < mc.ndecls; i++) {
        if (mc.decls[i].parent != i || mc.decls[i].pinned)
            continue;
        {
            char cand[16];
            do {
                encode_ident(gen++, alpha, cand);
            } while (is_reserved_name(cand) || nameset_has(&mc.used_names, cand, strlen(cand)));
            mc.decls[i].mangled = xstrdup(cand, strlen(cand));
            if (mc.decls[i].mangled == NULL)
                goto oom;
            nameset_add(&mc.used_names, cand, strlen(cand));
            if (on_sym && mc.decls[i].orig) {
                char full[256];
                if (mc.decls[i].owner) {
                    snprintf(full, sizeof full, "%s.%s", mc.decls[i].owner, mc.decls[i].orig);
                    on_sym(ud, mc.decls[i].mangled, full);
                } else {
                    on_sym(ud, mc.decls[i].mangled, mc.decls[i].orig);
                }
            }
        }
    }

    /* 8. Apply non-overlapping byte-span replacements per file and emit rewritten source. */
    for (i = 0; i < mc.nfiles; i++) {
        File *f = mc.files[i];
        EditSpan *edits = NULL;
        size_t nedits = 0, cap = 0, outlen = f->len, e, cur = 0, outpos = 0;
        char *out;
        int s;
        for (s = 0; s < mc.nspans; s++) {
            int root;
            if (mc.spans[s].file_idx != i)
                continue;
            root = uf_find(&mc, mc.spans[s].decl_idx);
            if (mc.decls[root].pinned || mc.decls[root].mangled == NULL)
                continue;
            if (nedits == cap) {
                cap = cap ? cap * 2 : 64;
                edits = (EditSpan *)realloc(edits, cap * sizeof *edits);
                if (edits == NULL)
                    goto oom;
            }
            edits[nedits].start = mc.spans[s].start;
            edits[nedits].end = mc.spans[s].end;
            edits[nedits].text = mc.decls[root].mangled;
            nedits++;
        }
        if (nedits > 1)
            qsort(edits, nedits, sizeof *edits, cmp_edit);
        for (e = 0; e < nedits; e++) {
            if (e > 0 && edits[e].start < edits[e - 1].end)
                continue;
            outlen = outlen - (edits[e].end - edits[e].start) + strlen(edits[e].text);
        }
        out = (char *)malloc(outlen + 1);
        if (out == NULL) {
            free(edits);
            goto oom;
        }
        for (e = 0; e < nedits; e++) {
            size_t tl;
            if (edits[e].start < cur)
                continue;
            if (edits[e].start > cur) {
                memcpy(out + outpos, f->src + cur, edits[e].start - cur);
                outpos += edits[e].start - cur;
            }
            tl = strlen(edits[e].text);
            memcpy(out + outpos, edits[e].text, tl);
            outpos += tl;
            cur = edits[e].end;
        }
        if (cur < f->len) {
            memcpy(out + outpos, f->src + cur, f->len - cur);
            outpos += f->len - cur;
        }
        out[outpos] = 0;
        if (on_file)
            on_file(ud, f->chunk, out, outpos);
        free(out);
        free(edits);
    }
    ok = 1;
    goto done;
oom:
    if (err && errcap)
        snprintf(err, errcap, "mangle: out of memory");
done:
    for (i = 0; i < mc.ndecls; i++) {
        free(mc.decls[i].orig);
        free(mc.decls[i].owner);
        free(mc.decls[i].mangled);
    }
    free(mc.decls);
    free(mc.spans);
    free(mc.files);
    nameset_free(&mc.dyn_names);
    nameset_free(&mc.dyn_where);
    nameset_free(&mc.shape_names);
    nameset_free(&mc.used_names);
    return ok;
}
