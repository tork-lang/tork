/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Bytecode loader (docs/internals/bytecode-format.md). Loading is linear in the input. The
** header, version and every bound are checked; the code itself is trusted
** (docs/embedding/sandbox.md).
**
** A buffer starting with a 0 byte is a failed compile: the rest is the
** message (docs/embedding/c-api.md).
*/
#include "tk_cipher.h"
#include "tk_debug.h"
#include "tk_func.h"
#include "tk_gc.h"
#include "tk_mem.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"

/* Compact RFC 8439 ChaCha20 stream cipher (shared with tklib_require and tools). */
static uint32_t cc_ld32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

TKI_COLD void tki_chacha_init(tki_ChaCha *cc, const uint8_t key[32], const uint8_t nonce[12], uint32_t counter)
{
    /* Sigma words masked with a volatile mask so the compiler cannot constant-fold
       literal "expand 32-byte k" into .rodata. */
    static const uint32_t sig[4] = {
        0x61707865u ^ 0xA55A3CC3u, 0x3320646eu ^ 0x5AA5C33Cu,
        0x79622d32u ^ 0x5A3CC3A5u, 0x6b206574u ^ 0xA5C33C5Au
    };
    volatile uint32_t vm = 0xA55A3CC3u;
    uint32_t m = vm;
    int i;
    cc->state[0] = sig[0] ^ m;
    cc->state[1] = sig[1] ^ ~m;
    cc->state[2] = sig[2] ^ ((m << 8) | (m >> 24));
    cc->state[3] = sig[3] ^ ((~m << 8) | (~m >> 24));
    for (i = 0; i < 8; i++)
        cc->state[4 + i] = cc_ld32(key + 4 * i);
    cc->state[12] = counter;
    for (i = 0; i < 3; i++)
        cc->state[13 + i] = cc_ld32(nonce + 4 * i);
    cc->pos = 64;
}

TKI_COLD void tki_chacha_xor(tki_ChaCha *cc, uint8_t *dst, const uint8_t *src, size_t len)
{
    static const uint8_t qr[8][4] = {
        {0, 4, 8, 12}, {1, 5, 9, 13}, {2, 6, 10, 14}, {3, 7, 11, 15},
        {0, 5, 10, 15}, {1, 6, 11, 12}, {2, 7, 8, 13}, {3, 4, 9, 14}
    };
    size_t k;
    for (k = 0; k < len; k++) {
        if (cc->pos == 64) {
            uint32_t x[16];
            int i;
            for (i = 0; i < 16; i++)
                x[i] = cc->state[i];
            for (i = 0; i < 80; i++) {
                int a = qr[i & 7][0], b = qr[i & 7][1], c = qr[i & 7][2], d = qr[i & 7][3];
                x[a] += x[b]; x[d] ^= x[a]; x[d] = (x[d] << 16) | (x[d] >> 16);
                x[c] += x[d]; x[b] ^= x[c]; x[b] = (x[b] << 12) | (x[b] >> 20);
                x[a] += x[b]; x[d] ^= x[a]; x[d] = (x[d] << 8)  | (x[d] >> 24);
                x[c] += x[d]; x[b] ^= x[c]; x[b] = (x[b] << 7)  | (x[b] >> 25);
            }
            for (i = 0; i < 16; i++) {
                uint32_t v = x[i] + cc->state[i];
                cc->block[4 * i] = (uint8_t)v;
                cc->block[4 * i + 1] = (uint8_t)(v >> 8);
                cc->block[4 * i + 2] = (uint8_t)(v >> 16);
                cc->block[4 * i + 3] = (uint8_t)(v >> 24);
            }
            cc->state[12]++;
            cc->pos = 0;
        }
        dst[k] = (uint8_t)(src[k] ^ cc->block[cc->pos++]);
    }
}

