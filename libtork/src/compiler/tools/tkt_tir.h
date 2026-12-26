/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork Intermediate Representation (TIR) decoded from canonical bytecode
** chunks for `tork build --aot` and `tork disasm --tir`.
** Built into the tork command only, never into libtork.
*/
#ifndef TKT_TIR_H
#define TKT_TIR_H

#include <stddef.h>
#include <stdint.h>

#include "tkt_tools.h"

/* Value types carried on TIR instructions (defaults to TKT_TIR_ANY;
   specialization populates concrete types from tkt_Checker). */
typedef enum tkt_TirTypeKind {
    TKT_TIR_ANY = 0,
    TKT_TIR_NIL,
    TKT_TIR_BOOL,
    TKT_TIR_DOUBLE,
    TKT_TIR_INT,
    TKT_TIR_VECTOR,
    TKT_TIR_STRING,
    TKT_TIR_TABLE,
    TKT_TIR_STRUCT,
    TKT_TIR_PACKED_ARRAY
} tkt_TirTypeKind;

/* Pure C <math.h> operations lowered directly on unboxed Double arguments. */
typedef enum tkt_TirMathOp {
    TKT_MATH_NONE = 0,
    TKT_MATH_ABS,
    TKT_MATH_FLOOR,
    TKT_MATH_CEIL,
    TKT_MATH_ROUND,
    TKT_MATH_SQRT,
    TKT_MATH_SIN,
    TKT_MATH_COS,
    TKT_MATH_TAN,
    TKT_MATH_ASIN,
    TKT_MATH_ACOS,
    TKT_MATH_ATAN,
    TKT_MATH_ATAN2,
    TKT_MATH_EXP,
    TKT_MATH_LOG,
    TKT_MATH_POW,
    TKT_MATH_MIN2,
    TKT_MATH_MAX2,
    TKT_MATH_CLAMPED,
    TKT_MATH_SIGN
} tkt_TirMathOp;

/* Direct packed-array operations lowered without dynamic method dispatch. */
typedef enum tkt_TirPackedOp {
    TKT_PACKED_NONE = 0,
    TKT_PACKED_NEW,
    TKT_PACKED_APPEND,
    TKT_PACKED_COUNT,
    TKT_PACKED_CLEAR,
    TKT_PACKED_POPLAST,
    TKT_PACKED_NOOP,
    TKT_PACKED_COPY
} tkt_TirPackedOp;

/* Per-instruction effect flags. */
enum {
    TKT_TIR_F_MAY_GC    = 1 << 0,
    TKT_TIR_F_MAY_THROW = 1 << 1,
    TKT_TIR_F_MAY_YIELD = 1 << 2
};

/* Prototype flags (mirrors TK_PF_* without exposing tk_opcodes.h). */
enum {
    TKT_TIR_PF_VARARG  = 1,
    TKT_TIR_PF_HASTRY  = 2,
    TKT_TIR_PF_ASYNC   = 4,
    TKT_TIR_PF_EXPORTS = 8,
    TKT_TIR_PF_DEBUG   = 16,
    TKT_TIR_PF_NAMED   = 32,
    TKT_TIR_PF_LABELS  = 64
};

/* Upvalue capture kinds (mirrors TK_UP*). */
enum {
    TKT_TIR_UPREF = 0,
    TKT_TIR_UPVAL = 1,
    TKT_TIR_UPUP  = 2
};

/* Constant kinds. */
typedef enum tkt_TirConstKind {
    TKT_TIR_KNIL = 0,
    TKT_TIR_KFALSE,
    TKT_TIR_KTRUE,
    TKT_TIR_KNUMBER,
    TKT_TIR_KINTEGER,
    TKT_TIR_KVECTOR,
    TKT_TIR_KSTRING,
    TKT_TIR_KTEMPLATE,
    TKT_TIR_KIMPORT,
    TKT_TIR_KJUMPS
} tkt_TirConstKind;

/* Canonical TIR opcodes (1:1 with canonical Tork operations, CFG-split). */
#define TKT_TIR_OPS(X) \
    X(NOP) X(MOV) X(KNIL) X(KBOOL) X(KNUM) X(KCONST) \
    X(UGET) X(USET) X(UCLOSE) \
    X(GGET) X(GSET) X(GPATH) \
    X(TNEW) X(TCLONE) X(TCLONER) X(TOBJ) \
    X(TGET) X(TSET) X(TGETN) X(TSETN) X(TGETF) X(TSETF) X(TFILL) X(TSEAL) \
    X(SELF) X(BUILTIN) X(CALL) X(RET) X(VARARG) \
    X(ADD) X(SUB) X(MUL) X(DIV) X(MOD) X(POW) X(IDIV) \
    X(ADDK) X(SUBK) X(MULK) X(DIVK) X(MODK) X(POWK) X(IDIVK) \
    X(RSUBK) X(RDIVK) X(NEG) X(NOT) X(LEN) X(CAT) X(ICAT) \
    X(ISTYPE) X(ISA) X(UNWRAP) \
    X(JMP) X(LOOP) X(JT) X(JF) X(JNIL) X(JNNIL) \
    X(JEQ) X(JNE) X(JLT) X(JLE) X(JNLT) X(JNLE) X(JEQK) X(JNEK) X(JTABLE) \
    X(NFORPREP) X(NFORLOOP) X(RFORPREP) X(RFORLOOP) X(RFORLOOPX) \
    X(AFORPREP) X(AFORLOOP) X(GFORPREP) X(GFORLOOP) \
    X(CLOSURE) X(TRY) X(ENDTRY) X(THROW) X(VARPACK)

