/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Shared state of one compilation (docs/internals/compiler.md): the host allocator, the
** AST arena, the name table, a scratch stack for building lists, the line
** table and the first error (docs/internals/compiler.md, docs/embedding/c-api.md).
**
** The compiler sees only the public runtime API (docs/internals/repository.md), so it keeps
** its own names instead of runtime strings.
*/
#ifndef TKC_COMP_H
#define TKC_COMP_H

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "tork.h"
#include "tkc_diagnostic.h"

/* setjmp without saving the signal mask, as the runtime's TKI_SETJMP: the
   compiler and the tools never change it, and saving it is a system call on
   macOS and the BSDs for every recovered statement (R1). */
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
#define TKC_SETJMP(b) _setjmp(b)
#define TKC_LONGJMP(b, v) _longjmp(b, v)
#else
#define TKC_SETJMP(b) setjmp(b)
#define TKC_LONGJMP(b, v) longjmp(b, v)
#endif

#if defined(__GNUC__) || defined(__clang__)
#define tkc_likely(x) __builtin_expect(!!(x), 1)
#define tkc_unlikely(x) __builtin_expect(!!(x), 0)
#define TKC_NORETURN __attribute__((noreturn))
#define TKC_INLINE inline __attribute__((always_inline))
/* Keeps a helper's locals out of the frame of a recursive walker that
   calls it, so the deepest nesting allowed fits a small stack. */
#define TKC_NOINLINE __attribute__((noinline))
#define TKC_PRINTF(f, a) __attribute__((format(printf, f, a)))
#elif defined(_MSC_VER)
#define tkc_likely(x) (x)
#define tkc_unlikely(x) (x)
#define TKC_NORETURN __declspec(noreturn)
#define TKC_INLINE __forceinline
#define TKC_NOINLINE __declspec(noinline)
#define TKC_PRINTF(f, a)
#else
#define tkc_likely(x) (x)
#define tkc_unlikely(x) (x)
#define TKC_NORETURN
#define TKC_INLINE inline
#define TKC_NOINLINE
#define TKC_PRINTF(f, a)
#endif

/* Internal consistency checks of testing builds. */
#ifdef TORK_ASSERT
#include <assert.h>
#define tki_assert_c(c) assert(c)
#else
#define tki_assert_c(c) ((void)0)
#endif

/* Deepest nesting of expressions, blocks and types. */
#define TKC_MAXDEPTH 1000

struct tkc_Local;

/* An interned identifier or string literal. Equal names are the same
   pointer. The resolver keeps each name's current binding here, so lookups
   cost one load (docs/internals/compiler.md). */
typedef struct tkc_Name {
    struct tkc_Name *next;      /* bucket chain */
    struct tkc_Local *bound;    /* innermost local or module binding */
    void *member;               /* member of the type being resolved */
    void *fields;               /* func t.<this name> declarations (tkc_FieldFunc) */
    uint32_t hash;
    uint32_t len;
    uint32_t sidx;              /* code generation: string table index + 1, or 0 */
    uint8_t kw;                 /* keyword token, or 0 */
    uint8_t flags;              /* TKC_NF_* */
    uint8_t btype;              /* builtin type tag + 1 (for `is`), or 0 */
    char data[1];               /* len bytes and a 0 */
} tkc_Name;

#define TKC_NF_LIB 1      /* standard library table: calls through it are plain */
#define TKC_NF_MUTABLE 2  /* in tkc_Options.mutableglobals: no GPATH, no builtins */
#define TKC_NF_KNOWN 4    /* in tkc_Options.knownlibs */
#define TKC_NF_ALIAS 16   /* names a type alias (with the type hook) */
#define TKC_NF_SELECTED 64 /* selective import: annotations remain qualified/unknown */

