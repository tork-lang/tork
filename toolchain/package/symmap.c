/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Off-device symbol maps and `tork symbolicate` (docs/toolchain/build.md).
**
** Line-oriented format (TORKMAP 1):
**   M <mod_id> <orig_path>
**   P <mod_id> <bcid> <linedefined> <name> [<pc>:<line> ...]
**   S <mangled> <original>
*/
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "symmap.h"

static void addz(Buf *b, const char *s)
{
    buf_add(b, s, strlen(s));
}

void symmap_init(SymMap *m)
{
    memset(m, 0, sizeof *m);
    m->active = 1;
    addz(&m->buf, "TORKMAP 1\n");
}

void symmap_free(SymMap *m)
{
    buf_free(&m->buf);
    m->active = 0;
}

void symmap_add_module(SymMap *m, const char *modid, const char *origpath)
{
    if (!m || !m->active)
        return;
    addz(&m->buf, "M ");
    addz(&m->buf, modid);
    addz(&m->buf, " ");
    addz(&m->buf, origpath);
    addz(&m->buf, "\n");
}

typedef struct ProtoCtx {
    SymMap *m;
    const char *modid;
} ProtoCtx;

static void on_proto(void *ud, uint32_t bcid, const char *name, uint32_t linedef,
                     const uint32_t *pcs, const uint32_t *lines, uint32_t npairs)
{
    ProtoCtx *ctx = (ProtoCtx *)ud;
    char head[128], pair[32];
    uint32_t i;
    int n;
    const char *nm = (name && *name) ? name : "-";
    n = snprintf(head, sizeof head, "P %s %u %u ", ctx->modid, (unsigned)bcid, (unsigned)linedef);
    buf_add(&ctx->m->buf, head, (size_t)n);
    /* Prototype names cannot contain spaces in our map token; replace any space with '_'. */
    for (i = 0; nm[i]; i++) {
        char c = (nm[i] == ' ' || nm[i] == '\t' || nm[i] == '\n' || nm[i] == '\r') ? '_' : nm[i];
        buf_add(&ctx->m->buf, &c, 1);
    }
    for (i = 0; i < npairs; i++) {
        n = snprintf(pair, sizeof pair, " %u:%u", (unsigned)pcs[i], (unsigned)lines[i]);
        buf_add(&ctx->m->buf, pair, (size_t)n);
    }
    addz(&ctx->m->buf, "\n");
}

int symmap_add_chunk(SymMap *m, const char *modid, const char *bc, size_t size)
{
    ProtoCtx ctx;
    if (!m || !m->active)
        return 1;
    ctx.m = m;
    ctx.modid = modid;
    return tkt_symmap_extract(bc, size, on_proto, &ctx);
}

void symmap_add_symbol(SymMap *m, const char *mangled, const char *orig)
{
    if (!m || !m->active)
        return;
    addz(&m->buf, "S ");
    addz(&m->buf, mangled);
    addz(&m->buf, " ");
    addz(&m->buf, orig);
    addz(&m->buf, "\n");
}

int symmap_write(const SymMap *m, const char *path)
{
    if (!cli_writefile(path, m->buf.p ? m->buf.p : "", m->buf.n)) {
        fprintf(stderr, "tork: cannot write symbol map %s\n", path);
        return 0;
    }
    return 1;
}

/* ---- tork symbolicate <map> [trace-file] ---- */

typedef struct MapMod {
    char *id, *path;
} MapMod;

typedef struct MapPair {
    uint32_t pc, line;
} MapPair;

typedef struct MapProto {
    char *modid, *name;
    uint32_t bcid, linedef;
    MapPair *pairs;
    uint32_t npairs;
} MapProto;

typedef struct MapSym {
    char *mangled, *orig;
} MapSym;

typedef struct ParsedMap {
    MapMod *mods;
    size_t nmods, capmods;
    MapProto *protos;
    size_t nprotos, capprotos;
    MapSym *syms;
    size_t nsyms, capsyms;
} ParsedMap;

static char *dupstr(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1);
    if (p) {
        memcpy(p, s, n);
        p[n] = 0;
    }
    return p;
}

