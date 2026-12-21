/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
#ifndef TKC_DIAGNOSTIC_H
#define TKC_DIAGNOSTIC_H

/* Private numeric projection. Registry prose is never linked by compilation. */
enum {
    TKC_DIAG_NONE = 0,
#define TKT_DIAG(id, value, context, severity, state, rule, summary, remedy) id = value,
#include "tools/tkt_diagnostics.def"
#undef TKT_DIAG
};

#endif