/* Names the parser and resolver compare with. */
enum {
    TKC_N_GET, TKC_N_SET, TKC_N_TYPE, TKC_N_EACH, TKC_N_THROWS, TKC_N_STRIDE,
    TKC_N_ENUMERATED, TKC_N_FROM, TKC_N_TO, TKC_N_THROUGH, TKC_N_BY,
    TKC_N_NEWVALUE, TKC_N_ERROR, TKC_N_TASK, TKC_N_UNDERSCORE, TKC_N_SELF,
    TKC_N_SUPER, TKC_N_INIT, TKC_N_DEINIT, TKC_N_DESCRIPTION,
    TKC_N_CALLASFUNCTION, TKC_N_MAKEITERATOR, TKC_N_SUBSCRIPT, TKC_N_EMPTY,
    TKC_N_INT, TKC_N_DOUBLE, TKC_N_STRING, TKC_N_BUFFER,
    TKC_N_EFFECT, TKC_N_RESULT,
    TKC_N_COUNT
};

typedef struct tkc_Chunk {
    struct tkc_Chunk *next;
    size_t size;                /* bytes including this header */
} tkc_Chunk;

typedef struct tkc_C {
    tk_Alloc alloc;
    void *ud;

    /* Arena for the AST and names, freed in one call (docs/internals/compiler.md). */
    tkc_Chunk *chunks;
    char *ap, *aend;
    size_t nextchunk, arenabytes;

    /* Name table: power-of-two buckets, load factor 1. */
    tkc_Name **buckets;
    uint32_t mask, count;
    tkc_Name *names[TKC_N_COUNT];

    /* Scratch stack for lists of unknown length, copied to the arena when
       complete. */
    void **stk;
    uint32_t stktop, stkcap;

    /* Byte buffer for string contents and number spellings. */
    char *buf;
    uint32_t buflen, bufcap;

    /* Byte offset of the start of each line; lines[0] is 0. */
    uint32_t *lines;
    uint32_t nlines, linecap;

    const char *chunkname;
    int repl;                   /* tkc_Options.repl */
    int check_contracts;        /* tkc_Options.check_contracts */
    int keepconst;              /* level 0 with debug level 2: no constant lets */
    const char *const *plainnames; /* tkc_Options.plainnames */
    int (*submodule)(void *ud, const char *ns, const char *name); /* tkc_Options.submodule */
    void *submoduleud;
    const char *const *mutableglobals, *const *knownlibs; /* tkc_Options (docs/embedding/c-api.md) */
    const char *vectorlib, *vectortype;
    /* The developer tools' hook (docs/toolchain/README.md): called for each token
       (t a token type) and comment (t TKC_COMMENT) the lexer reads, with
       its byte range; a range may come twice when the parser looks ahead.
       NULL when compiling. */
    void (*onlex)(void *ud, int t, uint32_t pos, uint32_t end, unsigned flags);
    void *onlexud;
    /* The type checker's hook (docs/toolchain/check.md): when set, the parser
       builds each annotation as a type node and reports it (TKC_ANN_* with
       its info, tkc_ast.h), keeps protocol requirements as members, and
       recovers from a syntax error at the next statement, reporting each
       error through onerror. NULL when compiling. */
    void (*ontype)(void *ud, int what, uint32_t pos, void *info);
    void (*onerror)(void *ud, unsigned code, uint32_t pos, const char *msg);
    void *ontypeud;
    /* With the type hook set: erased typeof expressions needing name binding. */
    struct tkc_TypeQueries *queries;
    int typedefs;               /* a definition file: keywords may name methods (docs/toolchain/check.md) */
    jmp_buf *jmp;
    int status;                 /* TK_OK, TK_ERRSYNTAX or TK_ERRMEM */
    uint32_t errline, errcol;
    uint32_t errpos;            /* byte offset of the error */
    uint16_t errcode;           /* private tooling identity */
    char errmsg[256];
} tkc_C;

/* Sets up C. alloc may be NULL for the C library allocator. */
void tkc_init(tkc_C *C, tk_Alloc alloc, void *ud, const char *chunkname);
/* Allocates the tables; call with C->jmp set. */
void tkc_setup(tkc_C *C);
/* Frees everything C holds. */
void tkc_release(tkc_C *C);

/* Raw host memory; throws TK_ERRMEM on failure. */
void *tkc_realloc(tkc_C *C, void *p, size_t osize, size_t nsize);