TKI_COLD int tki_resolve_bckey(const uint8_t *hostkey, int hashost, uint8_t out[32])
{
    if (hashost) {
        memcpy(out, hostkey, 32);
        return 1;
    }
#ifdef TORK_PROFILE_HAS_KEY
    {
        static const uint32_t ka[8] = {TORK_PROFILE_KEY_A};
        static const uint32_t kb[8] = {TORK_PROFILE_KEY_B};
        uint32_t acc = (uint32_t)TORK_PROFILE_FP * 0x9E3779B1u + 0x85EBCA77u;
        int i;
        for (i = 0; i < 8; i++) {
            uint32_t t = (kb[i] + acc);
            uint32_t r = (t << ((i * 5 + 3) & 31)) | (t >> (32 - ((i * 5 + 3) & 31)));
            uint32_t v = ka[i] ^ r;
            acc = acc * 0x27D4EB2Du + 0x165667B1u;
            out[4 * i] = (uint8_t)v;
            out[4 * i + 1] = (uint8_t)(v >> 8);
            out[4 * i + 2] = (uint8_t)(v >> 16);
            out[4 * i + 3] = (uint8_t)(v >> 24);
        }
        return 1;
    }
#else
    (void)out;
    return 0;
#endif
}

/* Small chunks keep their string and prototype tables on the C stack, so a
   load leaves no allocator page behind for them. */
#define INLINESTRINGS 64
#define INLINEPROTOS 32

typedef struct Reader {
    const uint8_t *p, *end;
    tki_String **strings;
    uint32_t nstrings;
    tki_Proto **protos;
    uint32_t nprotos;
    uint32_t protocap;
    const char *chunkname;
    tki_String *source;
    tki_Table *env;
    tk_State *L;
    tki_Import *nextimport;  /* the record for the next import constant */
    uint8_t *nextjump;       /* where the next jump map goes */
    uint32_t nmaps, nentries; /* jump maps of the prototype being read */
    uint8_t *decbuf;
    size_t declen;
    tki_String *strbuf[INLINESTRINGS];
    tki_Proto *protobuf[INLINEPROTOS];
} Reader;

TKI_COLD static TKI_NORETURN void loaderr(Reader *r, const char *msg)
{
    tki_setstr(r->L->top, tki_newstr(r->L, msg));
    r->L->top++;
    tki_throw(r->L, TK_ERRSYNTAX);
}

TKI_COLD static TKI_NORETURN void malformed(Reader *r)
{
    loaderr(r, "malformed bytecode");
}

#define NEED(r, n) \
    do { \
        if ((size_t)((r)->end - (r)->p) < (size_t)(n)) \
            malformed(r); \
    } while (0)

TKI_NOINLINE TKI_COLD static void decryptchunk(Reader *r)
{
    uint8_t key[32];
    tki_ChaCha cc;
    size_t rem;
    if (!tki_resolve_bckey(r->L->g->bckey, r->L->g->hasbckey, key))
        malformed(r);
    NEED(r, 12);
    tki_chacha_init(&cc, key, r->p, 0);
    r->p += 12;
    rem = (size_t)(r->end - r->p);
    if (rem == 0)
        malformed(r);
    r->decbuf = (uint8_t *)tki_alloc(r->L, rem, 0);
    r->declen = rem;
    tki_chacha_xor(&cc, r->decbuf, r->p, rem);
    r->p = r->decbuf;
    r->end = r->decbuf + rem;
}

static uint8_t byte(Reader *r)
{
    NEED(r, 1);
    return *r->p++;
}

TKI_COLD static uint32_t varintslow(Reader *r)
{
    uint32_t v = 0;
    int shift = 0;
    uint8_t b;
    do {
        if (shift > 28)
            malformed(r);
        b = byte(r);
        v |= (uint32_t)(b & 0x7F) << shift;
        shift += 7;
    } while (b & 0x80);
    return v;
}

/* Most varints are one byte. */
static inline uint32_t varint(Reader *r)
{
    if (r->p < r->end && *r->p < 0x80)
        return *r->p++;
    return varintslow(r);
}

static uint64_t u64(Reader *r)
{
    uint64_t v = 0;
    int i;
    NEED(r, 8);
    for (i = 0; i < 8; i++)
        v |= (uint64_t)r->p[i] << (8 * i);
    r->p += 8;
    return v;
}

static uint32_t u32(Reader *r)
{
    uint32_t v;
    NEED(r, 4);
    v = (uint32_t)r->p[0] | (uint32_t)r->p[1] << 8 | (uint32_t)r->p[2] << 16 | (uint32_t)r->p[3] << 24;
    r->p += 4;
    return v;
}

static tki_String *string(Reader *r)
{
    uint32_t i = varint(r);
    if (i >= r->nstrings)
        malformed(r);
    return r->strings[i];
}

