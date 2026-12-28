/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Read-only AOT fact export over a completed tkt_Checker session.
** Built into the tork command only, never into libtork or amalgamation.
*/
#ifndef TKT_AOT_FACTS_H
#define TKT_AOT_FACTS_H

#include <stddef.h>
#include <stdint.h>

#include "tkt_tools.h"
#include "tkt_tir.h"

typedef struct tkt_AotFieldFact {
    char *name;
    uint8_t ty;              /* tkt_TirTypeKind */
    int16_t nested_class;    /* index into facts.classes if ty == TKT_TIR_STRUCT, else -1 */
    uint32_t ndefs;
    tkt_TirDefault *defs;    /* its constant default */
} tkt_AotFieldFact;

typedef struct tkt_AotMethodFact {
    char *name;
    uint32_t linedefined;
} tkt_AotMethodFact;

typedef struct tkt_AotFnFact {
    char *chunkname;
    char *name;
    uint32_t linedefined;
    uint8_t nparams;
    uint8_t param_types[16]; /* tkt_TirTypeKind */
    int16_t param_class[16]; /* index into facts.classes, or -1 */
    uint8_t param_is_arr[16];/* 1 if param is [Class] */
    uint8_t ret_type;        /* tkt_TirTypeKind */
    int16_t ret_class;       /* index into facts.classes, or -1 */
    uint8_t ret_is_arr;      /* 1 if return is [Class] */
    uint8_t nrets;           /* 0 = void, 1 = single, 2 = multi */
    uint8_t is_pure;
    uint8_t is_nothrow;
    uint8_t is_bounded;
    uint8_t is_async;
    uint8_t may_suspend;
    uint8_t is_recursive;
    uint8_t is_method;
    uint8_t forbid_alloc;
    uint8_t is_public;
    int16_t owner_class;     /* index into facts.classes when is_method, else -1 */
} tkt_AotFnFact;

typedef struct tkt_AotHostFnFact {
    char *module_name;       /* e.g. "Arena", or "" for global */
    char *member_name;       /* e.g. "heal" */
    uint8_t nparams;
    uint8_t nreq;
    uint8_t param_types[16]; /* tkt_TirTypeKind */
    uint8_t ret_type;        /* tkt_TirTypeKind */
    uint8_t nrets;           /* 0 = void, 1 = single, 2 = multi */
    uint8_t is_nothrow;
    uint8_t is_pure;
} tkt_AotHostFnFact;

typedef struct tkt_AotClassFact {
    char *chunkname;
    char *name;
    uint32_t linedefined;
    int16_t parent_class;    /* index into facts.classes if parent in same file, else -1 */
    uint8_t is_leaf;
    uint8_t has_open_parent;
    uint8_t has_deinit;
    uint8_t runs_defaults;   /* a default is not constant */
    uint8_t has_sub;
    uint8_t is_value;
    uint8_t is_struct_eligible;
    uint8_t is_public;
    tkt_AotFieldFact *fields;
    uint32_t nfields;
    tkt_AotMethodFact *methods;
    uint32_t nmethods;
} tkt_AotClassFact;

typedef struct tkt_AotLocalArrFact {
    uint32_t line;
    int16_t class_idx;
} tkt_AotLocalArrFact;

typedef struct tkt_AotFacts {
    tkt_AotFnFact *fns;
    uint32_t nfns;
    tkt_AotHostFnFact *host_fns;
    uint32_t nhost_fns;
    tkt_AotClassFact *classes;
    uint32_t nclasses;
    tkt_AotLocalArrFact *arr_hints;
    uint32_t narr_hints;
} tkt_AotFacts;

/* Exports read-only type, effect, host module signature, and class/struct facts for
   chunkname (and its imported host modules) from a checked tkt_Checker session.
   Returns 1 on success, 0 on OOM. */
int tkt_export_aot_facts(tkt_Checker *K, const char *chunkname, tkt_AotFacts *out);
void tkt_free_aot_facts(tkt_AotFacts *facts);

#endif
