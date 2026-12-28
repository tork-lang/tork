/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Auto-generated self-contained C99/C11 host header (--emit-header).
** Emits typedef struct definitions with C11 _Static_assert(sizeof/offsetof)
** layout verification for every `public struct`, module loader
** declarations, and direct typed C entrypoints for `public func`s.
*/
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork2c.h"

static void hf(Buf *b, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;
    int n;
    if (b->failed)
        return;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) {
        b->failed = 1;
        return;
    }
    if ((size_t)n < sizeof tmp) {
        buf_add(b, tmp, (size_t)n);
    } else {
        char *heap = (char *)malloc((size_t)n + 1);
        if (!heap) {
            b->failed = 1;
            return;
        }
        va_start(ap, fmt);
        vsnprintf(heap, (size_t)n + 1, fmt, ap);
        va_end(ap);
        buf_add(b, heap, (size_t)n);
        free(heap);
    }
}

static void emit_ident(Buf *b, const char *s, size_t len)
{
    size_t i;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        char out = (isalnum(c) || c == '_') ? (char)c : '_';
        buf_add(b, &out, 1);
    }
}

static void emit_guard_name(Buf *b, const char *path)
{
    const char *base = path ? strrchr(path, '/') : NULL;
    const char *s = base ? base + 1 : (path ? path : "tork_aot");
    size_t i, n = strlen(s);
    hf(b, "TORK_AOT_HEADER_");
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char out = isalnum(c) ? (char)toupper(c) : '_';
        buf_add(b, &out, 1);
    }
    hf(b, "_H");
}

static int is_c_scalar(uint8_t ty)
{
    return ty == TKT_TIR_DOUBLE || ty == TKT_TIR_INT || ty == TKT_TIR_BOOL || ty == TKT_TIR_VECTOR;
}

static void emit_hdr_c_type(Buf *b, const tkt_TirModule *m, uint8_t ty, int16_t sid, int as_ptr)
{
    switch (ty) {
    case TKT_TIR_DOUBLE: hf(b, "double"); break;
    case TKT_TIR_INT:    hf(b, "int64_t"); break;
    case TKT_TIR_BOOL:   hf(b, "int"); break;
    case TKT_TIR_VECTOR: hf(b, "tka_Vec3"); break;
    case TKT_TIR_PACKED_ARRAY: hf(b, "tka_PackedArr *"); break;
    case TKT_TIR_STRUCT:
        if (sid >= 0 && (uint32_t)sid < m->nstructs && m->structs[sid].name) {
            hf(b, "tork_");
            emit_ident(b, m->structs[sid].name, strlen(m->structs[sid].name));
            if (as_ptr)
                hf(b, " *");
        } else {
            hf(b, "void *");
        }
        break;
    default:
        hf(b, "void");
        break;
    }
}

/* Whether p gets a C function of its own, in the library and in its header. */
int aot_proto_is_c_exportable(const tkt_TirModule *m, const tkt_TirProto *p)
{
    uint32_t k;
    if (!p->is_public || !p->has_fast_abi || p->owner_struct >= 0 || p->name_str == 0 ||
        p->nfast_uvs > 0 || p->fast_uses_gc_roots)
        return 0;
    /* tork_<mod>_load is the module's loader */
    if (m->strings[p->name_str - 1].len == 4 && memcmp(m->strings[p->name_str - 1].data, "load", 4) == 0)
        return 0;
    if (p->nrets > 1)
        return 0;
    if (p->nrets == 1) {
        if (is_c_scalar(p->ret_ty)) {
            /* ok */
        } else if (p->ret_ty == TKT_TIR_STRUCT && p->ret_struct >= 0 &&
                   (uint32_t)p->ret_struct < m->nstructs &&
                   m->structs[p->ret_struct].is_value && m->structs[p->ret_struct].is_public) {
            /* ok */
        } else {
            return 0;
        }
    }
    for (k = 0; k < p->nparams; k++) {
        uint8_t pt = p->param_ty[k];
        if (is_c_scalar(pt) || pt == TKT_TIR_PACKED_ARRAY) {
            /* ok */
        } else if (pt == TKT_TIR_STRUCT && p->param_struct[k] >= 0 &&
                   (uint32_t)p->param_struct[k] < m->nstructs &&
                   m->structs[p->param_struct[k]].is_value && m->structs[p->param_struct[k]].is_public) {
            /* ok */
        } else {
            return 0;
        }
    }
    return 1;
}

