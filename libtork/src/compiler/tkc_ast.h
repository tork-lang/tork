/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The AST (docs/internals/compiler.md). Nodes live in the compilation arena. Every node
** starts with a tkc_Node header; lists are arena arrays with a count. The
** resolver annotates nodes in place and may replace an expression with a
** rewritten one (implicit self, `$0`, statics).
*/
#ifndef TKC_AST_H
#define TKC_AST_H

#include "tkc_comp.h"

/* Node kinds. */
enum {
    /* Expressions. */
    TKC_ENIL, TKC_ETRUE, TKC_EFALSE, TKC_EVARARG,
    TKC_ENUMBER,    /* tkc_ENumber */
    TKC_EINTEGER,   /* tkc_EInteger */
    TKC_ESTRING,    /* tkc_EString */
    TKC_EINTERP,    /* tkc_EList: strings and expressions, alternating */
    TKC_ENAME,      /* tkc_EName */
    TKC_EFIELD,     /* tkc_EField: obj.name, obj?.name */
    TKC_ESUPER,     /* tkc_EField: super.name (obj is NULL) */
    TKC_EMEMBER,    /* tkc_EField: implicit member .name (obj is NULL) */
    TKC_EINDEX,     /* tkc_EIndex */
    TKC_ECALL,      /* tkc_ECall */
    TKC_EUNARY,     /* tkc_EUnary */
    TKC_EBINARY,    /* tkc_EBinary */
    TKC_EIS,        /* tkc_EIs */
    TKC_EPAREN,     /* tkc_EUnary: (e), also e as T; keeps one value */
    TKC_ETUPLE,     /* tkc_EList: (a, b), only after return and await */
    TKC_ETERNARY,   /* tkc_ETernary */
    TKC_EARRAY,     /* tkc_EList */
    TKC_ETABLE,     /* tkc_ETable */
    TKC_EFUNC,      /* tkc_EFunc: closure */
    TKC_ETYPE,      /* tkc_EType: the type in `is` and `catch ... as` */
    TKC_EOBJ,       /* tkc_EObj: a new instance from a type's template (resolver) */

    /* Statements. */
    TKC_SBLOCK,     /* tkc_EList */
    TKC_SLOCAL,     /* tkc_SLocal */
    TKC_SASSIGN,    /* tkc_SAssign */
    TKC_SEXPR,      /* tkc_SExpr: a call */
    TKC_SRETURN,    /* tkc_EList */
    TKC_SBREAK, TKC_SCONTINUE,
    TKC_STHROW,     /* tkc_SExpr */
    TKC_SIF,        /* tkc_SIf */
    TKC_SGUARD,     /* tkc_SIf: body is the else block */
    TKC_SWHILE,     /* tkc_SIf */
    TKC_SREPEAT,    /* tkc_SRepeat */
    TKC_SFOR,       /* tkc_SFor */
    TKC_SSWITCH,    /* tkc_SSwitch */
    TKC_SDO,        /* tkc_SDo */
    TKC_SFUNC,      /* tkc_SFunc */
    TKC_STYPE,      /* tkc_SType */
    TKC_SIMPORT,    /* tkc_SImport */

    TKC_NKINDS
};

/* Node flags. */
#define TKC_NF_OPT 1       /* EFIELD, ECALL: part of a ?. chain */
#define TKC_NF_SELECT 2    /* EFIELD/ENAME: expanded import, tkc_ESelected/Name */
#define TKC_NF_TRAIL 2     /* ECALL: the last argument is a trailing closure */
#define TKC_NF_CAST 4      /* EPAREN: from `as T` */
#define TKC_NF_INORDER 4   /* ECALL: a library member's call, its labels dropped (docs/language/functions.md#labeled-initializers) */
#define TKC_NF_FIELDKEY 8  /* ESTRING: a table key written as a bare name */
#define TKC_NF_QDOT 8      /* EFIELD: this link is ?. (the chain's later links only have TKC_NF_OPT) */
#define TKC_NF_EXCL 16     /* SFOR, range patterns: ..< (or stride to:) */
#define TKC_NF_SEAL 16     /* EARRAY, ETABLE: a let's literal, built read-only (docs/language/variables.md) */
#define TKC_NF_STRIDE 32   /* SFOR: the source has the shape of stride(...) */
#define TKC_NF_CASEVAL 32  /* literal: an enum case's value, a tkc_ECaseVal (tools only) */
#define TKC_NF_PUBLIC 64   /* declarations */
#define TKC_NF_PRIVATE 128

