/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Release hardening tools (docs/toolchain/build.md, docs/internals/bytecode-format.md):
** symbol-map extraction from canonical bytecode chunks, build-profile
** generation and bytecode remapping, and ChaCha20 encryption at rest.
** Built into the tork command only, never into libtork.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../bytecode/tk_opcodes.h"
#include "../../bytecode/tk_cipher.h"
#include "tkt_tools.h"

/* ---- Canonical bytecode reader helpers. ---- */

typedef struct BcRd {
    const uint8_t *p, *end;
    int err;
} BcRd;

static uint8_t rd_u8(BcRd *r)
{
    if (r->p >= r->end) {
        r->err = 1;
        return 0;
    }
    return *r->p++;
}

static uint32_t rd_varint(BcRd *r)
{
    uint32_t v = 0;
    int shift = 0;
    for (;;) {
        uint8_t b = rd_u8(r);
        if (r->err || shift > 28) {
            r->err = 1;
            return 0;
        }
        v |= (uint32_t)(b & 0x7Fu) << shift;
        if (!(b & 0x80u))
            return v;
        shift += 7;
    }
}

static void rd_skip(BcRd *r, size_t n)
{
    if ((size_t)(r->end - r->p) < n) {
        r->err = 1;
        r->p = r->end;
        return;
    }
    r->p += n;
}

static uint32_t rd_u32(BcRd *r)
{
    uint32_t v;
    if ((size_t)(r->end - r->p) < 4) {
        r->err = 1;
        return 0;
    }
    v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) | ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
    r->p += 4;
    return v;
}

static void skip_simple_k(BcRd *r, uint32_t nstrings)
{
    uint8_t k = rd_u8(r);
    switch (k) {
    case TK_KNIL:
    case TK_KFALSE:
    case TK_KTRUE:
        break;
    case TK_KNUMBER:
    case TK_KINTEGER:
        rd_skip(r, 8);
        break;
    case TK_KVECTOR:
        rd_skip(r, 12);
        break;
    case TK_KSTRING:
        if (rd_varint(r) >= nstrings)
            r->err = 1;
        break;
    default:
        r->err = 1;
        break;
    }
}

static void skip_k(BcRd *r, uint32_t nstrings)
{
    uint8_t k;
    uint32_t n, i;
    if (r->p >= r->end) {
        r->err = 1;
        return;
    }
    k = *r->p;
    if (k == TK_KIMPORT) {
        r->p++;
        n = rd_varint(r);
        if (n == 0 || n > TK_MAXIMPORT) {
            r->err = 1;
            return;
        }
        for (i = 0; i < n && !r->err; i++)
            if (rd_varint(r) >= nstrings)
                r->err = 1;
    } else if (k == TK_KTEMPLATE) {
        r->p++;
        n = rd_varint(r);
        for (i = 0; i < n && !r->err; i++) {
            if (rd_varint(r) >= nstrings)
                r->err = 1;
            skip_simple_k(r, nstrings);
        }
    } else if (k == TK_KJUMPS) {
        r->p++;
        n = rd_varint(r);
        for (i = 0; i < n && !r->err; i++) {
            skip_simple_k(r, nstrings);
            (void)rd_varint(r);
        }
    } else {
        skip_simple_k(r, nstrings);
    }
}

/* ---- Symbol map extraction. ---- */

static const uint8_t canon_oplen[TK_NOPCODES] = {
#define TK_OPLEN(name, words) words,
    TK_OPCODES(TK_OPLEN)
#undef TK_OPLEN
};

