/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
#include <stdio.h>
#include <string.h>
#include "tkt_diagnostic.h"

static const tkt_DiagnosticRule rules[] = {
#define TKT_DIAG(id, value, context, severity, state, rule, summary, remedy) \
    {id, severity, state, rule, #id, context, summary, remedy},
#include "tkt_diagnostics.def"
#undef TKT_DIAG
};

const tkt_DiagnosticRule *tkt_diagnosticentry(size_t index)
{
    return index < sizeof rules / sizeof rules[0] ? &rules[index] : NULL;
}

const tkt_DiagnosticRule *tkt_diagnosticrule(unsigned id)
{
    size_t i;
    for (i = 0; i < sizeof rules / sizeof rules[0]; i++)
        if (rules[i].id == id)
            return &rules[i];
    return NULL;
}

const tkt_DiagnosticRule *tkt_lintrule(int rule)
{
    size_t i;
    if (rule < 0)
        return NULL;
    for (i = 0; i < sizeof rules / sizeof rules[0]; i++)
        if (rules[i].rule == rule && rules[i].state == TKT_ACTIVE)
            return &rules[i];
    return NULL;
}

static const char *const labels[] = {"changed here", "declared here", "the value comes from here",
                                     "first covered here"};

const char *tkt_relatedlabel(unsigned kind)
{
    return kind < sizeof labels / sizeof labels[0] ? labels[kind] : "related source";
}

/* Human output (docs/toolchain/check.md#human-output). */
typedef struct Out {
    void (*write)(void *, const char *, size_t);
    void *ud;
    int color, digits;
    const char *src;
    size_t len;
} Out;

#define SGR_RESET "\033[0m"
#define SGR_BOLD "\033[1m"
#define SGR_BLUE "\033[1;34m"

static void text(Out *o, const char *s) { o->write(o->ud, s, strlen(s)); }
static void paint(Out *o, const char *sgr) { if (o->color) text(o, sgr); }

static void repeat(Out *o, char c, size_t n)
{
    char block[64];
    memset(block, c, sizeof block);
    while (n) {
        size_t count = n < sizeof block ? n : sizeof block;
        o->write(o->ud, block, count);
        n -= count;
    }
}

/* Source columns are bytes; the underline follows expanded tabs and complete
   UTF-8 scalars. Wide CJK and supplementary characters occupy two cells. */
static unsigned cells(const char *src, size_t *at, size_t end, unsigned col)
{
    unsigned char c = (unsigned char)src[(*at)++];
    uint32_t cp = c;
    int n = c < 0x80 ? 0 : c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    if (c == '\t') return 4 - (col & 3);
    if (n) {
        cp &= (1u << (6 - n)) - 1;
        while (n-- && *at < end && ((unsigned char)src[*at] & 0xc0) == 0x80)
            cp = (cp << 6) | ((unsigned char)src[(*at)++] & 0x3f);
    }
    if ((cp >= 0x300 && cp <= 0x36f) || (cp >= 0xfe00 && cp <= 0xfe0f)) return 0;
    return cp >= 0x1100 && (cp <= 0x115f || cp == 0x2329 || cp == 0x232a ||
           (cp >= 0x2e80 && cp <= 0xa4cf) || (cp >= 0xac00 && cp <= 0xd7a3) ||
           (cp >= 0xf900 && cp <= 0xfaff) || (cp >= 0xfe10 && cp <= 0xfe6f) ||
           (cp >= 0xff00 && cp <= 0xff60) || cp >= 0x1f000) ? 2 : 1;
}

/* A span on one source line: its line, the line's bytes [begin, stop), and
   its underline's first cell and width. */
typedef struct Span {
    unsigned line, before, width;
    size_t begin, stop;
    char mark;
    const char *label;
} Span;

static size_t linebegin(const char *src, size_t pos)
{
    while (pos && src[pos - 1] != '\n') pos--;
    return pos;
}

static size_t linestop(const char *src, size_t len, size_t pos)
{
    while (pos < len && src[pos] != '\n' && src[pos] != '\r') pos++;
    return pos;
}

static void locate(Span *sp, const char *src, size_t len, size_t start, size_t end)
{
    size_t at, spanend;
    start = start < len ? start : len;
    sp->begin = linebegin(src, start);
    sp->stop = linestop(src, len, start);
    spanend = end < sp->stop ? end : sp->stop;
    sp->before = sp->width = 0;
    for (at = sp->begin; at < start;) sp->before += cells(src, &at, start, sp->before);
    for (at = start; at < spanend;) sp->width += cells(src, &at, spanend, sp->before + sp->width);
    if (!sp->width) sp->width = 1;
}

/* The gutter: a line number or blanks, then "| ". */
static void gutter(Out *o, unsigned line, int bar)
{
    paint(o, SGR_BLUE);
    if (line) {
        char number[16];
        int n = snprintf(number, sizeof number, "%*u", o->digits, line);
        o->write(o->ud, number, (size_t)n);
        text(o, " |");
    } else {
        repeat(o, ' ', (size_t)o->digits + 1);
        text(o, "|");
    }
    paint(o, SGR_RESET);
    if (bar) text(o, " ");
}

/* A source line; bar keeps the space after '|' on an empty line (a span's). */
static void sourceline(Out *o, unsigned line, size_t begin, size_t stop, int bar)
{
    size_t at;
    unsigned column = 0;
    gutter(o, line, bar || begin < stop);
    for (at = begin; at < stop;) {
        size_t from = at;
        unsigned count = cells(o->src, &at, stop, column);
        if (o->src[from] == '\t') repeat(o, ' ', count);
        else o->write(o->ud, o->src + from, at - from);
        column += count;
    }
    text(o, "\n");
}

/* The underline row of the n (1 or 2) spans of one line, then the label of
   the labeled one: after it when it is rightmost, else below a '|'. */
static void underline(Out *o, Span **spans, int n, const char *primary)
{
    unsigned cell = 0;
    int i;
    const Span *labeled = NULL;
    gutter(o, 0, 1);
    for (i = 0; i < n; i++) {
        const Span *sp = spans[i];
        unsigned from = sp->before > cell ? sp->before : cell, to = sp->before + sp->width;
        if (sp->label) labeled = sp;
        if (to <= from) continue;
        repeat(o, ' ', from - cell);
        paint(o, sp->mark == '^' ? primary : SGR_BLUE);
        repeat(o, sp->mark, to - from);
        paint(o, SGR_RESET);
        cell = to;
    }
    if (labeled && labeled == spans[n - 1]) {
        paint(o, SGR_BLUE);
        text(o, " ");
        text(o, labeled->label);
        paint(o, SGR_RESET);
    } else if (labeled) {
        text(o, "\n");
        gutter(o, 0, 1);
        repeat(o, ' ', labeled->before);
        paint(o, SGR_BLUE);
        text(o, "|");
        paint(o, SGR_RESET);
        text(o, "\n");
        gutter(o, 0, 1);
        repeat(o, ' ', labeled->before);
        paint(o, SGR_BLUE);
        text(o, labeled->label);
        paint(o, SGR_RESET);
    }
    text(o, "\n");
}

/* The lines strictly between two shown lines: printed when at most 2, else "...". */
static void gap(Out *o, const Span *above, const Span *below)
{
    unsigned between = below->line - above->line - 1, line = above->line;
    size_t at = above->stop;
    if (!between) return;
    if (between > 2) {
        paint(o, SGR_BLUE);
        text(o, "...");
        paint(o, SGR_RESET);
        text(o, "\n");
        return;
    }
    while (between--) {
        size_t stop;
        if (at < o->len && o->src[at] == '\r') at++;
        if (at < o->len && o->src[at] == '\n') at++;
        stop = linestop(o->src, o->len, at);
        sourceline(o, ++line, at, stop, 0);
        at = stop;
    }
}

/* The related span's line, counted from the primary's. */
static unsigned lineat(const char *src, size_t from, unsigned line, size_t to)
{
    size_t at;
    if (to >= from) {
        for (at = from; at < to; at++) line += src[at] == '\n';
    } else {
        for (at = to; at < from; at++) line -= src[at] == '\n';
    }
    return line;
}

void tkt_renderdiagnostic(const tkt_Diagnostic *d, unsigned line, unsigned col, const char *name, int color,
                          void (*write)(void *, const char *, size_t), void *ud)
{
    const tkt_DiagnosticRule *r = tkt_diagnosticrule(d->id);
    const char *chunk = name ? name : d->chunk;
    const char *severity = d->severity == TKT_ERROR ? "error" : "warn";
    const char *tint = d->severity == TKT_ERROR ? "\033[1;31m" : "\033[1;33m";
    char where[64];
    Out o;
    int n;
    o.write = write; o.ud = ud; o.color = color; o.src = d->src; o.len = d->len; o.digits = 1;
    if (chunk[0] == '@') chunk++;
    paint(&o, tint);
    text(&o, severity);
    text(&o, "[");
    text(&o, r->code);
    text(&o, "]");
    paint(&o, SGR_RESET);
    paint(&o, SGR_BOLD);
    text(&o, ": ");
    text(&o, d->message);
    paint(&o, SGR_RESET);
    text(&o, "\n  ");
    paint(&o, SGR_BLUE);
    text(&o, "-->");
    paint(&o, SGR_RESET);
    text(&o, " ");
    text(&o, chunk);
    if (d->src) {
        /* The column counts UTF-16 code units, as JSON ranges and editors do
           (docs/toolchain/check.md). */
        size_t pos = d->start < d->len ? d->start : d->len, at = linebegin(d->src, pos);
        for (col = 1; at < pos; at++) {
            unsigned char c = (unsigned char)d->src[at];
            if ((c & 0xc0) != 0x80) col += c >= 0xf0 ? 2 : 1;
        }
    }
    n = snprintf(where, sizeof where, ":%u:%u\n", line, col);
    write(ud, where, (size_t)n);
    if (d->src) {
        Span spans[2], *order[2], *row[2];
        int count = 1, i;
        size_t pos = d->start < d->len ? d->start : d->len;
        char number[16];
        spans[0].line = line;
        spans[0].mark = '^';
        spans[0].label = NULL;
        locate(&spans[0], d->src, d->len, d->start, d->end);
        if (d->nrelated && d->related[0].chunk && !strcmp(d->related[0].chunk, d->chunk) &&
            d->related[0].start <= d->len && d->related[0].start != d->start) {
            const tkt_Evidence *e = &d->related[0];
            spans[1].line = lineat(d->src, pos, line, e->start);
            spans[1].mark = '-';
            spans[1].label = tkt_relatedlabel(e->kind);
            locate(&spans[1], d->src, d->len, e->start, e->end);
            count = 2;
        }
        order[0] = &spans[0];
        order[1] = &spans[1];
        if (count == 2 && (spans[1].line < spans[0].line ||
                           (spans[1].line == spans[0].line && spans[1].before < spans[0].before))) {
            order[0] = &spans[1];
            order[1] = &spans[0];
        }
        o.digits = snprintf(number, sizeof number, "%u", order[count - 1]->line);
        gutter(&o, 0, 0);
        text(&o, "\n");
        for (i = 0; i < count;) {
            int k = 0;
            if (i) gap(&o, order[i - 1], order[i]);
            sourceline(&o, order[i]->line, order[i]->begin, order[i]->stop, 1);
            row[k++] = order[i++];
            if (i < count && order[i]->line == row[0]->line) row[k++] = order[i++];
            underline(&o, row, k, tint);
        }
    }
    write(ud, "\n", 1);
}
