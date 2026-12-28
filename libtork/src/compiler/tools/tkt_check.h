/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The type checker's internals
** (docs/toolchain/check.md, docs/toolchain/lsp.md): types, declared types, the session and its files. tkt_types.c
** builds, compares and prints types; tkt_check.c walks the resolved AST;
** tkt_typefunc.c runs type functions.
*/
#ifndef TKT_CHECK_H
#define TKT_CHECK_H

#include "tkt_front.h"
#include "tkt_flow.h"
#include "tkt_tools.h"

/* An interned name, shared by every file of a session (each file's
   compiler interns its own tkc_Name). */
typedef struct Atom {
    struct Atom *next;
    uint32_t hash, len;
    char s[1];
} Atom;

typedef struct Ty Ty;
typedef struct Class Class;
typedef struct File File;
typedef struct File tkt_Analysis;
typedef struct Summary Summary;

/* Checker-owned effect paths. Prefixes form a finite source-observed vocabulary.
   A NULL string on a wildcard never denotes a named field. */
enum { ROOT_LOCAL, ROOT_PARAM, ROOT_RECEIVER, ROOT_CAPTURE, ROOT_MODULE };
enum { KEY_ROOT, KEY_STRING, KEY_NUMBER, KEY_INTEGER, KEY_BOOL, KEY_WILD, KEY_TAIL };
typedef struct EffectPath {
    struct EffectPath *next, *parent;
    const tkc_Local *root;
    Atom *key;
    union { double number; int64_t integer; } keyvalue;
    uint32_t depth, parameter;
    uint8_t kind, rootkind, observed;
} EffectPath;

enum { EFFECT_BIND, EFFECT_WRITE, EFFECT_RETURN, EFFECT_CALL,
       EFFECT_THROW, EFFECT_SUSPEND, EFFECT_DISPATCH, EFFECT_DEFAULTS };
enum { CALLBACK_IMMEDIATE = 1, CALLBACK_DEFERRED = 2,
       CALLBACK_ESCAPING = 4, CALLBACK_UNRESOLVED = 8 };
enum { EFFECT_CONDITIONAL = 1, EFFECT_PROTECTED = 2, EFFECT_DEFERRED = 4,
       EFFECT_PARALLEL = 8, EFFECT_COMPOUND = 16 };
typedef struct Effect {
    struct Effect *next;
    const tkc_Node *node, *value;
    EffectPath *path, *valuepath;
    const tkc_Func *callee;     /* directly resolved source declaration, if any */
    uint32_t pos, end, order;
    uint8_t kind, context, callback;
} Effect;

typedef struct SummaryOrder {
    struct SummaryOrder *next, *tail;
    uint32_t order;
} SummaryOrder;

typedef struct SummaryWrite {
    struct SummaryWrite *next, *snapshotparent;
    EffectPath *path, *valuepath;
    File *file;
    const Effect *origin;
    EffectPath *snapshot;
    uint32_t order, snapshotorder;
    SummaryOrder *suborder, *snapshotsuborder;
    const tkc_Node *flowsite;   /* the site writeflow last found not guaranteed */
    uint8_t context, prefix, guaranteed;
} SummaryWrite;

typedef struct SummaryEvent {
    SummaryWrite *write;
    uint32_t index;
    uint8_t snapshot;
} SummaryEvent;

typedef struct Alias {
    struct Alias *next;
    const tkc_Local *local;
    const void *object;         /* immutable identity; NULL never proves an alias */
} Alias;

typedef struct Mutation {
    struct Mutation *next, *allnext;
    EffectPath *path;
    const SummaryWrite *write;
    const void *object;
    uint64_t serial;
} Mutation;

typedef struct ObjectView {
    struct ObjectView *next;
    const void *parent;
    EffectPath *path;
    const Mutation *history;
    uint64_t serial;
} ObjectView;

typedef struct SummaryCallback {
    struct SummaryCallback *next;
    EffectPath *path;
    File *file;
    const Effect *origin;
    uint8_t usage;
} SummaryCallback;

typedef struct SummaryInput {
    EffectPath *snapshot;
    SummaryWrite *snapshotparent;
    uint32_t order;
    SummaryOrder *suborder;
} SummaryInput;

typedef struct SummaryInvocation {
    struct SummaryInvocation *next;
    EffectPath *callback;
    EffectPath **arguments;
    SummaryInput *inputs;
    uint32_t nargument;
    File *file;
    const Effect *origin;
    uint32_t order;
    SummaryOrder *suborder;
    uint8_t usage, context;
} SummaryInvocation;

typedef struct SummaryEdge {
    struct SummaryEdge *next, *setter, *iteration, *completion, *deferred, *resulttask, *initializers;
    Summary *callee;
    const Effect *call;
    SummaryOrder *callsuborder;
    const tkc_Node *receiver;   /* implicit first argument of a resolved method */
    const tkc_Node **actuals;   /* source arguments, including implicit operands */
    EffectPath **arguments, **captures;
    SummaryInput *argumentinputs, *captureinputs;
    const tkc_Func **argumentfunctions, **capturefunctions;
    struct SummaryEdge **argumentbodies, **capturebodies;
    struct SummaryEdge **argumentcalls, **capturecalls; /* values from earlier calls */
    uint32_t nargument, ncapture;
    uint8_t dependencyonly;    /* analyze a passed body without executing it */
    uint8_t taskusage;         /* scheduling boundary: immediate/deferred */
    uint8_t taskstate;         /* preparing: 1 pending, 2 conditional completion */
    uint8_t beforeyield;       /* call occurs before a possible suspension */
    uint8_t prefixonly;        /* immediate part of a spawned task */
    uint8_t constructor;       /* fresh self precedes explicit arguments */
    uint8_t defaults;          /* constructor defaults run before explicit arguments */
    uint8_t issetter;
    uint8_t reversed;          /* comparison arguments reverse evaluation order */
} SummaryEdge;

