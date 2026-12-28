/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Bridges tkt_Checker type, effect, host module signature, struct layout, and
** @forbid(Alloc) facts plus `--extern-header` C prototypes onto decoded TIR modules.
** Runs silently on demand during `tork build --aot` and `tork disasm --tir`
** without affecting `tork check` diagnostics or performance.
*/
#include <stdlib.h>
#include <string.h>

#include "aot.h"
#include "tkt_aot_facts.h"
#include "../check/check.h"

static void silent_report(void *ud, const tkt_Diagnostic *d)
{
    (void)ud;
    (void)d;
}

static char *dup_str(const char *s)
{
    size_t n;
    char *p;
    if (!s)
        return NULL;
    n = strlen(s);
    p = (char *)malloc(n + 1);
    if (p)
        memcpy(p, s, n + 1);
    return p;
}

static tkt_TirDefault *dup_defaults(const tkt_TirDefault *src, uint32_t n)
{
    tkt_TirDefault *d = n ? (tkt_TirDefault *)malloc(n * sizeof *d) : NULL;
    uint32_t i;
    for (i = 0; d && i < n; i++) {
        d[i] = src[i];
        d[i].path = dup_str(src[i].path);
    }
    return d;
}

/* Strip leading "(...)" parameter label suffix from a Tork prototype name. */
static int proto_name_matches(const char *proto_name, const char *fact_name)
{
    size_t flen;
    if (!proto_name || !fact_name)
        return 0;
    flen = strlen(fact_name);
    if (strncmp(proto_name, fact_name, flen) != 0)
        return 0;
    return proto_name[flen] == '\0' || proto_name[flen] == '(';
}

static uint32_t align_up(uint32_t off, uint32_t align)
{
    if (align <= 1)
        return off;
    return (off + align - 1u) & ~(align - 1u);
}

static void field_size_align(const tkt_TirModule *m, const tkt_TirStructField *f,
                             uint32_t *sz, uint32_t *al)
{
    switch (f->ty) {
    case TKT_TIR_DOUBLE: *sz = 8; *al = 8; return;
    case TKT_TIR_INT:    *sz = 8; *al = 8; return;
    case TKT_TIR_BOOL:   *sz = 4; *al = 4; return;
    case TKT_TIR_VECTOR: *sz = 12; *al = 4; return;
    case TKT_TIR_STRUCT:
        if (f->nested_sid >= 0 && (uint32_t)f->nested_sid < m->nstructs) {
            *sz = m->structs[f->nested_sid].c_size;
            *al = m->structs[f->nested_sid].c_align;
            return;
        }
        break;
    default:
        break;
    }
    *sz = 8;
    *al = 8;
}

static size_t append_snake(char *dst, size_t cap, size_t len, const char *src)
{
    size_t i;
    for (i = 0; src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c >= 'A' && c <= 'Z') {
            if (i > 0 && src[i - 1] != '_' &&
                !((unsigned char)src[i - 1] >= 'A' && (unsigned char)src[i - 1] <= 'Z')) {
                if (len + 1 < cap)
                    dst[len++] = '_';
            }
            if (len + 1 < cap)
                dst[len++] = (char)(c - 'A' + 'a');
        } else {
            if (len + 1 < cap)
                dst[len++] = (char)c;
        }
    }
    if (cap > 0)
        dst[len < cap ? len : cap - 1] = '\0';
    return len;
}

static void tork_to_c_snake(const char *mod, const char *mem, char *out, size_t cap)
{
    size_t len = 0;
    if (mod && mod[0]) {
        len = append_snake(out, cap, len, mod);
        if (len + 1 < cap)
            out[len++] = '_';
    }
    (void)append_snake(out, cap, len, mem);
}

static void c_snake_to_camel(const char *src, char *out, size_t cap)
{
    size_t i, len = 0;
    int cap_next = 0;
    for (i = 0; src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '_') {
            cap_next = (len > 0);
            continue;
        }
        if (cap_next && c >= 'a' && c <= 'z')
            c = (unsigned char)(c - 'a' + 'A');
        cap_next = 0;
        if (len + 1 < cap)
            out[len++] = (char)c;
    }
    if (cap > 0)
        out[len < cap ? len : cap - 1] = '\0';
}