static void constant(Reader *r, tk_Value *v, int depth)
{
    uint8_t kind = byte(r);
    uint64_t b;
    switch (kind) {
    case TK_KNIL:
        tki_setnil(v);
        break;
    case TK_KFALSE:
        tki_setbool(v, 0);
        break;
    case TK_KTRUE:
        tki_setbool(v, 1);
        break;
    case TK_KNUMBER: {
        double d;
        b = u64(r);
        memcpy(&d, &b, 8);
        tki_setnum(v, d);
        break;
    }
    case TK_KINTEGER:
        tki_setint(v, (int64_t)u64(r));
        break;
    case TK_KVECTOR: {
        float f[3];
        uint32_t w;
        int i;
        for (i = 0; i < 3; i++) {
            w = u32(r);
            memcpy(&f[i], &w, 4);
        }
        tki_setvec(v, f[0], f[1], f[2]);
        break;
    }
    case TK_KSTRING:
        tki_setstr(v, string(r));
        break;
    case TK_KIMPORT: {
        /* Light userdata pointing to the prototype's record for it. */
        tki_Import *im;
        uint32_t n, i;
        if (depth > 0 || r->nextimport == NULL)
            malformed(r);
        n = varint(r);
        if (n == 0 || n > TK_MAXIMPORT)
            malformed(r);
        im = r->nextimport++;
        tki_setnil(&im->value);
        im->env = NULL;
        im->n = (uint8_t)n;
        im->pad = 0;
        for (i = 0; i < TK_MAXIMPORT; i++) {
            im->name[i] = i < n ? string(r) : NULL;
            im->hint[i] = 0;
        }
        tki_setlud(v, im, 0);
        break;
    }
    case TK_KTEMPLATE: {
        uint32_t n = varint(r), i;
        tki_Table *t;
        if (depth > 0 || n > (uint32_t)(r->end - r->p))
            malformed(r);
        t = tki_newtable(r->L, 0, n);
        tki_settab(v, t);
        for (i = 0; i < n; i++) {
            tki_String *key = string(r);
            tk_Value val;
            constant(r, &val, depth + 1);
            /* A nil value holds its key's node with the table itself until
               every key is in, so the node array keeps room for it. */
            if (tki_isnil(&val))
                tki_settab(&val, t);
            *tki_tsetstr(r->L, t, key) = val;
            tki_barrierobj(r->L->g, &t->h, &key->h);
            tki_barriert(r->L->g, t, &val);
        }
        for (i = 0; i < tki_nodecap(t); i++)
            if (t->nodes[i].val.tag == TKI_TTABLE && tki_tabv(&t->nodes[i].val) == t)
                tki_setnil(&t->nodes[i].val);
        /* Never written again; frozen, its nil keys outlive collections
           (tk_gc.c), so every copy keeps their room. */
        t->flags |= TKI_TF_READONLY;
        break;
    }
    case TK_KJUMPS: {
        /* A sorted map in the prototype's block (JTABLE). */
        uint32_t n = varint(r), i, j;
        tki_JumpMap *m;
        if (depth > 0 || r->nextjump == NULL)
            malformed(r);
        m = (tki_JumpMap *)(void *)r->nextjump;
        m->n = n;
        m->pad = 0;
        for (i = 0; i < n; i++) {
            tki_JumpEntry e;
            uint32_t z;
            constant(r, &e.key, depth + 1);
            z = varint(r);
            if (e.key.tag != TKI_TSTRING && (e.key.tag != TKI_TNUMBER || e.key.u.num != e.key.u.num))
                malformed(r);
            e.off = (int32_t)((z >> 1) ^ (0u - (z & 1)));
            e.hash = e.key.tag == TKI_TSTRING ? tki_strv(&e.key)->hash : 0;
            for (j = i; j > 0 && tki_jumpcmp(&e.key, e.hash, &m->e[j - 1]) < 0; j--)
                m->e[j] = m->e[j - 1];
            m->e[j] = e;
        }
        r->nextjump += TKI_JUMPMAPSIZE(n);
        tki_setlud(v, m, 0);
        break;
    }
    default:
        malformed(r);
    }
}

#define ALIGN8(n) (((n) + 7) & ~(size_t)7)