/* Pending is the lattice bottom. After convergence it still proves no value
   relationship (an ungrounded recursive return), never nontermination. */
enum { RESULT_PENDING, RESULT_ALIAS, RESULT_LITERAL, RESULT_FRESH, RESULT_UNKNOWN };
typedef struct SummaryValue {
    EffectPath *path;
    const tkc_Node *literal;
    File *file;
    const Effect *origin;
    uint8_t kind, unresolved;
} SummaryValue;

typedef struct SummaryReturn {
    struct SummaryReturn *next;
    const Effect *origin;
    SummaryEdge *call;
    SummaryValue value;
} SummaryReturn;

enum { SUMMARY_THROWS = 1, SUMMARY_SUSPENDS = 2, SUMMARY_UNKNOWN_CALL = 4,
       SUMMARY_UNKNOWN_DISPATCH = 8, SUMMARY_UNKNOWN_WRITE = 16,
       SUMMARY_UNBOUNDED = 32, SUMMARY_RECURSIVE = 64,
       SUMMARY_MUTATES_OUTER = 128, SUMMARY_CALLS_IMPURE = 256,
       SUMMARY_CALLS_UNBOUNDED = 512 };

/* A small deduplicated list of interned host effect tags (@effect / @forbid). */
typedef struct EffectList {
    Atom **v;
    uint32_t n;
} EffectList;

/* A host-declared domain effect (`effect Name`). */
typedef struct EffectDecl {
    struct EffectDecl *next;
    Atom *name;
    File *file;
    uint32_t pos;
    uint8_t ispublic;
} EffectDecl;

struct Summary {
    Summary *next;
    File *file;
    const tkc_Func *decl;
    uint64_t generation, configuration, definitions;
    EffectPath *paths;
    EffectPath **pathindex;     /* paths by identity (pathpart), open addressing */
    uint32_t pathmask;
    Effect *first, *last;
    SummaryWrite *writes, *snapshots;
    SummaryOrder *orders;
    SummaryEvent *events;
    uint32_t nwrite, nevent;
    SummaryCallback *callbacks;
    SummaryInvocation *invocations;
    SummaryEdge *edges;
    SummaryReturn *returns;
    const tkc_ECall *taskschedule;
    SummaryValue result;
    uint32_t neffect, npath;
    uint32_t effects, graphindex;
    EffectList hosteffects;     /* direct @effect(...) + transitive callee host effects */
    File **hosteffectfile;      /* evidence file per hosteffects[i] */
    uint32_t *hosteffectpos;    /* evidence pos (origin) per hosteffects[i] */
    uint32_t *hosteffecthere;   /* call-site pos inside this function per hosteffects[i] */
    uint32_t mutpos, unboundedpos, recursivepos, impurepos, unboundedcallpos;
    Atom *impurename, *unboundedname;
    uint8_t collected;         /* direct facts complete; does not mean solved/pure */
    uint8_t declaredthrows, declaredasync, bodyunknown;
    uint8_t preparing, prepared, solved;
    uint8_t taskreturnchecked, completionproof; /* 0 unset, proof 1 yes/2 unresolved */
};

/* Type kinds. */
enum {
    K_ANY, K_UNKNOWN, K_NEVER, K_NIL, K_BOOL, K_NUMBER, K_INT, K_STRING,
    K_VECTOR, K_BUFFER, K_THREAD, K_USERDATA,
    K_TABLEANY,     /* Table: any table */
    K_FUNCANY,      /* Function: any function */
    K_SINGLE,       /* a string or boolean literal type */
    K_UNION, K_INTER,
    K_TABLE,        /* a shape, array or map */
    K_FUNC,
    K_CLASS,        /* an instance of a struct, class, enum or protocol */
    K_TYPEOBJ,      /* the value naming a struct, class or enum */
    K_GENERIC,      /* a type parameter */
    K_GPACK,        /* each T */
    K_LAZY,         /* a type alias not yet resolved (recursion) */
    K_META          /* T.Type of a generic T not yet bound (docs/language/type-annotations.md#metatypes) */
};

/* A list of types: values, parameters or results. tail is the type of
   the rest (T... or a K_GPACK), or NULL when the list is exact. */
typedef struct TList {
    uint32_t n;
    Ty **v;
    Ty *tail;
} TList;

/* Field access, as tkc's TKC_ACC_*. */
enum { ACC_VAR, ACC_LET, ACC_SET };

typedef struct Field {
    Atom *name;
    Ty *t;
    uint8_t acc;
    File *file;                 /* where it is declared, or NULL */
    uint32_t pos;
} Field;