/* SLOCAL flags (in op). */
#define TKC_BIND_LET 1
#define TKC_BIND_ASYNC 2
#define TKC_BIND_TUPLE 4

typedef struct tkc_Node {
    uint8_t kind;
    uint8_t flags;
    uint8_t op;     /* operator, loop kind, type kind, binding kind */
    uint8_t res;    /* resolver: name kind, call kind */
    uint32_t pos;   /* byte offset in the source */
} tkc_Node;

/* Unary operators. */
enum { TKC_UNEG, TKC_UNOT, TKC_ULEN, TKC_UTRY, TKC_UTRYQ, TKC_UAWAIT, TKC_UFORCE,
       TKC_UCOPY /* resolver: the value moves to a new home, copied if a struct */ };

/* Binary operators. 0 in SASSIGN means plain `=`. */
enum {
    TKC_BNONE, TKC_BADD, TKC_BSUB, TKC_BMUL, TKC_BDIV, TKC_BIDIV, TKC_BMOD,
    TKC_BPOW, TKC_BCONCAT, TKC_BEQ, TKC_BNE, TKC_BLT, TKC_BLE, TKC_BGT,
    TKC_BGE, TKC_BAND, TKC_BOR, TKC_BCOALESCE
};

/* Name kinds (res of ENAME). */
enum { TKC_RGLOBAL, TKC_RLOCAL, TKC_RUPVAL, TKC_RQUERY }; /* erased local reference */

/* Call kinds (res of ECALL), docs/language/types.md. */
enum {
    TKC_CPLAIN,     /* f(x), lib.f(x), Type.f(x), (obj.f)(x) */
    TKC_CMETHOD,    /* value.m(x): value is passed as self */
    TKC_CCTOR,      /* Type(x): constructor */
    TKC_CSUPER,     /* super.m(x): the parent's function, with self */
    TKC_CCASE       /* .circle(radius: 2): enum case value */
};

/* Loop kinds (op of SFOR), docs/language/control-flow.md. */
enum {
    TKC_FNUM,       /* for i in a...b, a..<b (a, b) */
    TKC_FSTRIDE,    /* stride(from: a, to/through: b, by: c) */
    TKC_FARRAY,     /* for x in xs: values of the array part (a) */
    TKC_FENUM,      /* for (i, x) in xs.enumerated() (a) */
    TKC_FGEN        /* for (k, v) in t: general iteration (a) */
};

/* Type kinds (op of STYPE). */
enum { TKC_TCLASS, TKC_TENUM, TKC_TEXTENSION, TKC_TPROTOCOL };

struct tkc_Local;
struct tkc_Func;
struct tkc_TypeInfo;

typedef struct tkc_ENumber { tkc_Node h; double n; } tkc_ENumber;
typedef struct tkc_EInteger { tkc_Node h; int64_t i; } tkc_EInteger;
typedef struct tkc_EString { tkc_Node h; tkc_Name *s; } tkc_EString;
typedef struct tkc_EList { tkc_Node h; uint32_t n; tkc_Node **items; } tkc_EList;

typedef struct tkc_EName {
    tkc_Node h;
    tkc_Name *name;
    struct tkc_Local *local;    /* RLOCAL, RUPVAL */
    uint32_t upidx;             /* RUPVAL: index in the function's upvalues */
} tkc_EName;

typedef struct tkc_ESelectedName { tkc_EName name; struct tkc_Local *alias; } tkc_ESelectedName;

typedef struct tkc_EField { tkc_Node h; tkc_Node *obj; tkc_Name *name; } tkc_EField;
typedef struct tkc_ESelected { tkc_EField field; struct tkc_Local *alias; } tkc_ESelected;
typedef struct tkc_EIndex { tkc_Node h; tkc_Node *obj, *key; } tkc_EIndex;

typedef struct tkc_ECall {
    tkc_Node h;
    tkc_Node *fn;
    uint32_t n;
    tkc_Node **args;
    tkc_Name **labels;          /* NULL when no argument has a label */
    struct tkc_TypeInfo *type;  /* CCTOR, CSUPER */
} tkc_ECall;

