/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The developer tools' front end (docs/toolchain/README.md): the formatter, the
** linter and the documentation generator, on the one lexer and parser of
** libtork's compiler. Built into the tork command only, never into
** libtork's library or amalgamation.
*/
#ifndef TKT_TOOLS_H
#define TKT_TOOLS_H

#include <stddef.h>
#include <stdint.h>
#include "tkt_diagnostic.h"

/* Where output goes: called with each piece in order. */
typedef void (*tkt_Write)(void *ud, const char *s, size_t len);

/* ---- tork fmt (docs/toolchain/fmt.md). ---- */

typedef struct tkt_Format {
    int indent;     /* spaces per level */
    int tabs;       /* a tab per level instead */
} tkt_Format;

/* Formats src to out. Returns 1, or 0 on a syntax error with the message
   ("line:col: text") in err. */
int tkt_format(const char *src, size_t len, const tkt_Format *opt, tkt_Write out, void *ud,
               char *err, size_t errcap);

/* ---- tork lint (docs/toolchain/lint.md). ---- */

enum {
    TKT_UNKNOWNGLOBAL, TKT_GLOBALUSEDASLOCAL, TKT_SHADOWEDLOCAL, TKT_MULTILINESTATEMENT,
    TKT_UNUSEDLOCAL, TKT_UNUSEDFUNCTION, TKT_UNUSEDIMPORT, TKT_BUILTINGLOBALWRITE,
    TKT_PLACEHOLDERREAD, TKT_UNREACHABLECODE, TKT_UNKNOWNTYPE, TKT_FORRANGE,
    TKT_UNBALANCEDASSIGNMENT, TKT_IMPLICITRETURN, TKT_FORMATSTRING, TKT_TABLELITERAL,
    TKT_UNINITIALIZEDLOCAL, TKT_DUPLICATEFUNCTION, TKT_TABLEOPERATIONS, TKT_DUPLICATECONDITION,
    TKT_MISLEADINGANDOR, TKT_INTEGERPARSING, TKT_COMPARISONPRECEDENCE,
    TKT_DUPLICATESWITCHCASE, TKT_UNUSEDRESULT,
    TKT_UNDOCUMENTEDPUBLIC, TKT_NAMINGCONVENTION, TKT_REDUNDANTCONVERSION, TKT_EMPTYCATCH,
    TKT_UNUSEDPARAMETER, TKT_PREFERFORIN, TKT_ALLOCINLOOP,
    TKT_NRULES
};

/* A rule's name, and the rule of a name (-1 when there is none). */
const char *tkt_rulename(int rule);
int tkt_rule(const char *name);

typedef struct tkt_Lint {
    unsigned char on[TKT_NRULES];   /* nonzero: the rule runs */
    /* Whether a global is known: builtin (2, so writing it is reported) or
       declared by the host (1); 0 when unknown. */
    int (*known)(void *ud, const char *name);
    /* A local never reported unused (`package` in Package.tork), or NULL. */
    const char *used;
    void *ud;
    tkt_Report diagnostic;      /* each finding, in source order */
    unsigned char severity[TKT_NRULES]; /* zero: warning; on still selects rules */
} tkt_Lint;

/* Lints src. Returns 1, or 0 on a syntax error with the message in err. */
int tkt_lint(const char *src, size_t len, const char *chunkname, const tkt_Lint *opt, char *err, size_t errcap);

/* ---- tork doc (docs/toolchain/doc.md). ---- */

/* Writes the Markdown of src's public declarations under headings of level
   2, with prefix ("Type.") before member names. With filecomment set, the
   file's own comment is written first (or only it, when decls is 0).
   Returns 1, or 0 on a syntax error with the message in err. */
int tkt_doc(const char *src, size_t len, int filecomment, int decls, tkt_Write out, void *ud,
            char *err, size_t errcap);
/* A definition file's sections (docs/toolchain/doc.md#definition-files);
   fragment puts headings one level lower. */
int tkt_docdefs(const char *src, size_t len, int fragment, tkt_Write out, void *ud, char *err, size_t errcap);
/* A module that exports by assignment (M.Name = Name), its sections named
   module.Name (docs/toolchain/doc.md). */
int tkt_docmodule(const char *src, size_t len, const char *module, int fragment, tkt_Write out, void *ud,
                  char *err, size_t errcap);
/* Writes a documentation comment's text (its lines without `/// `) as
   Markdown, with the markup's labeled sections and examples. */
void tkt_docmarkup(const char *text, size_t len, tkt_Write out, void *ud);

/* ---- tork check (docs/toolchain/check.md, docs/toolchain/lsp.md). ---- */