typedef struct Shape {
    File *owner;
    Field *f;
    uint32_t n, cap;
    Ty *key, *val;              /* the indexer, or NULL */
    uint8_t dictionary;         /* ordinary dictionary reads may be nil */
    uint8_t open;               /* a table literal: other fields read as Any, writes add */
    Atom *name;                 /* a type alias's name, for messages */
} Shape;

/* Decidable contract AST (M3: @requires / @ensures). */
enum { CT_NONE, CT_PARAM, CT_RESULT, CT_NUM, CT_BOOL, CT_COUNT };
enum { CP_NONE, CP_NONNIL, CP_ISNIL, CP_ISTYPE, CP_CMP };
enum { NF_CONST, NF_LOCAL, NF_COUNT };

typedef struct ContractTerm {
    uint8_t kind;               /* CT_* */
    uint16_t idx;               /* CT_PARAM / CT_COUNT: parameter index (0 = self for methods) */
    double num;                 /* CT_NUM */
    int bval;                   /* CT_BOOL */
} ContractTerm;

typedef struct ContractPred {
    uint8_t kind;               /* CP_* */
    uint8_t op;                 /* CP_CMP: TKC_BLT..TKC_BGE, TKC_BEQ, TKC_BNE */
    ContractTerm lhs, rhs;
    Ty *ty;                     /* CP_ISTYPE */
} ContractPred;

typedef struct ContractClause {
    uint8_t is_ensures;
    uint8_t has_implies;
    uint32_t pos;
    ContractPred cond;          /* when has_implies */
    ContractPred pred;
} ContractClause;

/* Function safety attribute flags (Fn.attrs). */
#define FN_PURE    1
#define FN_NOTHROW 2
#define FN_BOUNDED 4

typedef struct Fn {
    TList par, ret;
    Atom **labels;              /* per parameter (entries NULL for none); NULL when unknown */
    uint8_t *skip;              /* per parameter: 1 when a call may leave it out before a later
                                   argument (a default, = nil in a type); NULL for none */
    uint32_t nreq;              /* parameters an argument must be given for */
    uint32_t ngen;
    Ty **gen;                   /* K_GENERIC and K_GPACK */
    uint8_t async;
    uint8_t throws;             /* erased permission; no compatibility check yet */
    uint8_t method;             /* the first parameter is self */
    uint8_t discardable;        /* @discardableResult on its declaration */
    uint8_t attrs;              /* FN_PURE | FN_NOTHROW | FN_BOUNDED */
    EffectList effects;         /* @effect(...) */
    EffectList forbids;         /* @forbid(...) */
    const tkc_Attr *contracts;  /* @requires/@ensures list (owned by declfile) */
    ContractClause *clauses;    /* validated decidable contract clauses */
    uint32_t nclause;
    uint8_t clausesparsed;
    File *declfile;             /* file declaring this function/signature */
    const tkc_Func *declfunc;   /* source function, or NULL for native/type signatures */
    Atom *name;
} Fn;

/* A member of a declared type. */
enum { M_PROP, M_METHOD, M_STATIC, M_CASE, M_OP, M_INIT };

typedef struct Mem {
    Atom *name;
    Ty *t;                      /* property type, function type, case type */
    uint8_t kind;
    uint8_t let;
    uint8_t override;
    uint8_t hasdef;             /* property: has a default */
    File *file;
    uint32_t pos;
    const tkc_Member *m;
} Mem;

/* Declared type kinds. */
enum { C_CLASS, C_ENUM, C_PROTOCOL };

struct Class {
    Atom *name;
    uint8_t kind;
    uint8_t native;             /* from a definition file */
    uint8_t filled;             /* members are known */
    uint8_t hassub;             /* a subscript: unknown fields read as Any */
    uint8_t openparent;         /* a parent known only at runtime: the same */
    uint8_t is_value;           /* struct: flat fixed-layout value type */
    Class *parent;
    uint32_t nproto;
    Class **protos;
    Mem *mems;
    uint32_t nmem, capmem;
    uint32_t ngen;
    Ty **gen;
    Ty *self;                   /* the instance type with its own parameters */
    Ty *typeobj;
    Fn *ctor;
    File *file;
    uint32_t pos;
    const tkc_SType *decl;
    Ty *raw;                    /* enum: the raw value type, or NULL */
};

struct Ty {
    uint8_t k;
    uint8_t flags;
    union {
        struct { Atom *s; int b; } lit;             /* K_SINGLE: string s, else boolean b */
        struct { uint32_t n; Ty **v; } set;         /* K_UNION, K_INTER */
        Shape *tab;
        Fn *fn;
        struct { Class *c; Ty **args; uint32_t nargs; } cls;        /* K_CLASS, K_TYPEOBJ */
        struct { Atom *name; Ty *bound; uint32_t id; } gen;
        struct { struct TypeDef *def; } lazy;
        struct { Ty *of; } meta;    /* K_META */
    } u;
};

/* Type flags. */
#define TF_ERROR 1      /* Any standing for an error already reported */

/* A named type in a scope: an alias, a declared type, or a type function. */
typedef struct TypeDef {
    Atom *name;
    uint8_t state;              /* 0 new, 1 resolving, 2 done */
    uint8_t ispublic;
    File *file;
    uint32_t pos;
    const tkc_TypeAlias *alias;
    const tkc_TypeFunc *tfunc;
    Class *cls;
    Ty *t;                      /* resolved alias (with gen as its parameters) */
    uint32_t ngen;
    Ty **gen;
    struct TypeDef *next;       /* hash chain */
    struct TypeDef *nextimport; /* unresolved import aliases of one loading module */
} TypeDef;

