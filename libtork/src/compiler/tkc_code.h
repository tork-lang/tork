/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Code generation and the bytecode writer (docs/internals/bytecode-format.md, docs/internals/compiler.md).
*/
#ifndef TKC_CODE_H
#define TKC_CODE_H

#include "tkc_ast.h"
#include "tork_compile.h"

/* A growable byte buffer in compiler memory. */
typedef struct tkc_Buf {
    uint8_t *p;
    size_t n, cap;
} tkc_Buf;

void tkc_bufput(tkc_C *C, tkc_Buf *b, const void *p, size_t n);
void tkc_bufvarint(tkc_C *C, tkc_Buf *b, uint32_t v);

/* State shared by every function of a chunk: the string table and the
   serialized prototypes, children first. */
typedef struct tkc_Gen {
    tkc_Name **strings;
    uint32_t nstrings, strcap;
    tkc_Buf protos;
    uint32_t nprotos;
    void *cur;                  /* the innermost function being generated */
    tkc_Buf lines;              /* scratch for line tables */
    int optimize;               /* tkc_Options.optimize */
    int debuglevel;             /* tkc_Options.debuginfo */
    int strip;                  /* tkc_Options.strip */
    int coverage;               /* tkc_Options.coverage */
    int repl;                   /* tkc_Options.repl and declared */
    void (*declared)(void *ud, const char *name, int plain);
    void *declaredud;
    /* tkc_Options (docs/embedding/c-api.md). */
    const char *const *builtins_off;
    const char *vectorlib, *vectorctor;
    void (*libconstant)(void *ud, const char *library, const char *member, tkc_Constant *k);
    void *libconstantud;
    const char *(*importpath)(void *ud, const char *path);
    void *importpathud;
    tkc_C *C;
} tkc_Gen;

/* The builtin a call of fn reaches (docs/internals/instructions.md), or -1. */
int tkc_builtin(const tkc_Gen *g, const tkc_Node *fn);

/* Generates the chunk's functions into g; returns the main prototype. */
uint32_t tkc_codegen(tkc_C *C, tkc_Gen *g, tkc_Func *main);
/* Frees what generation holds, also after an error. */
void tkc_genfree(tkc_C *C, tkc_Gen *g);

#endif