int tkt_symmap_extract(const char *bc, size_t size, tkt_SymProtoCb cb, void *ud)
{
    BcRd r;
    uint32_t nstrings, nprotos, i;
    char **strs = NULL;
    int ok = 0;
    if (bc == NULL || size < 6 || memcmp(bc, "TORK", 4) != 0)
        return 0;
    r.p = (const uint8_t *)bc + 4;
    r.end = (const uint8_t *)bc + size;
    r.err = 0;
    if (rd_u8(&r) != TK_BCVERSION)
        return 0;
    (void)rd_u8(&r); /* flags */
    nstrings = rd_varint(&r);
    if (r.err || nstrings > size)
        return 0;
    if (nstrings > 0) {
        strs = (char **)calloc(nstrings, sizeof(char *));
        if (strs == NULL)
            return 0;
    }
    for (i = 0; i < nstrings && !r.err; i++) {
        uint32_t len = rd_varint(&r);
        if (r.err || (size_t)(r.end - r.p) < len) {
            r.err = 1;
            break;
        }
        strs[i] = (char *)malloc((size_t)len + 1);
        if (strs[i] == NULL) {
            r.err = 1;
            break;
        }
        if (len)
            memcpy(strs[i], r.p, len);
        strs[i][len] = 0;
        r.p += len;
    }
    nprotos = rd_varint(&r);
    if (r.err || nprotos == 0 || nprotos > size)
        goto done;
    for (i = 0; i < nprotos && !r.err; i++) {
        uint8_t flags, nupvals;
        uint32_t ncode, nk, nchild, nameidx, linedef, nlineinfo, j;
        uint32_t *code = NULL, *pcs = NULL, *lines = NULL, npairs = 0;
        const uint8_t *lp, *lend;
        (void)rd_u8(&r); /* maxregs */
        (void)rd_u8(&r); /* nparams */
        flags = rd_u8(&r);
        nupvals = rd_u8(&r);
        rd_skip(&r, 2u * (size_t)nupvals);
        ncode = rd_varint(&r);
        if (r.err || ncode == 0 || ncode > (uint32_t)(r.end - r.p) / 4u) {
            r.err = 1;
            break;
        }
        code = (uint32_t *)malloc((size_t)ncode * sizeof(uint32_t));
        if (code == NULL) {
            r.err = 1;
            break;
        }
        for (j = 0; j < ncode; j++)
            code[j] = rd_u32(&r);
        nk = rd_varint(&r);
        for (j = 0; j < nk && !r.err; j++)
            skip_k(&r, nstrings);
        nchild = rd_varint(&r);
        for (j = 0; j < nchild && !r.err; j++)
            (void)rd_varint(&r);
        if (flags & TK_PF_LABELS) {
            uint32_t nsites = rd_varint(&r), s;
            for (s = 0; s < nsites && !r.err; s++) {
                uint32_t v, m;
                (void)rd_varint(&r); /* pc delta */
                v = rd_varint(&r);
                m = v >> 1;
                for (j = 0; j < m && !r.err; j++)
                    (void)rd_varint(&r);
            }
        }
        nameidx = rd_varint(&r);
        linedef = rd_varint(&r);
        nlineinfo = rd_varint(&r);
        if (r.err || nameidx > nstrings || (size_t)(r.end - r.p) < nlineinfo) {
            free(code);
            r.err = 1;
            break;
        }
        lp = r.p;
        lend = r.p + nlineinfo;
        r.p += nlineinfo;
        if (flags & TK_PF_DEBUG) {
            uint32_t nloc = rd_varint(&r), nup;
            for (j = 0; j < 4u * nloc && !r.err; j++)
                (void)rd_varint(&r);
            nup = rd_varint(&r);
            for (j = 0; j < nup && !r.err; j++)
                (void)rd_varint(&r);
        }
        if (!r.err && nlineinfo > 0) {
            uint32_t pc = 0, cur = linedef, prev = 0;
            pcs = (uint32_t *)malloc((size_t)ncode * sizeof(uint32_t));
            lines = (uint32_t *)malloc((size_t)ncode * sizeof(uint32_t));
            if (pcs == NULL || lines == NULL) {
                free(code);
                free(pcs);
                free(lines);
                r.err = 1;
                break;
            }
            while (pc < ncode && lp < lend) {
                uint32_t z = *lp++;
                uint32_t op = (uint32_t)TK_OP(code[pc]);
                if (z == 0xFFu) {
                    uint32_t v = 0;
                    int sh = 0;
                    for (;;) {
                        uint8_t b;
                        if (lp >= lend || sh > 28) {
                            r.err = 1;
                            break;
                        }
                        b = *lp++;
                        v |= (uint32_t)(b & 0x7Fu) << sh;
                        if (!(b & 0x80u))
                            break;
                        sh += 7;
                    }
                    z = v;
                }
                cur = (uint32_t)((int32_t)cur + (int32_t)((z >> 1) ^ (0u - (z & 1u))));
                if (npairs == 0 || cur != prev) {
                    pcs[npairs] = pc;
                    lines[npairs] = cur;
                    npairs++;
                    prev = cur;
                }
                pc += op < TK_NOPCODES ? canon_oplen[op] : 1u;
            }
        }
        if (!r.err && cb)
            cb(ud, i, nameidx ? strs[nameidx - 1] : NULL, linedef, pcs, lines, npairs);
        free(code);
        free(pcs);
        free(lines);
    }
    if (!r.err) {
        (void)rd_varint(&r); /* main index */
        ok = !r.err && r.p == r.end;
    }
done:
    if (strs) {
        for (i = 0; i < nstrings; i++)
            free(strs[i]);
        free(strs);
    }
    return ok;
}