/* A recorded name for the language server: a use or a declaration. */
typedef struct Ref {
    uint32_t pos, end;
    Ty *t;
    File *deffile;
    uint32_t defpos;
    uint8_t kind;               /* RK_* */
    uint8_t provenance;         /* FACT_* trust at this occurrence */
    uint8_t flags;              /* RF_* */
} Ref;

enum { RK_LOCAL, RK_FIELD, RK_GLOBAL, RK_TYPE, RK_MODULE };

/* Ref flags (docs/toolchain/lsp.md): a declaration; a binding written
   without an annotation, for inlay hints; an enum case. */
enum { RF_DECL = 1, RF_INFER = 2, RF_CASE = 4 };

/* A local's scope, for completion. */
typedef struct Scope {
    const tkc_Local *l;
    uint32_t from, to;          /* visible in [from, to) */
} Scope;

typedef struct Err {
    uint32_t pos, end;
    char *msg;
    uint16_t code;
    uint8_t severity, completeness;
    tkt_Evidence *related;
    uint32_t nrelated;
    const char *fixtitle;       /* a safe fix (docs/toolchain/lint.md#fixes), or NULL */
    tkt_Edit *edits;
    uint32_t nedits;
} Err;

/* Annotations reported by the parser, by (what, pos). */
typedef struct Import {
    struct Import *next;
    struct Import *nextroot;    /* File.roots: one import per module binding */
    Atom *name;
    Ty *module;
    char *chunk;                /* the imported file's chunkname, or NULL */
    const tkc_SImport *decl;
    int sub;                    /* a namespace's module: module is that module */
} Import;

typedef struct Ann {
    uint32_t pos;
    uint8_t what;
    void *info;
} Ann;

enum { FACT_PROVEN, FACT_CONTRACT, FACT_UNRESOLVED };
enum { FACT_TYPE, FACT_NARROW, FACT_REACH, FACT_COVERAGE, FACT_UNINIT };
typedef struct Fact {
    const tkc_Node *node;
    Ty *type;
    File *causefile;
    uint32_t pos, end, cause;
    uint8_t provenance, kind, termination;
} Fact;

struct File {
    File *next;
    File *worknext;
    tkt_Checker *owner;
    char *chunk;
    char *src;
    size_t len;
    tkt_Src S;
    struct Chunk *arena;
    char *ap, *aend;
    uint64_t visit;
    int invalid, requested, retained;
    int library, sharedwrite;
    int parsed;                 /* S is open */
    int checking, checked;
    uint32_t declarationnext;   /* next top-level declaration; advances before following an import */
    int declaring, declared;    /* headers started / complete, including reentrant cycle completion */
    int interfacecycle;         /* declarations participate in the active import cycle */
    int reported;
    int syntax;                 /* a syntax error, reported */
    int dead;                   /* replaced by a newer version (tkt_recheck) */
    const char *environment;   /* tkt_CheckHost.environment's module, or NULL */
    const char *origin;         /* a definition's tkt_ModuleSrc.origin: its imports are asked from it */
    Shape *env;                 /* and its members, when this file was last checked */
    int unknowneffects;
    uint32_t effectstart, effectend;
    Fact *facts;
    uint32_t nfact, capfact;
    uint64_t generation;
    Summary *summaries;
    Summary *solvedsummaries;   /* cached boundary; newer summaries precede it */
    int isdefs;                 /* a definition file */
    Ann *anns;
    uint32_t nann, capann, annmask;
    uint32_t *annidx;           /* open addressing: index + 1 */
    TypeDef **types;            /* the file's type names */
    uint32_t tmask;
    EffectDecl *edecls;         /* host-declared domain effect tags (`effect Name`) */
    Ty *module;                 /* what an import of it gives */
    Ty *exports;                /* public types, as a shape of K_TYPEOBJ / aliases */
    Err *errs;
    uint32_t nerr, caperr, nerrors;
    Err *serrs;                 /* syntax errors the parser passed over */
    uint32_t nserr, capserr;
    Ref *refs;
    uint32_t nref, capref;
    Scope *scopes;
    uint32_t nscope, capscope;
    uint32_t *close;            /* per item: the index of its closing brace + 1, or 0 */
    struct Import *imports;     /* module-level imports, for Module.Type */
    struct Import *roots;       /* the first import of each module binding: the
                                   selections of one module share its root */
    uint32_t nroots;
    struct ImportKey *importkeys; /* roots by declaration, local and root binding,
                                     sorted for importof; built for nimportroots */
    uint32_t nimportkeys, nimportroots;
    TypeDef *importalias;       /* loading import aliases, linked by nextimport until publication */
    TList vararg;               /* the main chunk's `...` */
};

/* A fact about another immutable local that holds while this local is
   truthy (docs/toolchain/check.md, protected calls). */
typedef struct Correlation {
    struct Correlation *next;
    const tkc_Local *target;
    Ty *t;
} Correlation;

