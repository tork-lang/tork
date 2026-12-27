/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Automatic C99 host header scanner for `tork build --aot --extern-header <path.h>`.
**
** Parses top-level C function prototypes and infers:
**   - C symbol name (`c_symbol`)
**   - Optional explicit Tork mapping via `TORK_HOST(Mod, Member)` or `TORK_HOST_GLOBAL(Member)`
**   - Automatic `pass_state = 1` when the first C parameter is `tk_State *` / `struct tk_State *`
**   - Direct scalar / string / vector ABI parameter and return types
**
** Unrecognized or complex C declarations (structs, pointers, variadics, macros) are
** skipped silently so those functions remain on the standard VM C-API bridge.
*/
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aot.h"

typedef struct CHeaderTok {
    const char *p;
    size_t len;
    int kind; /* 0 = eof, 'I' = ident, 'S' = string, or single punctuation char */
} CHeaderTok;

typedef struct CHeaderLex {
    const char *s;
    size_t pos;
    size_t len;
} CHeaderLex;

static int is_id_start(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int is_id_cont(unsigned char c)
{
    return is_id_start(c) || (c >= '0' && c <= '9');
}

static void skip_ws_comments_preproc(CHeaderLex *lx)
{
    for (;;) {
        while (lx->pos < lx->len && isspace((unsigned char)lx->s[lx->pos]))
            lx->pos++;
        if (lx->pos >= lx->len)
            return;
        /* Line comment */
        if (lx->pos + 1 < lx->len && lx->s[lx->pos] == '/' && lx->s[lx->pos + 1] == '/') {
            lx->pos += 2;
            while (lx->pos < lx->len && lx->s[lx->pos] != '\n')
                lx->pos++;
            continue;
        }
        /* Block comment */
        if (lx->pos + 1 < lx->len && lx->s[lx->pos] == '/' && lx->s[lx->pos + 1] == '*') {
            lx->pos += 2;
            while (lx->pos + 1 < lx->len && !(lx->s[lx->pos] == '*' && lx->s[lx->pos + 1] == '/'))
                lx->pos++;
            if (lx->pos + 1 < lx->len)
                lx->pos += 2;
            continue;
        }
        /* Preprocessor line (handles backslash line continuations) */
        if (lx->s[lx->pos] == '#') {
            lx->pos++;
            while (lx->pos < lx->len) {
                if (lx->s[lx->pos] == '\\' && lx->pos + 1 < lx->len) {
                    lx->pos++;
                    if (lx->s[lx->pos] == '\r' && lx->pos + 1 < lx->len && lx->s[lx->pos + 1] == '\n')
                        lx->pos += 2;
                    else
                        lx->pos++;
                    continue;
                }
                if (lx->s[lx->pos] == '\n') {
                    lx->pos++;
                    break;
                }
                lx->pos++;
            }
            continue;
        }
        return;
    }
}

static CHeaderTok next_tok(CHeaderLex *lx)
{
    CHeaderTok t;
    unsigned char c;
    t.p = NULL;
    t.len = 0;
    t.kind = 0;
    skip_ws_comments_preproc(lx);
    if (lx->pos >= lx->len)
        return t;
    c = (unsigned char)lx->s[lx->pos];
    if (is_id_start(c)) {
        size_t start = lx->pos++;
        while (lx->pos < lx->len && is_id_cont((unsigned char)lx->s[lx->pos]))
            lx->pos++;
        t.p = lx->s + start;
        t.len = lx->pos - start;
        t.kind = 'I';
        return t;
    }
    if (c == '"' || c == '\'') {
        char q = (char)c;
        size_t start = lx->pos++;
        while (lx->pos < lx->len && lx->s[lx->pos] != q) {
            if (lx->s[lx->pos] == '\\' && lx->pos + 1 < lx->len)
                lx->pos += 2;
            else
                lx->pos++;
        }
        if (lx->pos < lx->len)
            lx->pos++;
        t.p = lx->s + start;
        t.len = lx->pos - start;
        t.kind = 'S';
        return t;
    }
    if (c >= '0' && c <= '9') {
        size_t start = lx->pos++;
        while (lx->pos < lx->len && (is_id_cont((unsigned char)lx->s[lx->pos]) || lx->s[lx->pos] == '.'))
            lx->pos++;
        t.p = lx->s + start;
        t.len = lx->pos - start;
        t.kind = 'N';
        return t;
    }
    t.p = lx->s + lx->pos;
    t.len = 1;
    t.kind = (int)c;
    lx->pos++;
    return t;
}

static int tok_eq(const CHeaderTok *t, const char *lit)
{
    size_t n = strlen(lit);
    return t->kind == 'I' && t->len == n && memcmp(t->p, lit, n) == 0;
}

static char *dup_span(const char *p, size_t n)
{
    char *s = (char *)malloc(n + 1);
    if (!s)
        return NULL;
    if (n > 0)
        memcpy(s, p, n);
    s[n] = '\0';
    return s;
}

static void skip_braced(CHeaderLex *lx)
{
    int depth = 1;
    while (depth > 0) {
        CHeaderTok t = next_tok(lx);
        if (t.kind == 0)
            break;
        if (t.kind == '{')
            depth++;
        else if (t.kind == '}')
            depth--;
    }
}

static void skip_parens(CHeaderLex *lx)
{
    int depth = 1;
    while (depth > 0) {
        CHeaderTok t = next_tok(lx);
        if (t.kind == 0)
            break;
        if (t.kind == '(')
            depth++;
        else if (t.kind == ')')
            depth--;
    }
}

static void skip_to_semi_or_brace(CHeaderLex *lx)
{
    for (;;) {
        CHeaderTok t = next_tok(lx);
        if (t.kind == 0 || t.kind == ';')
            return;
        if (t.kind == '{') {
            skip_braced(lx);
            return;
        }
    }
}

/* Classify a sequence of C type tokens into a direct AOT ABI type.
   Returns:
     1..N: valid TKT_TIR_* scalar/string/vector type
     100 : void
     101 : tk_State * (or struct tk_State *)
     0   : unsupported C type */
static int classify_c_type(const CHeaderTok *toks, size_t n, int allow_string, int allow_state)
{
    size_t i;
    int stars = 0;
    int is_const = 0;
    int is_struct = 0;
    const CHeaderTok *base = NULL;
    size_t nbase = 0;

    for (i = 0; i < n; i++) {
        if (toks[i].kind == '*') {
            stars++;
        } else if (tok_eq(&toks[i], "const") || tok_eq(&toks[i], "restrict") || tok_eq(&toks[i], "volatile")) {
            if (tok_eq(&toks[i], "const"))
                is_const = 1;
        } else if (tok_eq(&toks[i], "struct")) {
            is_struct = 1;
        } else if (toks[i].kind == 'I') {
            base = &toks[i];
            nbase++;
        } else {
            return 0;
        }
    }

    if (nbase != 1 || !base)
        return 0;

    if (stars == 1) {
        if (allow_state && tok_eq(base, "tk_State"))
            return 101;
        if (allow_string && is_const && !is_struct && tok_eq(base, "char"))
            return TKT_TIR_STRING;
        return 0;
    }
    if (stars != 0 || is_struct)
        return 0;

    if (tok_eq(base, "void"))
        return 100;
    if (tok_eq(base, "double"))
        return TKT_TIR_DOUBLE;
    if (tok_eq(base, "int64_t") || tok_eq(base, "tk_Integer"))
        return TKT_TIR_INT;
    if (tok_eq(base, "int") || tok_eq(base, "bool") || tok_eq(base, "_Bool"))
        return TKT_TIR_BOOL;
    if (tok_eq(base, "tka_Vec3"))
        return TKT_TIR_VECTOR;
    return 0;
}

/* Parse a single parameter declaration's tokens (optional trailing parameter name). */
static int parse_param_type(const CHeaderTok *toks, size_t n, int allow_state)
{
    int ty;
    if (n == 0)
        return 0;
    /* Try full token sequence (unnamed parameter like `double` or `const char *`). */
    ty = classify_c_type(toks, n, 1, allow_state);
    if (ty != 0)
        return ty;
    /* Drop trailing parameter name identifier (e.g. `double amount`, `tk_State *L`, `const char *s`). */
    if (n >= 2 && toks[n - 1].kind == 'I')
        return classify_c_type(toks, n - 1, 1, allow_state);
    return 0;
}

static char *read_header_resolved(const char *header_path, const char *chunkname, size_t *out_len)
{
    char *buf;
    if (!header_path || !header_path[0])
        return NULL;
    buf = cli_readfile(header_path, out_len);
    if (buf)
        return buf;
    if (chunkname && chunkname[0]) {
        const char *cpath = (chunkname[0] == '@') ? (chunkname + 1) : chunkname;
        const char *slash = strrchr(cpath, '/');
        const char *bslash = strrchr(cpath, '\\');
        if (bslash && (!slash || bslash > slash))
            slash = bslash;
        if (slash) {
            size_t dlen = (size_t)(slash - cpath);
            size_t hlen = strlen(header_path);
            char *joined = (char *)malloc(dlen + 1 + hlen + 1);
            if (joined) {
                memcpy(joined, cpath, dlen);
                joined[dlen] = '/';
                memcpy(joined + dlen + 1, header_path, hlen + 1);
                buf = cli_readfile(joined, out_len);
                free(joined);
                if (buf)
                    return buf;
            }
        }
    }
    return NULL;
}

int aot_scan_extern_header(const char *header_path, const char *chunkname,
                           AotExternDecl **out, uint32_t *nout)
{
    char *src;
    size_t srclen = 0;
    CHeaderLex lx;
    AotExternDecl *decls = NULL;
    uint32_t nd = 0, cap = 0;

    *out = NULL;
    *nout = 0;
    src = read_header_resolved(header_path, chunkname, &srclen);
    if (!src)
        return 0;

    lx.s = src;
    lx.pos = 0;
    lx.len = srclen;

    for (;;) {
        CHeaderTok lead[16];
        size_t nlead = 0;
        int has_tag = 0;
        char *tag_mod = NULL;
        char *tag_mem = NULL;
        CHeaderTok t = next_tok(&lx);

        if (t.kind == 0)
            break;
        if (t.kind == '}' || t.kind == ';')
            continue;

        /* Skip `extern "C" {` wrapper while continuing to scan inside it. */
        if (tok_eq(&t, "extern")) {
            CHeaderTok t2 = next_tok(&lx);
            if (t2.kind == 'S') {
                CHeaderTok t3 = next_tok(&lx);
                if (t3.kind != '{')
                    skip_to_semi_or_brace(&lx);
                continue;
            }
            t = t2;
            if (t.kind == 0)
                break;
        }

        /* Optional TORK_HOST(Mod, Member) or TORK_HOST_GLOBAL(Member) prefix. */
        if (tok_eq(&t, "TORK_HOST")) {
            CHeaderTok lp = next_tok(&lx);
            if (lp.kind == '(') {
                CHeaderTok mtok = next_tok(&lx);
                CHeaderTok comma = next_tok(&lx);
                CHeaderTok ntok = next_tok(&lx);
                CHeaderTok rp = next_tok(&lx);
                if (mtok.kind == 'I' && comma.kind == ',' && ntok.kind == 'I' && rp.kind == ')') {
                    tag_mod = dup_span(mtok.p, mtok.len);
                    tag_mem = dup_span(ntok.p, ntok.len);
                    has_tag = (tag_mod != NULL && tag_mem != NULL);
                } else if (rp.kind != ')') {
                    skip_parens(&lx);
                }
            }
            t = next_tok(&lx);
            if (t.kind == 0) {
                free(tag_mod);
                free(tag_mem);
                break;
            }
        } else if (tok_eq(&t, "TORK_HOST_GLOBAL")) {
            CHeaderTok lp = next_tok(&lx);
            if (lp.kind == '(') {
                CHeaderTok ntok = next_tok(&lx);
                CHeaderTok rp = next_tok(&lx);
                if (ntok.kind == 'I' && rp.kind == ')') {
                    tag_mod = dup_span("", 0);
                    tag_mem = dup_span(ntok.p, ntok.len);
                    has_tag = (tag_mod != NULL && tag_mem != NULL);
                } else if (rp.kind != ')') {
                    skip_parens(&lx);
                }
            }
            t = next_tok(&lx);
            if (t.kind == 0) {
                free(tag_mod);
                free(tag_mem);
                break;
            }
        }

        /* Skip storage / linkage qualifiers. */
        while (tok_eq(&t, "extern") || tok_eq(&t, "static") || tok_eq(&t, "inline") ||
               tok_eq(&t, "__inline") || tok_eq(&t, "__inline__")) {
            t = next_tok(&lx);
        }

        /* Skip typedef / struct / enum / union definitions. */
        if (tok_eq(&t, "typedef") || tok_eq(&t, "enum") || tok_eq(&t, "union")) {
            free(tag_mod);
            free(tag_mem);
            skip_to_semi_or_brace(&lx);
            continue;
        }

        /* Collect return type tokens + function symbol name up to '(' or ';' or '{'. */
        while (t.kind != 0 && t.kind != '(' && t.kind != ';' && t.kind != '{') {
            if (nlead < 16)
                lead[nlead++] = t;
            t = next_tok(&lx);
        }

        if (t.kind == '{') {
            free(tag_mod);
            free(tag_mem);
            skip_braced(&lx);
            continue;
        }
        if (t.kind != '(' || nlead < 2 || lead[nlead - 1].kind != 'I') {
            free(tag_mod);
            free(tag_mem);
            if (t.kind == '(') {
                skip_parens(&lx);
                skip_to_semi_or_brace(&lx);
            }
            continue;
        }

        /* Validate return type and parse parameter list inside `(...)`. */
        {
            int ret_cls = classify_c_type(lead, nlead - 1, 0, 0);
            CHeaderTok sym_tok = lead[nlead - 1];
            uint8_t param_types[16];
            uint8_t nparams = 0;
            uint8_t pass_state = 0;
            int params_ok = (ret_cls != 0);
            int pindex = 0;
            CHeaderTok ptoks[16];
            size_t npt = 0;
            int depth = 1;

            while (depth > 0) {
                CHeaderTok pt = next_tok(&lx);
                if (pt.kind == 0) {
                    params_ok = 0;
                    break;
                }
                if (pt.kind == '(') {
                    depth++;
                    params_ok = 0; /* function pointer parameter: unsupported */
                    continue;
                }
                if (pt.kind == ')') {
                    depth--;
                    if (depth > 0)
                        continue;
                    /* Finalize last parameter (if any). */
                    if (params_ok && npt > 0) {
                        int pcls = parse_param_type(ptoks, npt, pindex == 0);
                        if (pcls == 100 && pindex == 0) {
                            /* `(void)` -> 0 params */
                        } else if (pcls == 101 && pindex == 0) {
                            pass_state = 1;
                        } else if (pcls >= 1 && pcls < 100 && nparams < 16) {
                            param_types[nparams++] = (uint8_t)pcls;
                        } else {
                            params_ok = 0;
                        }
                    }
                    break;
                }
                if (depth == 1 && pt.kind == ',') {
                    if (params_ok) {
                        int pcls = parse_param_type(ptoks, npt, pindex == 0);
                        if (pcls == 101 && pindex == 0) {
                            pass_state = 1;
                        } else if (pcls >= 1 && pcls < 100 && nparams < 16) {
                            param_types[nparams++] = (uint8_t)pcls;
                        } else {
                            params_ok = 0;
                        }
                    }
                    pindex++;
                    npt = 0;
                    continue;
                }
                if (depth == 1) {
                    if (npt < 16)
                        ptoks[npt++] = pt;
                    else
                        params_ok = 0;
                }
            }

            /* Consume trailing `;` (or skip inline body `{ ... }`). */
            {
                CHeaderTok after = next_tok(&lx);
                if (after.kind == '{') {
                    skip_braced(&lx);
                } else if (after.kind != ';') {
                    params_ok = 0;
                    if (after.kind != 0)
                        skip_to_semi_or_brace(&lx);
                }
            }

            if (params_ok) {
                AotExternDecl *d;
                if (nd == cap) {
                    uint32_t nc = cap ? cap * 2 : 16;
                    AotExternDecl *nv = (AotExternDecl *)realloc(decls, (size_t)nc * sizeof *nv);
                    if (!nv) {
                        free(tag_mod);
                        free(tag_mem);
                        aot_free_extern_decls(decls, nd);
                        free(src);
                        return 0;
                    }
                    decls = nv;
                    cap = nc;
                }
                d = &decls[nd];
                memset(d, 0, sizeof *d);
                d->c_symbol = dup_span(sym_tok.p, sym_tok.len);
                d->has_explicit_map = (uint8_t)has_tag;
                d->module_name = tag_mod;
                d->member_name = tag_mem;
                d->pass_state = pass_state;
                d->nparams = nparams;
                memcpy(d->param_types, param_types, sizeof param_types);
                if (ret_cls == 100) {
                    d->nrets = 0;
                    d->ret_type = TKT_TIR_NIL;
                } else {
                    d->nrets = 1;
                    d->ret_type = (uint8_t)ret_cls;
                }
                if (!d->c_symbol) {
                    free(d->module_name);
                    free(d->member_name);
                } else {
                    nd++;
                }
            } else {
                free(tag_mod);
                free(tag_mem);
            }
        }
    }

    free(src);
    *out = decls;
    *nout = nd;
    return 1;
}

void aot_free_extern_decls(AotExternDecl *decls, uint32_t n)
{
    uint32_t i;
    if (!decls)
        return;
    for (i = 0; i < n; i++) {
        free(decls[i].c_symbol);
        free(decls[i].module_name);
        free(decls[i].member_name);
    }
    free(decls);
}
