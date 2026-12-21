/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** JSON for the tork command: .torkrc files (docs/language/modules.md) and the Debug
** Adapter Protocol (docs/toolchain/debug.md). Values are a tree of malloc'd
** nodes; .torkrc files are read once and kept.
*/
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#endif

#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"

typedef struct Parser {
    const char *p, *end;
    int depth;
} Parser;

static void space(Parser *P)
{
    while (P->p < P->end && (*P->p == ' ' || *P->p == '\t' || *P->p == '\n' || *P->p == '\r'))
        P->p++;
}

static Json *node(int type)
{
    Json *j = (Json *)calloc(1, sizeof *j);
    if (j)
        j->type = type;
    return j;
}

static void utf8(Buf *b, unsigned long c)
{
    char s[4];
    size_t n;
    if (c < 0x80) {
        s[0] = (char)c;
        n = 1;
    } else if (c < 0x800) {
        s[0] = (char)(0xC0 | (c >> 6));
        s[1] = (char)(0x80 | (c & 0x3F));
        n = 2;
    } else if (c < 0x10000) {
        s[0] = (char)(0xE0 | (c >> 12));
        s[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        s[2] = (char)(0x80 | (c & 0x3F));
        n = 3;
    } else {
        s[0] = (char)(0xF0 | (c >> 18));
        s[1] = (char)(0x80 | ((c >> 12) & 0x3F));
        s[2] = (char)(0x80 | ((c >> 6) & 0x3F));
        s[3] = (char)(0x80 | (c & 0x3F));
        n = 4;
    }
    buf_add(b, s, n);
}

static int hex4(Parser *P, unsigned long *c)
{
    int i;
    *c = 0;
    if (P->end - P->p < 4)
        return 0;
    for (i = 0; i < 4; i++) {
        char h = *P->p++;
        *c <<= 4;
        if (h >= '0' && h <= '9') *c |= (unsigned long)(h - '0');
        else if (h >= 'a' && h <= 'f') *c |= (unsigned long)(h - 'a' + 10);
        else if (h >= 'A' && h <= 'F') *c |= (unsigned long)(h - 'A' + 10);
        else return 0;
    }
    return 1;
}

/* A string after its opening quote, as a malloc'd C string. */
static char *string(Parser *P, size_t *len)
{
    Buf b = {0};
    b.limit = (size_t)64 << 20;
    while (P->p < P->end && *P->p != '"') {
        char c = *P->p++;
        if ((unsigned char)c < 0x20)
            goto bad;
        if (c != '\\') {
            buf_add(&b, &c, 1);
            continue;
        }
        if (P->p >= P->end)
            goto bad;
        c = *P->p++;
        switch (c) {
        case '"': case '\\': case '/': buf_add(&b, &c, 1); break;
        case 'b': buf_add(&b, "\b", 1); break;
        case 'f': buf_add(&b, "\f", 1); break;
        case 'n': buf_add(&b, "\n", 1); break;
        case 'r': buf_add(&b, "\r", 1); break;
        case 't': buf_add(&b, "\t", 1); break;
        case 'u': {
            unsigned long u, lo;
            if (!hex4(P, &u))
                goto bad;
            if (u >= 0xD800 && u < 0xDC00) {
                if (P->end - P->p < 6 || P->p[0] != '\\' || P->p[1] != 'u') goto bad;
                P->p += 2;
                if (!hex4(P, &lo) || lo < 0xDC00 || lo >= 0xE000)
                    goto bad;
                u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
            } else if (u >= 0xDC00 && u < 0xE000) goto bad;
            utf8(&b, u);
            break;
        }
        default:
            goto bad;
        }
    }
    if (P->p >= P->end)
        goto bad;
    P->p++;
    *len = b.n;
    buf_add(&b, "", 1);
    if (b.failed) goto bad;
    return b.p;
bad:
    buf_free(&b);
    return NULL;
}

static Json *value(Parser *P)
{
    Json *j = NULL, **tail;
    space(P);
    if (P->p >= P->end || ++P->depth > 200)
        return NULL;
    switch (*P->p) {
    case '{':
    case '[': {
        int obj = *P->p++ == '{';
        j = node(obj ? JSON_OBJECT : JSON_ARRAY);
        if (j == NULL)
            return NULL;
        tail = &j->child;
        space(P);
        if (P->p < P->end && *P->p == (obj ? '}' : ']')) {
            P->p++;
            break;
        }
        for (;;) {
            char *key = NULL;
            size_t keylen = 0;
            Json *v;
            space(P);
            if (obj) {
                if (P->p >= P->end || *P->p != '"')
                    goto bad;
                P->p++;
                key = string(P, &keylen);
                space(P);
                if (key == NULL || P->p >= P->end || *P->p++ != ':') {
                    free(key);
                    goto bad;
                }
            }
            v = value(P);
            if (v == NULL) {
                free(key);
                goto bad;
            }
            v->key = key;
            v->keylen = keylen;
            *tail = v;
            tail = &v->next;
            space(P);
            if (P->p < P->end && *P->p == ',') {
                P->p++;
                continue;
            }
            if (P->p < P->end && *P->p == (obj ? '}' : ']')) {
                P->p++;
                break;
            }
            goto bad;
        }
        break;
    }
    case '"':
        P->p++;
        j = node(JSON_STRING);
        if (j == NULL || (j->str = string(P, &j->len)) == NULL)
            goto bad;
        break;
    case 't':
    case 'f':
    case 'n': {
        static const char *const words[] = {"true", "false", "null"};
        int k = *P->p == 't' ? 0 : *P->p == 'f' ? 1 : 2;
        size_t n = strlen(words[k]);
        if ((size_t)(P->end - P->p) < n || memcmp(P->p, words[k], n) != 0)
            return NULL;
        P->p += n;
        j = node(k == 2 ? JSON_NULL : JSON_BOOL);
        if (j)
            j->num = k == 0;
        break;
    }
    default: {
        char tmp[64], *e, *number = tmp;
        const char *start = P->p;
        size_t n;
        if (*P->p == '-') P->p++;
        if (P->p == P->end) return NULL;
        if (*P->p == '0') P->p++;
        else {
            if (*P->p < '1' || *P->p > '9') return NULL;
            while (P->p < P->end && *P->p >= '0' && *P->p <= '9') P->p++;
        }
        if (P->p < P->end && *P->p == '.') {
            P->p++;
            if (P->p == P->end || *P->p < '0' || *P->p > '9') return NULL;
            while (P->p < P->end && *P->p >= '0' && *P->p <= '9') P->p++;
        }
        if (P->p < P->end && (*P->p == 'e' || *P->p == 'E')) {
            P->p++;
            if (P->p < P->end && (*P->p == '+' || *P->p == '-')) P->p++;
            if (P->p == P->end || *P->p < '0' || *P->p > '9') return NULL;
            while (P->p < P->end && *P->p >= '0' && *P->p <= '9') P->p++;
        }
        n = (size_t)(P->p - start);
        if (n >= sizeof tmp) {
            number = (char *)malloc(n + 1);
            if (!number) return NULL;
        }
        memcpy(number, start, n);
        number[n] = 0;
        if (n == 0)
            return NULL;
        j = node(JSON_NUMBER);
        if (j == NULL) {
            if (number != tmp) free(number);
            return NULL;
        }
        j->num = strtod(number, &e);
        /* Valid JSON numbers need not fit double. Keep their spelling, so
           an invalid known request is recoverable rather than bad framing. */
        if (number != tmp) { j->str = number; j->len = n; }
        else if (!isfinite(j->num)) {
            j->str = (char *)malloc(n + 1);
            if (!j->str) goto bad;
            memcpy(j->str, tmp, n + 1); j->len = n;
        }
        if (*e != 0) goto bad;
        break;
    }
    }
    P->depth--;
    return j;
bad:
    json_free(j);
    return NULL;
}

int json_utf8(const char *s, size_t len)
{
    size_t i;
    /* JSON transport is UTF-8, including bytes outside string escapes. */
    for (i = 0; i < len; i++) {
        unsigned c = (unsigned char)s[i], n, v, min;
        if (c < 0x80) continue;
        if (c >= 0xC2 && c <= 0xDF) { n = 1; v = c & 31; min = 0x80; }
        else if (c >= 0xE0 && c <= 0xEF) { n = 2; v = c & 15; min = 0x800; }
        else if (c >= 0xF0 && c <= 0xF4) { n = 3; v = c & 7; min = 0x10000; }
        else return 0;
        if (n > len - i - 1) return 0;
        while (n--) {
            c = (unsigned char)s[++i];
            if ((c & 0xC0) != 0x80) return 0;
            v = (v << 6) | (c & 63);
        }
        if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
    }
    return 1;
}

Json *json_parse(const char *s, size_t len)
{
    Parser P;
    Json *j;
    if (!json_utf8(s, len)) return NULL;
    P.p = s;
    P.end = s + len;
    P.depth = 0;
    j = value(&P);
    space(&P);
    if (j && P.p != P.end) {
        json_free(j);
        return NULL;
    }
    return j;
}

void json_free(Json *j)
{
    while (j) {
        Json *next = j->next;
        json_free(j->child);
        free(j->key);
        free(j->str);
        free(j);
        j = next;
    }
}

const Json *json_get(const Json *obj, const char *key)
{
    const Json *c;
    if (obj == NULL || obj->type != JSON_OBJECT)
        return NULL;
    for (c = obj->child; c; c = c->next)
        if (c->keylen == strlen(key) && memcmp(c->key, key, c->keylen) == 0)
            return c;
    return NULL;
}

const char *json_str(const Json *obj, const char *key)
{
    const Json *v = json_get(obj, key);
    return v && v->type == JSON_STRING ? v->str : NULL;
}

double json_num(const Json *obj, const char *key, double dflt)
{
    const Json *v = json_get(obj, key);
    return v && (v->type == JSON_NUMBER || v->type == JSON_BOOL) && isfinite(v->num) ? v->num : dflt;
}

void json_quote(Buf *b, const char *s, size_t len)
{
    size_t i;
    buf_add(b, "\"", 1);
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            char e[2] = {'\\', (char)c};
            buf_add(b, e, 2);
        } else if (c == '\n') {
            buf_add(b, "\\n", 2);
        } else if (c == '\r') {
            buf_add(b, "\\r", 2);
        } else if (c == '\t') {
            buf_add(b, "\\t", 2);
        } else if (c < 0x20) {
            char e[8];
            snprintf(e, sizeof e, "\\u%04x", c);
            buf_add(b, e, 6);
        } else if (c >= 0x80) {
            size_t width = c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            if (width <= len - i && json_utf8(s + i, width)) {
                buf_add(b, s + i, width);
                i += width - 1;
            } else buf_add(b, "\\ufffd", 6);
        } else {
            buf_add(b, s + i, 1);
        }
    }
    buf_add(b, "\"", 1);
}

