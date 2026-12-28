/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The instruction set and its encoding
** (docs/internals/instructions.md). Shared by
** the runtime and the compiler, so it holds definitions only (docs/internals/repository.md).
**
** Every instruction is one or two 32-bit words; the opcode alone gives the
** length.
**
**   word 0   bits 0..7 opcode, bits 8..15 A, then
**            bits 16..23 B and 24..31 C     (ABC)
**            bits 16..31 D                  (AD: unsigned, or signed where noted)
**            bits 8..31 E, signed           (E)
**   word 1   a 32-bit operand: a jump offset, a constant index, or the pair
**            key (low 16 bits) and cached node index (high 16 bits) of field,
**            global and SELF instructions, rewritten in place by the
**            interpreter (docs/internals/tables.md)
**
** Jump offsets count words from the word after the whole instruction.
** R(x) is a register, K(x) a constant, U(x) an upvalue.
*/
#ifndef TK_OPCODES_H
#define TK_OPCODES_H

#include <stdint.h>

#ifdef TORK_PROFILE_HEADER
#include TORK_PROFILE_HEADER
#endif

/* Bytecode format version (docs/internals/bytecode-format.md): 1 until a
   release; there is no compatibility between builds. */
#define TK_BCVERSION 1

/* Bytecode header flags (docs/internals/bytecode-format.md). */
#define TK_BF_STRIPPED  1
#define TK_BF_ENCRYPTED 2
#define TK_BF_PROFILED  4

/* Header magic bytes and profile fingerprint (overridden by TORK_PROFILE_HEADER). */
#ifndef TORK_BC_MAGIC0
#define TORK_BC_MAGIC0 'T'
#define TORK_BC_MAGIC1 'O'
#define TORK_BC_MAGIC2 'R'
#define TORK_BC_MAGIC3 'K'
#endif
#ifndef TORK_BN_MAGIC0
#define TORK_BN_MAGIC0 'T'
#define TORK_BN_MAGIC1 'K'
#define TORK_BN_MAGIC2 'B'
#define TORK_BN_MAGIC3 'N'
#endif
#ifndef TORK_PROFILE_FP
#define TORK_PROFILE_FP 0
#endif
#ifndef TORK_WORD0_LAYOUT
#define TORK_WORD0_LAYOUT 0
#endif