typedef struct tkc_EUnary { tkc_Node h; tkc_Node *e; } tkc_EUnary;
typedef struct tkc_EBinary { tkc_Node h; tkc_Node *l, *r; } tkc_EBinary;
typedef struct tkc_EIs { tkc_Node h; tkc_Node *e, *type; } tkc_EIs;
typedef struct tkc_ETernary { tkc_Node h; tkc_Node *c, *a, *b; } tkc_ETernary;
typedef struct tkc_ETable { tkc_Node h; uint32_t n; tkc_Node **keys, **vals; } tkc_ETable;
typedef struct tkc_EFunc { tkc_Node h; struct tkc_Func *f; } tkc_EFunc;

/* A new instance of a class: its field template, with the
   metatable meta (TOBJ, docs/language/types.md). Made by the resolver for
   constructors. */
typedef struct tkc_EObj { tkc_Node h; struct tkc_TypeInfo *type; tkc_Node *meta; } tkc_EObj;

/* With the type hook set (docs/toolchain/check.md), a case folded to its value
   remembers the case. */
typedef struct tkc_ECaseVal {
    union { tkc_Node h; tkc_ENumber n; tkc_EInteger i; tkc_EString s; } u;
    struct tkc_Member *m;
} tkc_ECaseVal;

/* A type in `is T` and `catch let e as T`: a builtin tag (op = tag + 1) or
   an expression naming a type table. */
typedef struct tkc_EType { tkc_Node h; tkc_Node *path; } tkc_EType;

/* A name being bound, with its simple annotation (a type name, used for
   implicit members, docs/language/types.md). */
typedef struct tkc_Bind {
    tkc_Name *name;
    tkc_Name *tname;
    tkc_Name *elem_tname;       /* [T]: simple element type name for struct value-copy */
    struct tkc_Type *ty;        /* its annotation, with the type hook set (docs/toolchain/check.md) */
    uint32_t pos;
    struct tkc_Local *local;
} tkc_Bind;

/* Function parameter flags. */
#define TKC_PF_VARIADIC 1 /* xs: T... */
#define TKC_PF_DEFAULT 2  /* no def, but the body applies a default: a synthesized constructor's */

typedef struct tkc_Param {
    tkc_Bind b;
    tkc_Name *label;            /* NULL for `_` or no label */
    tkc_Node *def;              /* default value */
    uint8_t flags;
} tkc_Param;

/* Function flags. */
#define TKC_FF_VARARG 1     /* bare `...` parameter, or the main chunk */
#define TKC_FF_PACK 2       /* the last parameter is xs: T... */
#define TKC_FF_ASYNC 4
#define TKC_FF_METHOD 8     /* first parameter is self */
#define TKC_FF_STATIC 16
#define TKC_FF_INIT 32
#define TKC_FF_DEINIT 64
#define TKC_FF_CLOSURE 128
#define TKC_FF_EXPRBODY 256 /* single-expression body, returned */
#define TKC_FF_TASKBODY 512 /* closure passed directly to Task */
#define TKC_FF_DOLLAR 1024  /* closure parameters are $0, $1, ... */
#define TKC_FF_THROWS 2048  /* erased declaration effect */
#define TKC_FF_DISCARDABLE 4096 /* @discardableResult: checker metadata only */

typedef struct tkc_Func {
    uint32_t pos;
    uint16_t flags;
    uint16_t nparams;
    tkc_Name *name;             /* for messages and debug info; NULL for closures */
    tkc_Param *params;          /* self, when present, is params[0] */
    tkc_Node *body;             /* SBLOCK */
    tkc_Name *rtype;            /* simple return annotation, for implicit members (docs/language/types.md) */
    struct tkc_Type *rty;       /* with type information on: the return annotation */
    struct tkc_Generics *gen;   /* and the generics */
    struct tkc_Attr *contracts; /* @requires/@ensures when C->check_contracts is set; NULL otherwise */
    /* Resolver. */
    struct tkc_Func *parent;
    struct tkc_TypeInfo *type;  /* enclosing type, for methods */
    struct tkc_Local **upvals;
    uint32_t nupvals, upcap;
} tkc_Func;

typedef struct tkc_SLocal {
    tkc_Node h;                 /* op: TKC_BIND_* */
    uint32_t nt, nv;
    tkc_Bind *targets;
    tkc_Node **vals;
} tkc_SLocal;

