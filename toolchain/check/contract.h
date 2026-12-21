/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
#ifndef CHECK_CONTRACT_H
#define CHECK_CONTRACT_H

#include "../cli/cli.h"

#define CHECK_BYTES ((size_t)64 << 20)
#define CHECK_LINE ((size_t)1 << 20)
enum { CHECK_RUN = 1, CHECK_STDIO = 2, CHECK_HELP = 4, CHECK_SCHEMA = 8, CHECK_EXPLAIN = 16, CHECK_VERIFY = 32 };
typedef struct CheckArgs {
    int mode, json, npaths, strict;
    char **paths;
    const char *schema, *patch;
    char *explainfile;          /* --explain: the file part, malloc'd */
    unsigned line, column;      /* one-based; the column in UTF-16 code units */
} CheckArgs;
typedef struct CheckContract { Json *defs; } CheckContract;

int check_contract(CheckContract *c);
int check_args(CheckArgs *a, int argc, char **argv);
int check_discovery(CheckContract *c, const CheckArgs *a, Buf *out);
int check_request(const CheckContract *c, const Json *request);
int check_explainrequest(const CheckContract *c, const Json *request);
int check_verifyrequest(const CheckContract *c, const Json *request);
int check_selector(const char *name);
void check_text(Buf *b, const char *s);
void check_quote(Buf *b, const char *s);
int check_publish(Buf *b);
#endif