/* Arena memory, 8-byte aligned, valid until tkc_release. */
void *tkc_arenaslow(tkc_C *C, size_t size);
static inline void *tkc_arena(tkc_C *C, size_t size)
{
    char *p = C->ap;
    size = (size + 7) & ~(size_t)7;
    if (tkc_unlikely((size_t)(C->aend - p) < size))
        return tkc_arenaslow(C, size);
    C->ap = p + size;
    return p;
}
#define tkc_new(C, T) ((T *)tkc_arena(C, sizeof(T)))

/* Interning. The lookup is inline; a new name takes tkc_newname. */
static TKC_INLINE uint32_t tkc_hash(const char *s, size_t len)
{
    uint64_t h = 0x9E3779B97F4A7C15ull ^ len, w;
    while (len >= 8) {
        memcpy(&w, s, 8);
        h = (h ^ w) * 0xBF58476D1CE4E5B9ull;
        h ^= h >> 29;
        s += 8;
        len -= 8;
    }
    if (len >= 4) {
        uint32_t a, b;
        memcpy(&a, s, 4);
        memcpy(&b, s + len - 4, 4);
        w = a | (uint64_t)b << 32;
    } else if (len > 0) {
        w = (uint8_t)s[0] | (uint32_t)(uint8_t)s[len / 2] << 8 | (uint32_t)(uint8_t)s[len - 1] << 16;
    } else {
        w = 0;
    }
    h = (h ^ w) * 0x94D049BB133111EBull;
    return (uint32_t)(h ^ (h >> 32));
}

static TKC_INLINE int tkc_sameb(const char *a, const char *b, size_t len)
{
    if (len > 16)
        return memcmp(a, b, len) == 0;
    while (len--)
        if (*a++ != *b++)
            return 0;
    return 1;
}

tkc_Name *tkc_newname(tkc_C *C, const char *s, size_t len, uint32_t h);
/* The name if the source has it, without adding it. */
tkc_Name *tkc_findname(const tkc_C *C, const char *s);

static TKC_INLINE tkc_Name *tkc_intern(tkc_C *C, const char *s, size_t len)
{
    uint32_t h = tkc_hash(s, len);
    tkc_Name *x;
    for (x = C->buckets[h & C->mask]; x; x = x->next)
        if (x->hash == h && x->len == len && tkc_sameb(x->data, s, len))
            return x;
    return tkc_newname(C, s, len, h);
}

/* Scratch stack: push items, then tkc_collect copies the ones above base to
   the arena and pops them. */
void tkc_growstk(tkc_C *C);
static inline void tkc_push(tkc_C *C, void *item)
{
    if (tkc_unlikely(C->stktop == C->stkcap))
        tkc_growstk(C);
    C->stk[C->stktop++] = item;
}
void *tkc_collect(tkc_C *C, uint32_t base);

/* Byte buffer. */
void tkc_growbuf(tkc_C *C, uint32_t need);
static inline void tkc_putc(tkc_C *C, char c)
{
    if (tkc_unlikely(C->buflen == C->bufcap))
        tkc_growbuf(C, 1);
    C->buf[C->buflen++] = c;
}

/* Line table. */
void tkc_growlines(tkc_C *C);
static inline void tkc_addline(tkc_C *C, uint32_t start)
{
    if (tkc_unlikely(start <= C->lines[C->nlines - 1]))
        return; /* seen before, during lookahead */
    if (tkc_unlikely(C->nlines == C->linecap))
        tkc_growlines(C);
    C->lines[C->nlines++] = start;
}
void tkc_where(const tkc_C *C, uint32_t pos, uint32_t *line, uint32_t *col);

/* Records the first error at a byte offset and unwinds to tkc_init's
   caller's protected point. */
TKC_NORETURN void tkc_error(tkc_C *C, uint32_t pos, const char *fmt, ...) TKC_PRINTF(3, 4);
TKC_NORETURN void tkc_errorcode(tkc_C *C, unsigned code, uint32_t pos, const char *fmt, ...) TKC_PRINTF(4, 5);
TKC_NORETURN void tkc_nomem(tkc_C *C);

#endif
