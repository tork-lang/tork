/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork lsp (docs/toolchain/lsp.md): the language server, on standard input and
** output with Content-Length framing. Open documents are kept in memory;
** each change marks the session stale, and the next request (or the
** diagnostics of the change) checks every open document again, with the
** files they import, through one checker session (check/check.c).
*/
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "../cli/cli.h"
#include "../check/check.h"

typedef struct Doc {
    char *uri;
    char *path;
    char *text;
    size_t len;
    Buf diags;                  /* the diagnostics array's items, built by a check */
    int ndiags;
    int failed;                 /* operation error; prior diagnostics remain published */
    char failtext[CLI_MAXPATH + 200]; /* its message when not tkt_operationmessage's: a .torkrc's */
    int version;
    int dirty;                  /* changed since the session checked it */
} Doc;

static Doc *docs;
static int ndocs, capdocs;
static tkt_Checker *session;    /* NULL when stale */
static char root[CLI_MAXPATH];
static int shutdown_;

/* ---- Text. ---- */

static void addz(Buf *b, const char *s)
{
    buf_add(b, s, strlen(s));
}

static void addq(Buf *b, const char *s)
{
    json_quote(b, s, strlen(s));
}

static void collect(void *ud, const char *s, size_t len)
{
    buf_add((Buf *)ud, s, len);
}

static void addint(Buf *b, long v)
{
    char n[32];
    snprintf(n, sizeof n, "%ld", v);
    addz(b, n);
}

static char *sdup(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1);
    if (p) {
        memcpy(p, s, n);
        p[n] = 0;
    }
    return p;
}

/* file:///a%20b -> /a b; NULL on OOM or embedded NUL (%00). */
static char *uripath(const char *uri)
{
    const char *s = strncmp(uri, "file://", 7) == 0 ? uri + 7 : uri;
    char *out = (char *)malloc(strlen(s) + 1), *o = out;
    if (out == NULL)
        return NULL;
    while (*s) {
        if (s[0] == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char hex[3] = { s[1], s[2], 0 };
            long v = strtol(hex, NULL, 16);
            if (v == 0) {
                free(out);
                return NULL;
            }
            *o++ = (char)v;
            s += 3;
        } else {
            *o++ = *s++;
        }
    }
    *o = 0;
#ifdef _WIN32
    if (out[0] == '/' && isalpha((unsigned char)out[1]) && out[2] == ':')
        memmove(out, out + 1, strlen(out));
#endif
    return out;
}

static void adduri(Buf *b, const char *path)
{
    Buf u = {0};
    const char *s;
    addz(&u, "file://");
#ifdef _WIN32
    if (isalpha((unsigned char)path[0]) && path[1] == ':')
        addz(&u, "/");
#endif
    for (s = path; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            strchr("/-_.~", c)) {
            buf_add(&u, s, 1);
        } else {
            char e[4];
            snprintf(e, sizeof e, "%%%02X", c);
            addz(&u, e);
        }
    }
    json_quote(b, u.p, u.n);
    buf_free(&u);
}

/* Byte offset of an LSP position (line, UTF-16 character). */
static size_t offsetof_(const char *text, size_t len, long line, long ch)
{
    size_t i = 0;
    long l = 0;
    while (l < line && i < len) {
        if (text[i++] == '\n')
            l++;
    }
    while (ch > 0 && i < len && text[i] != '\n') {
        unsigned char c = (unsigned char)text[i];
        int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        ch -= n == 4 ? 2 : 1;
        i += (size_t)n;
    }
    return i > len ? len : i;
}

/* The LSP position of a byte offset. */
static void positionof(const char *text, size_t len, size_t off, long *line, long *ch)
{
    size_t i, start = 0;
    *line = 0;
    if (off > len)
        off = len;
    for (i = 0; i < off; i++)
        if (text[i] == '\n') {
            (*line)++;
            start = i + 1;
        }
    *ch = 0;
    for (i = start; i < off;) {
        unsigned char c = (unsigned char)text[i];
        int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        *ch += n == 4 ? 2 : 1;
        i += (size_t)n;
    }
}

static void addrange(Buf *b, const char *text, size_t len, size_t a, size_t z)
{
    long l1, c1, l2, c2;
    positionof(text, len, a, &l1, &c1);
    positionof(text, len, z, &l2, &c2);
    addz(b, "{\"start\":{\"line\":");
    addint(b, l1);
    addz(b, ",\"character\":");
    addint(b, c1);
    addz(b, "},\"end\":{\"line\":");
    addint(b, l2);
    addz(b, ",\"character\":");
    addint(b, c2);
    addz(b, "}}");
}

/* ---- Documents. ---- */

static Doc *finddoc(const char *uri)
{
    int i;
    for (i = 0; i < ndocs; i++)
        if (strcmp(docs[i].uri, uri) == 0)
            return &docs[i];
    return NULL;
}

static Doc *docbypath(const char *path)
{
    int i;
    for (i = 0; i < ndocs; i++)
        if (strcmp(docs[i].path, path) == 0)
            return &docs[i];
    return NULL;
}

static void stale(void)
{
    if (session)
        tkt_checkerfree(session);
    session = NULL;
}

/* A file's text: the open document's, else the file on disk (malloc'd in
   *owned, freed by the caller). */
static const char *textof(const char *path, size_t *len, char **owned)
{
    Doc *d = docbypath(path);
    *owned = NULL;
    if (d) {
        *len = d->len;
        return d->text;
    }
    *owned = cli_readfile(path, len);
    return *owned;
}

/* ---- Messages. ---- */

#define LSP_MAX_BODY (64u * 1024u * 1024u)

static void send(Buf *body)
{
    printf("Content-Length: %zu\r\n\r\n", body->n);
    if (body->n > 0)
        fwrite(body->p, 1, body->n, stdout);
    fflush(stdout);
    buf_free(body);
}

static void addid(Buf *b, const Json *msg)
{
    const Json *id = msg ? json_get(msg, "id") : NULL;
    if (id == NULL || id->type == JSON_NULL)
        addz(b, "null");
    else if (id->type == JSON_STRING)
        json_quote(b, id->str, id->len);
    else if (id->type == JSON_NUMBER && isfinite(id->num) &&
             id->num >= (double)LONG_MIN && id->num <= (double)LONG_MAX)
        addint(b, (long)id->num);
    else
        addz(b, "null");
}

