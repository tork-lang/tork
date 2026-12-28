/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Direct C99 host entrypoints auto-discovered by `tork build --aot --extern-header swarm_extern.h`.
   Standard C snake_case (`arena_set_wave` -> `Arena.setWave`) binds automatically with zero Tork
   annotations, and leading `tk_State *L` is auto-detected. */
#ifndef SWARM_EXTERN_H
#define SWARM_EXTERN_H

#include "tork.h"

void arena_heal(tk_State *L, double amount);
void arena_set_wave(tk_State *L, double wave);
double arena_enemy_count(tk_State *L);
void arena_shake(tk_State *L, double amount);

#endif
