/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
#ifndef TKT_FLOW_H
#define TKT_FLOW_H
#include "../tkc_ast.h"
enum { TKT_RETURN = 1, TKT_THROW = 2, TKT_BREAK = 4, TKT_CONTINUE = 8, TKT_LOOP = 16 };
int tkt_exitcall(const tkc_Node *e);
int tkt_flowbranches(int a, int b);
int tkt_breaks(const tkc_Node *s);
#endif