typedef struct tkc_SAssign {
    tkc_Node h;                 /* op: binary operator, or TKC_BNONE */
    uint32_t nt, nv;
    tkc_Node **targets, **vals;
} tkc_SAssign;

typedef struct tkc_SExpr { tkc_Node h; tkc_Node *e; } tkc_SExpr;

/* A condition: an expression, or `let name = e` when bind is set. */
typedef struct tkc_Cond { tkc_Node *e; tkc_Bind *bind; } tkc_Cond;

typedef struct tkc_SIf {
    tkc_Node h;
    uint32_t n;
    tkc_Cond *conds;
    tkc_Node *body;
    tkc_Node *orelse;           /* SIF: SBLOCK, SIF or NULL */
} tkc_SIf;

typedef struct tkc_SRepeat { tkc_Node h; tkc_Node *body, *cond; } tkc_SRepeat;

typedef struct tkc_SFor {
    tkc_Node h;                 /* op: TKC_F* */
    uint32_t nvars;
    tkc_Bind vars[2];           /* `_` binds nothing (name NULL) */
    tkc_Node *a, *b, *c;
    tkc_Node *body;
} tkc_SFor;

/* Patterns (docs/language/control-flow.md). */
enum { TKC_PEXPR, TKC_PRANGE, TKC_PLET, TKC_PCASE, TKC_PIS };

/* PCASE flags: the subject may be a case table, so the tag is compared
   (the resolver sets a to the case's value). */
#define TKC_PAT_TAG 1
enum { TKC_PBLET, TKC_PBWILD, TKC_PBEXPR };

typedef struct tkc_PatBind {
    uint8_t kind;               /* TKC_PB* */
    tkc_Bind b;
    tkc_Node *e;
} tkc_PatBind;

typedef struct tkc_Pat {
    uint8_t kind;
    uint8_t flags;              /* TKC_NF_EXCL for ranges */
    uint32_t pos;
    tkc_Node *a, *b;            /* PEXPR a; PRANGE a, b; PIS a is an EType */
    tkc_Bind bind;              /* PLET */
    tkc_Name *name;             /* PCASE */
    uint32_t nbind;
    tkc_PatBind *binds;         /* PCASE: NULL without parentheses */
} tkc_Pat;

typedef struct tkc_Case {
    uint32_t pos;
    uint32_t npat;
    tkc_Pat *pats;
    tkc_Node *where;
    tkc_Node *body;             /* SBLOCK */
} tkc_Case;

typedef struct tkc_SSwitch {
    tkc_Node h;
    tkc_Node *subj;
    uint32_t ncase;
    tkc_Case *cases;
    tkc_Node *dflt;             /* SBLOCK or NULL */
} tkc_SSwitch;

typedef struct tkc_Catch {
    uint32_t pos;
    tkc_Bind bind;              /* the name, or `error` */
    tkc_Node *type;             /* EType or NULL */
    tkc_Node *body;
} tkc_Catch;

typedef struct tkc_SDo {
    tkc_Node h;
    tkc_Node *body;
    uint32_t ncatch;
    tkc_Catch *catches;
} tkc_SDo;

typedef struct tkc_SFunc {
    tkc_Node h;
    uint32_t npath;
    tkc_Name **path;            /* func a.b.c: a, b, c */
    tkc_Node *target;           /* npath > 1: the field a.b.c as an expression */
    tkc_Func *f;
    tkc_Bind b;                 /* npath == 1: the local */
} tkc_SFunc;

/* Type members. */
enum { TKC_MPROP, TKC_MFUNC, TKC_MINIT, TKC_MDEINIT, TKC_MOP, TKC_MSUBSCRIPT, TKC_MCASE };

#define TKC_MF_STATIC 1
#define TKC_MF_LET 2
#define TKC_MF_OVERRIDE 4
#define TKC_MF_PREFIX 8
#define TKC_MF_CONSTDEF 16  /* property: its default is a literal, kept in the field template */
#define TKC_MF_MUTATING 64  /* struct method: changes self (docs/language/types.md#struct) */
#define TKC_MF_PRIVATE 32   /* private: only the type's own methods use it (docs/language/types.md#private-members) */