/* A registered module's sources for the checker: its definition file (or
   NULL) and its .tork files in load order. */
typedef struct tkt_ModuleSrc {
    const char *types;
    const char *const *files;   /* sources */
    const char *const *names;   /* their file names, for messages */
    int nfiles;
    /* Or a module the host registers from Tork source: its text and its file's
       chunk name ("@path"); the module's type is that module's interface, as
       for an import of the path (docs/toolchain/packages.md#types-of-host-modules).
       The checker zeroes the record before asking. */
    const char *source, *sourcechunk;
    /* A definition's own location, a chunk name such as "@path" unique to the
       package that declares the module: the checker keys the module by it and
       asks for the definition's own imports from it
       (docs/toolchain/packages.md#types-of-host-modules). NULL keys the module
       by its name. */
    const char *origin;
    /* Or a namespace (docs/language/modules.md#sub-modules): its modules'
       names, each asked for as "Namespace.Name". */
    const char *const *modules;
    int nmodules;
} tkt_ModuleSrc;

typedef struct tkt_CheckHost {
    /* The source of import "path", seen from the file named from; sets
       *src (malloc'd, freed by the checker) and *chunkname (malloc'd, freed
       by the checker). With src NULL, only the chunkname is wanted (the
       session may have the file). Returns 0 when a required input is
       unavailable, failing the operation. TKT_LOAD_DYNAMIC (with no output
       buffers) or a missing loader marks a deliberate dynamic host boundary. */
    int (*load)(void *ud, const char *from, const char *path, char **src, size_t *len, char **chunkname);
    /* A registered module (import Name) for the file chunkname from, or ""
       (from NULL) for the standard library's definitions; returns 0 when
       there is none. A selective import Namespace.Name asks for
       "Namespace.Name" first, a namespace's module
       (docs/language/modules.md#sub-modules). */
    int (*module)(void *ud, const char *from, const char *name, tkt_ModuleSrc *out);
    /* The registered module whose members are also globals of the file
       chunkname, or NULL (docs/toolchain/check.md#modules-and-globals); a
       name valid for the session. */
    const char *(*environment)(void *ud, const char *chunkname);
    void *ud;
    int record;                 /* keep names and scopes for tkt_infoat and the others */
    tkt_Report diagnostic;      /* same findings, with originating identity and spans */
    void (*freeud)(void *);     /* successful session owns ud when set */
} tkt_CheckHost;

enum { TKT_LOAD_DYNAMIC = -1, TKT_LOAD_MISSING = 0, TKT_LOAD_SOURCE = 1 };

typedef struct tkt_Checker tkt_Checker;

/* Internal session controls, shared by synchronous tooling hosts. */
enum {
    TKT_OP_OK, TKT_OP_ALLOCATION, TKT_OP_CANCELLED, TKT_OP_MEMORY,
    TKT_OP_WORK, TKT_OP_TYPES, TKT_OP_DEPENDENCIES, TKT_OP_TYPEFUNC, TKT_OP_INVARIANT,
    TKT_OP_INPUT
};
typedef struct tkt_Limits {
    size_t memory;
    uint64_t work, types, dependencies, instructions;
} tkt_Limits;
typedef struct tkt_Usage {
    size_t current, peak;
    uint64_t work, types, dependencies, instructions;
} tkt_Usage;
int tkt_operationerror(tkt_Checker *K);
const char *tkt_operationmessage(int error);
void tkt_limits(tkt_Checker *K, const tkt_Limits *limits);
void tkt_usage(tkt_Checker *K, tkt_Usage *usage);
void tkt_cancel(tkt_Checker *K, int (*cancelled)(void *), void *ud);
/* --effects=strict (docs/toolchain/check.md#effects): nonzero reports E1164 for
   unknown effects where a func promises no suspension or no thrown error. */
void tkt_effects(tkt_Checker *K, int strict);
void tkt_revisions(tkt_Checker *K, uint64_t configuration, uint64_t definitions);
/* Deterministic allocation injection for internal tests; SIZE_MAX disables it. */
void tkt_failallocation(tkt_Checker *K, size_t after);

/* A checking session: imports are checked once per session. Returns NULL
   when out of memory. */
tkt_Checker *tkt_checker(const tkt_CheckHost *host);
/* Checks a file and reports its errors (a file checked before as an import
   reports them now). Returns the number of errors in it, or -1 on an
   operation failure (see tkt_operationerror). */
