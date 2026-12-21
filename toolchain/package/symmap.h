/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Off-device symbol maps and `tork symbolicate` (docs/toolchain/build.md).
*/
#ifndef TORK_SYMMAP_H
#define TORK_SYMMAP_H

#include <stddef.h>
#include "../cli/cli.h"

typedef struct SymMap {
    Buf buf;
    int active;
} SymMap;

void symmap_init(SymMap *m);
void symmap_free(SymMap *m);
void symmap_add_module(SymMap *m, const char *modid, const char *origpath);
int  symmap_add_chunk(SymMap *m, const char *modid, const char *bc, size_t size);
void symmap_add_symbol(SymMap *m, const char *mangled, const char *orig);
int  symmap_write(const SymMap *m, const char *path);

int cmd_symbolicate(int argc, char **argv);

#endif