void json_write(Buf *b, const Json *j)
{
    const Json *c;
    char number[64];
    switch (j->type) {
    case JSON_NULL: buf_add(b, "null", 4); break;
    case JSON_BOOL: buf_add(b, j->num ? "true" : "false", j->num ? 4 : 5); break;
    case JSON_NUMBER:
        if (j->str) { buf_add(b, j->str, j->len); break; }
        snprintf(number, sizeof number, "%.17g", j->num);
        buf_add(b, number, strlen(number)); break;
    case JSON_STRING: json_quote(b, j->str, j->len); break;
    default:
        buf_add(b, j->type == JSON_ARRAY ? "[" : "{", 1);
        for (c = j->child; c; c = c->next) {
            if (c != j->child) buf_add(b, ",", 1);
            if (j->type == JSON_OBJECT) {
                json_quote(b, c->key, c->keylen);
                buf_add(b, ":", 1);
            }
            json_write(b, c);
        }
        buf_add(b, j->type == JSON_ARRAY ? "]" : "}", 1);
    }
}

/* ---- .torkrc files, read once each. ---- */

typedef struct Rc {
    struct Rc *next;
    char *dir;
    char *source;
    size_t len;
    Json *json;                 /* NULL when the folder has none */
    int bad;
} Rc;

static Rc *rcs;
static char rcerror[CLI_MAXPATH + 200];

