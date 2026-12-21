/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** What the tools share: a source parsed (and resolved) with every token and
** comment recorded in source order (docs/toolchain/README.md).
*/
#ifndef TKT_FRONT_H
#define TKT_FRONT_H

#include "../tkc_ast.h"
#include "../tkc_lex.h"

/* A token or comment (t TKC_COMMENT) and its bytes [pos, end). */
typedef struct tkt_Item {
    uint8_t t;
    uint8_t flags;              /* TKC_TF_* */
    uint32_t pos, end;
} tkt_Item;

typedef struct tkt_Src {
    tkc_C C;
    const char *src;
    size_t len;
    tkt_Item *items;            /* ends with the TKC_EOF token */
    uint32_t n, cap;
    int oom;
    uint32_t pendingwork;
    void (*work)(void *);
    void *workud;
    int (*coverage)(void *, const tkc_Node *);
    void *flowud;
    tkc_Func *main;
} tkt_Src;

/* Parses src, resolving it when resolve is set. Returns 1, or 0 with the
   message ("line:col: text") in err; tkt_close it either way. */
int tkt_open(tkt_Src *S, const char *src, size_t len, const char *chunkname, int resolve, char *err,
             size_t errcap);
/* The same, with the type checker's hooks (tkc_C.ontype,
   docs/toolchain/check.md). */
int tkt_openhook(tkt_Src *S, const char *src, size_t len, const char *chunkname, int resolve, int repl,
                 void (*ontype)(void *ud, int what, uint32_t pos, void *info),
                 void (*onerror)(void *ud, unsigned code, uint32_t pos, const char *msg), void *ud, char *err,
                 size_t errcap);
int tkt_openowned(tkt_Src *S, const char *src, size_t len, const char *chunkname, int resolve, int repl,
                  void (*ontype)(void *, int, uint32_t, void *),
                  void (*onerror)(void *, unsigned, uint32_t, const char *), void *ud,
                  tk_Alloc alloc, void *allocud, void (*work)(void *), void *workud,
                  int (*submodule)(void *, const char *, const char *), void *submoduleud, char *err, size_t errcap);
void tkt_close(tkt_Src *S);

/* The 1-based line and column of a byte offset. */
void tkt_where(const tkt_Src *S, uint32_t pos, unsigned *line, unsigned *col);
/* The index of the first item at or after pos. */
uint32_t tkt_find(const tkt_Src *S, uint32_t pos);
/* End of the token containing pos; one complete UTF-8 scalar if not recorded. */
uint32_t tkt_spanend(const tkt_Src *S, uint32_t pos);
/* A declaration tork doc documents (docs/toolchain/doc.md), for the lint
   rule UndocumentedPublic (docs/toolchain/lint.md#public-declarations). */
typedef struct tkt_DocEntry {
    const char *name;
    size_t len;
    uint32_t pos;               /* the name, where findings point */
    uint32_t start, end;        /* items [start, end): the signature, its modifiers first */
    uint32_t comment;           /* the first item of its `///` run; start when there is none */
    const tkc_Func *f;          /* its function, when it has one */
    int member;                 /* a type's member, or a table type's field */
    int typed;                  /* the signature is a type: `let name: T` in a definition file */
} tkt_DocEntry;
enum { TKT_DOCPUBLIC, TKT_DOCMODULE, TKT_DOCDEFS };
/* Each declaration tork doc would document in S: its public declarations,
   a module's exports by assignment, or a definition file's entries. */
void tkt_docvisit(tkt_Src *S, int mode, void (*each)(void *ud, const tkt_DocEntry *e), void *ud);
struct tkt_Lint;
int tkt_lintsource(tkt_Src *S, const struct tkt_Lint *opt, char *err, size_t errcap);

#endif