/* Skips one constant, checking its bounds. */
/* Skips a constant that holds no others, checking its bounds. */
static void skipsimple(Reader *r)
{
    switch (byte(r)) {
    case TK_KNIL: case TK_KFALSE: case TK_KTRUE:
        break;
    case TK_KNUMBER: case TK_KINTEGER:
        NEED(r, 8);
        r->p += 8;
        break;
    case TK_KVECTOR:
        NEED(r, 12);
        r->p += 12;
        break;
    case TK_KSTRING:
        (void)string(r);
        break;
    default:
        malformed(r);
    }
}

static void skipconstant(Reader *r)
{
    if (r->p < r->end && *r->p == TK_KIMPORT) {
        uint32_t n, j;
        r->p++;
        n = varint(r);
        if (n == 0 || n > TK_MAXIMPORT)
            malformed(r);
        for (j = 0; j < n; j++)
            (void)string(r);
    } else if (r->p < r->end && *r->p == TK_KTEMPLATE) {
        uint32_t n, j;
        r->p++;
        n = varint(r);
        for (j = 0; j < n; j++) {
            (void)string(r);
            skipsimple(r);
        }
    } else if (r->p < r->end && *r->p == TK_KJUMPS) {
        uint32_t n, j;
        r->p++;
        n = varint(r);
        if (n > (uint32_t)(r->end - r->p))
            malformed(r);
        for (j = 0; j < n; j++) {
            skipsimple(r);
            (void)varint(r);
        }
        r->nmaps++;
        r->nentries += n;
    } else {
        skipsimple(r);
    }
}

TKI_NOINLINE TKI_COLD static void debuglocals(Reader *r, tki_ProtoDebug *d, const tki_Proto *p, uint32_t ncode, uint32_t nloc,
                        uint32_t nup)
{
    uint32_t i;
    for (i = 0; i < nloc; i++) {
        tki_LocVar *v = &d->locvars[i];
        uint32_t name = varint(r), reg = varint(r), s = varint(r), n = varint(r);
        if (name == 0 || name > r->nstrings || reg >= p->maxregs || s > ncode || n > ncode - s)
            malformed(r);
        v->name = r->strings[name - 1];
        v->reg = reg;
        v->startpc = s;
        v->endpc = s + n;
    }
    (void)varint(r);
    for (i = 0; i < nup; i++) {
        uint32_t name = varint(r);
        if (name > r->nstrings)
            malformed(r);
        d->upnames[i] = name ? r->strings[name - 1] : NULL;
    }
}

/* What goes in the prototype's side block (tki_ProtoDebug), read and
   checked first. Debug level 2 (docs/internals/bytecode-format.md): the locals, each a name,
   register, start and length, then the names of the upvalues (none, or one
   each, 0 for none). */
TKI_NOINLINE TKI_COLD static void sideblock(Reader *r, tki_Proto *p, uint32_t ncode)
{
    uint32_t nloc = 0, nup = 0, i;
    const uint8_t *dbg = NULL, *end;
    tki_ProtoDebug *d;
    if (p->flags & TK_PF_DEBUG) {
        nloc = varint(r);
        dbg = r->p;
        if (nloc > (uint32_t)(r->end - r->p) / 4)
            malformed(r);
        for (i = 0; i < 4 * nloc; i++)
            (void)varint(r);
        nup = varint(r);
        if (nup != 0 && nup != p->nupvals)
            malformed(r);
        for (i = 0; i < nup; i++)
            (void)varint(r);
        if (nloc == 0 && nup == 0)
            dbg = NULL;
    }
    if (dbg == NULL)
        return;
    end = r->p;
    d = tki_protodebug(r->L, p, nloc, nup);
    r->p = dbg;
    debuglocals(r, d, p, ncode, nloc, nup);
    r->p = end;
}

/* The call labels (docs/internals/bytecode-format.md): checked and sized
   with c NULL, then copied into c, each call's labels as a count and, per
   argument, a length (0: none) and the bytes; the top bit of its offset is
   set when a receiver comes first. */
TKI_NOINLINE TKI_COLD static size_t addsz(Reader *r, size_t a, size_t b)
{
    if (b > (size_t)0xFFFFFFFFu || a > (size_t)0xFFFFFFFFu - b || b > SIZE_MAX - a)
        malformed(r);
    return a + b;
}