/* A local's type. */
typedef struct Var {
    Ty *t;
    Ty *decl;                   /* its annotation, or NULL */
    uint32_t defpos;
    uint8_t provenance;
    uint8_t dynmeta;            /* given a metatable that is not a source type */
    File *file;
    Correlation *corr;          /* facts implied by this local being truthy */
    uint8_t contained;          /* 0 unknown, 1 only indexed in place, 2 escapes */
    uint8_t fresh;              /* never rebound; initialized by a table literal */
    uint8_t nestedbind;         /* 0 unknown, 1 rebound by a nested function, 2 not */
    uint8_t sealmodule;         /* a module-level let literal: its top level may fill it */
    const tkc_Node *sealed;     /* a let's table literal, read-only (docs/language/variables.md) */
    uint32_t letpos;            /* its `let` keyword, for E1168's fix */
} Var;

/* Pointer keys to values. */
typedef struct PMap {
    const void **k;
    void **v;
    uint32_t mask, n;
} PMap;

/* A narrowing of a stable access path. l/field retain legacy local helpers. */
typedef struct Narrow {
    EffectPath *path;
    const void *object;
    const tkc_Local *l;
    Atom *field;
    Ty *t;
    uint64_t mutation;
    const Mutation *write;     /* direct assignment establishing this value */
    Atom *tag;                 /* a discriminant field: writing it ends the fact */
    uint8_t presence;          /* a dictionary key-presence proof */
    uint8_t numop;             /* nonzero: numeric bound fact (TKC_BLT..TKC_BGE, TKC_BEQ, TKC_BNE) */
    uint8_t numrhs;            /* NF_CONST, NF_LOCAL, NF_COUNT */
    uint8_t provenance;        /* FACT_PROVEN or FACT_CONTRACT */
    double numval;             /* when numrhs == NF_CONST */
    const tkc_Local *rhs;      /* when numrhs == NF_LOCAL or NF_COUNT */
    File *causefile;           /* the condition, call or store establishing it, for explain */
    uint32_t cause;
} Narrow;

/* An evaluated value seen by tkt_explain's probe. */
typedef struct ProbeValue {
    const tkc_Node *node;
    Ty *type;
    const Mutation *write;      /* the known write establishing or ending a fact */
    File *causefile;            /* the narrowing's cause, when narrowed */
    uint32_t cause, effect;     /* effect: a later unresolved boundary */
    uint8_t provenance, narrowed, presence, haseffect;
} ProbeValue;

/* tkt_explain's on-demand probe; absent during ordinary checks. */
typedef struct Probe {
    const char *chunk;
    File *file;                 /* the probed file's analysis */
    uint32_t start, end;
    unsigned code;
    ProbeValue expr, last, subject;
    uint32_t exprstart, exprend;
    int hasexpr, hassubject;
    Ty *got, *want;             /* a pending mismatch at the selection */
    uint32_t wantpos;
    Ty *expected;
    unsigned diag;
    const char *diagmsg;
    uint32_t diagstart, diagend;
    const tkc_ECall *call;      /* the call whose callee is selected */
    PMap inits;                 /* tkc_Local -> its initializer */
    PMap dictreads;             /* EINDEX reads made optional by a dictionary */
    uint32_t effect;
    int haseffect, syntax;
} Probe;

typedef struct Chunk {
    struct Chunk *next;
    size_t size;
    File *owner;
    size_t used;
} Chunk;

/* The function being checked. */
typedef struct FnCtx {
    struct FnCtx *up;
    const tkc_Func *f;
    TList *ret;                 /* the declared results, or NULL */
    Ty *inferred;               /* the join of returned values' first types, for closures */
    TList *inferredall;
    int returns;
    int async;
    Class *cls;                 /* the type of its methods */
    int init;                   /* an init: let properties may be set */
    int ctxret;                 /* ret comes from the context (a closure) */
    int immediate;              /* a closure invoked only during the call it is passed to */
    uint32_t handled;           /* inside do with a catch that takes every error, or try? */
} FnCtx;

typedef struct Assume { Ty *a, *b; } Assume;

