/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The type checker's session for the tork command's tools: tork check, the
** language server and the REPL's :type (docs/toolchain/check.md, docs/toolchain/lsp.md).
*/
#ifndef CHECK_H
#define CHECK_H

#include "tkt_tools.h"
#include "../cli/cli.h"

/* A session resolving imports as tork run does, with the embedded
   definitions; rep receives each error. */
tkt_Checker *check_session(tkt_Report rep, void *ud);
/* The same for the language server: open documents (path and text, n of
   them) stand for their files, and names are recorded. */
tkt_Checker *check_lspsession(tkt_Report rep,
                              void *ud, const char *const *paths, const char *const *texts, int n);
/* A module's types for the file chunkname from: a battery's, or a host
   module's from from's package (docs/toolchain/packages.md#types-of-host-modules);
   0 when there is none. A manifest that cannot be read sets *error. */
int check_module(const char *from, const char *name, tkt_ModuleSrc *out, const char **error);
/* Forgets the packages read, so the next check reads them again. */
void check_clearmodules(void);
/* Whether a file has Testing's environment (docs/toolchain/lint.md). */
const char *check_environment(void *ud, const char *chunkname);
/* path relative to root, as tork check writes public paths. */
void check_relative(const char *root, const char *path, char *out, size_t cap);
/* Where an explanation's file chunk is: its source and its path as the
   response writes it (cap bytes); 0 when it has none. */
typedef int (*check_Where)(void *ud, const char *chunk, const char **src, size_t *len, char *file, size_t cap);
/* The data of an explain.response (docs/toolchain/check.md#explaining-a-location)
   for e, explained in chunk, with its fix when fix->text is set. */
void check_explaindata(Buf *b, const char *snapshot, const char *chunk, const tkt_Explain *e, const tkt_Fix *fix,
                       check_Where where, void *ud);
int cmd_check(int argc, char **argv);

#endif