TKI_NOINLINE TKI_COLD static size_t mulsz(Reader *r, size_t a, size_t b)
{
    if (b != 0 && (a > (size_t)0xFFFFFFFFu / b || a > SIZE_MAX / b))
        malformed(r);
    return a * b;
}

TKI_NOINLINE TKI_COLD static size_t calllabels(Reader *r, tki_Calls *c, uint32_t ncode)
{
    uint32_t n = varintslow(r), i, j, pc = 0;
    size_t size;
    uint8_t *q = NULL;
    if (n > (uint32_t)(r->end - r->p))
        malformed(r);
    size = addsz(r, offsetof(tki_Calls, e), mulsz(r, n, sizeof(tki_Call)));
    if (c) {
        c->n = n;
        q = (uint8_t *)c + size;
    }
    for (i = 0; i < n; i++) {
        uint32_t d = varintslow(r), v = varintslow(r), m = v >> 1;
        if (d == 0 || d > ncode - pc || m > 255 || size > 0x7FFFFFFFu)
            malformed(r);
        pc += d;
        if (c) {
            c->e[i].pc = pc;
            c->e[i].lab = (uint32_t)size | (v & 1) << 31;
            c->e[i].callee = NULL;
            *q++ = (uint8_t)m;
        }
        size = addsz(r, size, 1);
        for (j = 0; j < m; j++) {
            uint32_t k = varintslow(r);
            const tki_String *l = k && k <= r->nstrings ? r->strings[k - 1] : NULL;
            size_t len = l ? l->len : 0;
            if (k > r->nstrings || len > 255)
                malformed(r);
            if (c) {
                *q++ = (uint8_t)len;
                if (len)
                    memcpy(q, tki_strdata(l), len);
                q += len;
            }
            size = addsz(r, size, 1 + len);
        }
    }
    if (size > 0x7FFFFFFFu)
        malformed(r);
    return size;
}

/* A prototype: the fields are read and checked first, then its arrays are
   laid out in one block. */