int tkt_check(tkt_Checker *K, const char *src, size_t len, const char *chunkname);
/* Visit stored findings, including recovered/fatal syntax, without analysis. */
int tkt_diagnostics(tkt_Checker *K, const char *chunkname, tkt_Report each, void *ud);
/* Completed disk-source closure of roots; borrowed bytes remain valid until
   the next analysis. Unknown roots are skipped. Returns -1 on budget/cancel
   or an incomplete retained closure. */
int tkt_sources(tkt_Checker *K, const char *const *roots, int n,
                 void (*each)(void *, const char *, const char *, size_t), void *ud);
/* The first unresolved dynamic call, summarized once per completed file. */
int tkt_unknowncall(tkt_Checker *K, const char *chunkname, uint32_t *start, uint32_t *end);
/* Borrow the retained source for related evidence; generation is private. */
int tkt_evidencesource(tkt_Checker *K, const tkt_Evidence *e, const char **src, size_t *len);
int tkt_lintchecked(tkt_Checker *K, const char *chunkname, const tkt_Lint *opt, char *err, size_t errcap);
/* Checks a new version of a file in the session (the language server's
   edits): its affected importers are reanalyzed before publication. Failed
   analysis retains the previous completed version. Returns as tkt_check. */
int tkt_recheck(tkt_Checker *K, const char *src, size_t len, const char *chunkname);
/* Whether the file chunkname imports dep, directly or through others. */
int tkt_depends(tkt_Checker *K, const char *chunkname, const char *dep);
/* Bytes the session holds, to decide when a fresh one is cheaper. */
size_t tkt_checkerbytes(tkt_Checker *K);
void tkt_checkerfree(tkt_Checker *K);

/* The REPL's :type (docs/toolchain/repl.md): an entry that ran, checked in the
   compiler's REPL mode so later entries see its declarations; and the
   type of an expression with them in scope, written as Tork into out.
   tkt_repltype returns the number of errors it reported. */
void tkt_replentry(tkt_Checker *K, const char *src, size_t len);
int tkt_repltype(tkt_Checker *K, const char *expr, size_t len, char *out, size_t cap);

/* For the language server and the REPL, after tkt_check of that file. */
typedef struct tkt_Info {
    char *type;                 /* the type at the position, written as Tork (malloc'd), or NULL */
    char *doc;                  /* the declaration's /// comment (malloc'd), or NULL */
    char *detail;               /* optional allocation/layout note (malloc'd), or NULL */
    const char *defchunk;       /* the declaration's file, or NULL */
    unsigned defline, defcol;
    uint32_t start, end;        /* the name's byte range */
    uint32_t defpos;            /* the declaration's byte offset */
} tkt_Info;

/* The name at byte offset pos in a checked file. Returns 0 when there is
   none. Free type and doc. */
int tkt_infoat(tkt_Checker *K, const char *chunkname, uint32_t pos, tkt_Info *out);

/* Inlay hints (docs/toolchain/lsp.md): each binding written without an
   annotation whose name starts in [start, end) of a checked file, in source
   order, with the end of its name and its type as tkt_infoat writes it, when
   that type is not Any or Unknown. Returns 0 when the file has no completed
   analysis or memory runs out. */
int tkt_hints(tkt_Checker *K, const char *chunkname, uint32_t start, uint32_t end,
              void (*each)(void *ud, uint32_t at, const char *type), void *ud);

/* Semantic tokens (docs/toolchain/lsp.md): the recorded names starting in
   [start, end) of a checked file, in source order and not overlapping, each
   with a TKT_TOK* type and TKT_TOK* modifier bits. Returns 0 when the file
   has no completed analysis or memory runs out. */
enum { TKT_TOKNAMESPACE, TKT_TOKTYPE, TKT_TOKCLASS, TKT_TOKENUM, TKT_TOKINTERFACE, TKT_TOKENUMMEMBER,
       TKT_TOKFUNCTION, TKT_TOKMETHOD, TKT_TOKPROPERTY, TKT_TOKPARAMETER, TKT_TOKVARIABLE, TKT_TOKSTRUCT };
#define TKT_TOKDECLARATION 1
#define TKT_TOKREADONLY 2
#define TKT_TOKLIBRARY 4
int tkt_tokens(tkt_Checker *K, const char *chunkname, uint32_t start, uint32_t end,
               void (*each)(void *ud, uint32_t start, uint32_t end, int type, int mods), void *ud);

/* tork check --explain (docs/toolchain/check.md#explaining-a-location): the
   evidence for the checked file location [start, end), recomputed on demand
   and rolled back, so the session and its snapshot are unchanged. Strings
   and arrays are malloc'd; free with tkt_explainfree. A located item has a
   chunk (malloc'd) and a byte range; chunk NULL means no location. */