/* X(name, words). The order is the encoding; keep related handlers close. */
#ifndef TK_OPCODES
#define TK_OPCODES(X) \
    X(NOP, 1)       /* */ \
    X(MOV, 1)       /* A B      R(A) = R(B) */ \
    X(COPY, 1)      /* A B      R(A) = R(B), or a copy of it when it is a struct instance (docs/language/types.md) */ \
    X(KNIL, 1)      /* A B      R(A)..R(A+B) = nil */ \
    X(KBOOL, 1)     /* A B C    R(A) = (B != 0); if C, skip the next word */ \
    X(KNUM, 1)      /* A D      R(A) = D as a double; D signed */ \
    X(KCONST, 1)    /* A D      R(A) = K(D) */ \
    X(KCONSTX, 2)   /* A        R(A) = K(word1) */ \
    X(UGET, 1)      /* A B      R(A) = U(B) */ \
    X(USET, 1)      /* A B      U(B) = R(A) */ \
    X(UCLOSE, 1)    /* A        close open upvalues at or above R(A) */ \
    X(GGET, 2)      /* A        R(A) = env[K(key)], cached */ \
    X(GSET, 2)      /* A        env[K(key)] = R(A), cached */ \
    X(GPATH, 1)     /* A D      R(A) = import path K(D), such as Bit32.bitNot, cached (docs/internals/tables.md) */ \
    X(TNEW, 2)      /* A B C    R(A) = new table: 1 << (B - 1) nodes (none if B = 0), word1 array slots; C = 1: read-only */ \
    X(TCLONE, 1)    /* A D      R(A) = copy of template K(D) */ \
    X(TCLONER, 1)   /* A D      R(A) = read-only copy of template K(D) (a let literal, docs/language/variables.md) */ \
    X(TOBJ, 2)      /* A B      R(A) = copy of template K(word1) with metatable R(B) (construction, docs/language/types.md) */ \
    X(TGET, 1)      /* A B C    R(A) = R(B)[R(C)] */ \
    X(TSET, 1)      /* A B C    R(B)[R(C)] = R(A) */ \
    X(TGETN, 1)     /* A B C    R(A) = R(B)[C + 1]: C is the array slot */ \
    X(TSETN, 1)     /* A B C    R(B)[C + 1] = R(A) */ \
    X(TGETF, 2)     /* A B      R(A) = R(B)[K(key)], cached */ \
    X(TGETC, 1)     /* A B C    TGET, then COPY R(A) */ \
    X(TGETNC, 1)    /* A B C    TGETN, then COPY R(A) */ \
    X(TGETFC, 2)    /* A B      TGETF, then COPY R(A) */ \
    X(TSETF, 2)     /* A B      R(B)[K(key)] = R(A), cached */ \
    X(TFILL, 2)     /* A B C    R(A)[word1 + 1 + i] = R(A+1+i) for i < B; C = 0: up to the top; raw, read-only or not */ \
    X(TSEAL, 1)     /* A        make the table R(A) read-only (a let literal, docs/language/variables.md) */ \
    X(SELF, 2)      /* A B      R(A+1) = R(B); R(A) = R(B)[K(key)], cached */ \
    X(BUILTIN, 2)   /* A B C    if R(A) is builtin word1 (any function with TK_BIANY) and the environment is safe, run it on R(A+1)..R(A+B-1) keeping C-1 results and skip the CALL that follows (docs/internals/instructions.md) */ \
    X(CALL, 1)      /* A B C    R(A)..R(A+C-2) = R(A)(R(A+1)..R(A+B-1)); B = 0: args up to the top; C = 0: all results, top set */ \
    X(RET, 1)       /* A B      return R(A)..R(A+B-2); B = 0: up to the top */ \
    X(VARARG, 1)    /* A B      R(A)..R(A+B-2) = varargs; B = 0: all, top set */ \
    X(ADD, 1)       /* A B C    R(A) = R(B) + R(C) */ \
    X(SUB, 1) \
    X(MUL, 1) \
    X(DIV, 1) \
    X(MOD, 1) \
    X(POW, 1) \
    X(IDIV, 1) \
    X(ADDK, 1)      /* A B C    R(A) = R(B) + K(C) */ \
    X(SUBK, 1) \
    X(MULK, 1) \
    X(DIVK, 1) \
    X(MODK, 1) \
    X(POWK, 1) \
    X(IDIVK, 1) \
    X(RSUBK, 1)     /* A B C    R(A) = K(C) - R(B) */ \
    X(RDIVK, 1)     /* A B C    R(A) = K(C) / R(B) */ \
    X(NEG, 1)       /* A B      R(A) = -R(B) */ \
    X(NOT, 1)       /* A B      R(A) = !R(B) */ \
    X(LEN, 1)       /* A B      R(A) = #R(B) */ \
    X(CAT, 1)       /* A B C    R(A) = R(B) .. ... .. R(C) */ \
    X(ICAT, 1)      /* A B C    the same, converting each piece as tostring does (interpolation, docs/internals/instructions.md) */ \
    X(ISTYPE, 1)    /* A B C    R(A) = (type tag of R(B) == C) */ \
    X(ISA, 1)       /* A B C    R(A) = whether type table R(C) is on the type chain of R(B) (docs/language/types.md) */ \
    X(UNWRAP, 1)    /* A        raise "unexpectedly found nil" if R(A) is nil (x!) */ \
    X(JMP, 1)       /* E        jump by E */ \
    X(LOOP, 1)      /* E        jump back by E; a loop back-edge */ \
    X(JT, 1)        /* A D      jump by D (signed) if R(A) is truthy */ \
    X(JF, 1)        /* A D      ... if falsy */ \
    X(JNIL, 1)      /* A D      ... if nil */ \
    X(JNNIL, 1)     /* A D      ... if not nil */ \
    X(JEQ, 2)       /* A B      jump by word1 if R(A) == R(B) */ \
    X(JNE, 2)       /* A B      ... if R(A) != R(B) */ \
    X(JLT, 2)       /* A B      ... if R(A) < R(B) */ \
    X(JLE, 2)       /* A B      ... if R(A) <= R(B) */ \
    X(JNLT, 2)      /* A B      ... if not R(A) < R(B) (docs/internals/instructions.md) */ \
    X(JNLE, 2)      /* A B      ... if not R(A) <= R(B) */ \
    X(JEQK, 2)      /* A        jump by word1.off if R(A) == K(word1.k) */ \
    X(JNEK, 2)      /* A        ... if R(A) != K(word1.k) */ \
    X(JTABLE, 1)    /* A D      jump by the offset jump map K(D) holds for R(A); fall through when it has none (dense switch) */ \
    X(NFORPREP, 1)  /* A D      R(A) start, R(A+1) limit, R(A+2) step; D bit 0: exclusive limit; jump by D >> 1 past the loop if it runs zero times */ \
    X(NFORLOOP, 1)  /* A D      step and test as NFORPREP; jump back by D >> 1 */ \
    X(RFORPREP, 1)  /* A D      R(A) start, R(A+1) limit, step 1 (a range); D bit 0: exclusive limit; jump by D >> 1 past the loop if it runs zero times */ \
    X(RFORLOOP, 1)  /* A D      R(A) += 1; jump back by D (signed) while R(A) <= R(A+1) */ \
    X(RFORLOOPX, 1) /* A D      R(A) += 1; jump back by D (signed) while R(A) < R(A+1) */ \
    X(AFORPREP, 1)  /* A D      R(A) iterated, R(A+1) R(A+2) state; D bit 0: enumerated(); jump by D >> 1 to AFORLOOP */ \
    X(AFORLOOP, 1)  /* A D      next array value to R(A+3), or index to R(A+3) and value to R(A+4) when D bit 0 is set; jump back by D >> 1 */ \
    X(GFORPREP, 1)  /* A D      R(A) R(A+1) R(A+2) generator, state, control; jump by D to GFORLOOP */ \
    X(GFORLOOP, 1)  /* A D      next pair to R(A+3), R(A+4); jump back by D */ \
    X(CLOSURE, 1)   /* A D      R(A) = closure of child prototype D */ \
    X(TRY, 1)       /* A D      install a handler: on error, the error value goes to R(A) and execution continues D words on */ \
    X(ENDTRY, 1)    /*          remove the innermost handler */ \
    X(THROW, 1)     /* A        raise R(A) unchanged */ \
    X(VARPACK, 1)   /* A        R(A) = a table of the varargs from 0, with n (xs: T..., docs/language/functions.md) */ \
    X(COVERAGE, 1)  /* E        hits of the statement that follows (tkc_Options.coverage), counted up to TK_MAXE */ \
    X(BREAK, 1)     /*          a breakpoint over an instruction, whose opcode its prototype keeps; never compiled */