static tki_Proto *proto(Reader *r)
{
    tk_State *L = r->L;
    tki_Proto *p = tki_newproto(L);
    uint32_t ncode, nk, nchild, nlineinfo, nspans, name, i, nimports = 0;
    const uint8_t *code, *kstart, *childstart, *lines, *ups, *callstart = NULL;
    size_t absoff, koff, childoff, upoff, lineoff, impoff, jumpoff, size, calloff = 0, callsize = 0;
    char *blk;

    p->maxregs = byte(r);
    p->nparams = byte(r);
    p->flags = byte(r);
    p->nupvals = byte(r);
    if (p->nparams > p->maxregs)
        malformed(r);
    p->source = r->source;
    NEED(r, 2 * (size_t)p->nupvals);
    ups = r->p;
    r->p += 2 * (size_t)p->nupvals;
    ncode = varint(r);
    if (ncode == 0 || ncode > (uint32_t)(r->end - r->p) / 4)
        malformed(r);
    code = r->p;
    r->p += 4 * (size_t)ncode;
    nk = varint(r);
    if (nk > (uint32_t)(r->end - r->p))
        malformed(r);
    kstart = r->p;
    r->nmaps = r->nentries = 0;
    for (i = 0; i < nk; i++) {
        if (r->p < r->end && *r->p == TK_KIMPORT)
            nimports++;
        skipconstant(r);
    }
    nchild = varint(r);
    if (nchild > r->nprotos)
        malformed(r);
    childstart = r->p;
    for (i = 0; i < nchild; i++)
        if (varint(r) >= r->nprotos)
            malformed(r);
    if (p->flags & TK_PF_LABELS) {
        callstart = r->p;
        callsize = calllabels(r, NULL, ncode);
    }
    name = varint(r);
    if (name > r->nstrings)
        malformed(r);
    p->linedefined = varint(r);
    nlineinfo = varint(r);
    NEED(r, nlineinfo);
    lines = r->p;
    r->p += nlineinfo;
    if (p->flags & TK_PF_DEBUG)
        sideblock(r, p, ncode);
    nspans = nlineinfo ? (ncode + 255) >> 8 : 0;
    {
        uint64_t o_abs = 4 * (uint64_t)ncode;
        uint64_t o_k = (o_abs + 12 * (uint64_t)nspans + 7) & ~(uint64_t)7;
        uint64_t o_child = o_k + (uint64_t)nk * sizeof(tk_Value);
        uint64_t o_up = o_child + (uint64_t)nchild * sizeof(tki_Proto *);
        uint64_t o_line = o_up + 2 * (uint64_t)p->nupvals;
        uint64_t o_imp = (o_line + (uint64_t)nlineinfo + 7) & ~(uint64_t)7;
        uint64_t o_jmp = o_imp + (uint64_t)nimports * sizeof(tki_Import);
        uint64_t o_sz = (nimports || r->nmaps)
                            ? o_jmp + (uint64_t)r->nmaps * offsetof(tki_JumpMap, e) +
                                  (uint64_t)r->nentries * sizeof(tki_JumpEntry)
                            : o_line + (uint64_t)nlineinfo;
        uint64_t o_call = 0;
        if (callstart) {
            o_call = (o_sz + 7) & ~(uint64_t)7;
            o_sz = o_call + (uint64_t)callsize;
        }
        if (o_sz > 0x7FFFFFFFu)
            malformed(r);
        absoff = (size_t)o_abs;
        koff = (size_t)o_k;
        childoff = (size_t)o_child;
        upoff = (size_t)o_up;
        lineoff = (size_t)o_line;
        impoff = (size_t)o_imp;
        jumpoff = (size_t)o_jmp;
        calloff = (size_t)o_call;
        size = (size_t)o_sz;
    }
    blk = (char *)tki_alloc(L, size, L->memcat);
    p->blocksize = (uint32_t)size;
    p->code = (uint32_t *)(void *)blk;
    p->ncode = ncode;
    {
        const uint32_t one = 1;
        if (*(const uint8_t *)&one) {
            memcpy(p->code, code, 4 * (size_t)ncode);
        } else {
            for (i = 0; i < ncode; i++)
                p->code[i] = (uint32_t)code[4 * i] | (uint32_t)code[4 * i + 1] << 8 |
                             (uint32_t)code[4 * i + 2] << 16 | (uint32_t)code[4 * i + 3] << 24;
        }
    }
    p->abslines = nspans ? (uint32_t *)(void *)(blk + absoff) : NULL;
    p->k = (tk_Value *)(void *)(blk + koff);
    p->nk = nk;
    for (i = 0; i < nk; i++)
        tki_setnil(&p->k[i]);
    p->child = (tki_Proto **)(void *)(blk + childoff);
    p->nchild = nchild;
    p->upinfo = (uint8_t *)(blk + upoff);
    memcpy(p->upinfo, ups, 2 * (size_t)p->nupvals);
    p->lineinfo = (uint8_t *)(blk + lineoff);
    p->nlineinfo = nlineinfo;
    memcpy(p->lineinfo, lines, nlineinfo);
    p->imports = nimports ? (tki_Import *)(void *)(blk + impoff) : NULL;
    p->nimports = nimports;
    r->nextimport = p->imports;
    p->jumps = r->nmaps ? (uint8_t *)(blk + jumpoff) : NULL;
    p->njumps = r->nmaps;
    r->nextjump = p->jumps;
    p->name = name ? r->strings[name - 1] : NULL;
    {
        const uint8_t *save = r->p;
        r->p = kstart;
        for (i = 0; i < nk; i++)
            constant(r, &p->k[i], 0);
        r->p = childstart;
        for (i = 0; i < nchild; i++)
            p->child[i] = r->protos[varint(r)];
        if (callstart) {
            r->p = callstart;
            p->calls = (tki_Calls *)(void *)(blk + calloff);
            calllabels(r, p->calls, ncode);
        }
        r->p = save;
    }
    /* The line checkpoints are built on the first line lookup. */
    if (p->abslines)
        p->abslines[0] = TKI_NOLINES;
    return p;
}

typedef struct LoadArgs {
    Reader *r;
} LoadArgs;