static const tkt_AotHostFnFact *find_host_fn(const tkt_AotFacts *facts,
                                             const char *mod, const char *mem)
{
    uint32_t i;
    if (!facts)
        return NULL;
    for (i = 0; i < facts->nhost_fns; i++) {
        if (strcmp(facts->host_fns[i].module_name, mod) == 0 &&
            strcmp(facts->host_fns[i].member_name, mem) == 0)
            return &facts->host_fns[i];
    }
    return NULL;
}

static const tkt_AotHostFnFact *find_host_fn_by_c_symbol(const tkt_AotFacts *facts,
                                                         const char *c_symbol)
{
    uint32_t i;
    char snake[192];
    if (!facts || !c_symbol)
        return NULL;
    for (i = 0; i < facts->nhost_fns; i++) {
        const tkt_AotHostFnFact *hf = &facts->host_fns[i];
        tork_to_c_snake(hf->module_name, hf->member_name, snake, sizeof snake);
        if (strcmp(snake, c_symbol) == 0)
            return hf;
    }
    return NULL;
}

static int find_imported_module_by_snake_prefix(const tkt_TirModule *m, const tkt_AotFacts *facts,
                                                const char *c_symbol,
                                                char *mod_out, size_t mod_cap,
                                                const char **rest_out)
{
    uint32_t i, j;
    char msnake[128];

    if (facts) {
        for (i = 0; i < facts->nhost_fns; i++) {
            const char *mn = facts->host_fns[i].module_name;
            size_t slen;
            if (!mn[0])
                continue;
            tork_to_c_snake("", mn, msnake, sizeof msnake);
            slen = strlen(msnake);
            if (slen > 0 && strncmp(c_symbol, msnake, slen) == 0 &&
                c_symbol[slen] == '_' && c_symbol[slen + 1] != '\0') {
                size_t mlen = strlen(mn);
                if (mlen < mod_cap) {
                    memcpy(mod_out, mn, mlen + 1);
                    *rest_out = c_symbol + slen + 1;
                    return 1;
                }
            }
        }
    }
    /* Also detect `import Mod` directly from TIR KIMPORT / KSTRING require patterns
       so scripts without a types.tork file still auto-bind `mod_member_name(...)`. */
    for (i = 0; i < m->nprotos; i++) {
        const tkt_TirProto *p = &m->protos[i];
        for (j = 0; j < p->nconsts; j++) {
            const tkt_TirConst *kc = &p->consts[j];
            const tkt_TirString *ms = NULL;
            if (kc->kind == TKT_TIR_KIMPORT && kc->u.imp.n >= 1 &&
                kc->u.imp.names[0] < m->nstrings)
                ms = &m->strings[kc->u.imp.names[0]];
            else if (kc->kind == TKT_TIR_KSTRING && kc->u.str_idx < m->nstrings)
                ms = &m->strings[kc->u.str_idx];
            if (ms && ms->len > 0 && ms->len < mod_cap &&
                (unsigned char)ms->data[0] >= 'A' && (unsigned char)ms->data[0] <= 'Z') {
                char tmp[128];
                size_t slen;
                if (ms->len >= sizeof tmp)
                    continue;
                memcpy(tmp, ms->data, ms->len);
                tmp[ms->len] = '\0';
                tork_to_c_snake("", tmp, msnake, sizeof msnake);
                slen = strlen(msnake);
                if (slen > 0 && strncmp(c_symbol, msnake, slen) == 0 &&
                    c_symbol[slen] == '_' && c_symbol[slen + 1] != '\0') {
                    memcpy(mod_out, tmp, ms->len + 1);
                    *rest_out = c_symbol + slen + 1;
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int host_sig_compatible(const tkt_AotHostFnFact *hf, const AotExternDecl *d)
{
    uint8_t k;
    if (hf->nparams != d->nparams || hf->nreq != hf->nparams)
        return 0;
    if (hf->nrets != d->nrets)
        return 0;
    if (d->nrets == 1 && hf->ret_type != d->ret_type && hf->ret_type != TKT_TIR_ANY)
        return 0;
    for (k = 0; k < d->nparams; k++) {
        if (hf->param_types[k] != d->param_types[k] && hf->param_types[k] != TKT_TIR_ANY)
            return 0;
    }
    return 1;
}

/* The Tork type of a C type: `int` is what types.tork declares it to be, else
   a number. */
static uint8_t c_to_tork_type(uint8_t c, int declared)
{
    if (c != AOT_C_INT)
        return c;
    return declared == TKT_TIR_BOOL || declared == TKT_TIR_INT ? (uint8_t)declared : TKT_TIR_DOUBLE;
}

static void attach_extern_header_decls(tkt_TirModule *m, const tkt_AotFacts *facts,
                                       const char *extern_header)
{
    AotExternDecl *decls = NULL;
    uint32_t ndecls = 0, di, ei;

    if (!extern_header || !extern_header[0])
        return;
    if (!aot_scan_extern_header(extern_header, &decls, &ndecls) || ndecls == 0) {
        aot_free_extern_decls(decls, ndecls);
        return;
    }

    m->externs = (tkt_TirExtern *)calloc(ndecls, sizeof(tkt_TirExtern));
    if (!m->externs) {
        aot_free_extern_decls(decls, ndecls);
        return;
    }

    for (di = 0; di < ndecls; di++) {
        AotExternDecl *d = &decls[di];
        uint16_t cint = 0;
        uint8_t k;
        const tkt_AotHostFnFact *hf = NULL;
        char modbuf[128];
        char membuf[128];
        const char *modname = "";
        const char *memname = d->c_symbol;
        int dup = 0;

        if (d->has_explicit_map && d->module_name && d->member_name) {
            modname = d->module_name;
            memname = d->member_name;
            hf = find_host_fn(facts, modname, memname);
        } else {
            /* Standard C snake_case convention:
               `Arena.setWave` <-> `arena_set_wave`, global `addFast` <-> `add_fast`. */
            hf = find_host_fn_by_c_symbol(facts, d->c_symbol);
            if (hf) {
                modname = hf->module_name;
                memname = hf->member_name;
            } else {
                const char *rest = NULL;
                if (find_imported_module_by_snake_prefix(m, facts, d->c_symbol,
                                                         modbuf, sizeof modbuf, &rest)) {
                    c_snake_to_camel(rest, membuf, sizeof membuf);
                    modname = modbuf;
                    memname = membuf;
                } else {
                    c_snake_to_camel(d->c_symbol, membuf, sizeof membuf);
                    modname = "";
                    memname = membuf;
                }
                hf = find_host_fn(facts, modname, memname);
            }
        }

        for (k = 0; k < d->nparams; k++) {
            int declared = hf && k < hf->nparams ? hf->param_types[k] : TKT_TIR_ANY;
            if (d->param_types[k] == AOT_C_INT)
                cint |= (uint16_t)(1u << k);
            d->param_types[k] = c_to_tork_type(d->param_types[k], declared);
        }
        d->ret_type = c_to_tork_type(d->ret_type, hf && hf->nrets == 1 ? hf->ret_type : TKT_TIR_ANY);
        if (hf && !host_sig_compatible(hf, d))
            continue;

        for (ei = 0; ei < m->nexterns; ei++) {
            if (strcmp(m->externs[ei].module_name, modname) == 0 &&
                strcmp(m->externs[ei].member_name, memname) == 0) {
                dup = 1;
                break;
            }
        }
        if (dup)
            continue;

        {
            tkt_TirExtern *dst_ef = &m->externs[m->nexterns];
            dst_ef->module_name = dup_str(modname);
            dst_ef->member_name = dup_str(memname);
            dst_ef->c_symbol = dup_str(d->c_symbol);
            if (!dst_ef->module_name || !dst_ef->member_name || !dst_ef->c_symbol) {
                free(dst_ef->module_name);
                free(dst_ef->member_name);
                free(dst_ef->c_symbol);
                continue;
            }
            dst_ef->pass_state = d->pass_state;
            dst_ef->nparams = d->nparams;
            dst_ef->nreq = d->nparams;
            memcpy(dst_ef->param_types, d->param_types, sizeof dst_ef->param_types);
            dst_ef->cint_params = cint;
            dst_ef->ret_type = d->ret_type;
            dst_ef->nrets = d->nrets;
            dst_ef->is_pure = hf ? hf->is_pure : 0;
            dst_ef->is_nothrow = hf ? hf->is_nothrow : 0;
            m->nexterns++;
        }
    }

    aot_free_extern_decls(decls, ndecls);
}

void aot_attach_checker_facts(tkt_TirModule *m, const char *src, size_t len,
                              const char *chunkname, const char *extern_header)
{
    tkt_Checker *K;
    tkt_AotFacts facts;
    uint32_t pi, fi, ci, i;
    int16_t *old_to_new = NULL;

    if (!m || !src || !chunkname)
        return;

    K = check_session(silent_report, NULL);
    if (!K) {
        attach_extern_header_decls(m, NULL, extern_header);
        return;
    }

    (void)tkt_check(K, src, len, chunkname);
    if (!tkt_export_aot_facts(K, chunkname, &facts)) {
        tkt_checkerfree(K);
        attach_extern_header_decls(m, NULL, extern_header);
        return;
    }

    /* 1. Auto-bind direct C99 host functions discovered in `--extern-header`. */
    attach_extern_header_decls(m, &facts, extern_header);

    /* 2. Topologically order and attach class / value struct layouts. */
    if (facts.nclasses > 0) {
        uint8_t *placed = (uint8_t *)calloc(facts.nclasses, 1);
        uint32_t *order = (uint32_t *)calloc(facts.nclasses, sizeof(uint32_t));
        uint32_t nplaced = 0;
        old_to_new = (int16_t *)malloc(facts.nclasses * sizeof(int16_t));
        if (placed && order && old_to_new) {
            uint32_t round;
            for (ci = 0; ci < facts.nclasses; ci++)
                old_to_new[ci] = -1;
            for (round = 0; round < facts.nclasses && nplaced < facts.nclasses; round++) {
                int progress = 0;
                for (ci = 0; ci < facts.nclasses; ci++) {
                    const tkt_AotClassFact *cf = &facts.classes[ci];
                    int deps_ok = 1;
                    if (placed[ci])
                        continue;
                    if (cf->parent_class >= 0 && (uint32_t)cf->parent_class < facts.nclasses && !placed[cf->parent_class])
                        deps_ok = 0;
                    for (fi = 0; deps_ok && fi < cf->nfields; fi++) {
                        int16_t nc = cf->fields[fi].nested_class;
                        if (nc >= 0 && (uint32_t)nc < facts.nclasses && !placed[nc]) {
                            deps_ok = 0;
                            break;
                        }
                    }
                    if (deps_ok) {
                        placed[ci] = 1;
                        old_to_new[ci] = (int16_t)nplaced;
                        order[nplaced++] = ci;
                        progress = 1;
                    }
                }
                if (!progress)
                    break;
            }
            /* Place any remaining classes (e.g., non-value classes) in original order. */
            for (ci = 0; ci < facts.nclasses; ci++) {
                if (!placed[ci]) {
                    placed[ci] = 1;
                    old_to_new[ci] = (int16_t)nplaced;
                    order[nplaced++] = ci;
                }
            }

            m->structs = (tkt_TirStruct *)calloc(nplaced, sizeof(tkt_TirStruct));
            if (m->structs) {
                m->nstructs = nplaced;
                for (i = 0; i < nplaced; i++) {
                    const tkt_AotClassFact *cf = &facts.classes[order[i]];
                    tkt_TirStruct *st = &m->structs[i];
                    uint32_t off = 0, max_al = 1;
                    int16_t psid = (cf->parent_class >= 0 && (uint32_t)cf->parent_class < facts.nclasses)
                                   ? old_to_new[cf->parent_class] : -1;
                    uint32_t p_nfields = 0;
                    int can_flat_cls = 0;
                    st->name = dup_str(cf->name);
                    st->linedefined = cf->linedefined;
                    st->parent_sid = psid;
                    /* Later structs stay boxed: specialization tracks flat ones in 64-bit masks. */
                    st->is_value = (uint8_t)(cf->is_value && i < TKT_TIR_MAX_FLAT);
                    st->is_struct_eligible = cf->is_struct_eligible;
                    st->is_leaf = cf->is_leaf;
                    st->is_public = cf->is_public;
                    st->ctor_proto = -1;

                    /* Determine if a closed non-public class can use flat C struct + pointer layout. */
                    if (i < TKT_TIR_MAX_FLAT && !cf->is_value && !cf->is_public && !cf->has_open_parent &&
                        !cf->has_deinit && !cf->has_sub &&
                        (psid < 0 || ((uint32_t)psid < i && m->structs[psid].is_flat_class))) {
                        int all_ok = 1;
                        for (fi = 0; fi < cf->nfields; fi++) {
                            const tkt_AotFieldFact *sf = &cf->fields[fi];
                            int16_t nsid = (sf->nested_class >= 0 && (uint32_t)sf->nested_class < facts.nclasses)
                                           ? old_to_new[sf->nested_class] : -1;
                            if (sf->ty == TKT_TIR_DOUBLE || sf->ty == TKT_TIR_INT ||
                                sf->ty == TKT_TIR_BOOL || sf->ty == TKT_TIR_VECTOR) {
                                /* scalar field ok */
                            } else if (nsid >= 0 && (uint32_t)nsid < i && tkt_struct_is_flat(&m->structs[nsid])) {
                                /* nested value struct or closed flat class ok */
                            } else {
                                all_ok = 0;
                                break;
                            }
                        }
                        if (all_ok && (cf->nfields > 0 || (psid >= 0 && m->structs[psid].nfields > 0)))
                            can_flat_cls = 1;
                    }
                    st->is_flat_class = (uint8_t)can_flat_cls;
                    if (can_flat_cls && psid >= 0)
                        p_nfields = m->structs[psid].nfields;

                    st->runs_defaults = cf->runs_defaults || (psid >= 0 && m->structs[psid].runs_defaults);
                    if (p_nfields + cf->nfields > 0) {
                        st->fields = (tkt_TirStructField *)calloc(p_nfields + cf->nfields, sizeof(tkt_TirStructField));
                        if (st->fields) {
                            /* Prefix-copy inherited parent fields first for C99 struct-prefix inheritance. */
                            for (fi = 0; fi < p_nfields; fi++) {
                                const tkt_TirStructField *pf = &m->structs[psid].fields[fi];
                                tkt_TirStructField *df = &st->fields[st->nfields++];
                                uint32_t fsz = 8, fal = 8;
                                *df = *pf;
                                df->name = dup_str(pf->name);
                                df->defs = dup_defaults(pf->defs, pf->ndefs);
                                df->ndefs = df->defs ? pf->ndefs : 0;
                                field_size_align(m, df, &fsz, &fal);
                                off = align_up(off, fal);
                                df->c_offset = off;
                                off += fsz;
                                if (fal > max_al)
                                    max_al = fal;
                            }
                            for (fi = 0; fi < cf->nfields; fi++) {
                                const tkt_AotFieldFact *sf = &cf->fields[fi];
                                tkt_TirStructField *df = &st->fields[st->nfields++];
                                uint32_t fsz = 8, fal = 8;
                                df->name = dup_str(sf->name);
                                df->nested_sid = (sf->nested_class >= 0 && (uint32_t)sf->nested_class < facts.nclasses)
                                                 ? old_to_new[sf->nested_class] : -1;
                                df->ty = (can_flat_cls && df->nested_sid >= 0 && tkt_struct_is_flat(&m->structs[df->nested_sid]))
                                         ? TKT_TIR_STRUCT : sf->ty;
                                df->defs = dup_defaults(sf->defs, sf->ndefs);
                                df->ndefs = df->defs ? sf->ndefs : 0;
                                if (df->nested_sid >= 0 && m->structs[df->nested_sid].runs_defaults)
                                    st->runs_defaults = 1;
                                if (st->is_value || st->is_flat_class) {
                                    field_size_align(m, df, &fsz, &fal);
                                    off = align_up(off, fal);
                                    df->c_offset = off;
                                    off += fsz;
                                    if (fal > max_al)
                                        max_al = fal;
                                }
                            }
                        }
                    }
                    if (st->is_value || st->is_flat_class) {
                        if (off == 0) {
                            st->c_size = 4;
                            st->c_align = 4;
                        } else {
                            st->c_align = max_al;
                            st->c_size = align_up(off, max_al);
                        }
                    }
                    /* Resolve constructor proto by matching ctor_tmpl_k >= 0 and line. */
                    for (pi = 0; pi < m->nprotos; pi++) {
                        const tkt_TirProto *p = &m->protos[pi];
                        if (p->ctor_tmpl_k >= 0 && p->linedefined == st->linedefined) {
                            st->ctor_proto = (int32_t)pi;
                            break;
                        }
                    }
                    /* Resolve & merge inherited + own method protos (child overrides parent). */
                    {
                        uint32_t p_nm = (psid >= 0 && (uint32_t)psid < i) ? m->structs[psid].nmethods : 0;
                        uint32_t mcap = p_nm + cf->nmethods;
                        if (mcap > 0) {
                            st->method_names = (char **)calloc(mcap, sizeof(char *));
                            st->method_protos = (int32_t *)malloc(mcap * sizeof(int32_t));
                            if (st->method_names && st->method_protos) {
                                uint32_t mi;
                                for (mi = 0; mi < p_nm; mi++) {
                                    st->method_names[st->nmethods] = dup_str(m->structs[psid].method_names[mi]);
                                    st->method_protos[st->nmethods] = m->structs[psid].method_protos[mi];
                                    st->nmethods++;
                                }
                                for (mi = 0; mi < cf->nmethods; mi++) {
                                    int32_t mpid = -1;
                                    uint32_t existing = st->nmethods;
                                    for (pi = 0; pi < m->nprotos; pi++) {
                                        const tkt_TirProto *p = &m->protos[pi];
                                        const char *pnm = p->name_str ? m->strings[p->name_str - 1].data : NULL;
                                        const char *match_nm = (strcmp(cf->methods[mi].name, "__init") == 0) ? "init" : cf->methods[mi].name;
                                        if (p->linedefined == cf->methods[mi].linedefined &&
                                            pnm && proto_name_matches(pnm, match_nm)) {
                                            mpid = (int32_t)pi;
                                            break;
                                        }
                                    }
                                    if (mpid >= 0) {
                                        uint32_t k;
                                        for (k = 0; k < st->nmethods; k++) {
                                            if (st->method_names[k] && strcmp(st->method_names[k], cf->methods[mi].name) == 0) {
                                                existing = k;
                                                break;
                                            }
                                        }
                                        if (existing < st->nmethods) {
                                            st->method_protos[existing] = mpid;
                                        } else {
                                            st->method_names[st->nmethods] = dup_str(cf->methods[mi].name);
                                            st->method_protos[st->nmethods] = mpid;
                                            st->nmethods++;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        free(placed);
        free(order);
    }

    /* 3. Copy typed array hints for packed-array construction sites (structs & scalars). */
    if (facts.narr_hints > 0) {
        m->arr_hints = (tkt_TirArrHint *)calloc(facts.narr_hints, sizeof(tkt_TirArrHint));
        if (m->arr_hints) {
            for (i = 0; i < facts.narr_hints; i++) {
                int16_t oc = facts.arr_hints[i].class_idx;
                if (tkt_packed_is_scalar(oc)) {
                    m->arr_hints[m->narr_hints].line = facts.arr_hints[i].line;
                    m->arr_hints[m->narr_hints].struct_id = oc;
                    m->narr_hints++;
                } else if (old_to_new && oc >= 0 && (uint32_t)oc < facts.nclasses && old_to_new[oc] >= 0 &&
                           old_to_new[oc] < TKT_TIR_MAX_FLAT) {
                    m->arr_hints[m->narr_hints].line = facts.arr_hints[i].line;
                    m->arr_hints[m->narr_hints].struct_id = old_to_new[oc];
                    m->narr_hints++;
                }
            }
        }
    }

    /* 4. Match per-function type, struct/array, and effect facts to TIR prototypes. */
    for (pi = 0; pi < m->nprotos; pi++) {
        tkt_TirProto *p = &m->protos[pi];
        const char *pnm = p->name_str ? m->strings[p->name_str - 1].data : NULL;
        const tkt_AotFnFact *best = NULL;
        uint32_t matches = 0;

        if (p->id == m->main_proto || p->linedefined == 0)
            continue;

        /* First pass: exact (line, nparams, name) match. */
        for (fi = 0; fi < facts.nfns; fi++) {
            const tkt_AotFnFact *ff = &facts.fns[fi];
            if (ff->linedefined != p->linedefined || ff->nparams != p->nparams)
                continue;
            if (pnm && ff->name && proto_name_matches(pnm, ff->name)) {
                best = ff;
                matches = 1;
                break;
            }
        }
        /* Second pass: unique (line, nparams) match for closures / unnamed funcs. */
        if (!best) {
            for (fi = 0; fi < facts.nfns; fi++) {
                const tkt_AotFnFact *ff = &facts.fns[fi];
                if (ff->linedefined == p->linedefined && ff->nparams == p->nparams) {
                    best = ff;
                    matches++;
                }
            }
            if (matches != 1)
                best = NULL;
        }
        if (!best)
            continue;

        for (i = 0; i < p->nparams && i < 16; i++) {
            p->param_ty[i] = best->param_types[i];
            if (tkt_packed_is_scalar(best->param_class[i])) {
                p->param_struct[i] = best->param_class[i];
            } else if (old_to_new && best->param_class[i] >= 0 && (uint32_t)best->param_class[i] < facts.nclasses) {
                int16_t nsid = old_to_new[best->param_class[i]];
                if (nsid >= TKT_TIR_MAX_FLAT) {
                    p->param_ty[i] = TKT_TIR_ANY;
                    continue;
                }
                p->param_struct[i] = nsid;
                if (p->param_ty[i] == TKT_TIR_TABLE && nsid >= 0 && (uint32_t)nsid < m->nstructs &&
                    m->structs[nsid].is_flat_class && !best->param_is_arr[i])
                    p->param_ty[i] = TKT_TIR_STRUCT;
            }
        }
        p->ret_ty = best->ret_type;
        if (tkt_packed_is_scalar(best->ret_class)) {
            p->ret_struct = best->ret_class;
        } else if (old_to_new && best->ret_class >= 0 && (uint32_t)best->ret_class < facts.nclasses) {
            int16_t nsid = old_to_new[best->ret_class];
            if (nsid >= TKT_TIR_MAX_FLAT) {
                p->ret_ty = TKT_TIR_ANY;
                nsid = -1;
            }
            p->ret_struct = nsid;
            if (p->ret_ty == TKT_TIR_TABLE && nsid >= 0 && (uint32_t)nsid < m->nstructs &&
                m->structs[nsid].is_flat_class && !best->ret_is_arr)
                p->ret_ty = TKT_TIR_STRUCT;
        }
        p->nrets = best->nrets;
        /* Class initializers (`init`) return the class type in the type checker,
           but mutate `self` in place and execute `RET b=1` (0 values) in bytecode. */
        if (p->nrets > 0 && p->ninsts > 0) {
            uint32_t ii;
            int has_ret = 0, all_void_ret = 1;
            for (ii = 0; ii < p->ninsts; ii++) {
                if (p->insts[ii].op == TKT_TIROP_RET) {
                    has_ret = 1;
                    if (p->insts[ii].b != 1) {
                        all_void_ret = 0;
                        break;
                    }
                }
            }
            if (has_ret && all_void_ret) {
                p->nrets = 0;
                p->ret_ty = TKT_TIR_NIL;
                p->ret_struct = -1;
            }
        }
        p->is_pure = best->is_pure;
        p->is_nothrow = best->is_nothrow;
        p->is_bounded = best->is_bounded;
        p->is_recursive = best->is_recursive;
        p->forbid_alloc = best->forbid_alloc;
        p->is_public = best->is_public;
        if (old_to_new && best->owner_class >= 0 && (uint32_t)best->owner_class < facts.nclasses)
            p->owner_struct = old_to_new[best->owner_class];
    }

    free(old_to_new);
    tkt_free_aot_facts(&facts);
    tkt_checkerfree(K);
}
