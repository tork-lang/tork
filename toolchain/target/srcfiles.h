/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The C sources AOT builds need, embedded in the tork command by
** check/gen/embeddefs.c (docs/toolchain/aot.md, "Where the runtime comes from").
*/
#ifndef TORK_SRCFILES_H
#define TORK_SRCFILES_H

#include <stddef.h>

typedef struct TorkSrcFile {
    const char *path; /* under the source tree; NULL ends the table */
    const char *data;
    size_t len;
} TorkSrcFile;

extern const TorkSrcFile tork_src_files[]; /* empty on Windows */
extern const char tork_src_hash[];

#endif