void cli_rcerror(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(rcerror, sizeof rcerror, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", rcerror);
}

const char *cli_configerror(void)
{
    return rcerror[0] ? rcerror : NULL;
}

void cli_noconfigerror(void)
{
    rcerror[0] = 0;
}

void cli_clearconfig(void)
{
    Rc *r = rcs;
    while (r) {
        Rc *next = r->next;
        free(r->dir);
        json_free(r->json);
        free(r->source);
        free(r);
        r = next;
    }
    rcs = NULL;
}

const Json *cli_rc(const char *dir, int *bad)
{
    char path[CLI_MAXPATH];
    char *src;
    size_t len;
    Rc *r;
    for (r = rcs; r; r = r->next)
        if (strcmp(r->dir, dir) == 0)
            break;
    if (r == NULL) {
        r = (Rc *)calloc(1, sizeof *r);
        if (r == NULL)
            { if (bad) *bad = 1; return NULL; }
        r->dir = (char *)malloc(strlen(dir) + 1);
        if (r->dir == NULL) {
            free(r);
            if (bad) *bad = 1;
            return NULL;
        }
        strcpy(r->dir, dir);
        snprintf(path, sizeof path, "%s/.torkrc", dir);
        src = cli_readfile(path, &len);
        if (src != NULL) {
            r->json = json_parse(src, len);
            if (r->json == NULL || r->json->type != JSON_OBJECT) {
                json_free(r->json);
                r->json = NULL;
                r->bad = 1;
            }
            r->source = src;
            r->len = len;
        } else if (cli_exists(path)) r->bad = 1;
        r->next = rcs;
        rcs = r;
    }
    if (bad)
        *bad = r->bad;
    return r->json;
}

const char *cli_rcsource(const char *dir, size_t *len)
{
    Rc *r;
    (void)cli_rc(dir, NULL);
    for (r = rcs; r; r = r->next) if (!strcmp(r->dir, dir)) {
        *len = r->len;
        return r->source;
    }
    *len = 0;
    return NULL;
}

int cli_rcdirs(const char *file, char dirs[][CLI_MAXPATH], int max)
{
    char abs[CLI_MAXPATH], *slash;
    int n = 0;
    if (!cli_realpath(file, abs, sizeof abs))
        return 0;
    if (!cli_isdir(abs) && (slash = strrchr(abs, '/')) != NULL)
        *slash = 0;
    while (n < max) {
        snprintf(dirs[n++], CLI_MAXPATH, "%s", abs[0] ? abs : "/");
        slash = strrchr(abs, '/');
        if (slash == NULL || abs[0] == 0)
            break;
        *slash = 0;
    }
    return n;
}