typedef struct tkc_Member {
    uint8_t kind;
    uint8_t flags;
    uint8_t op;                 /* TKC_MOP: the operator token */
    uint32_t pos;
    tkc_Name *name;             /* property, method or case name; metatable field for TKC_MOP */
    tkc_Name *tname;            /* property annotation */
    struct tkc_Type *ty;        /* with type information on: the whole annotation */
    tkc_Node *value;            /* property default, case raw value */
    tkc_Func *f;                /* function; subscript getter */
    tkc_Func *f2;               /* subscript setter */
    uint32_t nassoc;            /* TKC_MCASE: associated values */
    tkc_Name **labels;          /* TKC_MCASE: their labels (entries may be NULL) */
    struct tkc_TypeInfo *owner;
    struct tkc_TypeInfo *vtype; /* property's struct value type, if any */
} tkc_Member;

typedef struct tkc_SType {
    tkc_Node h;                 /* op: TKC_T* */
    tkc_Name *name;
    uint32_t ninh, nmem;
    tkc_Node **inherits;        /* type names after `:` */
    tkc_Member *mems;
    struct tkc_TypeInfo *info;
    tkc_Bind b;
    /* Resolver: functions it makes for the type (docs/language/types.md)
       and, for an extension, the extended type as an expression. */
    tkc_Func *ctor;             /* the type metatable's __call */
    tkc_Func *fill;             /* __fill(self, all): field defaults */
    tkc_Func *index;            /* __index looking in the type before the subscript getter */
    tkc_Node *target;
    struct tkc_SType *nextctor; /* module types whose constructor waits for the end of the module */
    uint8_t is_value;           /* struct: flat fixed-layout value type */
} tkc_SType;

typedef struct tkc_SImport {
    tkc_Node h;
    tkc_Name *path;             /* import "path" as Name; NULL for named imports */
    tkc_Bind b;
    tkc_Name *module;           /* selective import's root, otherwise NULL */
    struct tkc_Local *root;     /* shared runtime binding */
    struct tkc_SImport *next;   /* resolver's named imports */
    int first;                 /* initializes root */
    int submodule;             /* selects a namespace's module (tkc_Options.submodule) */
} tkc_SImport;

/* ---- Type annotations, built only for the tools (docs/toolchain/check.md). ---- */

/* Type kinds. */
enum {
    TKC_TYNAME,     /* name (path: Module.Name), args: generic arguments */
    TKC_TYSTRING,   /* singleton string: name */
    TKC_TYTRUE, TKC_TYFALSE, TKC_TYNIL,
    TKC_TYARRAY,    /* [a] */
    TKC_TYMAP,      /* [a: b] */
    TKC_TYSHAPE,    /* { names[i]: items[i] }, access per field */
    TKC_TYFUNC,     /* (items) -> a; gen for <T>(...) -> R */
    TKC_TYPACK,     /* (items) without an arrow: a result list or a group */
    TKC_TYOPT,      /* a? */
    TKC_TYUNION,    /* items */
    TKC_TYINTER,    /* items */
    TKC_TYTYPEOF,   /* typeof(e) */
    TKC_TYEACH      /* each name */
};

/* Type flags. */
#define TKC_TYF_VARIADIC 1  /* T... in a list: the rest */
#define TKC_TYF_ASYNC 2     /* function type: async */
#define TKC_TYF_THROWS 4    /* function type: erased throws */
#define TKC_TYF_SPREAD 8    /* ...Name among a function type's parameters: a pasted group */

/* Shape field access. */
enum { TKC_ACC_VAR, TKC_ACC_LET, TKC_ACC_SET };
#define TKC_ACC_DISCARD 0x80 /* a definition file's @discardableResult field (docs/language/functions.md) */

struct tkc_Generics;
struct tkc_Attr;

typedef struct tkc_Type {
    uint8_t kind;
    uint8_t flags;
    uint16_t npath;
    uint32_t pos;
    uint32_t n;                 /* items, names */
    tkc_Name *name;
    tkc_Name **path;            /* TYNAME: the names before the last */
    struct tkc_Type **items;    /* union, intersection, pack and parameter members; TYNAME arguments */
    tkc_Name **names;           /* TYSHAPE field names; TYFUNC parameter names (entries may be NULL) */
    uint8_t *access;            /* TYSHAPE: TKC_ACC_* per field */
    struct tkc_Type *a, *b;     /* element, key and value; function result; optional's type */
    tkc_Node *e;                /* TYTYPEOF */
    struct tkc_Generics *gen;   /* TYFUNC */
    struct tkc_Attr *attrs;     /* TYFUNC: attributed function type prefixes */
    struct tkc_Attr **fattrs;   /* TYSHAPE: per-field attributes in definition files */
} tkc_Type;