typedef struct tkt_ExplainItem {
    char *message, *chunk;
    uint32_t start, end;
} tkt_ExplainItem;
typedef struct tkt_Explain {
    char *subject;              /* the subject's source text */
    uint32_t start, end;        /* its byte range */
    char *inferred, *expected;  /* Tork types, or NULL */
    unsigned code;              /* the explained diagnostic's id, or 0 */
    char *finding;              /* its message, or NULL */
    uint32_t findstart, findend; /* its byte range */
    tkt_ExplainItem *facts, *limitations;
    uint32_t nfacts, nlimitations;
    char **assumptions, **writes;
    uint32_t nassumptions, nwrites;
    int truncated;              /* detail exceeded its bound: report an operation error */
} tkt_Explain;
/* code 0 selects every diagnostic. Returns 1 with *out filled, 0 when the
   file is not checked or the range is outside its source, -1 on an
   operation failure (tkt_operationerror). */
int tkt_explain(tkt_Checker *K, const char *chunkname, uint32_t start, uint32_t end, unsigned code,
                tkt_Explain *out);
void tkt_explainfree(tkt_Explain *e);

/* tork check --verify (docs/toolchain/check.md#verifying-edits): replace the
   n files chunks[i] with srcs[i] (lens[i] bytes), recheck them and their
   importers, call visit while that candidate analysis is current (the
   tkt_sources, tkt_diagnostics, tkt_unknowncall and tkt_evidencesource
   readers see it), then roll everything back. Returns 1, or -1 on an
   operation failure (tkt_operationerror). */
int tkt_overlay(tkt_Checker *K, const char *const *chunks, const char *const *srcs, const size_t *lens, int n,
                void (*visit)(void *ud), void *ud);

/* The proven E1001 nil-default fix for an explanation of the checked file
   chunkname whose current source is src (docs/toolchain/check.md#explaining-a-location):
   replace [start, end) with text, "(subject ?? dflt)". It is offered only
   when a tkt_overlay check of that edit removes the finding without a new
   error. Returns 1 with *out filled (free with tkt_fixfree), else 0. */
typedef struct tkt_Fix {
    char *text;                 /* malloc'd */
    const char *dflt;           /* the default: "", 0, 0i or false */
    uint32_t start, end;
} tkt_Fix;
int tkt_fix(tkt_Checker *K, const char *chunkname, const char *src, size_t len, const tkt_Explain *e,
            tkt_Fix *out);
void tkt_fixfree(tkt_Fix *f);

/* Completion at pos: each candidate's name and kind ("local", "function",
   "field", "method", "module", "type", "keyword", "global"). */
void tkt_complete(tkt_Checker *K, const char *chunkname, const char *src, size_t len, uint32_t pos,
                  void (*each)(void *ud, const char *name, const char *kind, const char *type), void *ud);

/* Every reference to the declaration at (defchunk, defpos) in the files
   checked so far: each file and byte range. */
void tkt_references(tkt_Checker *K, const char *defchunk, uint32_t defpos,
                    void (*each)(void *ud, const char *chunkname, uint32_t start, uint32_t end), void *ud);

/* ---- The language server's outline and folding (docs/toolchain/lsp.md). ---- */

enum {
    TKT_SYMCLASS, TKT_SYMENUM, TKT_SYMEXTENSION, TKT_SYMPROTOCOL, TKT_SYMFUNC,
    TKT_SYMMETHOD, TKT_SYMINIT, TKT_SYMDEINIT, TKT_SYMSUBSCRIPT, TKT_SYMOPERATOR, TKT_SYMPROPERTY,
    TKT_SYMCASE, TKT_SYMLET, TKT_SYMVAR, TKT_SYMALIAS, TKT_SYMTYPEFUNC, TKT_SYMIMPORT, TKT_SYMSTRUCT
};

/* A declaration: its name (in src), kind, depth (1 for a type's member,
   after the type), and byte ranges: the whole declaration, its name, and
   the end of its signature (before a body or a value). */
typedef struct tkt_Symbol {
    const char *name;
    size_t namelen;
    int kind;
    int depth;
    uint32_t start, end;
    uint32_t namestart, nameend;
    uint32_t sigend;
} tkt_Symbol;

/* Each top-level declaration of src (imports too, named by the name they
   bind) and each member of its types, in source order. A syntax error is passed over. Returns 0 when out of memory. */
int tkt_symbols(const char *src, size_t len, void (*each)(void *ud, const tkt_Symbol *s), void *ud);