#endif

enum {
#define TK_OPENUM(name, words) TK_OP_##name,
    TK_OPCODES(TK_OPENUM)
#undef TK_OPENUM
    TK_NOPCODES
};

/* Fields of word 0 (layout 0 is the canonical default; 1..3 are zero-cost
   build-profile permutations selected by TORK_WORD0_LAYOUT). */
#if TORK_WORD0_LAYOUT == 0
#define TK_OP(i) ((int)((i) & 0xFF))
#define TK_A(i) ((int)(((i) >> 8) & 0xFF))
#define TK_B(i) ((int)(((i) >> 16) & 0xFF))
#define TK_C(i) ((int)((i) >> 24))
#define TK_D(i) ((int)((i) >> 16))
#define TK_SD(i) ((int)(int16_t)(uint16_t)((i) >> 16))
#define TK_E(i) ((int32_t)(i) >> 8)
#define TK_SETOP(i, op) (((uint32_t)(i) & ~0xFFu) | (uint32_t)(op))
#define TK_ABC(op, a, b, c) \
    ((uint32_t)(op) | ((uint32_t)(a) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 24))
#define TK_AD(op, a, d) ((uint32_t)(op) | ((uint32_t)(a) << 8) | ((uint32_t)(uint16_t)(d) << 16))
#define TK_EOP(op, e) ((uint32_t)(op) | ((uint32_t)(e) << 8))
#elif TORK_WORD0_LAYOUT == 1
#define TK_OP(i) ((int)((i) & 0xFF))
#define TK_A(i) ((int)(((i) >> 8) & 0xFF))
#define TK_B(i) ((int)((i) >> 24))
#define TK_C(i) ((int)(((i) >> 16) & 0xFF))
#define TK_D(i) ((int)((i) >> 16))
#define TK_SD(i) ((int)(int16_t)(uint16_t)((i) >> 16))
#define TK_E(i) ((int32_t)(i) >> 8)
#define TK_SETOP(i, op) (((uint32_t)(i) & ~0xFFu) | (uint32_t)(op))
#define TK_ABC(op, a, b, c) \
    ((uint32_t)(op) | ((uint32_t)(a) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(b) << 24))