/* ---- Build-profile diversification and ChaCha20 encryption (M2 + M3). ---- */

typedef struct OutBuf {
    uint8_t *p;
    size_t n, cap;
    int oom;
} OutBuf;

static void ob_put(OutBuf *b, const void *data, size_t len)
{
    if (b->oom || len == 0)
        return;
    if (b->n + len > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        uint8_t *np;
        while (cap < b->n + len)
            cap *= 2;
        np = (uint8_t *)realloc(b->p, cap);
        if (np == NULL) {
            b->oom = 1;
            return;
        }
        b->p = np;
        b->cap = cap;
    }
    memcpy(b->p + b->n, data, len);
    b->n += len;
}

static void ob_u8(OutBuf *b, uint8_t v)
{
    ob_put(b, &v, 1);
}

static void ob_u32(OutBuf *b, uint32_t v)
{
    uint8_t x[4];
    x[0] = (uint8_t)v;
    x[1] = (uint8_t)(v >> 8);
    x[2] = (uint8_t)(v >> 16);
    x[3] = (uint8_t)(v >> 24);
    ob_put(b, x, 4);
}

static void ob_varint(OutBuf *b, uint32_t v)
{
    uint8_t x[5];
    size_t n = 0;
    do {
        x[n++] = (uint8_t)((v & 0x7Fu) | (v >= 0x80u ? 0x80u : 0u));
        v >>= 7;
    } while (v);
    ob_put(b, x, n);
}