/* Attribute kinds for @discardableResult, @pure, @nothrow, @bounded,
   @effect(...), @forbid(...), @requires(...), @ensures(...). */
enum {
    TKC_AK_DISCARD,
    TKC_AK_PURE,
    TKC_AK_NOTHROW,
    TKC_AK_BOUNDED,
    TKC_AK_EFFECT,
    TKC_AK_FORBID,
    TKC_AK_REQUIRES,
    TKC_AK_ENSURES
};

typedef struct tkc_Attr {
    struct tkc_Attr *next;
    uint8_t kind;               /* TKC_AK_* */
    uint32_t pos;
    uint32_t nnames;            /* TKC_AK_EFFECT / TKC_AK_FORBID */
    tkc_Name **names;
    tkc_Node *cond;             /* TKC_AK_REQUIRES / TKC_AK_ENSURES (or LHS of =>) */
    tkc_Node *rhs;              /* TKC_AK_ENSURES: RHS of cond => rhs, or NULL */
} tkc_Attr;

/* Contextual `effect Name` declaration (docs/toolchain/packages.md). */
typedef struct tkc_EffectDecl {
    tkc_Name *name;
    uint32_t pos;
    int ispublic;
} tkc_EffectDecl;

/* <T, each U, V: P> */
typedef struct tkc_Generics {
    uint32_t n;
    tkc_Name **names;
    uint8_t *pack;              /* each */
    tkc_Type **bounds;          /* entries may be NULL */
} tkc_Generics;

typedef struct tkc_TypeAlias {
    tkc_Name *name;
    tkc_Generics *gen;          /* NULL without <...> */
    tkc_Type *type;
    int ispublic;
} tkc_TypeAlias;

/* A retained typeof expression and its enclosing annotation. Only tooling builds
   these records; the resolver binds them without creating runtime captures. */
typedef struct tkc_TypeQuery {
    struct tkc_TypeQuery *next;
    tkc_Type *type;
    uint32_t pos;
    uint8_t what, resolved;
} tkc_TypeQuery;

/* Arena-owned, tooling-only query storage; ordinary compilation allocates none. */
typedef struct tkc_TypeQueries {
    tkc_TypeQuery *first;
    uint32_t count;
} tkc_TypeQueries;

/* type func name(params) -> T { body }: the source range of the whole
   declaration from `func`, and its parameters. */
typedef struct tkc_TypeFunc {
    tkc_Name *name;
    uint32_t start, end;
    tkc_Func *f;
} tkc_TypeFunc;

/* What the parser's type hook reports, and its info. */
enum {
    TKC_ANN_BIND,   /* a name's annotation (tkc_Type), at the name */
    TKC_ANN_TUPLE,  /* let (a, b): (A, B) (tkc_Type), at the statement */
    TKC_ANN_RET,    /* a function's result (tkc_Type), at the function */
    TKC_ANN_GEN,    /* a function's or type's generics (tkc_Generics), at it */
    TKC_ANN_CAST,   /* e as T (tkc_Type), at the cast node */
    TKC_ANN_ALIAS,  /* typealias (tkc_TypeAlias), at the keyword */
    TKC_ANN_TYPEFUNC, /* type func (tkc_TypeFunc), at `type` */
    TKC_ANN_FIELD,  /* a field's name (its tkc_EField), at the name */
    TKC_ANN_DISCARD, /* @discardableResult before a definition file's let (its tkc_SLocal), at the name */
    TKC_ANN_ATTR,   /* tkc_Attr list on a func/method/init/let signature, at the declaration pos */
    TKC_ANN_EFFECT  /* tkc_EffectDecl for contextual `effect Name`, at the name pos */
};

/* ---- Resolver results (tkc_resolve.c). ---- */