static void load(tk_State *L, void *ud)
{
    Reader *r = ((LoadArgs *)ud)->r;
    uint32_t n, i, main;
    uint8_t flags;
    tki_LClosure *cl;
    NEED(r, 6);
    if (r->p[0] != (uint8_t)TORK_BC_MAGIC0 || r->p[1] != (uint8_t)TORK_BC_MAGIC1 ||
        r->p[2] != (uint8_t)TORK_BC_MAGIC2 || r->p[3] != (uint8_t)TORK_BC_MAGIC3)
        malformed(r);
    r->p += 4;
    if (byte(r) != TK_BCVERSION)
        loaderr(r, "bytecode version mismatch");
    flags = byte(r);
    if ((flags & ~(TK_BF_STRIPPED | TK_BF_ENCRYPTED | TK_BF_PROFILED)) != 0)
        malformed(r);
    if (TORK_PROFILE_FP != 0) {
        if (!(flags & TK_BF_PROFILED) || byte(r) != (uint8_t)TORK_PROFILE_FP)
            loaderr(r, "bytecode version mismatch");
    } else if (flags & TK_BF_PROFILED) {
        loaderr(r, "bytecode version mismatch");
    }
    if (flags & TK_BF_ENCRYPTED)
        decryptchunk(r);
    r->source = tki_newstr(L, r->chunkname);
    n = varint(r);
    if (n > (uint32_t)(r->end - r->p))
        malformed(r);
    r->strings = n <= INLINESTRINGS ? r->strbuf : (tki_String **)tki_alloc(L, (size_t)n * sizeof(tki_String *), 0);
    r->nstrings = n;
    for (i = 0; i < n; i++) {
        uint32_t len = varint(r);
        NEED(r, len);
        r->strings[i] = tki_newlstr(L, (const char *)r->p, len);
        r->p += len;
    }
    n = varint(r);
    if (n == 0 || n > (uint32_t)(r->end - r->p))
        malformed(r);
    r->protos = n <= INLINEPROTOS ? r->protobuf : (tki_Proto **)tki_alloc(L, (size_t)n * sizeof(tki_Proto *), 0);
    r->protocap = n;
    for (i = 0; i < n; i++) {
        r->protos[i] = proto(r);
        r->protos[i]->bcid = i;
        r->protos[i]->id = ++L->g->nprotoid;
        r->nprotos++;
        if (L->g->nstepping)
            tki_stepproto(L, r->protos[i], 1); /* a thread single-steps */
    }
    main = varint(r);
    if (main >= r->nprotos || r->p != r->end || r->protos[main]->nupvals != 0)
        malformed(r);
    cl = tki_newlclosure(L, r->protos[main], r->env);
    tki_setobj(L->top, cl, TKI_TFUNCTION);
    L->top++;
}

int tk_load(tk_State *L, const char *chunkname, const char *bytecode, size_t size, int env)
{
    Reader r;
    LoadArgs a;
    tki_Global *g = L->g;
    uint32_t top = tki_stackidx(L, L->top);
    int status;
    if (size > 0 && bytecode[0] == 0) {
        tk_pushlstring(L, bytecode + 1, size - 1);
        return TK_ERRSYNTAX;
    }
    /* Lookup arrays are filled before use, like their heap variants. */
    memset(&r, 0, offsetof(Reader, strbuf));
    r.p = (const uint8_t *)bytecode;
    r.end = r.p + size;
    r.L = L;
    r.chunkname = chunkname ? chunkname : "?";
    if (env == TK_GLOBALSINDEX) {
        r.env = L->gt;
    } else {
        tk_pushvalue(L, env);
        r.env = L->top[-1].tag == TKI_TTABLE ? tki_tabv(L->top - 1) : L->gt;
        L->top--;
    }
    a.r = &r;
    tki_gccheck(L);
    tki_checkstack(L, 2);
    status = tki_protect(L, load, &a);
    if (r.decbuf) {
        volatile uint8_t *vp = r.decbuf;
        size_t k;
        for (k = 0; k < r.declen; k++)
            vp[k] = 0;
        tki_free(g, r.decbuf, r.declen, 0);
    }
    if (r.strings && r.strings != r.strbuf)
        tki_free(g, r.strings, (size_t)r.nstrings * sizeof(tki_String *), 0);
    if (r.protos && r.protos != r.protobuf)
        tki_free(g, r.protos, (size_t)r.protocap * sizeof(tki_Proto *), 0);
    if (status != TK_OK) {
        tk_Value err = tki_errvalue(L, status);
        L->top = L->stack + top;
        *L->top++ = err;
    }
    return status;
}