#define TK_AD(op, a, d) ((uint32_t)(op) | ((uint32_t)(a) << 8) | ((uint32_t)(uint16_t)(d) << 16))
#define TK_EOP(op, e) ((uint32_t)(op) | ((uint32_t)(e) << 8))
#elif TORK_WORD0_LAYOUT == 2
#define TK_OP(i) ((int)((uint32_t)(i) >> 24))
#define TK_A(i) ((int)((i) & 0xFF))
#define TK_B(i) ((int)(((i) >> 8) & 0xFF))
#define TK_C(i) ((int)(((i) >> 16) & 0xFF))
#define TK_D(i) ((int)(((uint32_t)(i) >> 8) & 0xFFFFu))
#define TK_SD(i) ((int)(int16_t)(uint16_t)((uint32_t)(i) >> 8))
#define TK_E(i) ((int32_t)((((uint32_t)(i) & 0x00FFFFFFu) ^ 0x00800000u) - 0x00800000u))
#define TK_SETOP(i, op) (((uint32_t)(i) & 0x00FFFFFFu) | ((uint32_t)(op) << 24))
#define TK_ABC(op, a, b, c) \
    (((uint32_t)(op) << 24) | (uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16))
#define TK_AD(op, a, d) (((uint32_t)(op) << 24) | (uint32_t)(a) | ((uint32_t)(uint16_t)(d) << 8))
#define TK_EOP(op, e) (((uint32_t)(op) << 24) | ((uint32_t)(e) & 0x00FFFFFFu))
#elif TORK_WORD0_LAYOUT == 3
#define TK_OP(i) ((int)((uint32_t)(i) >> 24))
#define TK_A(i) ((int)((i) & 0xFF))
#define TK_B(i) ((int)(((i) >> 16) & 0xFF))
#define TK_C(i) ((int)(((i) >> 8) & 0xFF))
#define TK_D(i) ((int)(((uint32_t)(i) >> 8) & 0xFFFFu))
#define TK_SD(i) ((int)(int16_t)(uint16_t)((uint32_t)(i) >> 8))
#define TK_E(i) ((int32_t)((((uint32_t)(i) & 0x00FFFFFFu) ^ 0x00800000u) - 0x00800000u))
#define TK_SETOP(i, op) (((uint32_t)(i) & 0x00FFFFFFu) | ((uint32_t)(op) << 24))
#define TK_ABC(op, a, b, c) \
    (((uint32_t)(op) << 24) | (uint32_t)(a) | ((uint32_t)(c) << 8) | ((uint32_t)(b) << 16))
#define TK_AD(op, a, d) (((uint32_t)(op) << 24) | (uint32_t)(a) | ((uint32_t)(uint16_t)(d) << 8))
#define TK_EOP(op, e) (((uint32_t)(op) << 24) | ((uint32_t)(e) & 0x00FFFFFFu))
#else
#error "unsupported TORK_WORD0_LAYOUT"
#endif