struct tkt_Checker {
    tkt_CheckHost host;
    Chunk *chunks;
    Chunk *globalarena;
    char *ap, *aend;
    Atom **atoms;
    uint32_t amask, natoms;
    File *files;
    File *cur;                  /* the file being checked */
    union KAlloc *allocations;
    union KAlloc *largealloc[256];
    struct KOperation *operation;
    tkt_Limits limits;
    tkt_Usage usage;
    int operationerror;
    uint32_t recdepth;
    int (*cancelled)(void *);
    void *cancelud;
    size_t failafter;
    uint64_t generation, configuration, definitions, dependencyrevision, traversal;
    uint64_t operationgeneration;
    int revisionsdirty;
    File *std;                  /* the standard library's definitions */
    Shape *globals;             /* the standard library's globals */
    Shape *primext[3];          /* String, Vector and Buffer methods from definition files */
    TypeDef **stdtypes;
    uint32_t stdmask;
    PMap ifaces;                /* a module type's Shape -> its interface (docs/language/modules.md) */
    PMap ifacemodules;          /* an interface's Shape -> its module type */
    PMap vars;                  /* tkc_Local -> Var */
    PMap fns;                   /* tkc_Func -> Fn */
    PMap summaries;             /* tkc_Func -> file-owned Summary, never a Fn */
    PMap summarycalls;          /* resolved call expression -> SummaryEdge */
    uint32_t nsolve;            /* effect solves finished: tells one that another ran inside it */
    Alias *aliases;
    ObjectView *objectviews;
    const void *lastobject;
    Mutation *mutations, *allmutations;
    uint64_t mutationserial;
    const Mutation *readmutation, *errorwrite;
    Probe *probe;               /* tkt_explain only */
    File *narrowfile, *readnarrowfile; /* narrowing cause in effect / of the last lookup hit */
    uint32_t narrowpos, readnarrowpos;
    uint8_t readnarrowed, readpresence, narrowprov, readprovenance;
    PMap classes;               /* tkc_SType and tkc_TypeInfo -> Class */
    PMap fieldpos;              /* tkc_EField -> its name's offset + 1 */
    PMap immediates;            /* closure tkc_Func -> non-NULL: only invoked during its call */
    const tkc_ECall *appliedcall; /* the call applyfn last completed, and its signature */
    uint32_t trydepth;          /* inside the operand of try or try? */
    uint8_t strict;             /* --effects=strict */
    uint32_t polls;             /* work units since the last cancellation poll */
    Fn *appliedfn;
    Atom *a_self, *a_init, *a_string, *a_vector, *a_buffer, *a_void, *a_tablemethods, *a_alloc;
    Narrow *nar;
    uint32_t nnar, capnar;
    FnCtx *fn;
    Ty **gscope;                /* generic parameters in scope */
    uint32_t ngscope, capgscope;
    uint32_t genid;
    uint32_t scopeto;
    int ctxret;
    const tkc_Node *awaited;
    uint32_t cause;
    const tkc_Func *substfn;    /* a predicate helper being applied at a call */
    const tkc_ECall *substcall; /* its call: parameter i reads args[i] */
    File *causefile;
    const tkc_Node *lastvalue;  /* transient initializer, not a second type graph */
    uint64_t lastvaluegeneration, lastbindinggeneration;
    uint32_t lastbindingpos;
    uint8_t lastvalueprovenance, lastbindingprovenance;
    int importdepth;
    int depth;
    Assume *assumed;
    uint32_t nassumed, capassumed;
    int record;                 /* keep Refs and Scopes */
    int quiet;                  /* errors are only counted (overload trials) */
    int replmode;               /* the next file opened is a REPL entry */
    File **replfiles;           /* the REPL's entries, in order */
    uint32_t nrepl, caprepl;
    Shape *replglobals;         /* their top-level declarations */
    int failed;
    int oom;
    jmp_buf *jmp;
    struct Module *mods;
    struct Pending *pending;    /* function bodies checked after the module's statements */
    Ty *vararg;                 /* the main chunk's `...` */
    void *tfstate;              /* tkt_typefunc.c's state */
    /* Type names for messages, used in turn: kept here rather than on the
       stack of the recursive checking functions, so the deepest nesting
       the parser allows fits a small thread stack. */
    char tsbuf[4][200];
    unsigned tsnext;
};

typedef tkt_Checker K;

enum { KWORK_AST, KWORK_TYPES, KWORK_DEPENDENCY, KWORK_INSTRUCTION };
void kworkslow(K *k, int error);
static inline void kwork(K *k, int category, uint64_t amount)
{
    uint64_t *used, limit;
    int error;
    switch (category) {
    case KWORK_TYPES: used = &k->usage.types; limit = k->limits.types; error = TKT_OP_TYPES; break;
    case KWORK_DEPENDENCY: used = &k->usage.dependencies; limit = k->limits.dependencies; error = TKT_OP_DEPENDENCIES; break;
    case KWORK_INSTRUCTION: used = &k->usage.instructions; limit = k->limits.instructions; error = TKT_OP_TYPEFUNC; break;
    default: used = &k->usage.work; limit = k->limits.work; error = TKT_OP_WORK; break;
    }
    if (amount > limit || *used > limit - amount) {
        kworkslow(k, error);
        return;
    }
    *used += amount;
    /* Cancellation is polled every 256 units of work (allocations poll too):
       a host callback per unit dominated effect analysis (R1). */
    if (k->cancelled && (++k->polls & 255) == 0) kworkslow(k, TKT_OP_OK);
}
void kabort(K *k, int error);
void *kalloc(K *k, size_t n);
void *kcalloc(K *k, size_t n, size_t size);
void *krealloc(K *k, void *p, size_t n);
void kfree(K *k, void *p);
void *kfilealloc(File *f, void *p, size_t n);
void kowner(K *k, void *p, File *owner, int immutable);
void kmarkarena(K *k, void *p);
void ktouch(K *k, const void *p);
static inline void ktouchfile(K *k, File *f, const void *p)
{
    if (k->operation && f && f->generation <= k->operationgeneration) ktouch(k, p);
}
void *kfrontalloc(void *ud, void *p, size_t old, size_t n);
void *kvmalloc(void *ud, void *p, size_t old, size_t n);
int kbegin(K *k);
void krollback(K *k);
void kcommit(K *k);
void kfreeall(K *k);
int kownedby(K *k, const void *p, File *f);
void ksharedtype(K *k, const void *p);
void kcollect(K *k);
void *kscope(K *k);
void kdiscard(K *k, void *boundary);
void khostload(K *k, char **src, size_t len, char **chunk);