static void freemap(ParsedMap *pm)
{
    size_t i;
    for (i = 0; i < pm->nmods; i++) {
        free(pm->mods[i].id);
        free(pm->mods[i].path);
    }
    free(pm->mods);
    for (i = 0; i < pm->nprotos; i++) {
        free(pm->protos[i].modid);
        free(pm->protos[i].name);
        free(pm->protos[i].pairs);
    }
    free(pm->protos);
    for (i = 0; i < pm->nsyms; i++) {
        free(pm->syms[i].mangled);
        free(pm->syms[i].orig);
    }
    free(pm->syms);
}

static int parse_map(const char *text, size_t len, ParsedMap *pm)
{
    const char *p = text, *end = text + len;
    memset(pm, 0, sizeof *pm);
    if (len < 10 || memcmp(text, "TORKMAP 1\n", 10) != 0)
        return 0;
    p += 10;
    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        const char *q = p;
        if (le > p && le[-1] == '\r')
            le--;
        if (le - p >= 3 && p[1] == ' ') {
            char kind = p[0];
            q = p + 2;
            if (kind == 'M' || kind == 'S') {
                const char *sp = (const char *)memchr(q, ' ', (size_t)(le - q));
                if (sp && sp > q && sp + 1 < le) {
                    if (kind == 'M') {
                        if (pm->nmods == pm->capmods) {
                            pm->capmods = pm->capmods ? pm->capmods * 2 : 16;
                            pm->mods = (MapMod *)realloc(pm->mods, pm->capmods * sizeof *pm->mods);
                        }
                        pm->mods[pm->nmods].id = dupstr(q, (size_t)(sp - q));
                        pm->mods[pm->nmods].path = dupstr(sp + 1, (size_t)(le - (sp + 1)));
                        pm->nmods++;
                    } else {
                        if (pm->nsyms == pm->capsyms) {
                            pm->capsyms = pm->capsyms ? pm->capsyms * 2 : 32;
                            pm->syms = (MapSym *)realloc(pm->syms, pm->capsyms * sizeof *pm->syms);
                        }
                        pm->syms[pm->nsyms].mangled = dupstr(q, (size_t)(sp - q));
                        pm->syms[pm->nsyms].orig = dupstr(sp + 1, (size_t)(le - (sp + 1)));
                        pm->nsyms++;
                    }
                }
            } else if (kind == 'P') {
                const char *sp1 = (const char *)memchr(q, ' ', (size_t)(le - q));
                if (sp1) {
                    char *ep1 = NULL, *ep2 = NULL;
                    unsigned long bcid = strtoul(sp1 + 1, &ep1, 10);
                    if (ep1 && ep1 < le && *ep1 == ' ') {
                        unsigned long linedef = strtoul(ep1 + 1, &ep2, 10);
                        if (ep2 && ep2 < le && *ep2 == ' ') {
                            const char *ns = ep2 + 1;
                            const char *ne = (const char *)memchr(ns, ' ', (size_t)(le - ns));
                            MapProto *pr;
                            if (!ne)
                                ne = le;
                            if (pm->nprotos == pm->capprotos) {
                                pm->capprotos = pm->capprotos ? pm->capprotos * 2 : 32;
                                pm->protos = (MapProto *)realloc(pm->protos, pm->capprotos * sizeof *pm->protos);
                            }
                            pr = &pm->protos[pm->nprotos++];
                            memset(pr, 0, sizeof *pr);
                            pr->modid = dupstr(q, (size_t)(sp1 - q));
                            pr->bcid = (uint32_t)bcid;
                            pr->linedef = (uint32_t)linedef;
                            pr->name = (ne - ns == 1 && *ns == '-') ? NULL : dupstr(ns, (size_t)(ne - ns));
                            q = ne;
                            if (q < le) {
                                size_t cap = 16;
                                pr->pairs = (MapPair *)malloc(cap * sizeof *pr->pairs);
                                while (q < le) {
                                    char *c1 = NULL, *c2 = NULL;
                                    unsigned long pc, ln;
                                    while (q < le && *q == ' ')
                                        q++;
                                    if (q >= le)
                                        break;
                                    pc = strtoul(q, &c1, 10);
                                    if (!c1 || c1 >= le || *c1 != ':')
                                        break;
                                    ln = strtoul(c1 + 1, &c2, 10);
                                    if (!c2 || c2 == c1 + 1)
                                        break;
                                    if (pr->npairs == cap) {
                                        cap *= 2;
                                        pr->pairs = (MapPair *)realloc(pr->pairs, cap * sizeof *pr->pairs);
                                    }
                                    pr->pairs[pr->npairs].pc = (uint32_t)pc;
                                    pr->pairs[pr->npairs].line = (uint32_t)ln;
                                    pr->npairs++;
                                    q = c2;
                                }
                            }
                        }
                    }
                }
            }
        }
        p = nl ? nl + 1 : end;
    }
    return 1;
}