/* Ranges. */
#define TK_MAXREGS 255
#define TK_MAXD 0xFFFF
#define TK_MINSD (-32768)
#define TK_MAXSD 32767
#define TK_MINE (-8388608)
#define TK_MAXE 8388607

/* Word 1 of field, global and SELF instructions; of JEQK and JNEK. */
#define TK_KEY(w) ((int)((w) & 0xFFFF))
#define TK_NODEHINT(w) ((uint32_t)(w) >> 16)
#define TK_KEYNODE(k, n) ((uint32_t)(k) | ((uint32_t)(n) << 16))
#define TK_KOFF(w) ((int)(int16_t)(uint16_t)((w) >> 16))
#define TK_KJUMP(k, off) ((uint32_t)(k) | ((uint32_t)(uint16_t)(off) << 16))

/* Constant kinds in the bytecode file (docs/internals/bytecode-format.md). */
#ifndef TK_KTAGS
#define TK_KTAGS(X) \
    X(KNIL) X(KFALSE) X(KTRUE) X(KNUMBER) X(KINTEGER) X(KVECTOR) \
    X(KSTRING) X(KTEMPLATE) X(KIMPORT) X(KJUMPS)
#endif
enum {
#define TK_KENUM(name) TK_##name,
    TK_KTAGS(TK_KENUM)
#undef TK_KENUM
    TK_NKTAGS
};

#define TK_MAXIMPORT 3

/* Library functions with a register-based fast version (docs/internals/instructions.md):
   X(id, library, name). The compiler emits BUILTIN for a call of
   library.name (a type value's static member: "Int"), of a type value itself
   (library "": Int(x)), or of a method (library "@string", "@buffer": the
   method table of that type); the library registers both versions under the
   id. */
#ifndef TK_BUILTINS
#define TK_BUILTINS(X) \
    X(STRING_BYTE, "@string", "bytes") X(STRING_CHAR, "String", "bytes") \
    X(BIT32_ARSHIFT, "Bit32", "arithmeticShiftedRight") X(BIT32_BAND, "Bit32", "bitAnd") \
    X(BIT32_BNOT, "Bit32", "bitNot") X(BIT32_BOR, "Bit32", "bitOr") X(BIT32_BTEST, "Bit32", "hasCommonBits") \
    X(BIT32_BXOR, "Bit32", "bitXor") X(BIT32_BYTESWAP, "Bit32", "byteSwapped") \
    X(BIT32_COUNTLZ, "Bit32", "leadingZeroBitCount") X(BIT32_COUNTRZ, "Bit32", "trailingZeroBitCount") \
    X(BIT32_EXTRACT, "Bit32", "bits") X(BIT32_LROTATE, "Bit32", "rotatedLeft") \
    X(BIT32_LSHIFT, "Bit32", "shiftedLeft") X(BIT32_REPLACE, "Bit32", "replacingBits") \
    X(BIT32_RROTATE, "Bit32", "rotatedRight") X(BIT32_RSHIFT, "Bit32", "shiftedRight") \
    X(VECTOR_ABS, "Vector", "abs") X(VECTOR_CEIL, "Vector", "ceil") X(VECTOR_CLAMP, "Vector", "clamped") \
    X(VECTOR_CREATE, "", "Vector") X(VECTOR_CROSS, "Vector", "cross") X(VECTOR_DOT, "Vector", "dot") \
    X(VECTOR_FLOOR, "Vector", "floor") X(VECTOR_LERP, "Vector", "lerp") X(VECTOR_MAGNITUDE, "Vector", "magnitude") \
    X(VECTOR_MAX, "Vector", "max") X(VECTOR_MIN, "Vector", "min") X(VECTOR_NORMALIZE, "Vector", "normalized") \
    X(VECTOR_SIGN, "Vector", "sign") \
    X(BUFFER_READI8, "@buffer", "readInt8") X(BUFFER_READU8, "@buffer", "readUInt8") \
    X(BUFFER_READI16, "@buffer", "readInt16") X(BUFFER_READU16, "@buffer", "readUInt16") \
    X(BUFFER_READI32, "@buffer", "readInt32") X(BUFFER_READU32, "@buffer", "readUInt32") \
    X(BUFFER_READF32, "@buffer", "readFloat32") X(BUFFER_READF64, "@buffer", "readFloat64") \
    X(BUFFER_WRITEI8, "@buffer", "writeInt8") X(BUFFER_WRITEU8, "@buffer", "writeUInt8") \
    X(BUFFER_WRITEI16, "@buffer", "writeInt16") X(BUFFER_WRITEU16, "@buffer", "writeUInt16") \
    X(BUFFER_WRITEI32, "@buffer", "writeInt32") X(BUFFER_WRITEU32, "@buffer", "writeUInt32") \
    X(BUFFER_WRITEF32, "@buffer", "writeFloat32") X(BUFFER_WRITEF64, "@buffer", "writeFloat64") \
    X(TYPE_INT, "", "Int") X(TYPE_DOUBLE, "", "Double") X(TYPE_STRING, "", "String") \
    X(INT_EXACTLY, "Int", "exactly")