/* ---- tkt_types.c ---- */

void *karena(K *k, size_t size);
void *kglobalarena(K *k, size_t size);
#define KNEW(k, T) ((T *)karena(k, sizeof(T)))
Atom *atom(K *k, const char *s, size_t len);
Atom *natom(K *k, const tkc_Name *n);
#define ATOM(k, lit) atom(k, lit, sizeof(lit) - 1)

extern const Ty TY_ANY_, TY_UNKNOWN_, TY_NEVER_, TY_NIL_, TY_BOOL_, TY_NUMBER_, TY_INT_, TY_STRING_,
    TY_VECTOR_, TY_BUFFER_, TY_THREAD_, TY_USERDATA_, TY_TABLEANY_, TY_FUNCANY_, TY_ERR_;
#define TY_ANY ((Ty *)(const void *)&TY_ANY_)
#define TY_UNKNOWN ((Ty *)(const void *)&TY_UNKNOWN_)
#define TY_NEVER ((Ty *)(const void *)&TY_NEVER_)
#define TY_NIL ((Ty *)(const void *)&TY_NIL_)
#define TY_BOOL ((Ty *)(const void *)&TY_BOOL_)
#define TY_NUMBER ((Ty *)(const void *)&TY_NUMBER_)
#define TY_INT ((Ty *)(const void *)&TY_INT_)
#define TY_STRING ((Ty *)(const void *)&TY_STRING_)
#define TY_VECTOR ((Ty *)(const void *)&TY_VECTOR_)
#define TY_BUFFER ((Ty *)(const void *)&TY_BUFFER_)
#define TY_THREAD ((Ty *)(const void *)&TY_THREAD_)
#define TY_USERDATA ((Ty *)(const void *)&TY_USERDATA_)
#define TY_TABLEANY ((Ty *)(const void *)&TY_TABLEANY_)
#define TY_FUNCANY ((Ty *)(const void *)&TY_FUNCANY_)
#define TY_ERR ((Ty *)(const void *)&TY_ERR_)

Ty *tnew(K *k, int kind);
Ty *tsingle(K *k, Atom *s, int b);
Ty *ttable(K *k, int open);
Ty *tarray(K *k, Ty *elem);
Ty *tmap(K *k, Ty *key, Ty *val);
Ty *tfunc(K *k, Fn *fn);
Fn *fnew(K *k, uint32_t npar, uint32_t nret);
/* An instance with nargs arguments; a pack, last, takes those after the
   fixed ones (docs/language/type-annotations.md). args NULL: unspecialized. */
Ty *tinstance(K *k, Class *c, Ty **args, uint32_t nargs);
/* T.Type: a class's type object, a module interface's module type, or a
   K_META of a generic (docs/language/type-annotations.md#metatypes). */
Ty *tmeta(K *k, Ty *of);
/* The interface of a module type (docs/language/modules.md): its members,
   its functions as methods of the value; module itself when not a table. */
Ty *tinterface(K *k, Ty *module);
/* Whether c's last generic parameter is a pack. */
int cpack(const Class *c);
Ty *tunion2(K *k, Ty *a, Ty *b);
Ty *tunion(K *k, Ty **v, uint32_t n);
Ty *tinter(K *k, Ty **v, uint32_t n);
Ty *toptional(K *k, Ty *t);
Ty *tnonnil(K *k, Ty *t);
Ty *ttruthy(K *k, Ty *t);
Ty *tfalsy(K *k, Ty *t);
int tmaynil(K *k, Ty *t);
Ty *twiden(K *k, Ty *t);
int bindsbylabel(const Fn *f);
Ty *tresolve(K *k, Ty *t);
Ty *tdefresolve(K *k, TypeDef *d);
int tisany(Ty *t);

Field *sfield(Shape *s, Atom *name);
Field *saddfield(K *k, Shape *s, Atom *name, Ty *t);

/* a <: b */
int tsub(K *k, Ty *a, Ty *b);
int tlsub(K *k, const TList *a, const TList *b);
/* Whether the types can hold a common value (for casts and `is`). */
int toverlap(K *k, Ty *a, Ty *b);

/* Substitution of type parameters. */
typedef struct Subst {
    uint32_t n;
    int partial;                /* unbound parameters stay (else they become their bound or Any) */
    Ty **from;
    Ty **to;                    /* NULL entries: not bound yet */
    TList **packs;              /* K_GPACK bindings */
} Subst;
Ty *tsubst(K *k, Ty *t, const Subst *s);
TList tlsubst(K *k, const TList *l, const Subst *s);
/* Binds parameters in param from arg (left to right inference). */
void tbind(K *k, Ty *param, Ty *arg, Subst *s);
void tlbind(K *k, const TList *param, const TList *arg, Subst *s);
/* The substitution of a generic class's parameters by an instance's
   arguments, the pack taking those after the fixed ones; 0 for the class's
   own instance type, which needs none. */
int tclasssubst(K *k, const Ty *t, Subst *s);

/* Writes t as Tork to buf; returns buf. */
char *tstr(K *k, Ty *t, char *buf, size_t cap);
char *tlstr(K *k, const TList *l, char *buf, size_t cap);