typedef enum tkt_TirOp {
#define TKT_TIROP_ENUM(name) TKT_TIROP_##name,
    TKT_TIR_OPS(TKT_TIROP_ENUM)
#undef TKT_TIROP_ENUM
    TKT_TIROP_COUNT
} tkt_TirOp;

#define TKT_TIR_NONE 0xFFFFFFFFu

typedef struct tkt_TirString {
    char *data;
    uint32_t len;
} tkt_TirString;

typedef struct tkt_TirSimpleConst {
    tkt_TirConstKind kind;
    union {
        double num;
        int64_t i64;
        float vec[3];
        uint32_t str_idx;
    } u;
} tkt_TirSimpleConst;

typedef struct tkt_TirTemplateField {
    uint32_t key_str;
    tkt_TirSimpleConst val;
} tkt_TirTemplateField;

typedef struct tkt_TirJumpEntry {
    tkt_TirSimpleConst key;
    int32_t raw_off;     /* original bytecode word offset */
    uint32_t target_bb;  /* resolved basic block index */
} tkt_TirJumpEntry;

typedef struct tkt_TirConst {
    tkt_TirConstKind kind;
    union {
        double num;
        int64_t i64;
        float vec[3];
        uint32_t str_idx;
        struct {
            tkt_TirTemplateField *fields;
            uint32_t nfields;
        } tmpl;
        struct {
            uint32_t names[3];
            uint8_t n;
        } imp;
        struct {
            tkt_TirJumpEntry *entries;
            uint32_t nentries;
        } jumps;
    } u;
} tkt_TirConst;

typedef struct tkt_TirCallLabel {
    uint32_t pc;         /* word offset after CALL */
    uint8_t has_recv;
    uint8_t nlabels;
    uint32_t *labels;    /* string index + 1 (0 = unlabeled) */
} tkt_TirCallLabel;

typedef struct tkt_TirUpval {
    uint8_t kind;        /* TKT_TIR_UP* */
    uint8_t idx;
} tkt_TirUpval;

typedef struct tkt_TirInst {
    uint16_t op;         /* tkt_TirOp */
    uint8_t  ty;         /* tkt_TirTypeKind of result (or operand for cmp/loops) */
    uint8_t  flags;      /* TKT_TIR_F_* */
    uint8_t  a, b, c;    /* register / operand slots */
    uint8_t  math_op;    /* tkt_TirMathOp when lowered to direct <math.h> */
    int32_t  imm;        /* signed immediate, constant index, or target basic block */
    uint32_t extra;      /* secondary payload (key idx, builtin word1, call-label idx, cache slot) */
    uint32_t pc;         /* original bytecode word offset */
    uint32_t line;       /* source line (0 when stripped) */
    uint32_t yield_id;   /* 1..K assigned by tir_coro.c, 0 if non-yielding */
    int32_t  direct_proto; /* >= 0: CALL resolved statically to intra-module proto_id */
    int32_t  extern_id;    /* >= 0: CALL resolved statically to mod->externs[extern_id] */
    int16_t  struct_id;    /* >= 0: struct/class index for field/packed-array/ctor ops */
    int16_t  field_idx;    /* >= 0: struct field index for TGETF/TSETF */
    uint8_t  packed_op;    /* tkt_TirPackedOp for direct packed-array ops */
    uint8_t  struct_is_ptr;/* 1 if TGETF/TSETF receiver is a struct pointer (*p_rN), 0 if value (s_rN) */
} tkt_TirInst;

typedef struct tkt_TirBlock {
    uint32_t id;
    uint32_t start_pc;   /* first bytecode word offset of block */
    uint32_t first_inst; /* index into proto->insts */
    uint32_t ninsts;
    int32_t  succ0;      /* primary successor block (-1 if none) */
    int32_t  succ1;      /* branch target successor block (-1 if none) */
    int32_t  handler_bb; /* innermost enclosing TRY catch block (-1 if none) */
    uint8_t  try_reg;    /* destination register for caught error */
    uint8_t  try_depth;  /* static TRY nesting depth at block entry */
} tkt_TirBlock;

