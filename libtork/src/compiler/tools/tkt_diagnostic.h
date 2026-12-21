/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
#ifndef TKT_DIAGNOSTIC_H
#define TKT_DIAGNOSTIC_H

#include <stddef.h>
#include <stdint.h>
#include "../tkc_diagnostic.h"

enum { TKT_OFF, TKT_WARNING, TKT_ERROR };
enum { TKT_ACTIVE, TKT_RESERVED, TKT_RETIRED, TKT_INTERNAL };
enum { TKT_COMPLETE, TKT_RECOVERED, TKT_FATAL };

typedef struct tkt_DiagnosticRule {
    uint16_t id;
    uint8_t severity, state;
    int rule;
    const char *code, *context, *summary, *remedy;
} tkt_DiagnosticRule;

/* What related evidence is, named by its label (docs/toolchain/check.md#human-output). */
enum { TKT_RELATED_CHANGED, TKT_RELATED_DECLARED, TKT_RELATED_CAUSE, TKT_RELATED_EARLIER };

typedef struct tkt_Evidence {
    const char *chunk;
    uint64_t generation;
    uint32_t start, end;
    uint8_t kind;               /* TKT_RELATED_* */
} tkt_Evidence;

/* One edit of a fix: replace bytes [start, end) with text (docs/toolchain/lint.md#fixes). */
typedef struct tkt_Edit {
    uint32_t start, end;
    const char *text;
} tkt_Edit;

typedef struct tkt_Diagnostic {
    const char *chunk, *message;
    const char *src;
    size_t len;
    uint32_t start, end;
    unsigned line, col;          /* one-based byte coordinates, derived from start */
    uint16_t id;
    uint8_t severity, completeness;
    const tkt_Evidence *related;
    uint32_t nrelated;
    /* A fix: its title and edits, in source order and not overlapping; safe
       when tork lint --fix may apply it. */
    const char *fixtitle;
    const tkt_Edit *edits;
    uint32_t nedits;
    uint8_t fixsafe;
} tkt_Diagnostic;

typedef void (*tkt_Report)(void *ud, const tkt_Diagnostic *d);
const tkt_DiagnosticRule *tkt_diagnosticrule(unsigned id);
const tkt_DiagnosticRule *tkt_diagnosticentry(size_t index);
const tkt_DiagnosticRule *tkt_lintrule(int rule);
/* The label of a TKT_RELATED_* kind, as human, JSON and LSP output show it. */
const char *tkt_relatedlabel(unsigned kind);
/* Human form (docs/toolchain/check.md#human-output): with a source, the column
   printed counts UTF-16 code units from the line start; col is used without
   one. name, when not NULL, is the file name printed instead of d->chunk;
   color adds the terminal colors. Related evidence is shown only when its
   chunk is d->chunk. */
void tkt_renderdiagnostic(const tkt_Diagnostic *d, unsigned line, unsigned col, const char *name, int color,
                          void (*write)(void *, const char *, size_t), void *ud);

#endif