static uint64_t splitmix64(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static void shuffle_u8(uint64_t *st, uint8_t *a, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        a[i] = (uint8_t)i;
    for (i = n; i > 1; i--) {
        size_t j = (size_t)(splitmix64(st) % i);
        uint8_t t = a[i - 1];
        a[i - 1] = a[j];
        a[j] = t;
    }
}

void tkt_profile_init(tkt_Profile *p, uint64_t seed)
{
    uint64_t st = seed ? seed : 0x544F524B50524F46ULL;
    size_t i;
    memset(p, 0, sizeof *p);
    p->seed = st;
    /* Magic bytes: avoid leading 0 (failed-compile marker) and default TORK/TKBN. */
    do {
        uint64_t m = splitmix64(&st);
        p->bc_magic[0] = (uint8_t)(0x80u | ((m >> 0) & 0x7Fu));
        p->bc_magic[1] = (uint8_t)(m >> 8);
        p->bc_magic[2] = (uint8_t)(m >> 16);
        p->bc_magic[3] = (uint8_t)(m >> 24);
        p->bn_magic[0] = (uint8_t)(0x80u | ((m >> 32) & 0x7Fu));
        p->bn_magic[1] = (uint8_t)(m >> 40);
        p->bn_magic[2] = (uint8_t)(m >> 48);
        p->bn_magic[3] = (uint8_t)(m >> 56);
    } while (memcmp(p->bc_magic, p->bn_magic, 4) == 0);
    p->fp = (uint8_t)(1u + (splitmix64(&st) % 255u));
    p->word0_layout = (uint8_t)(splitmix64(&st) & 3u);
    shuffle_u8(&st, p->op_inv, (size_t)TK_NOPCODES);
    for (i = 0; i < (size_t)TK_NOPCODES; i++)
        p->op_map[p->op_inv[i]] = (uint8_t)i;
    shuffle_u8(&st, p->k_inv, (size_t)TK_NKTAGS);
    for (i = 0; i < (size_t)TK_NKTAGS; i++)
        p->k_map[p->k_inv[i]] = (uint8_t)i;
    shuffle_u8(&st, p->bi_inv, (size_t)TK_NBUILTINS);
    for (i = 0; i < (size_t)TK_NBUILTINS; i++)
        p->bi_map[p->bi_inv[i]] = (uint8_t)i;
    {
        uint32_t acc = (uint32_t)p->fp * 0x9E3779B1u + 0x85EBCA77u;
        for (i = 0; i < 8; i++) {
            uint32_t kw = (uint32_t)splitmix64(&st);
            uint32_t kb = (uint32_t)splitmix64(&st);
            uint32_t t = kb + acc;
            uint32_t rot = (uint32_t)((i * 5 + 3) & 31);
            uint32_t r = (t << rot) | (t >> (32 - rot));
            p->key_a[i] = kw ^ r;
            p->key_b[i] = kb;
            acc = acc * 0x27D4EB2Du + 0x165667B1u;
            tki_cc_st32(p->key + 4 * i, kw);
        }
    }
    p->nonce_seq = 1;
}

static const struct { const char *name; int words; } canon_ops[TK_NOPCODES] = {
#define TK_OPMETA(name, words) { #name, words },
    TK_OPCODES(TK_OPMETA)
#undef TK_OPMETA
};

static const char *const canon_ktags[TK_NKTAGS] = {
#define TK_KNAME(name) #name,
    TK_KTAGS(TK_KNAME)
#undef TK_KNAME
};

static const struct { const char *id, *lib, *name; } canon_bis[TK_NBUILTINS] = {
#define TK_BIMETA(id, lib, name) { #id, lib, name },
    TK_BUILTINS(TK_BIMETA)
#undef TK_BIMETA
};

static void hprintf(tkt_Write out, void *ud, const char *s)
{
    out(ud, s, strlen(s));
}

void tkt_profile_header(const tkt_Profile *p, int encrypt, tkt_Write out, void *ud)
{
    char line[1024];
    size_t i;
    snprintf(line, sizeof line,
             "/* Generated by tork build --profile (seed 0x%016llx). Do not edit. */\n"
             "#ifndef TORK_GENERATED_PROFILE_H\n"
             "#define TORK_GENERATED_PROFILE_H\n\n"
             "#define TORK_BC_MAGIC0 0x%02Xu\n"
             "#define TORK_BC_MAGIC1 0x%02Xu\n"
             "#define TORK_BC_MAGIC2 0x%02Xu\n"
             "#define TORK_BC_MAGIC3 0x%02Xu\n"
             "#define TORK_BN_MAGIC0 0x%02Xu\n"
             "#define TORK_BN_MAGIC1 0x%02Xu\n"
             "#define TORK_BN_MAGIC2 0x%02Xu\n"
             "#define TORK_BN_MAGIC3 0x%02Xu\n"
             "#define TORK_PROFILE_FP %uu\n"
             "#define TORK_WORD0_LAYOUT %u\n\n",
             (unsigned long long)p->seed,
             p->bc_magic[0], p->bc_magic[1], p->bc_magic[2], p->bc_magic[3],
             p->bn_magic[0], p->bn_magic[1], p->bn_magic[2], p->bn_magic[3],
             (unsigned)p->fp, (unsigned)p->word0_layout);
    hprintf(out, ud, line);
    if (encrypt) {
        hprintf(out, ud, "#define TORK_PROFILE_HAS_KEY 1\n#define TORK_PROFILE_KEY_A ");
        for (i = 0; i < 8; i++) {
            snprintf(line, sizeof line, "%s0x%08Xu", i ? ", " : "", (unsigned)p->key_a[i]);
            hprintf(out, ud, line);
        }
        hprintf(out, ud, "\n#define TORK_PROFILE_KEY_B ");
        for (i = 0; i < 8; i++) {
            snprintf(line, sizeof line, "%s0x%08Xu", i ? ", " : "", (unsigned)p->key_b[i]);
            hprintf(out, ud, line);
        }
        hprintf(out, ud, "\n\n");
    }
    hprintf(out, ud, "#define TK_OPCODES(X)");
    for (i = 0; i < (size_t)TK_NOPCODES; i++) {
        uint8_t c = p->op_inv[i];
        snprintf(line, sizeof line, " \\\n    X(%s, %d)", canon_ops[c].name, canon_ops[c].words);
        hprintf(out, ud, line);
    }
    hprintf(out, ud, "\n\n#define TK_KTAGS(X)");
    for (i = 0; i < (size_t)TK_NKTAGS; i++) {
        uint8_t c = p->k_inv[i];
        snprintf(line, sizeof line, " \\\n    X(%s)", canon_ktags[c]);
        hprintf(out, ud, line);
    }
    hprintf(out, ud, "\n\n#define TK_BUILTINS(X)");
    for (i = 0; i < (size_t)TK_NBUILTINS; i++) {
        uint8_t c = p->bi_inv[i];
        snprintf(line, sizeof line, " \\\n    X(%s, \"%s\", \"%s\")",
                 canon_bis[c].id, canon_bis[c].lib, canon_bis[c].name);
        hprintf(out, ud, line);
    }
    hprintf(out, ud, "\n\n#endif\n");
}

enum { OPF_ABC, OPF_AD, OPF_E };

static int canon_op_fmt(uint8_t op)
{
    switch (op) {
    case TK_OP_JMP:
    case TK_OP_LOOP:
    case TK_OP_COVERAGE:
        return OPF_E;
    case TK_OP_KNUM:
    case TK_OP_KCONST:
    case TK_OP_GPATH:
    case TK_OP_TCLONE:
    case TK_OP_TCLONER:
    case TK_OP_JT:
    case TK_OP_JF:
    case TK_OP_JNIL:
    case TK_OP_JNNIL:
    case TK_OP_JTABLE:
    case TK_OP_NFORPREP:
    case TK_OP_NFORLOOP:
    case TK_OP_RFORPREP:
    case TK_OP_RFORLOOP:
    case TK_OP_RFORLOOPX:
    case TK_OP_AFORPREP:
    case TK_OP_AFORLOOP:
    case TK_OP_GFORPREP:
    case TK_OP_GFORLOOP:
    case TK_OP_CLOSURE:
    case TK_OP_TRY:
        return OPF_AD;
    default:
        return OPF_ABC;
    }
}

static uint32_t encode_word0(uint8_t layout, int fmt, uint8_t newop, uint32_t w)
{
    if (fmt == OPF_E) {
        int32_t e = TK_E(w);
        if (layout == 0 || layout == 1)
            return (uint32_t)newop | ((uint32_t)e << 8);
        return ((uint32_t)newop << 24) | ((uint32_t)e & 0x00FFFFFFu);
    }
    if (fmt == OPF_AD) {
        uint32_t a = (uint32_t)TK_A(w);
        uint32_t d = (uint32_t)TK_D(w);
        if (layout == 0 || layout == 1)
            return (uint32_t)newop | (a << 8) | (d << 16);
        return ((uint32_t)newop << 24) | a | (d << 8);
    }
    {
        uint32_t a = (uint32_t)TK_A(w);
        uint32_t b = (uint32_t)TK_B(w);
        uint32_t c = (uint32_t)TK_C(w);
        switch (layout) {
        case 0: return (uint32_t)newop | (a << 8) | (b << 16) | (c << 24);
        case 1: return (uint32_t)newop | (a << 8) | (c << 16) | (b << 24);
        case 2: return ((uint32_t)newop << 24) | a | (b << 8) | (c << 16);
        default: return ((uint32_t)newop << 24) | a | (c << 8) | (b << 16);
        }
    }
}

static void next_nonce(tkt_Profile *p, uint8_t nonce[12])
{
    uint64_t s = p->seed ^ (p->nonce_seq++ * 0x9E3779B97F4A7C15ULL);
    uint64_t a = splitmix64(&s);
    uint64_t b = splitmix64(&s);
    tki_cc_st32(nonce + 0, (uint32_t)a);
    tki_cc_st32(nonce + 4, (uint32_t)(a >> 32));
    tki_cc_st32(nonce + 8, (uint32_t)b);
}

static void remap_simple_k(const tkt_Profile *p, BcRd *r, OutBuf *o, uint32_t nstrings)
{
    uint8_t k = rd_u8(r);
    if (r->err || k >= TK_NKTAGS) {
        r->err = 1;
        return;
    }
    ob_u8(o, p->k_map[k]);
    switch (k) {
    case TK_KNIL:
    case TK_KFALSE:
    case TK_KTRUE:
        break;
    case TK_KNUMBER:
    case TK_KINTEGER:
        if ((size_t)(r->end - r->p) < 8) { r->err = 1; return; }
        ob_put(o, r->p, 8);
        r->p += 8;
        break;
    case TK_KVECTOR:
        if ((size_t)(r->end - r->p) < 12) { r->err = 1; return; }
        ob_put(o, r->p, 12);
        r->p += 12;
        break;
    case TK_KSTRING: {
        uint32_t idx = rd_varint(r);
        if (idx >= nstrings) { r->err = 1; return; }
        ob_varint(o, idx);
        break;
    }
    default:
        r->err = 1;
        break;
    }
}

static void remap_k(const tkt_Profile *p, BcRd *r, OutBuf *o, uint32_t nstrings)
{
    uint8_t k;
    uint32_t n, i;
    if (r->p >= r->end) {
        r->err = 1;
        return;
    }
    k = *r->p;
    if (k == TK_KIMPORT) {
        r->p++;
        ob_u8(o, p->k_map[k]);
        n = rd_varint(r);
        if (n == 0 || n > TK_MAXIMPORT) { r->err = 1; return; }
        ob_varint(o, n);
        for (i = 0; i < n && !r->err; i++) {
            uint32_t idx = rd_varint(r);
            if (idx >= nstrings) { r->err = 1; return; }
            ob_varint(o, idx);
        }
    } else if (k == TK_KTEMPLATE) {
        r->p++;
        ob_u8(o, p->k_map[k]);
        n = rd_varint(r);
        ob_varint(o, n);
        for (i = 0; i < n && !r->err; i++) {
            uint32_t idx = rd_varint(r);
            if (idx >= nstrings) { r->err = 1; return; }
            ob_varint(o, idx);
            remap_simple_k(p, r, o, nstrings);
        }
    } else if (k == TK_KJUMPS) {
        r->p++;
        ob_u8(o, p->k_map[k]);
        n = rd_varint(r);
        ob_varint(o, n);
        for (i = 0; i < n && !r->err; i++) {
            remap_simple_k(p, r, o, nstrings);
            ob_varint(o, rd_varint(r));
        }
    } else {
        remap_simple_k(p, r, o, nstrings);
    }
}

char *tkt_profile_remap_chunk(tkt_Profile *p, const char *bc, size_t size, int encrypt, size_t *outsize)
{
    BcRd r;
    OutBuf o;
    tki_ChaCha cc;
    uint8_t orig_flags, new_flags, nonce[12];
    uint32_t nstrings, nprotos, i;
    size_t body_off;
    *outsize = 0;
    if (bc == NULL || size < 6 || memcmp(bc, "TORK", 4) != 0)
        return NULL;
    memset(&o, 0, sizeof o);
    r.p = (const uint8_t *)bc + 4;
    r.end = (const uint8_t *)bc + size;
    r.err = 0;
    if (rd_u8(&r) != TK_BCVERSION)
        return NULL;
    orig_flags = rd_u8(&r);
    new_flags = (uint8_t)((orig_flags & TK_BF_STRIPPED) | TK_BF_PROFILED | (encrypt ? TK_BF_ENCRYPTED : 0));
    ob_put(&o, p->bc_magic, 4);
    ob_u8(&o, TK_BCVERSION);
    ob_u8(&o, new_flags);
    ob_u8(&o, p->fp);
    if (encrypt) {
        next_nonce(p, nonce);
        ob_put(&o, nonce, 12);
        tki_chacha_init(&cc, p->key, nonce, 0);
    }
    body_off = o.n;
    nstrings = rd_varint(&r);
    if (r.err)
        goto fail;
    ob_varint(&o, nstrings);
    for (i = 0; i < nstrings && !r.err && !o.oom; i++) {
        uint32_t len = rd_varint(&r);
        if (r.err || (size_t)(r.end - r.p) < len) {
            r.err = 1;
            break;
        }
        ob_varint(&o, len);
        ob_put(&o, r.p, len);
        r.p += len;
    }
    nprotos = rd_varint(&r);
    if (r.err || o.oom)
        goto fail;
    ob_varint(&o, nprotos);
    for (i = 0; i < nprotos && !r.err && !o.oom; i++) {
        uint8_t maxregs = rd_u8(&r), nparams = rd_u8(&r), pflags = rd_u8(&r), nupvals = rd_u8(&r);
        uint32_t ncode, nk, nchild, nameidx, linedef, nlineinfo, j;
        ob_u8(&o, maxregs);
        ob_u8(&o, nparams);
        ob_u8(&o, pflags);
        ob_u8(&o, nupvals);
        if ((size_t)(r.end - r.p) < 2u * (size_t)nupvals) { r.err = 1; break; }
        ob_put(&o, r.p, 2u * (size_t)nupvals);
        r.p += 2u * (size_t)nupvals;
        ncode = rd_varint(&r);
        if (r.err || ncode == 0 || ncode > (uint32_t)(r.end - r.p) / 4u) { r.err = 1; break; }
        ob_varint(&o, ncode);
        {
            j = 0;
            while (j < ncode && !r.err && !o.oom) {
                uint32_t w0 = rd_u32(&r);
                uint8_t cop = (uint8_t)TK_OP(w0);
                uint8_t nop;
                int words, fmt;
                if (cop >= TK_NOPCODES) { r.err = 1; break; }
                words = canon_ops[cop].words;
                fmt = canon_op_fmt(cop);
                nop = p->op_map[cop];
                ob_u32(&o, encode_word0(p->word0_layout, fmt, nop, w0));
                j++;
                if (words == 2) {
                    uint32_t w1;
                    if (j >= ncode) { r.err = 1; break; }
                    w1 = rd_u32(&r);
                    if (cop == TK_OP_BUILTIN) {
                        uint32_t bid = TK_BIID(w1);
                        if (bid >= TK_NBUILTINS) { r.err = 1; break; }
                        w1 = (w1 & TK_BIANY) | (uint32_t)p->bi_map[bid];
                    }
                    ob_u32(&o, w1);
                    j++;
                }
            }
        }
        nk = rd_varint(&r);
        ob_varint(&o, nk);
        for (j = 0; j < nk && !r.err && !o.oom; j++)
            remap_k(p, &r, &o, nstrings);
        nchild = rd_varint(&r);
        ob_varint(&o, nchild);
        for (j = 0; j < nchild && !r.err && !o.oom; j++)
            ob_varint(&o, rd_varint(&r));
        if (pflags & TK_PF_LABELS) {
            uint32_t nsites = rd_varint(&r), s;
            ob_varint(&o, nsites);
            for (s = 0; s < nsites && !r.err && !o.oom; s++) {
                uint32_t d = rd_varint(&r), v = rd_varint(&r), m = v >> 1;
                ob_varint(&o, d);
                ob_varint(&o, v);
                for (j = 0; j < m && !r.err && !o.oom; j++)
                    ob_varint(&o, rd_varint(&r));
            }
        }
        nameidx = rd_varint(&r);
        linedef = rd_varint(&r);
        nlineinfo = rd_varint(&r);
        if (r.err || (size_t)(r.end - r.p) < nlineinfo) { r.err = 1; break; }
        ob_varint(&o, nameidx);
        ob_varint(&o, linedef);
        ob_varint(&o, nlineinfo);
        ob_put(&o, r.p, nlineinfo);
        r.p += nlineinfo;
        if (pflags & TK_PF_DEBUG) {
            uint32_t nloc = rd_varint(&r), nup;
            ob_varint(&o, nloc);
            for (j = 0; j < 4u * nloc && !r.err && !o.oom; j++)
                ob_varint(&o, rd_varint(&r));
            nup = rd_varint(&r);
            ob_varint(&o, nup);
            for (j = 0; j < nup && !r.err && !o.oom; j++)
                ob_varint(&o, rd_varint(&r));
        }
    }
    if (r.err || o.oom)
        goto fail;
    ob_varint(&o, rd_varint(&r)); /* main */
    if (r.err || o.oom || r.p != r.end)
        goto fail;
    if (encrypt && o.n > body_off)
        tki_chacha_xor(&cc, o.p + body_off, o.p + body_off, o.n - body_off);
    *outsize = o.n;
    return (char *)o.p;
fail:
    free(o.p);
    return NULL;
}

static void ob_enc(OutBuf *o, tki_ChaCha *cc, int encrypt, const void *data, size_t len)
{
    size_t off = o->n;
    ob_put(o, data, len);
    if (encrypt && !o->oom && len > 0)
        tki_chacha_xor(cc, o->p + off, (const uint8_t *)data, len);
}

static void ob_enc_u8(OutBuf *o, tki_ChaCha *cc, int encrypt, uint8_t v)
{
    ob_enc(o, cc, encrypt, &v, 1);
}

static void ob_enc_u32(OutBuf *o, tki_ChaCha *cc, int encrypt, uint32_t v)
{
    uint8_t x[4];
    x[0] = (uint8_t)v;
    x[1] = (uint8_t)(v >> 8);
    x[2] = (uint8_t)(v >> 16);
    x[3] = (uint8_t)(v >> 24);
    ob_enc(o, cc, encrypt, x, 4);
}

char *tkt_profile_harden_bundle(tkt_Profile *p, const char *bundle, size_t size, int encrypt, size_t *outsize)
{
    BcRd r;
    OutBuf o;
    tki_ChaCha cc;
    uint8_t nonce[12], bflags;
    uint32_t count, i;
    *outsize = 0;
    if (bundle == NULL || size < 9 || memcmp(bundle, "TKBN", 4) != 0 || bundle[4] != 1)
        return NULL;
    memset(&o, 0, sizeof o);
    r.p = (const uint8_t *)bundle + 5;
    r.end = (const uint8_t *)bundle + size;
    r.err = 0;
    count = rd_u32(&r);
    if (r.err)
        return NULL;
    bflags = (uint8_t)(2u | (encrypt ? 1u : 0u));
    ob_put(&o, p->bn_magic, 4);
    ob_u8(&o, 2); /* bundle v2 */
    ob_u8(&o, bflags);
    ob_u8(&o, p->fp);
    if (encrypt) {
        next_nonce(p, nonce);
        ob_put(&o, nonce, 12);
        tki_chacha_init(&cc, p->key, nonce, 0);
    }
    ob_enc_u32(&o, &cc, encrypt, count);
    for (i = 0; i < count && !r.err && !o.oom; i++) {
        uint8_t kind = rd_u8(&r);
        ob_enc_u8(&o, &cc, encrypt, kind);
        if (kind == 'f' || kind == 'F') {
            uint32_t sl = rd_u32(&r), tl;
            const uint8_t *s, *t;
            char *hc;
            size_t hsz = 0;
            if (r.err || (size_t)(r.end - r.p) < sl) { r.err = 1; break; }
            s = r.p;
            r.p += sl;
            tl = rd_u32(&r);
            if (r.err || (size_t)(r.end - r.p) < tl) { r.err = 1; break; }
            t = r.p;
            r.p += tl;
            hc = tkt_profile_remap_chunk(p, (const char *)t, tl, encrypt, &hsz);
            if (hc == NULL) { r.err = 1; break; }
            ob_enc_u32(&o, &cc, encrypt, sl);
            ob_enc(&o, &cc, encrypt, s, sl);
            ob_enc_u32(&o, &cc, encrypt, (uint32_t)hsz);
            /* Chunk payload is already independently encrypted (when encrypt != 0). */
            ob_put(&o, hc, hsz);
            free(hc);
        } else if (kind == 'l' || kind == 'L') {
            uint32_t sl = rd_u32(&r), n, j;
            if (r.err || (size_t)(r.end - r.p) < sl) { r.err = 1; break; }
            ob_enc_u32(&o, &cc, encrypt, sl);
            ob_enc(&o, &cc, encrypt, r.p, sl);
            r.p += sl;
            n = rd_u32(&r);
            ob_enc_u32(&o, &cc, encrypt, n);
            for (j = 0; j < n && !r.err && !o.oom; j++) {
                uint32_t fl = rd_u32(&r);
                if (r.err || (size_t)(r.end - r.p) < fl) { r.err = 1; break; }
                ob_enc_u32(&o, &cc, encrypt, fl);
                ob_enc(&o, &cc, encrypt, r.p, fl);
                r.p += fl;
            }
        } else if (kind == 'a') {
            uint32_t sl = rd_u32(&r), tl;
            if (r.err || (size_t)(r.end - r.p) < sl) { r.err = 1; break; }
            ob_enc_u32(&o, &cc, encrypt, sl);
            ob_enc(&o, &cc, encrypt, r.p, sl);
            r.p += sl;
            tl = rd_u32(&r);
            if (r.err || (size_t)(r.end - r.p) < tl) { r.err = 1; break; }
            ob_enc_u32(&o, &cc, encrypt, tl);
            ob_enc(&o, &cc, encrypt, r.p, tl);
            r.p += tl;
        } else if (kind == 'e') {
            uint8_t ek = rd_u8(&r);
            uint32_t el = rd_u32(&r);
            if (r.err || (size_t)(r.end - r.p) < el) { r.err = 1; break; }
            ob_enc_u8(&o, &cc, encrypt, ek);
            ob_enc_u32(&o, &cc, encrypt, el);
            ob_enc(&o, &cc, encrypt, r.p, el);
            r.p += el;
        } else {
            r.err = 1;
            break;
        }
    }
    if (r.err || o.oom || r.p != r.end) {
        free(o.p);
        return NULL;
    }
    *outsize = o.n;
    return (char *)o.p;
}