typedef struct tkt_TirProto {
    uint32_t id;
    uint32_t name_str;   /* string index + 1 (0 = unnamed) */
    uint8_t  maxregs;
    uint8_t  nparams;
    uint8_t  flags;      /* TKT_TIR_PF_* */
    uint8_t  nupvals;
    uint32_t linedefined;

    tkt_TirUpval *upvals;
    tkt_TirConst *consts;
    uint32_t nconsts;
    uint32_t *children;  /* indices into mod->protos */
    uint32_t nchildren;
    tkt_TirCallLabel *call_labels;
    uint32_t ncall_labels;

    tkt_TirInst *insts;
    uint32_t ninsts;
    tkt_TirBlock *blocks;
    uint32_t nblocks;
    uint32_t ncaches;    /* number of inline field/global/self cache slots in this proto */

    /* Analysis flags (populated by tir_coro.c, checker bridge & specializer). */
    uint8_t  may_yield;
    uint8_t  has_try;
    uint8_t  uses_open_uv;
    int32_t  ctor_tmpl_k; /* >= 0 when first inst is TOBJ with b==0 (class constructor) */
    uint32_t nyield_sites;

    /* Specialization metadata. */
    uint8_t  param_ty[16];
    uint8_t  ret_ty;
    uint8_t  nrets;
    uint8_t  is_pure;
    uint8_t  is_nothrow;
    uint8_t  is_bounded;
    uint8_t  is_recursive;
    uint8_t  has_fast_abi;
    uint8_t  fast_needs_L;
    uint8_t  is_inline_leaf;
    uint8_t  reg_ty[256];
    uint8_t  reg_is_unboxed[256];
    uint8_t  reg_scalar_mask[256]; /* bitmask: 1=DOUBLE, 2=INT, 4=BOOL, 8=VECTOR */

    /* Value-struct, packed-array, @forbid(Alloc), and header export metadata. */
    uint8_t  forbid_alloc;
    uint8_t  is_public;
    int16_t  owner_struct;
    int16_t  param_struct[16];
    int16_t  ret_struct;
    int16_t  reg_struct[256];     /* >= 0 if reg holds a single value struct or packed array */
    int16_t  reg_ptr_struct[256]; /* >= 0 if reg holds a single transient struct pointer */
    int16_t  reg_val_struct[256]; /* >= 0 if reg holds a single stack value struct */
    int16_t  reg_pa_struct[256];  /* >= 0 if reg holds a packed array pointer (pa_rN) */
    uint64_t reg_val_mask[256];   /* bit sid: reg uses stack struct local s<sid>_r<r> */
    uint64_t reg_ptr_mask[256];   /* bit sid: reg uses struct pointer local p<sid>_r<r> */
    uint64_t boxed_struct_sids;   /* bit sid: value struct escaped to boxed ops in this proto */
    uint32_t boxed_struct_line[64]; /* first source line where struct sid escaped */
    uint16_t boxed_struct_op[64];   /* tkt_TirOp where struct sid escaped */
} tkt_TirProto;

typedef struct tkt_TirStructField {
    char *name;
    uint8_t ty;          /* DOUBLE, INT, BOOL, VECTOR, STRUCT */
    int16_t nested_sid;  /* struct index when ty == TKT_TIR_STRUCT, else -1 */
    uint32_t c_offset;   /* natural-aligned C99 byte offset */
    uint8_t has_default;
    double def_num;
    int64_t def_i64;
    int def_bool;
    float def_vec[3];
} tkt_TirStructField;

typedef struct tkt_TirStruct {
    char *name;
    uint32_t linedefined;
    uint8_t is_value;
    uint8_t is_struct_eligible;
    uint8_t is_leaf;
    uint8_t is_public;
    uint32_t nfields;
    tkt_TirStructField *fields;
    uint32_t c_size;
    uint32_t c_align;
    int32_t ctor_proto;      /* proto id of constructor, or -1 */
    uint32_t nmethods;
    char **method_names;
    int32_t *method_protos;
} tkt_TirStruct;

typedef struct tkt_TirArrHint {
    uint32_t line;
    int16_t struct_id;
} tkt_TirArrHint;

typedef struct tkt_TirExtern {
    char *module_name;
    char *member_name;
    char *c_symbol;
    uint8_t pass_state;
    uint8_t nparams;
    uint8_t nreq;
    uint8_t param_types[16];
    uint8_t ret_type;
    uint8_t nrets;
    uint8_t is_nothrow;
    uint8_t is_pure;
} tkt_TirExtern;

typedef struct tkt_TirModule {
    char *chunkname;
    uint8_t bc_flags;
    tkt_TirString *strings;
    uint32_t nstrings;
    tkt_TirProto *protos;
    uint32_t nprotos;
    uint32_t main_proto;
    tkt_TirExtern *externs;
    uint32_t nexterns;
    tkt_TirStruct *structs;
    uint32_t nstructs;
    tkt_TirArrHint *arr_hints;
    uint32_t narr_hints;
} tkt_TirModule;

/* Decodes a canonical bytecode chunk into a TIR module.
   Returns 1 on success, 0 on error with err filled. */
int tkt_tir_decode(const char *chunkname, const char *bc, size_t size,
                   tkt_TirModule **out, char *err, size_t errcap);

void tkt_tir_free(tkt_TirModule *m);
const char *tkt_tir_opname(uint16_t op);

/* Writes a human-readable TIR listing to out. */
void tkt_tir_dump(const tkt_TirModule *m, tkt_Write out, void *ud);

#endif