/* The ranges of src that fold, as byte ranges: a bracket pair that spans
   lines (TKT_FOLDBLOCK, end at the closing bracket), a block comment or
   run of line comments, a multi-line string, a run of imports (end at
   their last byte). Returns 0 when out of memory. */
enum { TKT_FOLDBLOCK, TKT_FOLDCOMMENT, TKT_FOLDSTRING, TKT_FOLDIMPORTS };
int tkt_folds(const char *src, size_t len, void (*each)(void *ud, uint32_t start, uint32_t end, int kind), void *ud);

/* Signature help at pos (docs/toolchain/lsp.md): the call whose parentheses
   hold pos, its callee's name and type written as Tork in label (malloc'd),
   each parameter's byte range in label, the parameter at pos (the commas
   before it), and the callee's /// comment in doc (malloc'd, or NULL).
   Returns 0 when pos is in no call with a known function. */
#define TKT_MAXPARAMS 32
typedef struct tkt_Signature {
    char *label;
    char *doc;
    uint32_t nparams;
    uint32_t params[TKT_MAXPARAMS][2];
    uint32_t active;
} tkt_Signature;
int tkt_signature(tkt_Checker *K, const char *chunkname, uint32_t pos, tkt_Signature *out);

/* ---- Release hardening tools (docs/toolchain/build.md). ---- */

typedef void (*tkt_SymProtoCb)(void *ud, uint32_t bcid, const char *name,
                               uint32_t linedefined, const uint32_t *pcs,
                               const uint32_t *lines, uint32_t npairs);
/* Extracts per-prototype debug metadata from a canonical unstripped chunk.
   Returns 1 on success, 0 on malformed input or OOM. */
int tkt_symmap_extract(const char *bc, size_t size, tkt_SymProtoCb cb, void *ud);

/* Build-profile diversification and encryption at rest (docs/toolchain/build.md). */
typedef struct tkt_Profile {
    uint64_t seed;
    uint8_t bc_magic[4];
    uint8_t bn_magic[4];
    uint8_t fp;               /* nonzero fingerprint 1..255 */
    uint8_t word0_layout;     /* 0..3 */
    uint8_t op_map[256];      /* canonical opcode -> profiled opcode */
    uint8_t op_inv[256];      /* profiled opcode -> canonical opcode */
    uint8_t k_map[16];        /* canonical constant tag -> profiled tag */
    uint8_t k_inv[16];        /* profiled constant tag -> canonical tag */
    uint8_t bi_map[64];       /* canonical builtin id -> profiled builtin id */
    uint8_t bi_inv[64];       /* profiled builtin id -> canonical builtin id */
    uint8_t key[32];          /* ChaCha20 key */
    uint32_t key_a[8];        /* split key shares emitted into TORK_PROFILE_HEADER */
    uint32_t key_b[8];
    uint64_t nonce_seq;       /* monotonic nonce counter per build */
} tkt_Profile;

void  tkt_profile_init(tkt_Profile *p, uint64_t seed);
void  tkt_profile_header(const tkt_Profile *p, int encrypt, tkt_Write out, void *ud);
char *tkt_profile_remap_chunk(tkt_Profile *p, const char *bc, size_t size, int encrypt, size_t *outsize);
char *tkt_profile_harden_bundle(tkt_Profile *p, const char *bundle, size_t size, int encrypt, size_t *outsize);

/* Whole-program symbol, field and call-label mangling (docs/toolchain/build.md). */
typedef struct tkt_MangleOpt {
    int strict;                     /* 0: pin dynamic Any boundaries; 1: fail on unpinned dynamic boundaries */
    uint64_t seed;                  /* 0: declaration order; nonzero: seeded shuffle */
    const char *const *keep;        /* NULL-terminated list of symbol or Type.member names to keep */
    int keep_exports;               /* 1 for library products: pin public exports of entry_chunks */
    const char *const *entry_chunks;/* NULL-terminated list of library entry chunk names (when keep_exports) */
} tkt_MangleOpt;

typedef void (*tkt_MangleFileCb)(void *ud, const char *chunkname, const char *src, size_t len);
typedef void (*tkt_MangleSymCb)(void *ud, const char *mangled, const char *orig);

/* Mangles the product files chunks[0..nchunks-1] already checked in K (with
   record = 1). Calls on_file for each rewritten source and on_sym for each
   mangled->original mapping. Returns 1 on success, or 0 with err filled. */
int tkt_mangle(tkt_Checker *K, const char *const *chunks, int nchunks, const tkt_MangleOpt *opt,
               tkt_MangleFileCb on_file, tkt_MangleSymCb on_sym, void *ud, char *err, size_t errcap);

#endif