typedef struct HdrStruct {
    const tkt_TirModule *m;
    const tkt_TirStruct *st;
} HdrStruct;

typedef struct HdrStructs {
    HdrStruct *v;
    uint32_t n, cap;
} HdrStructs;

static int same_layout(const tkt_TirModule *ma, const tkt_TirStruct *a, const tkt_TirModule *mb, const tkt_TirStruct *b)
{
    uint32_t i;
    if (a->nfields != b->nfields || a->c_size != b->c_size)
        return 0;
    for (i = 0; i < a->nfields; i++) {
        const tkt_TirStructField *x = &a->fields[i], *y = &b->fields[i];
        if (strcmp(x->name, y->name) != 0 || x->ty != y->ty || x->c_offset != y->c_offset)
            return 0;
        if (x->ty == TKT_TIR_STRUCT && !same_layout(ma, &ma->structs[x->nested_sid], mb, &mb->structs[y->nested_sid]))
            return 0;
    }
    return 1;
}

/* Emits the layout of st, after those of the structs inside it. */
static int emit_struct(Buf *b, HdrStructs *seen, const tkt_TirModule *m, const tkt_TirStruct *st)
{
    uint32_t fi;
    for (fi = 0; fi < seen->n; fi++) {
        if (strcmp(seen->v[fi].st->name, st->name) != 0)
            continue;
        if (same_layout(seen->v[fi].m, seen->v[fi].st, m, st))
            return 1;
        fprintf(stderr, "tork build --aot: two structs named '%s' with different fields cannot share a C header\n",
                st->name);
        return 0;
    }
    if (seen->n == seen->cap) {
        uint32_t nc = seen->cap ? seen->cap * 2 : 16;
        HdrStruct *nv = (HdrStruct *)realloc(seen->v, (size_t)nc * sizeof *nv);
        if (!nv)
            return 0;
        seen->v = nv;
        seen->cap = nc;
    }
    seen->v[seen->n].m = m;
    seen->v[seen->n++].st = st;
    for (fi = 0; fi < st->nfields; fi++) {
        const tkt_TirStructField *fld = &st->fields[fi];
        if (fld->ty == TKT_TIR_STRUCT && fld->nested_sid >= 0 && (uint32_t)fld->nested_sid < m->nstructs &&
            m->structs[fld->nested_sid].name && !emit_struct(b, seen, m, &m->structs[fld->nested_sid]))
            return 0;
    }
    hf(b, "typedef struct tork_");
    emit_ident(b, st->name, strlen(st->name));
    hf(b, " {\n");
    if (st->nfields == 0) {
        hf(b, "    int _empty;\n");
    } else {
        for (fi = 0; fi < st->nfields; fi++) {
            const tkt_TirStructField *fld = &st->fields[fi];
            hf(b, "    ");
            emit_hdr_c_type(b, m, fld->ty, fld->nested_sid, 0);
            hf(b, " ");
            emit_ident(b, fld->name, strlen(fld->name));
            hf(b, ";\n");
        }
    }
    hf(b, "} tork_");
    emit_ident(b, st->name, strlen(st->name));
    hf(b, ";\n");
    hf(b, "#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L\n");
    hf(b, "_Static_assert(sizeof(tork_");
    emit_ident(b, st->name, strlen(st->name));
    hf(b, ") == %uU, \"tork_", (unsigned)st->c_size);
    emit_ident(b, st->name, strlen(st->name));
    hf(b, " size mismatch\");\n");
    for (fi = 0; fi < st->nfields; fi++) {
        const tkt_TirStructField *fld = &st->fields[fi];
        hf(b, "_Static_assert(offsetof(tork_");
        emit_ident(b, st->name, strlen(st->name));
        hf(b, ", ");
        emit_ident(b, fld->name, strlen(fld->name));
        hf(b, ") == %uU, \"tork_", (unsigned)fld->c_offset);
        emit_ident(b, st->name, strlen(st->name));
        hf(b, ".");
        emit_ident(b, fld->name, strlen(fld->name));
        hf(b, " offset mismatch\");\n");
    }
    hf(b, "#endif\n\n");
    return 1;
}