static const char *find_mod(const ParsedMap *pm, const char *id, size_t n)
{
    size_t i;
    for (i = 0; i < pm->nmods; i++)
        if (strlen(pm->mods[i].id) == n && memcmp(pm->mods[i].id, id, n) == 0)
            return pm->mods[i].path;
    return NULL;
}

static const MapProto *find_proto(const ParsedMap *pm, const char *id, size_t n, uint32_t bcid)
{
    size_t i;
    for (i = 0; i < pm->nprotos; i++)
        if (pm->protos[i].bcid == bcid && strlen(pm->protos[i].modid) == n &&
            memcmp(pm->protos[i].modid, id, n) == 0)
            return &pm->protos[i];
    return NULL;
}

static uint32_t lookup_line(const MapProto *pr, uint32_t pc)
{
    uint32_t i, line = pr->linedef;
    for (i = 0; i < pr->npairs; i++) {
        if (pr->pairs[i].pc <= pc)
            line = pr->pairs[i].line;
        else
            break;
    }
    return line;
}

static void symbolicate_text(const ParsedMap *pm, const char *s, size_t len, FILE *out)
{
    size_t i = 0;
    while (i < len) {
        /* Look for <id>#<bcid>+<pc> where <id> is a known module id in pm. */
        size_t j = i;
        while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '_' || s[j] == '.' || s[j] == '/' || s[j] == '-'))
            j++;
        if (j > i && j < len && s[j] == '#') {
            const char *path = find_mod(pm, s + i, j - i);
            if (path != NULL) {
                size_t k = j + 1;
                if (k < len && isdigit((unsigned char)s[k])) {
                    uint32_t bcid = 0, pc = 0;
                    while (k < len && isdigit((unsigned char)s[k]))
                        bcid = bcid * 10u + (uint32_t)(s[k++] - '0');
                    if (k < len && s[k] == '+' && k + 1 < len && isdigit((unsigned char)s[k + 1])) {
                        const MapProto *pr;
                        k++;
                        while (k < len && isdigit((unsigned char)s[k]))
                            pc = pc * 10u + (uint32_t)(s[k++] - '0');
                        pr = find_proto(pm, s + i, j - i, bcid);
                        if (pr) {
                            uint32_t line = lookup_line(pr, pc);
                            if (pr->name)
                                fprintf(out, "%s:%u (%s)", path, (unsigned)line, pr->name);
                            else
                                fprintf(out, "%s:%u", path, (unsigned)line);
                        } else {
                            fprintf(out, "%s#%u+%u", path, (unsigned)bcid, (unsigned)pc);
                        }
                        i = k;
                        continue;
                    }
                }
            }
        }
        fputc((unsigned char)s[i], out);
        i++;
    }
}

int cmd_symbolicate(int argc, char **argv)
{
    size_t mlen = 0, tlen = 0;
    char *mtext, *ttext = NULL;
    ParsedMap pm;
    if (argc < 1 || argc > 2) {
        fprintf(stderr, "usage: tork symbolicate <map> [trace-file]\n");
        return 2;
    }
    mtext = cli_readfile(argv[0], &mlen);
    if (mtext == NULL) {
        fprintf(stderr, "tork: cannot read %s\n", argv[0]);
        return 1;
    }
    if (!parse_map(mtext, mlen, &pm)) {
        fprintf(stderr, "tork: malformed symbol map %s\n", argv[0]);
        free(mtext);
        return 1;
    }
    free(mtext);
    if (argc == 2) {
        ttext = cli_readfile(argv[1], &tlen);
        if (ttext == NULL) {
            fprintf(stderr, "tork: cannot read %s\n", argv[1]);
            freemap(&pm);
            return 1;
        }
    } else {
        Buf b = {0};
        char tmp[4096];
        size_t n;
        while ((n = fread(tmp, 1, sizeof tmp, stdin)) > 0)
            buf_add(&b, tmp, n);
        ttext = b.p;
        tlen = b.n;
    }
    if (ttext && tlen > 0)
        symbolicate_text(&pm, ttext, tlen, stdout);
    free(ttext);
    freemap(&pm);
    return 0;
}