#endif

/* In BUILTIN's word 1: the call names a host's vector constructor
   (tkc_Options.vectorctor, docs/embedding/c-api.md), so the fast version runs
   whatever function the callee is. */
#define TK_BIANY 0x8000u
#define TK_BIID(w) ((w) & 0x7FFFu)

enum {
#define TK_BIENUM(id, lib, name) TK_BI_##id,
    TK_BUILTINS(TK_BIENUM)
#undef TK_BIENUM
    TK_NBUILTINS
};

/* Whether builtin id is a type value (a table with __call), not a function.
   Permutation-safe across TORK_PROFILE_HEADER orderings. */
#define TK_BIISTYPE(id) \
    ((id) == TK_BI_TYPE_INT || (id) == TK_BI_TYPE_DOUBLE || (id) == TK_BI_TYPE_STRING)
/* Whether builtin id is a method of strings or buffers, reached after SELF. */
#define TK_BI_METHOD_MASK \
    ((1ULL << TK_BI_STRING_BYTE) | \
     (1ULL << TK_BI_BUFFER_READI8) | (1ULL << TK_BI_BUFFER_READU8) | \
     (1ULL << TK_BI_BUFFER_READI16) | (1ULL << TK_BI_BUFFER_READU16) | \
     (1ULL << TK_BI_BUFFER_READI32) | (1ULL << TK_BI_BUFFER_READU32) | \
     (1ULL << TK_BI_BUFFER_READF32) | (1ULL << TK_BI_BUFFER_READF64) | \
     (1ULL << TK_BI_BUFFER_WRITEI8) | (1ULL << TK_BI_BUFFER_WRITEU8) | \
     (1ULL << TK_BI_BUFFER_WRITEI16) | (1ULL << TK_BI_BUFFER_WRITEU16) | \
     (1ULL << TK_BI_BUFFER_WRITEI32) | (1ULL << TK_BI_BUFFER_WRITEU32) | \
     (1ULL << TK_BI_BUFFER_WRITEF32) | (1ULL << TK_BI_BUFFER_WRITEF64))
#define TK_BIISMETHOD(id) \
    ((unsigned)(id) < 64u && (((1ULL << (unsigned)(id)) & TK_BI_METHOD_MASK) != 0))

/* Upvalue sources in a prototype's descriptors (docs/internals/instructions.md). */
enum {
    TK_UPREF,       /* a box for the parent's register */
    TK_UPVAL,       /* a copy of the parent's register, taken at creation */
    TK_UPUP         /* the parent's upvalue */
};

/* Prototype flags. */
#define TK_PF_VARARG 1
#define TK_PF_HASTRY 2
#define TK_PF_ASYNC 4
#define TK_PF_EXPORTS 8 /* a main chunk that declares public names (docs/language/modules.md) */
#define TK_PF_DEBUG 16  /* the prototype has debug level 2 information (docs/internals/bytecode-format.md) */
#define TK_PF_NAMED 32  /* binds labeled arguments by label; its name lists the labels (docs/internals/instructions.md#calls-with-labels) */
#define TK_PF_LABELS 64 /* has call labels (docs/internals/bytecode-format.md) */

#endif