#define TKC_LF_LET 1        /* cannot be reassigned */
#define TKC_LF_CAPTURED 2   /* used by an inner function */
#define TKC_LF_ASSIGNED 4   /* assigned after its declaration */
#define TKC_LF_PARAM 8
#define TKC_LF_SELF 16
#define TKC_LF_MODULE 32    /* module-level declaration (docs/language/variables.md) */
#define TKC_LF_TYPE 64      /* names a class or enum */
#define TKC_LF_IMPORT 128
#define TKC_LF_DECLARED 256 /* its declaration has run (module locals) */
#define TKC_LF_FUNC 512     /* a func declaration */
#define TKC_LF_CONST 1024   /* a let bound to a literal (konst) */
#define TKC_LF_PROTOCOL 2048
#define TKC_LF_FIELDS 4096  /* a module table with func t.f declarations */
#define TKC_LF_EARLY 8192   /* a module local captured before its declaration runs */
#define TKC_LF_ASYNC 16384  /* an async let: a task handle, read only by await */
#define TKC_LF_GLOBAL 32768 /* a top-level var in the REPL's mode: a global (docs/toolchain/repl.md) */

/* Captured by reference (a box) rather than by value: assigned after its
   declaration, or captured before it (docs/internals/instructions.md). */
#define tkc_boxed(l) \
    (((l)->flags & TKC_LF_CAPTURED) && ((l)->flags & (TKC_LF_ASSIGNED | TKC_LF_EARLY)))

/* A function declared into a table: func t.f (docs/language/types.md). */
typedef struct tkc_FieldFunc {
    struct tkc_FieldFunc *next;     /* other tables declaring the same name */
    struct tkc_Local *table;
    int method;
} tkc_FieldFunc;

typedef struct tkc_Local {
    tkc_Name *name;
    struct tkc_Local *shadow;   /* the binding this one hides */
    tkc_Func *func;             /* the function it belongs to */
    struct tkc_TypeInfo *type;  /* TKC_LF_TYPE */
    struct tkc_TypeInfo *vtype; /* local/param statically known to hold a struct value */
    struct tkc_TypeInfo *elem_vtype; /* local/param statically known to hold [Struct] */
    union {
        tkc_Node *konst;        /* TKC_LF_CONST: let literal */
        tkc_SImport *import;    /* TKC_LF_IMPORT: alias declaration, or NULL for root */
    } value;
    tkc_Func *decl;             /* TKC_LF_FUNC: the function */
    uint32_t pos;
    uint16_t flags;
    uint16_t depth;             /* block depth, for redeclaration checks */
    uint32_t id;                /* declaration order, for dumps */
    int16_t reg;                /* code generation: its register, or -1 */
    uint8_t sealend;            /* a module-level let literal, read-only once the module's top level ends */
    uint8_t nostruct;           /* never holds a struct: 1 so far (cleared by an assignment), 2 by its declaration */
} tkc_Local;

typedef struct tkc_MemberLink {
    struct tkc_MemberLink *next;
    tkc_Member *m;
} tkc_MemberLink;

typedef struct tkc_TypeInfo {
    tkc_Name *name;
    uint8_t kind;               /* TKC_TCLASS, TKC_TENUM */
    uint8_t hasinit;
    uint8_t hasdeinit;
    struct tkc_TypeInfo *parent;    /* class parent declared in this module */
    tkc_Node *parentexpr;           /* class parent from elsewhere, read at runtime */
    tkc_MemberLink *mems;           /* declaration and same-module extensions */
    uint32_t nfields;
    tkc_Member **fields;            /* stored properties, parent's first */
    tkc_Local *local;
    struct tkc_TypeInfo *nextenum;  /* enums known to the resolver, for case patterns */
    struct tkc_SType *decl;
    uint8_t hasfill;                /* has a __fill function */
    uint8_t hassub;                 /* it or a known parent declares a subscript */
    uint8_t escapes;                /* used as a value, not only called or read from */
    uint8_t ispublic;
    uint8_t needfields;             /* keeps __fields (docs/language/types.md) */
    uint8_t is_value;               /* struct: flat fixed-layout value type */
} tkc_TypeInfo;

/* Parses a chunk into its main function. */
tkc_Func *tkc_parse(tkc_C *C, const char *src, size_t len);
/* Resolves names and calls in place (docs/internals/compiler.md). */
void tkc_resolve(tkc_C *C, tkc_Func *main);

/* Runs the front end under a protected point: returns TK_OK, TK_ERRSYNTAX
   or TK_ERRMEM, with the message in C->errmsg. */
int tkc_front(tkc_C *C, const char *src, size_t len, int resolve, tkc_Func **out);

/* Writes a debug dump of a function's resolved AST to C->buf (docs/internals/compiler.md). */
void tkc_dump(tkc_C *C, const tkc_Func *f);

#endif