/* A declared type's member, through parents (instance or static). */
Mem *cmember(K *k, Class *c, Atom *name, int statics);
int cdescends(const Class *c, const Class *anc);
void cfill(K *k, Class *c);

/* ---- tkt_decl.c ---- */

void *pget(const PMap *m, const void *key);
void pset(K *k, PMap *m, const void *key, void *val);
void pfree(K *k, PMap *m);
void pprune(K *k, PMap *m, File *f);

/* The parser's type hook, and the annotation reported at pos. */
void onann(void *ud, int what, uint32_t pos, void *info);
void *ann(File *f, int what, uint32_t pos);

/* Opens a file: parses it in tool mode, resolving it unless it is a
   definition file. Syntax errors are retained on the returned file; operation failures unwind. */
File *kopen(K *k, const char *chunk, char *src, size_t len, int isdefs);

TypeDef *deftype(K *k, File *f, Atom *name, uint32_t pos);
TypeDef *findtype(K *k, File *f, Atom *name);

void gpush(K *k, Ty *g);
void gpop(K *k, uint32_t mark);
Ty **mkgenerics(K *k, File *f, const tkc_Generics *g, uint32_t *n);

Ty *conv(K *k, File *f, const tkc_Type *t);
TList convlist(K *k, File *f, const tkc_Type *t);
Ty *annot(K *k, File *f, int what, uint32_t pos);

Fn *sigof(K *k, File *f, const tkc_Func *fn, Class *cls);
Class *mkclass(K *k, File *f, const tkc_SType *s);
Class *classfor(K *k, const void *key);
Class *classpath(K *k, File *f, const tkc_Node *path);
void declare_file(K *k, File *f);
int efhas(const EffectList *l, Atom *a);
int efadd(K *k, EffectList *l, Atom *a);
int efunion(K *k, EffectList *dst, const EffectList *src);
const EffectDecl *findeffect(K *k, File *f, Atom *name);

/* What a string-path or named import gives; selections use the named root.
   alias, when non-NULL, receives the annotated interface before cyclic bodies. */
Ty *importpath(K *k, File *from, const char *path, char **chunk, TypeDef *alias);
/* Publish a loading import's annotated interface after its declarations,
   before checking bodies that can refer back through a cycle. */
void publishinterface(K *k, File *f);
Ty *importname(K *k, const char *name);
/* A module's exported type. */
TypeDef *moduletype(K *k, Ty *module, Atom *name);
/* The module of chunk now comes from f (tkt_recheck). */
void modreplace(K *k, const char *chunk, File *f);
void modinvalidate(K *k);
void loadstd(K *k);

/* ---- tkt_check.c ---- */

void kfact(K *k, const tkc_Node *node, Ty *type, uint32_t pos, int kind, int provenance, int termination);
void kerror(K *k, unsigned code, uint32_t pos, const char *fmt, ...) TKC_PRINTF(4, 5);

/* tkt_definite.c: definite initialization (docs/toolchain/check.md). */
void kdefinite(K *k, const tkc_Node *body);
int kneedsinit(K *k, const tkc_SLocal *s);
int ksoftinit(K *k, const tkc_SLocal *s);
int kswitchcovered(K *k, const tkc_Node *node);
void kerrorin(K *k, unsigned code, File *f, uint32_t pos, const char *fmt, ...) TKC_PRINTF(5, 6);
/* The type of an expression (typeof). */
Ty *extype(K *k, const tkc_Node *e);
/* Checks a file once. */
void checkfile(K *k, File *f);

/* ---- tkt_summary.c ---- */
Summary *ksummary(K *k, File *file, const tkc_Func *decl);
Mem *kopmember(K *k, Ty *type, const char *field, Ty *a, Ty *b);
Mem *kmetamember(K *k, Ty *type, const char *field);
const tkc_Func *ksubscript(K *k, Class *cls, int write, File **file, Class **owner);
void ksolvesummaries(K *k, File *file);
int kaddsummaryeffect(K *k, Summary *s, Atom *name, File *evfile, uint32_t evpos, uint32_t herepos);
void kpropagatehosteffects(K *k, File *file);
int kvisiblecapture(K *k, const tkc_Func *scope, const tkc_Local *local);
EffectPath *keffectpath(K *k, Summary *s, const tkc_Node *node);
EffectPath *keffectappend(K *k, Summary *s, EffectPath *base, const EffectPath *suffix);
EffectPath *keffectsuffix(K *k, Summary *s, const EffectPath *path, uint32_t skip);
SummaryEvent *ksummaryevents(K *k, Summary *s);
SummaryOrder *korderpart(K *k, Summary *s, uint32_t order, SummaryOrder *tail);
SummaryOrder *korderconcat(K *k, Summary *s, SummaryOrder *prefix, SummaryOrder *tail);
int kcompareevents(K *k, const SummaryEvent *a, const SummaryEvent *b);
EffectPath *keffectlocal(K *k, Summary *s, const tkc_Local *local, Atom *field);
EffectPath *kcallpath(K *k, Summary *caller, SummaryEdge *edge, const EffectPath *path);

/* ---- tkt_typefunc.c ---- */

/* Applies the type function of def to args; reports errors at pos. */
Ty *tfapply(K *k, TypeDef *def, Ty **args, uint32_t n, uint32_t pos);
void tffree(K *k);

#endif