static void reply(const Json *msg, const char *result)
{
    Buf b = {0};
    addz(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
    addid(&b, msg);
    addz(&b, ",\"result\":");
    addz(&b, result ? result : "null");
    addz(&b, "}");
    send(&b);
}

static void replybuf(const Json *msg, Buf *result)
{
    Buf b = {0};
    addz(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
    addid(&b, msg);
    addz(&b, ",\"result\":");
    buf_add(&b, result->p, result->n);
    addz(&b, "}");
    buf_free(result);
    send(&b);
}

static void replyerror(const Json *msg, int code, const char *text)
{
    Buf b = {0};
    addz(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
    addid(&b, msg);
    addz(&b, ",\"error\":{\"code\":");
    addint(&b, code);
    addz(&b, ",\"message\":");
    addq(&b, text);
    addz(&b, "}}");
    send(&b);
}

static int parsecontentlen(const char *s, size_t *out)
{
    unsigned long long v;
    char *end = NULL;
    while (*s == ' ' || *s == '\t')
        s++;
    if (!isdigit((unsigned char)*s))
        return 0;
    errno = 0;
    v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || v > LSP_MAX_BODY)
        return 0;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
        end++;
    if (*end != '\0')
        return 0;
    *out = (size_t)v;
    return 1;
}

static Json *readmessage(int *parseerr)
{
    char line[512];
    int haslen = 0;
    size_t len = 0;
    char *body;
    Json *j;
    *parseerr = 0;
    for (;;) {
        size_t l;
        if (fgets(line, sizeof line, stdin) == NULL)
            return NULL;
        l = strlen(line);
        if (l == sizeof line - 1 && line[l - 1] != '\n') {
            /* Discard the rest of an overly long header line to keep framing intact. */
            int c;
            while ((c = getchar()) != '\n' && c != EOF)
                ;
            continue;
        }
        if (strncmp(line, "Content-Length:", 15) == 0) {
            if (!parsecontentlen(line + 15, &len))
                return NULL;
            haslen = 1;
        } else if (line[0] == '\r' || line[0] == '\n') {
            break;
        }
    }
    if (!haslen)
        return NULL;
    body = (char *)malloc(len + 1);
    if (body == NULL || (len > 0 && fread(body, 1, len, stdin) != len)) {
        free(body);
        return NULL;
    }
    body[len] = 0;
    j = json_parse(body, len);
    free(body);
    if (j == NULL)
        *parseerr = 1;
    return j;
}

/* ---- Checking. ---- */

static void adddiag(Doc *d, size_t off, size_t end, int severity, const char *source, const char *code,
                    const char *msg, const tkt_Diagnostic *diagnostic)
{
    if (d->ndiags++)
        addz(&d->diags, ",");
    addz(&d->diags, "{\"range\":");
    addrange(&d->diags, d->text, d->len, off, end);
    addz(&d->diags, ",\"severity\":");
    addint(&d->diags, severity);
    addz(&d->diags, ",\"source\":");
    addq(&d->diags, source);
    if (code) {
        addz(&d->diags, ",\"code\":");
        addq(&d->diags, code);
    }
    addz(&d->diags, ",\"message\":");
    addq(&d->diags, msg);
    /* Unused and unreachable code is faded (Unnecessary). */
    if (code && (!strcmp(code, "W1006") || !strcmp(code, "W1007") || !strcmp(code, "W1008") ||
                 !strcmp(code, "W1011") || !strcmp(code, "W1030")))
        addz(&d->diags, ",\"tags\":[1]");
    if (diagnostic && diagnostic->nrelated) {
        uint32_t i, n = 0;
        addz(&d->diags, ",\"relatedInformation\":[");
        for (i = 0; i < diagnostic->nrelated; i++) {
            const tkt_Evidence *e = &diagnostic->related[i];
            const char *src;
            size_t len;
            if (!tkt_evidencesource(session, e, &src, &len)) continue;
            if (n++) addz(&d->diags, ",");
            addz(&d->diags, "{\"location\":{\"uri\":");
            adduri(&d->diags, e->chunk[0] == '@' ? e->chunk + 1 : e->chunk);
            addz(&d->diags, ",\"range\":");
            addrange(&d->diags, src, len, e->start, e->end);
            addz(&d->diags, "},\"message\":");
            addq(&d->diags, tkt_relatedlabel(e->kind));
            addz(&d->diags, "}");
        }
        addz(&d->diags, "]");
    }
    addz(&d->diags, "}");
}

/* The end of the token at off, for a diagnostic's range. */
static size_t tokenend(const char *text, size_t len, size_t off)
{
    size_t i = off;
    while (i < len && (text[i] == '_' || (text[i] >= 'a' && text[i] <= 'z') || (text[i] >= 'A' && text[i] <= 'Z') ||
                       (text[i] >= '0' && text[i] <= '9') || (unsigned char)text[i] >= 0x80))
        i++;
    return i > off ? i : off + (off < len ? 1 : 0);
}

static void ondiag(void *ud, const tkt_Diagnostic *diag)
{
    const char *chunk = diag->chunk;
    Doc *d = docbypath(chunk[0] == '@' ? chunk + 1 : chunk);
    const tkt_DiagnosticRule *r = tkt_diagnosticrule(diag->id);
    (void)ud;
    if (d == NULL)
        return;
    adddiag(d, diag->start, diag->end, diag->severity == TKT_ERROR ? 1 : 2,
            "tork", r->code, diag->message, diag);
}

static void onlint(void *ud, const tkt_Diagnostic *diag)
{
    Doc *d = (Doc *)ud;
    const tkt_DiagnosticRule *r = tkt_diagnosticrule(diag->id);
    adddiag(d, diag->start, diag->end, diag->severity == TKT_ERROR ? 1 : 2, "tork", r->code, diag->message, diag);
}

static char *chunkof(const char *path)
{
    char *c = (char *)malloc(strlen(path) + 2);
    if (c) {
        c[0] = '@';
        strcpy(c + 1, path);
    }
    return c;
}

/* The open documents as the session sees them, kept while it lives. */
static const char **paths, **texts;

static void checkdoc(Doc *d, int again);
static void operationfailure(Doc *d, int error);

/* Checks every open document (and lints it): a changed one again in the
   session, with the files it imports kept; everything in a new session
   when there is none, or when the old versions it keeps grow large. */
static void ensure(void)
{
    int i;
    if (session && tkt_checkerbytes(session) > ((size_t)256 << 20))
        stale();
    if (session) {
        for (i = 0; i < ndocs; i++)
            texts[i] = docs[i].text;
        /* Imported documents first, so their importers see them. */
        for (;;) {
            int done = 1, j;
            for (i = 0; i < ndocs; i++) {
                int waits = 0;
                char *c;
                if (!docs[i].dirty)
                    continue;
                done = 0;
                c = chunkof(docs[i].path);
                for (j = 0; c && j < ndocs && !waits; j++) {
                    char *dc;
                    if (j == i || !docs[j].dirty)
                        continue;
                    dc = chunkof(docs[j].path);
                    waits = dc && tkt_depends(session, c, dc) > 0 && tkt_depends(session, dc, c) <= 0;
                    free(dc);
                }
                free(c);
                if (!waits)
                    checkdoc(&docs[i], 1);
            }
            if (done)
                break;
        }
        return;
    }
    free(paths);
    free(texts);
    paths = (const char **)malloc((size_t)(ndocs + 1) * sizeof *paths);
    texts = (const char **)malloc((size_t)(ndocs + 1) * sizeof *texts);
    if (paths == NULL || texts == NULL) {
        for (i = 0; i < ndocs; i++) operationfailure(&docs[i], TKT_OP_ALLOCATION);
        return;
    }
    for (i = 0; i < ndocs; i++) {
        paths[i] = docs[i].path;
        texts[i] = docs[i].text;

    }
    session = check_lspsession(ondiag, NULL, paths, texts, ndocs);
    for (i = 0; i < ndocs; i++)
        if (session) checkdoc(&docs[i], 0);
        else operationfailure(&docs[i], TKT_OP_ALLOCATION);
}

/* A failed document's message, for its requests' errors. */
static const char *failmessage(const Doc *d)
{
    return d->failtext[0] ? d->failtext : tkt_operationmessage(d->failed);
}

static void logerror(const char *text)
{
    Buf message = {0};
    addz(&message, "{\"jsonrpc\":\"2.0\",\"method\":\"window/logMessage\",\"params\":{\"type\":1,\"message\":");
    addq(&message, text);
    addz(&message, "}}");
    send(&message);
}

static void operationfailure(Doc *d, int error)
{
    d->failed = error;
    d->failtext[0] = 0;
    logerror(tkt_operationmessage(error));
}

static void checkdoc(Doc *d, int again)
{
    char *chunk = chunkof(d->path);
    Buf previous = d->diags;
    int previousn = d->ndiags, r = -1;
    (void)again;
    memset(&d->diags, 0, sizeof d->diags);
    d->ndiags = 0;
    d->dirty = 0;
    if (chunk) r = tkt_check(session, d->text, d->len, chunk);
    free(chunk);
    cli_noconfigerror();
    if (r >= 0 && lint_text(session, d->path, d->text, d->len, onlint, d)) {
        buf_free(&previous);
        d->failed = 0;
        d->failtext[0] = 0;
    } else {
        buf_free(&d->diags);
        d->diags = previous;
        d->ndiags = previousn;
        if (r >= 0 && cli_configerror()) {
            /* A .torkrc that cannot be read (docs/toolchain/lsp.md). */
            d->failed = TKT_OP_INPUT;
            snprintf(d->failtext, sizeof d->failtext, "%s", cli_configerror());
            logerror(d->failtext);
        } else {
            operationfailure(d, session && tkt_operationerror(session) ? tkt_operationerror(session) : TKT_OP_ALLOCATION);
        }
    }
}

static void publish(void)
{
    int i;
    ensure();
    for (i = 0; i < ndocs; i++) {
        Buf b = {0};
        if (docs[i].failed) continue;
        addz(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
        addq(&b, docs[i].uri);
        addz(&b, ",\"diagnostics\":[");
        if (docs[i].diags.n)
            buf_add(&b, docs[i].diags.p, docs[i].diags.n);
        addz(&b, "]}}");
        send(&b);
    }
}

/* ---- Requests. ---- */

static Doc *docparam(const Json *params)
{
    const Json *td = json_get(params, "textDocument");
    const char *uri = td ? json_str(td, "uri") : NULL;
    return uri ? finddoc(uri) : NULL;
}

static size_t posparam(const Json *params, const Doc *d)
{
    const Json *pos = json_get(params, "position");
    return offsetof_(d->text, d->len, (long)json_num(pos, "line", 0), (long)json_num(pos, "character", 0));
}

static void didopen(const Json *params)
{
    const Json *td = json_get(params, "textDocument");
    const Json *tj = td ? json_get(td, "text") : NULL;
    const char *uri = json_str(td, "uri");
    char *copy;
    Doc *d;
    if (uri == NULL || tj == NULL || tj->type != JSON_STRING)
        return;
    copy = sdup(tj->str, tj->len);
    if (copy == NULL)
        return;
    d = finddoc(uri);
    if (d == NULL) {
        char *u, *p;
        if (ndocs == capdocs) {
            int cap = capdocs ? capdocs * 2 : 8;
            Doc *arr = (Doc *)realloc(docs, (size_t)cap * sizeof *arr);
            if (arr == NULL) {
                free(copy);
                return;
            }
            docs = arr;
            capdocs = cap;
        }
        u = sdup(uri, strlen(uri));
        p = uripath(uri);
        if (u == NULL || p == NULL) {
            free(u);
            free(p);
            free(copy);
            return;
        }
        d = &docs[ndocs++];
        memset(d, 0, sizeof *d);
        d->uri = u;
        d->path = p;
    } else {
        free(d->text);
    }
    d->version = (int)json_num(td, "version", 0);
    d->len = tj->len;
    d->text = copy;
    stale();
    publish();
}

/* d changed: it is checked again, and every open document that imports
   it. */
static void changed(Doc *d)
{
    int i;
    char *dc = chunkof(d->path);
    d->dirty = 1;
    for (i = 0; i < ndocs; i++) {
        char *c;
        if (&docs[i] == d)
            continue;
        c = chunkof(docs[i].path);
        if (session == NULL || c == NULL || dc == NULL || tkt_depends(session, c, dc) > 0)
            docs[i].dirty = 1;
        free(c);
    }
    free(dc);
}

static void didchange(const Json *params)
{
    Doc *d = docparam(params);
    const Json *ch = json_get(params, "contentChanges"), *last = NULL, *c, *tj;
    char *copy;
    if (d == NULL || ch == NULL)
        return;
    for (c = ch->child; c; c = c->next)
        last = c;
    tj = last ? json_get(last, "text") : NULL;
    if (tj == NULL || tj->type != JSON_STRING)
        return;
    copy = sdup(tj->str, tj->len);
    if (copy == NULL)
        return;
    d->version = (int)json_num(json_get(params, "textDocument"), "version", d->version);
    free(d->text);
    d->len = tj->len;
    d->text = copy;
    changed(d);
    publish();
}

static void didclose(const Json *params)
{
    Doc *d = docparam(params);
    Buf b = {0};
    if (d == NULL)
        return;
    addz(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
    addq(&b, d->uri);
    addz(&b, ",\"diagnostics\":[]}}");
    send(&b);
    free(d->uri);
    free(d->path);
    free(d->text);
    buf_free(&d->diags);
    *d = docs[--ndocs];
    stale();
}

static void hover(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    char *chunk;
    tkt_Info info;
    Buf b = {0}, md = {0};
    if (d == NULL) {
        reply(msg, NULL);
        return;
    }
    ensure();
    chunk = chunkof(d->path);
    if (session == NULL || chunk == NULL || !tkt_infoat(session, chunk, (uint32_t)posparam(params, d), &info)) {
        free(chunk);
        reply(msg, NULL);
        return;
    }
    free(chunk);
    addz(&md, "```tork\n");
    buf_add(&md, d->text + info.start, info.end - info.start);
    addz(&md, ": ");
    addz(&md, info.type ? info.type : "Any");
    addz(&md, "\n```");
    if (info.detail) {
        addz(&md, "\n\n*");
        addz(&md, info.detail);
        addz(&md, "*");
    }
    if (info.doc) {
        addz(&md, "\n\n");
        tkt_docmarkup(info.doc, strlen(info.doc), collect, &md);
    }
    addz(&b, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
    json_quote(&b, md.p, md.n);
    addz(&b, "},\"range\":");
    addrange(&b, d->text, d->len, info.start, info.end);
    addz(&b, "}");
    buf_free(&md);
    free(info.type);
    free(info.detail);
    free(info.doc);
    replybuf(msg, &b);
}

static void definition(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    char *chunk, *owned;
    tkt_Info info;
    Buf b = {0};
    const char *path, *text;
    size_t len;
    if (d == NULL) {
        reply(msg, NULL);
        return;
    }
    ensure();
    chunk = chunkof(d->path);
    if (session == NULL || chunk == NULL || !tkt_infoat(session, chunk, (uint32_t)posparam(params, d), &info)) {
        free(chunk);
        reply(msg, NULL);
        return;
    }
    free(chunk);
    if (info.defchunk == NULL || info.defchunk[0] != '@') {
        free(info.type);
        free(info.detail);
        free(info.doc);
        reply(msg, NULL);
        return;
    }
    path = info.defchunk + 1;
    text = textof(path, &len, &owned);
    if (text == NULL) {
        free(info.type);
        free(info.detail);
        free(info.doc);
        reply(msg, NULL);
        return;
    }
    addz(&b, "{\"uri\":");
    adduri(&b, path);
    addz(&b, ",\"range\":");
    addrange(&b, text, len, info.defpos, tokenend(text, len, info.defpos));
    addz(&b, "}");
    free(owned);
    free(info.type);
    free(info.detail);
    free(info.doc);
    replybuf(msg, &b);
}

typedef struct Items {
    Buf b;
    int n;
    const char *prefix;
    size_t plen;
    char **seen;
    int nseen, capseen;
} Items;

static int lspkind(const char *kind)
{
    if (strcmp(kind, "function") == 0) return 3;
    if (strcmp(kind, "method") == 0) return 2;
    if (strcmp(kind, "field") == 0) return 5;
    if (strcmp(kind, "module") == 0) return 9;
    if (strcmp(kind, "type") == 0) return 7;
    if (strcmp(kind, "keyword") == 0) return 14;
    return 6;
}

static void onitem(void *ud, const char *name, const char *kind, const char *type)
{
    Items *it = (Items *)ud;
    int i;
    if (strncmp(name, it->prefix, it->plen) != 0)
        return;
    for (i = 0; i < it->nseen; i++)
        if (strcmp(it->seen[i], name) == 0)
            return;
    if (it->nseen == it->capseen) {
        int cap = it->capseen ? it->capseen * 2 : 64;
        char **p = (char **)realloc(it->seen, (size_t)cap * sizeof *p);
        if (p == NULL)
            return;
        it->seen = p;
        it->capseen = cap;
    }
    it->seen[it->nseen++] = sdup(name, strlen(name));
    if (it->n++)
        addz(&it->b, ",");
    addz(&it->b, "{\"label\":");
    addq(&it->b, name);
    addz(&it->b, ",\"kind\":");
    addint(&it->b, lspkind(kind));
    if (type && *type) {
        addz(&it->b, ",\"detail\":");
        addq(&it->b, type);
    }
    addz(&it->b, "}");
}

static void completion(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    char *chunk;
    Items it;
    size_t off, p;
    Buf b = {0};
    int i;
    if (d == NULL) {
        reply(msg, "[]");
        return;
    }
    ensure();
    off = posparam(params, d);
    p = off;
    while (p > 0 && (d->text[p - 1] == '_' || (d->text[p - 1] >= 'a' && d->text[p - 1] <= 'z') ||
                     (d->text[p - 1] >= 'A' && d->text[p - 1] <= 'Z') || (d->text[p - 1] >= '0' && d->text[p - 1] <= '9')))
        p--;
    memset(&it, 0, sizeof it);
    it.prefix = d->text + p;
    it.plen = off - p;
    chunk = chunkof(d->path);
    if (session && chunk)
        tkt_complete(session, chunk, d->text, d->len, (uint32_t)off, onitem, &it);
    free(chunk);
    addz(&b, "{\"isIncomplete\":false,\"items\":[");
    if (it.b.n)
        buf_add(&b, it.b.p, it.b.n);
    addz(&b, "]}");
    buf_free(&it.b);
    for (i = 0; i < it.nseen; i++)
        free(it.seen[i]);
    free(it.seen);
    replybuf(msg, &b);
}

typedef struct Edits {
    Buf b;
    const char *newname;
    char *file;                 /* the file whose edits are being written */
    int nfiles, nedits;
} Edits;

typedef struct Ref {
    char *chunk;
    uint32_t start, end;
} Ref;

static Ref *refs;
static int nrefs, caprefs;

static void onref(void *ud, const char *chunk, uint32_t start, uint32_t end)
{
    (void)ud;
    if (nrefs == caprefs) {
        int cap = caprefs ? caprefs * 2 : 64;
        Ref *p = (Ref *)realloc(refs, (size_t)cap * sizeof *p);
        if (p == NULL)
            return;
        refs = p;
        caprefs = cap;
    }
    refs[nrefs].chunk = sdup(chunk, strlen(chunk));
    refs[nrefs].start = start;
    refs[nrefs].end = end;
    nrefs++;
}

static int byfile(const void *a, const void *b)
{
    const Ref *x = (const Ref *)a, *y = (const Ref *)b;
    int c = strcmp(x->chunk, y->chunk);
    return c ? c : x->start < y->start ? -1 : x->start > y->start;
}

static void freerefs(void)
{
    int i;
    for (i = 0; i < nrefs; i++)
        free(refs[i].chunk);
    nrefs = 0;
}

/* Every reference to the declaration of info in the workspace files and
   the open documents, into refs by file and position (docs/toolchain/lsp.md). */
static void workspacerefs(const tkt_Info *info)
{
    int i;
    tkt_Checker *ws;
    const char **wpaths, **wtexts;
    char **files = NULL;
    int nfiles = 0;
    freerefs();
    /* Every workspace file, with the open documents' texts. */
    wpaths = (const char **)malloc((size_t)(ndocs + 1) * sizeof *wpaths);
    wtexts = (const char **)malloc((size_t)(ndocs + 1) * sizeof *wtexts);
    for (i = 0; wpaths && wtexts && i < ndocs; i++) {
        wpaths[i] = docs[i].path;
        wtexts[i] = docs[i].text;
    }
    ws = wpaths && wtexts ? check_lspsession(NULL, NULL, wpaths, wtexts, ndocs) : NULL;
    if (ws) {
        char *argv[1];
        argv[0] = root[0] ? root : (char *)".";
        files = root[0] ? cli_sourcefiles(argv, 1, &nfiles) : NULL;
        for (i = 0; i < ndocs; i++) {
            char *c = chunkof(docs[i].path);
            if (c)
                tkt_check(ws, docs[i].text, docs[i].len, c);
            free(c);
        }
        for (i = 0; files && i < nfiles; i++) {
            size_t len;
            char *owned, *c = chunkof(files[i]);
            const char *text = textof(files[i], &len, &owned);
            if (text && c)
                tkt_check(ws, text, len, c);
            free(owned);
            free(c);
        }
        tkt_references(ws, info->defchunk, info->defpos, onref, NULL);
        if (files)
            cli_freelist(files, nfiles);
        tkt_checkerfree(ws);
    }
    if (nrefs > 1)
        qsort(refs, (size_t)nrefs, sizeof *refs, byfile);
    free(wpaths);
    free(wtexts);
    stale(); /* the main session's documents again */
}

/* The declaration of the name at the request's position, when it is in
   the workspace (not a definition file). Free info's type and doc. */
static int declat(const Json *params, Doc *d, tkt_Info *info)
{
    char *chunk;
    int ok;
    ensure();
    chunk = chunkof(d->path);
    ok = session && chunk && tkt_infoat(session, chunk, (uint32_t)posparam(params, d), info);
    free(chunk);
    if (ok && (info->defchunk == NULL || info->defchunk[0] != '@' || strstr(info->defchunk, "types.tork"))) {
        free(info->type);
        free(info->detail);
        free(info->doc);
        ok = 0;
    }
    return ok;
}

static void rename_(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    const char *newname = json_str(params, "newName");
    tkt_Info info;
    Buf b = {0};
    int i;
    if (d == NULL || newname == NULL) {
        reply(msg, NULL);
        return;
    }
    if (!declat(params, d, &info)) {
        replyerror(msg, -32602, "nothing here can be renamed");
        return;
    }
    workspacerefs(&info);
    addz(&b, "{\"changes\":{");
    {
        const char *cur = NULL;
        for (i = 0; i < nrefs; i++) {
            size_t len;
            char *owned;
            const char *path = refs[i].chunk[0] == '@' ? refs[i].chunk + 1 : refs[i].chunk;
            const char *text = textof(path, &len, &owned);
            if (text == NULL) {
                free(owned);
                continue;
            }
            if (i > 0 && refs[i].start == refs[i - 1].start && strcmp(refs[i].chunk, refs[i - 1].chunk) == 0) {
                free(owned);
                continue;
            }
            if (cur == NULL || strcmp(cur, refs[i].chunk) != 0) {
                if (cur != NULL)
                    addz(&b, "],");
                adduri(&b, path);
                addz(&b, ":[");
                cur = refs[i].chunk;
            } else {
                addz(&b, ",");
            }
            addz(&b, "{\"range\":");
            addrange(&b, text, len, refs[i].start, refs[i].end);
            addz(&b, ",\"newText\":");
            addq(&b, newname);
            addz(&b, "}");
            free(owned);
        }
        if (cur != NULL)
            addz(&b, "]");
    }
    addz(&b, "}}");
    freerefs();
    free(info.type);
    free(info.detail);
    free(info.doc);
    replybuf(msg, &b);
}

/* Whether a reference is the declaration itself, in defchunk at defpos. */
static int isdecl(const Ref *r, const char *defchunk, uint32_t defpos)
{
    return strcmp(r->chunk, defchunk) == 0 && r->start <= defpos && defpos < r->end;
}

static void references(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    const Json *ctx = json_get(params, "context");
    int withdecl = ctx && json_get(ctx, "includeDeclaration") && json_get(ctx, "includeDeclaration")->num != 0;
    tkt_Info info;
    Buf b = {0};
    int i, n = 0;
    char *defchunk;
    if (d == NULL || !declat(params, d, &info)) {
        reply(msg, "[]");
        return;
    }
    /* The session that holds info's chunk name ends in workspacerefs. */
    defchunk = sdup(info.defchunk, strlen(info.defchunk));
    workspacerefs(&info);
    addz(&b, "[");
    for (i = 0; i < nrefs; i++) {
        size_t len;
        char *owned;
        const char *path = refs[i].chunk[0] == '@' ? refs[i].chunk + 1 : refs[i].chunk;
        const char *text;
        if ((i > 0 && refs[i].start == refs[i - 1].start && strcmp(refs[i].chunk, refs[i - 1].chunk) == 0) ||
            (!withdecl && defchunk && isdecl(&refs[i], defchunk, info.defpos)))
            continue;
        text = textof(path, &len, &owned);
        if (text == NULL)
            continue;
        if (n++)
            addz(&b, ",");
        addz(&b, "{\"uri\":");
        adduri(&b, path);
        addz(&b, ",\"range\":");
        addrange(&b, text, len, refs[i].start, refs[i].end);
        addz(&b, "}");
        free(owned);
    }
    addz(&b, "]");
    freerefs();
    free(defchunk);
    free(info.type);
    free(info.detail);
    free(info.doc);
    replybuf(msg, &b);
}

/* The references in this document only, from the main session. */
static void highlight(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    tkt_Info info;
    char *chunk;
    Buf b = {0};
    int i, n = 0;
    if (d == NULL || !declat(params, d, &info)) {
        reply(msg, "[]");
        return;
    }
    freerefs();
    tkt_references(session, info.defchunk, info.defpos, onref, NULL);
    chunk = chunkof(d->path);
    addz(&b, "[");
    for (i = 0; chunk && i < nrefs; i++) {
        if (strcmp(refs[i].chunk, chunk) != 0)
            continue;
        if (n++)
            addz(&b, ",");
        addz(&b, "{\"range\":");
        addrange(&b, d->text, d->len, refs[i].start, refs[i].end);
        addz(&b, isdecl(&refs[i], info.defchunk, info.defpos) ? ",\"kind\":3}" : ",\"kind\":2}");
    }
    addz(&b, "]");
    free(chunk);
    freerefs();
    free(info.type);
    free(info.detail);
    free(info.doc);
    replybuf(msg, &b);
}

static void formatting(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    tkt_Format f;
    Buf out = {0}, b = {0};
    char err[300];
    if (d == NULL) {
        reply(msg, NULL);
        return;
    }
    memset(&f, 0, sizeof f);
    /* tork fmt's settings, not the editor's (docs/toolchain/lsp.md). */
    cli_noconfigerror();
    if (!fmt_settings(d->path, &f)) {
        replyerror(msg, -32803, cli_configerror() ? cli_configerror() : "the .torkrc format settings cannot be read");
        return;
    }
    if (!tkt_format(d->text, d->len, &f, collect, &out, err, sizeof err)) {
        buf_free(&out);
        reply(msg, "[]");
        return;
    }
    addz(&b, "[{\"range\":");
    addrange(&b, d->text, d->len, 0, d->len);
    addz(&b, ",\"newText\":");
    json_quote(&b, out.p ? out.p : "", out.n);
    addz(&b, "}]");
    buf_free(&out);
    replybuf(msg, &b);
}

/* ---- Outline, folding, signatures and quick fixes. ---- */

/* LSP SymbolKind of each TKT_SYM*. */
static const int symkinds[] = {
    5,  /* class: Class */
    10, /* enum: Enum */
    5,  /* extension: Class */
    11, /* protocol: Interface */
    12, /* func: Function */
    6,  /* method: Method */
    9,  /* init: Constructor */
    6,  /* deinit: Method */
    6,  /* subscript: Method */
    25, /* operator: Operator */
    7,  /* property: Property */
    22, /* case: EnumMember */
    14, /* let: Constant */
    13, /* var: Variable */
    26, /* typealias: TypeParameter */
    12, /* type func: Function */
    2,  /* import: Module */
    23  /* struct: Struct */
};

/* The text from a to z with each run of whitespace made one space. */
static void addsquashed(Buf *b, const char *text, size_t a, size_t z)
{
    Buf t = {0};
    int space = 0;
    for (; a < z; a++) {
        char c = text[a];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = 1;
            continue;
        }
        if (space && t.n)
            buf_add(&t, " ", 1);
        space = 0;
        buf_add(&t, &c, 1);
    }
    json_quote(b, t.p ? t.p : "", t.n);
    buf_free(&t);
}

typedef struct Syms {
    Buf b;
    const char *text;
    size_t len;
    int n, open;                /* symbols written; a type's children are open */
    /* workspace/symbol */
    const char *path, *query;
    const char *container;
    size_t containerlen;
    int max;
} Syms;

static void ondocsym(void *ud, const tkt_Symbol *s)
{
    Syms *y = (Syms *)ud;
    if (s->depth == 0 && y->open) {
        addz(&y->b, "]}");
        y->open = 0;
    }
    if (s->depth > 0 && !y->open)
        return; /* a member with no type before it */
    if (y->n++ && !(s->depth > 0 && y->b.n && y->b.p[y->b.n - 1] == '['))
        addz(&y->b, ",");
    addz(&y->b, "{\"name\":");
    json_quote(&y->b, s->name, s->namelen);
    addz(&y->b, ",\"detail\":");
    addsquashed(&y->b, y->text, s->start, s->sigend);
    addz(&y->b, ",\"kind\":");
    addint(&y->b, symkinds[s->kind]);
    addz(&y->b, ",\"range\":");
    addrange(&y->b, y->text, y->len, s->start, s->end);
    addz(&y->b, ",\"selectionRange\":");
    addrange(&y->b, y->text, y->len, s->namestart, s->nameend);
    if (s->depth == 0 && s->kind <= 4) {
        addz(&y->b, ",\"children\":[");
        y->open = 1;
    } else {
        addz(&y->b, "}");
    }
}

static void documentsymbol(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    Syms y;
    if (d == NULL) {
        reply(msg, "[]");
        return;
    }
    memset(&y, 0, sizeof y);
    y.text = d->text;
    y.len = d->len;
    addz(&y.b, "[");
    tkt_symbols(d->text, d->len, ondocsym, &y);
    if (y.open)
        addz(&y.b, "]}");
    addz(&y.b, "]");
    replybuf(msg, &y.b);
}

/* Whether name contains query, ignoring case. */
static int matches(const char *name, size_t len, const char *query)
{
    size_t q = strlen(query), i, j;
    if (q == 0)
        return 1;
    for (i = 0; i + q <= len; i++) {
        for (j = 0; j < q; j++) {
            char a = name[i + j], b = query[j];
            if (a >= 'A' && a <= 'Z')
                a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z')
                b = (char)(b - 'A' + 'a');
            if (a != b)
                break;
        }
        if (j == q)
            return 1;
    }
    return 0;
}

static void onwssym(void *ud, const tkt_Symbol *s)
{
    Syms *y = (Syms *)ud;
    if (s->depth == 0) {
        y->container = s->name;
        y->containerlen = s->namelen;
    }
    if (s->kind == TKT_SYMIMPORT || y->n >= y->max || !matches(s->name, s->namelen, y->query))
        return;
    if (y->n++)
        addz(&y->b, ",");
    addz(&y->b, "{\"name\":");
    json_quote(&y->b, s->name, s->namelen);
    addz(&y->b, ",\"kind\":");
    addint(&y->b, symkinds[s->kind]);
    if (s->depth > 0 && y->container) {
        addz(&y->b, ",\"containerName\":");
        json_quote(&y->b, y->container, y->containerlen);
    }
    addz(&y->b, ",\"location\":{\"uri\":");
    adduri(&y->b, y->path);
    addz(&y->b, ",\"range\":");
    addrange(&y->b, y->text, y->len, s->namestart, s->nameend);
    addz(&y->b, "}}");
}

static void wssymfile(Syms *y, const char *path)
{
    size_t len;
    char *owned;
    const char *text = textof(path, &len, &owned);
    if (text == NULL)
        return;
    y->path = path;
    y->text = text;
    y->len = len;
    y->container = NULL;
    tkt_symbols(text, len, onwssym, y);
    free(owned);
}

static void workspacesymbol(const Json *msg, const Json *params)
{
    const char *query = json_str(params, "query");
    Syms y;
    char **files = NULL;
    int nfiles = 0, i, j;
    memset(&y, 0, sizeof y);
    y.query = query ? query : "";
    y.max = 500;
    addz(&y.b, "[");
    if (root[0]) {
        char *argv[1];
        argv[0] = root;
        files = cli_sourcefiles(argv, 1, &nfiles);
    }
    for (i = 0; files && i < nfiles; i++)
        wssymfile(&y, files[i]);
    /* Open documents outside the workspace. */
    for (i = 0; i < ndocs; i++) {
        for (j = 0; files && j < nfiles; j++)
            if (strcmp(files[j], docs[i].path) == 0)
                break;
        if (files == NULL || j == nfiles)
            wssymfile(&y, docs[i].path);
    }
    if (files)
        cli_freelist(files, nfiles);
    addz(&y.b, "]");
    replybuf(msg, &y.b);
}

typedef struct Folds {
    Buf b;
    const Doc *d;
    int n;
} Folds;

static void onfold(void *ud, uint32_t start, uint32_t end, int kind)
{
    Folds *f = (Folds *)ud;
    long l1, c1, l2, c2;
    positionof(f->d->text, f->d->len, start, &l1, &c1);
    positionof(f->d->text, f->d->len, end, &l2, &c2);
    /* A block's closing bracket stays visible. */
    if (kind == TKT_FOLDBLOCK)
        l2--;
    if (l2 <= l1)
        return;
    if (f->n++)
        addz(&f->b, ",");
    addz(&f->b, "{\"startLine\":");
    addint(&f->b, l1);
    addz(&f->b, ",\"endLine\":");
    addint(&f->b, l2);
    if (kind == TKT_FOLDCOMMENT)
        addz(&f->b, ",\"kind\":\"comment\"");
    else if (kind == TKT_FOLDIMPORTS)
        addz(&f->b, ",\"kind\":\"imports\"");
    addz(&f->b, "}");
}

static void foldingrange(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    Folds f;
    if (d == NULL) {
        reply(msg, "[]");
        return;
    }
    memset(&f, 0, sizeof f);
    f.d = d;
    addz(&f.b, "[");
    tkt_folds(d->text, d->len, onfold, &f);
    addz(&f.b, "]");
    replybuf(msg, &f.b);
}

/* UTF-16 code units in the first n bytes of s. */
static long utf16(const char *s, size_t n)
{
    long u = 0;
    size_t i;
    for (i = 0; i < n;) {
        unsigned char c = (unsigned char)s[i];
        int k = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        u += k == 4 ? 2 : 1;
        i += (size_t)k;
    }
    return u;
}

static void signaturehelp(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    tkt_Signature sig = {0};
    char *chunk;
    Buf b = {0};
    uint32_t i;
    int ok;
    if (d == NULL) {
        reply(msg, NULL);
        return;
    }
    ensure();
    chunk = chunkof(d->path);
    ok = session && chunk && tkt_signature(session, chunk, (uint32_t)posparam(params, d), &sig);
    free(chunk);
    if (!ok) {
        reply(msg, NULL);
        return;
    }
    addz(&b, "{\"signatures\":[{\"label\":");
    addq(&b, sig.label);
    if (sig.doc) {
        addz(&b, ",\"documentation\":{\"kind\":\"markdown\",\"value\":");
        addq(&b, sig.doc);
        addz(&b, "}");
    }
    addz(&b, ",\"parameters\":[");
    for (i = 0; i < sig.nparams; i++) {
        if (i)
            addz(&b, ",");
        addz(&b, "{\"label\":[");
        addint(&b, utf16(sig.label, sig.params[i][0]));
        addz(&b, ",");
        addint(&b, utf16(sig.label, sig.params[i][1]));
        addz(&b, "]}");
    }
    addz(&b, "]}],\"activeSignature\":0,\"activeParameter\":");
    addint(&b, (long)sig.active);
    addz(&b, "}");
    free(sig.label);
    free(sig.doc);
    replybuf(msg, &b);
}

/* ---- Inlay hints and semantic tokens (docs/toolchain/lsp.md). ---- */

/* An LSP position that only moves forward through a text, so a request's
   positions in source order cost one pass. */
typedef struct Cursor {
    const char *text;
    size_t len, at;
    long line, ch;
} Cursor;

static void seek(Cursor *c, size_t off)
{
    if (off > c->len)
        off = c->len;
    while (c->at < off) {
        unsigned char b = (unsigned char)c->text[c->at];
        if (b == '\n') {
            c->line++;
            c->ch = 0;
            c->at++;
        } else {
            int n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
            c->ch += n == 4 ? 2 : 1;
            c->at += (size_t)n;
        }
    }
}

/* A number without snprintf: tokens are many. */
static void addnum(Buf *b, unsigned long v)
{
    char t[24];
    int n = sizeof t;
    do
        t[--n] = (char)('0' + v % 10);
    while ((v /= 10) != 0);
    buf_add(b, t + n, sizeof t - (size_t)n);
}

/* The byte range of a request's range, else the whole document. */
static void rangeparam(const Json *params, const Doc *d, size_t *a, size_t *z)
{
    const Json *r = json_get(params, "range"), *st = r ? json_get(r, "start") : NULL, *en = r ? json_get(r, "end") : NULL;
    *a = st ? offsetof_(d->text, d->len, (long)json_num(st, "line", 0), (long)json_num(st, "character", 0)) : 0;
    *z = en ? offsetof_(d->text, d->len, (long)json_num(en, "line", 0), (long)json_num(en, "character", 0)) : d->len;
}

typedef struct Hints {
    Buf b;
    Cursor c;
    int n;
} Hints;

static void onhint(void *ud, uint32_t at, const char *type)
{
    Hints *h = (Hints *)ud;
    seek(&h->c, at);
    if (h->n++)
        addz(&h->b, ",");
    addz(&h->b, "{\"position\":{\"line\":");
    addnum(&h->b, (unsigned long)h->c.line);
    addz(&h->b, ",\"character\":");
    addnum(&h->b, (unsigned long)h->c.ch);
    addz(&h->b, "},\"label\":");
    {
        Buf label = {0};
        addz(&label, ": ");
        addz(&label, type);
        json_quote(&h->b, label.p, label.n);
        buf_free(&label);
    }
    addz(&h->b, ",\"kind\":1}");
}

static void inlayhint(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    Hints h;
    char *chunk;
    size_t a, z;
    int ok;
    if (d == NULL) {
        reply(msg, NULL);
        return;
    }
    ensure();
    memset(&h, 0, sizeof h);
    h.c.text = d->text;
    h.c.len = d->len;
    rangeparam(params, d, &a, &z);
    addz(&h.b, "[");
    chunk = chunkof(d->path);
    ok = session && chunk && tkt_hints(session, chunk, (uint32_t)a, (uint32_t)z, onhint, &h);
    free(chunk);
    if (!ok) {
        buf_free(&h.b);
        reply(msg, NULL);
        return;
    }
    addz(&h.b, "]");
    replybuf(msg, &h.b);
}

/* The legend's order is TKT_TOK*'s. */
#define TOKENLEGEND "{\"tokenTypes\":[\"namespace\",\"type\",\"class\",\"enum\",\"interface\",\"enumMember\"," \
                    "\"function\",\"method\",\"property\",\"parameter\",\"variable\",\"struct\"]," \
                    "\"tokenModifiers\":[\"declaration\",\"readonly\",\"defaultLibrary\"]}"

typedef struct Tokens {
    Buf b;
    Cursor c;
    long line, ch;
    int n;
} Tokens;

static long utf16(const char *s, size_t n);

static void ontoken(void *ud, uint32_t start, uint32_t end, int type, int mods)
{
    Tokens *t = (Tokens *)ud;
    seek(&t->c, start);
    if (t->n++)
        addz(&t->b, ",");
    addnum(&t->b, (unsigned long)(t->c.line - t->line));
    addz(&t->b, ",");
    addnum(&t->b, (unsigned long)(t->c.line == t->line ? t->c.ch - t->ch : t->c.ch));
    addz(&t->b, ",");
    addnum(&t->b, (unsigned long)utf16(t->c.text + start, end - start));
    addz(&t->b, ",");
    addnum(&t->b, (unsigned long)type);
    addz(&t->b, ",");
    addnum(&t->b, (unsigned long)mods);
    t->line = t->c.line;
    t->ch = t->c.ch;
}

static void semantictokens(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    Tokens t;
    char *chunk;
    int ok;
    if (d == NULL) {
        reply(msg, NULL);
        return;
    }
    ensure();
    memset(&t, 0, sizeof t);
    t.c.text = d->text;
    t.c.len = d->len;
    addz(&t.b, "{\"data\":[");
    chunk = chunkof(d->path);
    ok = session && chunk && tkt_tokens(session, chunk, 0, (uint32_t)d->len, ontoken, &t);
    free(chunk);
    if (!ok) {
        buf_free(&t.b);
        reply(msg, NULL);
        return;
    }
    addz(&t.b, "]}");
    replybuf(msg, &t.b);
}

/* ---- tork/explain (docs/toolchain/lsp.md, docs/toolchain/check.md#explaining-a-location). ---- */

typedef struct Where {
    char root[CLI_MAXPATH];
    char *owned[16];
    int nowned;
} Where;

/* A file's text (the open document's, else the disk's) and its path
   relative to the workspace root. */
static int lspwhere(void *ud, const char *chunk, const char **src, size_t *len, char *file, size_t cap)
{
    Where *w = (Where *)ud;
    const char *path = chunk[0] == '@' ? chunk + 1 : chunk;
    char real[CLI_MAXPATH], *owned;
    *src = textof(path, len, &owned);
    if (*src == NULL)
        return 0;
    if (owned) {
        if (w->nowned == (int)(sizeof w->owned / sizeof *w->owned)) {
            free(owned);
            return 0;
        }
        w->owned[w->nowned++] = owned;
    }
    if (!cli_realpath(path, real, sizeof real))
        snprintf(real, sizeof real, "%s", path);
    if (w->root[0])
        check_relative(w->root, real, file, cap);
    else
        snprintf(file, cap, "%s", real);
    return 1;
}

static void explainerror(const Json *msg, const char *reason, const char *message)
{
    Buf b = {0};
    addz(&b, "{\"error\":{\"reason\":");
    addq(&b, reason);
    addz(&b, ",\"message\":");
    addq(&b, message);
    addz(&b, "}}");
    replybuf(msg, &b);
}

static void explainrequest(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    const char *code = json_str(params, "code");
    char *chunk, snapshot[32];
    unsigned id = 0;
    size_t at;
    int result, i;
    tkt_Explain e;
    tkt_Fix fix;
    Where w;
    Buf b = {0};
    if (d == NULL || json_get(params, "position") == NULL) {
        replyerror(msg, -32602, "tork/explain takes an open document's textDocument and a position");
        return;
    }
    if (code) {
        id = UINT32_MAX;
        for (i = 0; tkt_diagnosticentry((size_t)i); i++)
            if (strcmp(tkt_diagnosticentry((size_t)i)->code, code) == 0) {
                id = tkt_diagnosticentry((size_t)i)->id;
                break;
            }
    }
    ensure();
    at = posparam(params, d);
    chunk = chunkof(d->path);
    if (session == NULL || chunk == NULL) {
        free(chunk);
        explainerror(msg, "checker-failure", "Not enough memory to prepare the check");
        return;
    }
    result = tkt_explain(session, chunk, (uint32_t)at, (uint32_t)at, id, &e);
    if (result < 0) {
        int error = tkt_operationerror(session);
        free(chunk);
        explainerror(msg, error == TKT_OP_CANCELLED ? "cancelled" : error == TKT_OP_INPUT ? "unavailable-input" :
                     error >= TKT_OP_MEMORY && error <= TKT_OP_TYPEFUNC ? "analysis-budget" : "checker-failure",
                     error ? tkt_operationmessage(error) : "Checker could not complete required analysis");
        return;
    }
    if (result == 0) {
        free(chunk);
        explainerror(msg, "invalid-location", "The location has no completed analysis; check the file again");
        return;
    }
    if (e.truncated) {
        tkt_explainfree(&e);
        free(chunk);
        explainerror(msg, "truncated", "The explanation exceeds its detail bound; select a smaller expression");
        return;
    }
    memset(&fix, 0, sizeof fix);
    (void)tkt_fix(session, chunk, d->text, d->len, &e, &fix);
    memset(&w, 0, sizeof w);
    if (!root[0] || !cli_realpath(root, w.root, sizeof w.root))
        snprintf(w.root, sizeof w.root, "%s", root);
    snprintf(snapshot, sizeof snapshot, "%d", d->version);
    check_explaindata(&b, snapshot, chunk, &e, &fix, lspwhere, &w);
    for (i = 0; i < w.nowned; i++)
        free(w.owned[i]);
    tkt_fixfree(&fix);
    tkt_explainfree(&e);
    free(chunk);
    replybuf(msg, &b);
}

/* One quick fix: a single edit of d. */
static void addfix(Buf *b, int *n, const Doc *d, const char *title, size_t a, size_t z, const char *text, int preferred)
{
    if ((*n)++)
        addz(b, ",");
    addz(b, "{\"title\":");
    addq(b, title);
    addz(b, preferred ? ",\"kind\":\"quickfix\",\"isPreferred\":true,\"edit\":{\"changes\":{"
                      : ",\"kind\":\"quickfix\",\"edit\":{\"changes\":{");
    addq(b, d->uri);
    addz(b, ":[{\"range\":");
    addrange(b, d->text, d->len, a, z);
    addz(b, ",\"newText\":");
    addq(b, text);
    addz(b, "}]}}}");
}

/* A lint finding's fix, kept while a code action is answered. */
typedef struct LintFix {
    unsigned id;
    uint32_t start, n;
    char *title;
    tkt_Edit *edits;
    int safe;
} LintFix;
typedef struct LintFixes { LintFix *p; int n, cap; } LintFixes;

static void keepfix(void *ud, const tkt_Diagnostic *g)
{
    LintFixes *fx = (LintFixes *)ud;
    LintFix *f;
    uint32_t i;
    if (!g->nedits || !g->fixtitle)
        return;
    if (fx->n == fx->cap) {
        int cap = fx->cap ? fx->cap * 2 : 16;
        LintFix *p = (LintFix *)realloc(fx->p, (size_t)cap * sizeof *p);
        if (!p)
            return;
        fx->p = p;
        fx->cap = cap;
    }
    f = &fx->p[fx->n];
    f->title = (char *)malloc(strlen(g->fixtitle) + 1);
    f->edits = (tkt_Edit *)calloc(g->nedits, sizeof *f->edits);
    if (!f->title || !f->edits) {
        free(f->title);
        free(f->edits);
        return;
    }
    strcpy(f->title, g->fixtitle);
    f->n = 0;
    for (i = 0; i < g->nedits; i++) {
        char *t = (char *)malloc(strlen(g->edits[i].text) + 1);
        if (!t)
            break;
        strcpy(t, g->edits[i].text);
        f->edits[i] = g->edits[i];
        f->edits[i].text = t;
        f->n++;
    }
    f->id = g->id;
    f->start = g->start;
    f->safe = g->fixsafe;
    fx->n++;
}

/* One quick fix of several edits of d. */
static void addfixes(Buf *b, int *n, const Doc *d, const LintFix *f)
{
    uint32_t i;
    if ((*n)++)
        addz(b, ",");
    addz(b, "{\"title\":");
    addq(b, f->title);
    addz(b, f->safe ? ",\"kind\":\"quickfix\",\"isPreferred\":true,\"edit\":{\"changes\":{"
                    : ",\"kind\":\"quickfix\",\"edit\":{\"changes\":{");
    addq(b, d->uri);
    addz(b, ":[");
    for (i = 0; i < f->n; i++) {
        if (i)
            addz(b, ",");
        addz(b, "{\"range\":");
        addrange(b, d->text, d->len, f->edits[i].start, f->edits[i].end);
        addz(b, ",\"newText\":");
        addq(b, f->edits[i].text);
        addz(b, "}");
    }
    addz(b, "]}}}");
}

/* Whether a code action request's context.only (NULL: none) asks for the
   action kind k: a kind asks for itself and the kinds under it. */
static int wants(const Json *only, const char *k)
{
    const Json *s;
    if (only == NULL || only->type != JSON_ARRAY)
        return only == NULL && strcmp(k, "quickfix") == 0;
    for (s = only->child; s; s = s->next) {
        size_t n = s->type == JSON_STRING ? strlen(s->str) : 0;
        if (s->type == JSON_STRING && (n == 0 || (strncmp(k, s->str, n) == 0 && (k[n] == 0 || k[n] == '.'))))
            return 1;
    }
    return 0;
}

/* Fix All (docs/toolchain/lsp.md): one edit to what tork lint --fix would
   write for the document's text. */
static void fixall(Buf *b, int *n, Doc *d)
{
    Buf out = {0};
    ensure();
    if (session == NULL || !lint_fixall(session, d->path, d->text, d->len, &out) || out.n == 0 ||
        (out.n == d->len && memcmp(out.p, d->text, d->len) == 0)) {
        buf_free(&out);
        return;
    }
    if ((*n)++)
        addz(b, ",");
    addz(b, "{\"title\":\"Fix all safe findings\",\"kind\":\"source.fixAll.tork\",\"edit\":{\"changes\":{");
    addq(b, d->uri);
    addz(b, ":[{\"range\":");
    addrange(b, d->text, d->len, 0, d->len);
    addz(b, ",\"newText\":");
    json_quote(b, out.p, out.n);
    addz(b, "}]}}}");
    buf_free(&out);
}

/* Quick fixes for the diagnostics the client sends back
   (docs/toolchain/lsp.md): each lint finding's fix, and E1001's proven
   default; and Fix All when context.only asks for it. */
static void codeaction(const Json *msg, const Json *params)
{
    Doc *d = docparam(params);
    const Json *ctx = json_get(params, "context"), *diags = ctx ? json_get(ctx, "diagnostics") : NULL, *g;
    const Json *only = ctx ? json_get(ctx, "only") : NULL;
    Buf b = {0};
    int n = 0;
    if (d == NULL) {
        reply(msg, "[]");
        return;
    }
    LintFixes fx = {0};
    int linted = 0, checked = 0, k;
    addz(&b, "[");
    if (wants(only, "source.fixAll.tork"))
        fixall(&b, &n, d);
    if (!wants(only, "quickfix"))
        diags = NULL;
    for (g = diags && diags->type == JSON_ARRAY ? diags->child : NULL; g; g = g->next) {
        const char *code = json_str(g, "code");
        const Json *r = json_get(g, "range"), *st = r ? json_get(r, "start") : NULL;
        size_t at, z;
        if (code == NULL || st == NULL)
            continue;
        at = offsetof_(d->text, d->len, (long)json_num(st, "line", 0), (long)json_num(st, "character", 0));
        if (code[0] == 'W') {
            if (!linted) {
                linted = 1;
                ensure();
                if (session)
                    lint_text(session, d->path, d->text, d->len, keepfix, &fx);
            }
            for (k = 0; k < fx.n; k++)
                if (fx.p[k].start == at && strcmp(tkt_diagnosticrule(fx.p[k].id)->code, code) == 0)
                    addfixes(&b, &n, d, &fx.p[k]);
        } else if (code[0] == 'E' && strcmp(code, "E1001") != 0) {
            /* A checker error's own fix, such as E1168's let -> var. */
            if (!checked) {
                char *ch;
                checked = 1;
                ensure();
                ch = chunkof(d->path);
                if (session && ch)
                    tkt_diagnostics(session, ch, keepfix, &fx);
                free(ch);
            }
            for (k = 0; k < fx.n; k++)
                if (fx.p[k].start == at && strcmp(tkt_diagnosticrule(fx.p[k].id)->code, code) == 0)
                    addfixes(&b, &n, d, &fx.p[k]);
        } else if (strcmp(code, "E1001") == 0) {
            /* The proven nil-default fix that explain returns; both roll back. */
            const Json *en = json_get(r, "end");
            char *chunk;
            tkt_Explain e;
            tkt_Fix f;
            z = en ? offsetof_(d->text, d->len, (long)json_num(en, "line", 0), (long)json_num(en, "character", 0)) : at;
            ensure();
            chunk = chunkof(d->path);
            if (session && chunk && tkt_explain(session, chunk, (uint32_t)at, (uint32_t)z, 1001, &e) > 0) {
                if (!e.truncated && tkt_fix(session, chunk, d->text, d->len, &e, &f)) {
                    char title[160];
                    int k = (int)(f.end - f.start);
                    if (k <= 60) snprintf(title, sizeof title, "Use %s when %.*s is nil", f.dflt, k, d->text + f.start);
                    else snprintf(title, sizeof title, "Use %s when the value is nil", f.dflt);
                    addfix(&b, &n, d, title, f.start, f.end, f.text, 0);
                    tkt_fixfree(&f);
                }
                tkt_explainfree(&e);
            }
            free(chunk);
        }
    }
    for (k = 0; k < fx.n; k++) {
        uint32_t e;
        for (e = 0; e < fx.p[k].n; e++)
            free((void *)fx.p[k].edits[e].text);
        free(fx.p[k].edits);
        free(fx.p[k].title);
    }
    free(fx.p);
    addz(&b, "]");
    replybuf(msg, &b);
}

static void initialize(const Json *msg, const Json *params)
{
    const char *uri = json_str(params, "rootUri");
    const char *rp = json_str(params, "rootPath");
    root[0] = 0;
    if (uri) {
        char *p = uripath(uri);
        if (p)
            snprintf(root, sizeof root, "%s", p);
        free(p);
    } else if (rp) {
        snprintf(root, sizeof root, "%s", rp);
    }
    reply(msg, "{\"capabilities\":{\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":true},"
               "\"hoverProvider\":true,\"definitionProvider\":true,"
               "\"completionProvider\":{\"triggerCharacters\":[\".\",\"@\"]},"
               "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"],\"retriggerCharacters\":[\",\"]},"
               "\"referencesProvider\":true,\"documentHighlightProvider\":true,"
               "\"documentSymbolProvider\":true,\"workspaceSymbolProvider\":true,"
               "\"foldingRangeProvider\":true,"
               "\"codeActionProvider\":{\"codeActionKinds\":[\"quickfix\",\"source.fixAll.tork\"]},"
               "\"renameProvider\":true,\"documentFormattingProvider\":true,\"inlayHintProvider\":true,"
               "\"semanticTokensProvider\":{\"legend\":" TOKENLEGEND ",\"full\":true},"
               "\"experimental\":{\"torkExplain\":true}},"
               "\"serverInfo\":{\"name\":\"tork lsp\"}}");
}

int cmd_lsp(int argc, char **argv)
{
    Json *msg;
    (void)argv;
    if (argc > 0) {
        fprintf(stderr, "usage: tork lsp\n");
        return 2;
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    for (;;) {
        int parseerr = 0;
        msg = readmessage(&parseerr);
        if (msg == NULL) {
            if (parseerr) {
                replyerror(NULL, -32700, "parse error");
                continue;
            }
            break;
        }
        const char *method = json_str(msg, "method");
        const Json *params = json_get(msg, "params");
        int isrequest = json_get(msg, "id") != NULL;
        if (method == NULL) {
            json_free(msg);
            continue;
        }
        if (isrequest && strcmp(method, "initialize") && strcmp(method, "shutdown")) {
            /* Only a request about a document whose analysis failed fails
               (docs/toolchain/lsp.md); a failed check is rolled back, so the
               other documents keep their analysis. */
            const Doc *d;
            ensure();
            d = docparam(params);
            if (d && d->failed) {
                replyerror(msg, -32803, failmessage(d));
                json_free(msg);
                continue;
            }
        }
        if (strcmp(method, "initialize") == 0)
            initialize(msg, params);
        else if (strcmp(method, "shutdown") == 0)
            shutdown_ = 1, reply(msg, NULL);
        else if (strcmp(method, "exit") == 0) {
            json_free(msg);
            break;
        } else if (strcmp(method, "textDocument/didOpen") == 0)
            didopen(params);
        else if (strcmp(method, "textDocument/didChange") == 0)
            didchange(params);
        else if (strcmp(method, "textDocument/didClose") == 0)
            didclose(params);
        else if (strcmp(method, "workspace/didChangeConfiguration") == 0 ||
                 strcmp(method, "workspace/didChangeWatchedFiles") == 0 ||
                 strcmp(method, "textDocument/didSave") == 0) {
            cli_clearconfig();
            stale();
            publish();
        }
        else if (strcmp(method, "textDocument/hover") == 0)
            hover(msg, params);
        else if (strcmp(method, "textDocument/definition") == 0)
            definition(msg, params);
        else if (strcmp(method, "textDocument/completion") == 0)
            completion(msg, params);
        else if (strcmp(method, "textDocument/rename") == 0)
            rename_(msg, params);
        else if (strcmp(method, "textDocument/formatting") == 0)
            formatting(msg, params);
        else if (strcmp(method, "textDocument/references") == 0)
            references(msg, params);
        else if (strcmp(method, "textDocument/documentHighlight") == 0)
            highlight(msg, params);
        else if (strcmp(method, "textDocument/documentSymbol") == 0)
            documentsymbol(msg, params);
        else if (strcmp(method, "workspace/symbol") == 0)
            workspacesymbol(msg, params);
        else if (strcmp(method, "textDocument/foldingRange") == 0)
            foldingrange(msg, params);
        else if (strcmp(method, "textDocument/signatureHelp") == 0)
            signaturehelp(msg, params);
        else if (strcmp(method, "textDocument/codeAction") == 0)
            codeaction(msg, params);
        else if (strcmp(method, "textDocument/inlayHint") == 0)
            inlayhint(msg, params);
        else if (strcmp(method, "textDocument/semanticTokens/full") == 0)
            semantictokens(msg, params);
        else if (strcmp(method, "tork/explain") == 0)
            explainrequest(msg, params);
        else if (isrequest)
            replyerror(msg, -32601, "method not found");
        json_free(msg);
    }
    stale();
    while (ndocs > 0) {
        Doc *d = &docs[--ndocs];
        free(d->uri);
        free(d->path);
        free(d->text);
        buf_free(&d->diags);
    }
    free(docs);
    free(refs);
    free(paths);
    free(texts);
    return shutdown_ ? 0 : 1;
}