int aot_emit_header_h(const tkt_TirModule *const *mods, const char *const *mod_syms,
                      const char *const *mod_aliases, uint32_t nmods,
                      int has_product, const char *header_path, Buf *b)
{
    HdrStructs seen = {0};
    uint32_t mi, si, pi, k;

    hf(b, "/* Generated by tork build --aot --emit-header. Do not edit. */\n");
    hf(b, "#ifndef "); emit_guard_name(b, header_path); hf(b, "\n");
    hf(b, "#define "); emit_guard_name(b, header_path); hf(b, "\n\n");
    hf(b, "#include <stddef.h>\n");
    hf(b, "#include <stdint.h>\n");
    hf(b, "#include \"tork.h\"\n");
    if (has_product)
        hf(b, "#include \"tork_host.h\"\n");
    hf(b, "\n");
    hf(b, "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n");
    hf(b, "#ifndef TKA_VEC3_DEFINED\n#define TKA_VEC3_DEFINED\n");
    hf(b, "typedef struct tka_Vec3 {\n    float x, y, z;\n} tka_Vec3;\n");
    hf(b, "#endif\n\n");
    hf(b, "typedef struct tka_PackedArr tka_PackedArr;\n\n");

    /* 1. Public value struct layouts with C11 _Static_assert checks. */
    for (mi = 0; mi < nmods; mi++) {
        const tkt_TirModule *m = mods[mi];
        if (!m)
            continue;
        for (si = 0; si < m->nstructs; si++) {
            const tkt_TirStruct *st = &m->structs[si];
            if (st->is_value && st->is_public && st->name && !emit_struct(b, &seen, m, st)) {
                free(seen.v);
                return 0;
            }
        }
    }
    free(seen.v);

    /* 2. Module loaders. */
    hf(b, "/* Module loaders (push main chunk closure onto L with given env_idx). */\n");
    for (mi = 0; mi < nmods; mi++) {
        if (mod_syms && mod_syms[mi])
            hf(b, "int %s_load(tk_State *L, int env_idx);\n", mod_syms[mi]);
        if (mod_aliases[mi][0]) {
            hf(b, "int tork_");
            emit_ident(b, mod_aliases[mi], strlen(mod_aliases[mi]));
            hf(b, "_load(tk_State *L, int env_idx);\n");
        }
    }
    hf(b, "\n");

    if (has_product)
        hf(b, "/* The whole package, for tkh_open_product (tork_host.h). */\nconst tkh_Product *tork_product_desc(void);\n\n");

    /* 3. Direct typed C entrypoints for public fast-ABI functions. */
    hf(b, "/* Direct typed C entrypoints for public fast-ABI functions. */\n");
    for (mi = 0; mi < nmods; mi++) {
        const tkt_TirModule *m = mods[mi];
        if (!m)
            continue;
        for (pi = 0; pi < m->nprotos; pi++) {
            const tkt_TirProto *p = &m->protos[pi];
            const tkt_TirString *nm;
            int first = 1;
            if (!aot_proto_is_c_exportable(m, p))
                continue;
            nm = &m->strings[p->name_str - 1];
            if (p->nrets == 1)
                emit_hdr_c_type(b, m, p->ret_ty, p->ret_struct, 0);
            else
                hf(b, "void");
            hf(b, " tork_");
            emit_ident(b, mod_aliases[mi], strlen(mod_aliases[mi]));
            hf(b, "_");
            emit_ident(b, nm->data, nm->len);
            hf(b, "(");
            if (p->fast_needs_L) {
                hf(b, "tk_State *L");
                first = 0;
            }
            for (k = 0; k < p->nparams; k++) {
                if (!first) hf(b, ", ");
                emit_hdr_c_type(b, m, p->param_ty[k], p->param_struct[k], 1);
                hf(b, " arg%u", (unsigned)k);
                first = 0;
            }
            if (first)
                hf(b, "void");
            hf(b, ");\n");
        }
    }

    hf(b, "\n#ifdef __cplusplus\n}\n#endif\n\n");
    hf(b, "#endif /* "); emit_guard_name(b, header_path); hf(b, " */\n");

    return !b->failed;
}
