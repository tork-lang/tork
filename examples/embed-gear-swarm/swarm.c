/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Gear Swarm — pure-C99 + libtork arena game host (native headless & WebAssembly).
** Exposes the `Arena` Tork module (`import Arena`), runs per-frame physics,
** collisions, particles, orbital blades, and cooperative `Task` coroutines
** (`tk_taskstep`), with transactional hot-reload that preserves live run state.
*/
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#define EMSCRIPTEN_KEEPALIVE
#endif

#include "tork.h"
#include "tork_lib.h"
#include "tork_math.h"
#include "swarm_extern.h"

#ifdef TORK_AOT_SWARM
extern int tork_aot_mod_0_load(tk_State *L, int env_idx);
#endif

#define REG_GAME   "demo.swarm.game"
#define REG_MODULE "demo.swarm.module"

#define ARENA_W 440.0f
#define ARENA_H 270.0f

#define MAX_ENEMIES   220
#define MAX_BOLTS     320
#define MAX_ORBITALS  16
#define MAX_GEMS      220
#define MAX_PARTICLES 320

/* Packed float buffer layout read directly by JS via Module.HEAPF32:
   Header (20 floats):
     [0]  player.x        [1]  player.y       [2]  player.aim_x    [3]  player.aim_y
     [4]  player.hp       [5]  player.max_hp  [6]  player.xp       [7]  player.next_xp
     [8]  player.level    [9]  score          [10] kills           [11] wave
     [12] sim_time        [13] shake          [14] dash_timer      [15] dash_cd
     [16] invuln          [17] game_over      [18] sound_flags     [19] player.spin
   Counts (5 floats at offset 20):
     [20] n_enemies  [21] n_bolts  [22] n_orbitals  [23] n_gems  [24] n_particles
   Streams starting at offset 25:
     Enemies:   8 floats each (x, y, vx, vy, radius, hp_ratio, kind, hit_flash)
     Bolts:     7 floats each (x, y, vx, vy, radius, spin, style)
     Orbitals:  4 floats each (x, y, radius, angle)
     Gems:      4 floats each (x, y, value, life)
     Particles: 6 floats each (x, y, size, alpha, color_id, kind)
*/
#define BUF_HDR    25
#define BUF_MAX    (BUF_HDR + MAX_ENEMIES * 8 + MAX_BOLTS * 7 + MAX_ORBITALS * 4 + MAX_GEMS * 4 + MAX_PARTICLES * 6 + 64)

enum {
    SND_FIRE    = 1 << 0,
    SND_HIT     = 1 << 1,
    SND_KILL    = 1 << 2,
    SND_XP      = 1 << 3,
    SND_LEVELUP = 1 << 4,
    SND_HURT    = 1 << 5,
    SND_DASH    = 1 << 6,
    SND_BOSS    = 1 << 7
};

enum {
    ENEMY_DRONE    = 0,
    ENEMY_CHARGER  = 1,
    ENEMY_SPLITTER = 2,
    ENEMY_BOSS     = 3
};

typedef struct Enemy {
    int   active;
    int   kind;
    float x, y;
    float vx, vy;
    float hp, max_hp;
    float speed;
    float radius;
    float hit_flash;
    float timer;
} Enemy;

typedef struct Bolt {
    int   active;
    int   style;
    int   pierce;
    float x, y;
    float vx, vy;
    float damage;
    float radius;
    float life;
    float spin;
} Bolt;

typedef struct Gem {
    int   active;
    float x, y;
    float vx, vy;
    float value;
    float life;
} Gem;

typedef struct Particle {
    int   active;
    int   color_id;
    int   kind;
    float x, y;
    float vx, vy;
    float life;
    float max_life;
    float size;
} Particle;

typedef struct Game {
    tk_State *L;
    uint32_t rng;

    float px, py;
    float pvx, pvy;
    float aim_x, aim_y;
    float hp, max_hp;
    float speed;
    float xp, next_xp;
    int   level;
    int   score;
    int   kills;
    int   wave;
    float invuln;
    float dash_timer;
    float dash_cd;
    float dash_dx, dash_dy;
    float player_spin;
    float trail_accum;

    float in_mx, in_my;
    float in_aim_x, in_aim_y;
    int   in_aim_active;
    int   in_dash;

    int   orb_count;
    float orb_radius;
    float orb_speed;
    float orb_damage;
    float orb_angle;

    double sim_time;
    float  shake;
    int    paused;
    int    game_over;
    int    reload_count;
    unsigned int sound_flags;

    char banner[96];
    float banner_timer;
    char error[256];

    Enemy    enemies[MAX_ENEMIES];
    Bolt     bolts[MAX_BOLTS];
    Gem      gems[MAX_GEMS];
    Particle particles[MAX_PARTICLES];
    float    render_buf[BUF_MAX];
} Game;

static Game G;

/* Fast deterministic xorshift32 RNG for sparks and spawns. */
static float randf(Game *g)
{
    uint32_t x = g->rng ? g->rng : 0x6d2b79f5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g->rng = x;
    return (float)(x & 0x00ffffffu) / (float)0x01000000u;
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void spawn_particle(Game *g, float x, float y, float vx, float vy,
                           float size, float life, int color_id, int kind)
{
    int i;
    for (i = 0; i < MAX_PARTICLES; i++) {
        if (!g->particles[i].active) {
            Particle *p = &g->particles[i];
            p->active = 1;
            p->x = x;
            p->y = y;
            p->vx = vx;
            p->vy = vy;
            p->size = size;
            p->life = life;
            p->max_life = life;
            p->color_id = color_id;
            p->kind = kind;
            return;
        }
    }
}

static void emit_burst(Game *g, float x, float y, int count, int color_id)
{
    int i;
    if (count > 36) count = 36;
    for (i = 0; i < count; i++) {
        float ang = randf(g) * 6.2831853f;
        float spd = 55.0f + randf(g) * 190.0f;
        float sz = 2.2f + randf(g) * 3.4f;
        float life = 0.22f + randf(g) * 0.34f;
        spawn_particle(g, x, y, cosf(ang) * spd, sinf(ang) * spd, sz, life, color_id, 0);
    }
}

static void emit_ring(Game *g, float x, float y, float size, int color_id)
{
    spawn_particle(g, x, y, 0.0f, 0.0f, size, 0.32f, color_id, 1);
}

static void spawn_gem(Game *g, float x, float y, float value)
{
    int i;
    for (i = 0; i < MAX_GEMS; i++) {
        if (!g->gems[i].active) {
            float ang = randf(g) * 6.2831853f;
            float spd = 25.0f + randf(g) * 45.0f;
            Gem *m = &g->gems[i];
            m->active = 1;
            m->x = x;
            m->y = y;
            m->vx = cosf(ang) * spd;
            m->vy = sinf(ang) * spd;
            m->value = value;
            m->life = 18.0f;
            return;
        }
    }
}

static int add_enemy(Game *g, int kind, float x, float y, float hp, float speed, float radius)
{
    int i;
    for (i = 0; i < MAX_ENEMIES; i++) {
        if (!g->enemies[i].active) {
            Enemy *e = &g->enemies[i];
            memset(e, 0, sizeof *e);
            e->active = 1;
            e->kind = kind;
            e->x = clampf(x, -ARENA_W + radius, ARENA_W - radius);
            e->y = clampf(y, -ARENA_H + radius, ARENA_H - radius);
            e->hp = hp > 1.0f ? hp : 1.0f;
            e->max_hp = e->hp;
            e->speed = speed;
            e->radius = radius;
            e->timer = randf(g) * 1.4f;
            if (kind == ENEMY_BOSS) g->sound_flags |= SND_BOSS;
            return 1;
        }
    }
    return 0;
}

static void reset_world(Game *g)
{
    int i;
    g->px = 0.0f;
    g->py = 0.0f;
    g->pvx = 0.0f;
    g->pvy = 0.0f;
    g->aim_x = 1.0f;
    g->aim_y = 0.0f;
    g->hp = 100.0f;
    g->max_hp = 100.0f;
    g->speed = 215.0f;
    g->xp = 0.0f;
    g->next_xp = 35.0f;
    g->level = 1;
    g->score = 0;
    g->kills = 0;
    g->wave = 1;
    g->invuln = 0.6f;
    g->dash_timer = 0.0f;
    g->dash_cd = 0.0f;
    g->player_spin = 0.0f;
    g->trail_accum = 0.0f;
    g->orb_count = 0;
    g->orb_radius = 62.0f;
    g->orb_speed = 3.6f;
    g->orb_damage = 18.0f;
    g->orb_angle = 0.0f;
    g->sim_time = 0.0;
    g->shake = 0.0f;
    g->paused = 0;
    g->game_over = 0;
    g->sound_flags = 0;
    g->banner[0] = '\0';
    g->banner_timer = 0.0f;
    for (i = 0; i < MAX_ENEMIES; i++) g->enemies[i].active = 0;
    for (i = 0; i < MAX_BOLTS; i++) g->bolts[i].active = 0;
    for (i = 0; i < MAX_GEMS; i++) g->gems[i].active = 0;
    for (i = 0; i < MAX_PARTICLES; i++) g->particles[i].active = 0;
}

/* ---- Tork `Arena` C API bindings ---- */

static Game *get_game(tk_State *L)
{
    Game *g;
    tk_getfield(L, TK_REGISTRYINDEX, REG_GAME);
    g = (Game *)tk_tolightuserdata(L, -1, NULL);
    tk_pop(L, 1);
    return g;
}

static int arena_set_player(tk_State *L)
{
    Game *g = get_game(L);
    if (!tk_isnoneornil(L, 1))
        g->speed = clampf((float)tkL_checknumber(L, 1), 60.0f, 520.0f);
    if (!tk_isnoneornil(L, 2)) {
        float mh = clampf((float)tkL_checknumber(L, 2), 10.0f, 500.0f);
        float ratio = g->max_hp > 0.0f ? g->hp / g->max_hp : 1.0f;
        g->max_hp = mh;
        g->hp = clampf(mh * ratio, 1.0f, mh);
    }
    return 0;
}

void arena_heal(tk_State *L, double amount)
{
    Game *g = get_game(L);
    g->hp = clampf(g->hp + (float)amount, 0.0f, g->max_hp);
}

static int l_arena_heal(tk_State *L)
{
    arena_heal(L, tkL_checknumber(L, 1));
    return 0;
}

static int arena_player_pos(tk_State *L)
{
    Game *g = get_game(L);
    tk_pushnumber(L, g->px);
    tk_pushnumber(L, g->py);
    return 2;
}

static int arena_aim_dir(tk_State *L)
{
    Game *g = get_game(L);
    tk_pushnumber(L, g->aim_x);
    tk_pushnumber(L, g->aim_y);
    return 2;
}

static int arena_nearest_enemy(tk_State *L)
{
    Game *g = get_game(L);
    int i, best = -1;
    float best_d2 = 1e18f;
    for (i = 0; i < MAX_ENEMIES; i++) {
        float dx, dy, d2;
        if (!g->enemies[i].active) continue;
        dx = g->enemies[i].x - g->px;
        dy = g->enemies[i].y - g->py;
        d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
            best_d2 = d2;
            best = i;
        }
    }
    if (best < 0) {
        tk_pushnil(L);
        return 1;
    }
    tk_pushnumber(L, g->enemies[best].x);
    tk_pushnumber(L, g->enemies[best].y);
    tk_pushnumber(L, sqrtf(best_d2));
    return 3;
}

static int arena_ring_pos(tk_State *L)
{
    Game *g = get_game(L);
    float dist = (float)tkL_optnumber(L, 1, 310.0);
    float ang = randf(g) * 6.2831853f;
    float x = clampf(g->px + cosf(ang) * dist, -ARENA_W + 24.0f, ARENA_W - 24.0f);
    float y = clampf(g->py + sinf(ang) * dist, -ARENA_H + 24.0f, ARENA_H - 24.0f);
    tk_pushnumber(L, x);
    tk_pushnumber(L, y);
    return 2;
}

static int arena_stats(tk_State *L)
{
    Game *g = get_game(L);
    tk_pushnumber(L, g->level);
    tk_pushnumber(L, g->wave);
    tk_pushnumber(L, g->kills);
    tk_pushnumber(L, g->score);
    tk_pushnumber(L, g->hp);
    tk_pushnumber(L, g->sim_time);
    return 6;
}

void arena_set_wave(tk_State *L, double wave)
{
    Game *g = get_game(L);
    int w = (int)wave;
    if (w < 1) w = 1;
    g->wave = w;
}

static int l_arena_set_wave(tk_State *L)
{
    arena_set_wave(L, tkL_checknumber(L, 1));
    return 0;
}

static int arena_announce(tk_State *L)
{
    Game *g = get_game(L);
    const char *msg = tkL_checkstring(L, 1);
    snprintf(g->banner, sizeof g->banner, "%s", msg);
    g->banner_timer = 2.4f;
    return 0;
}

double arena_enemy_count(tk_State *L)
{
    Game *g = get_game(L);
    int i, n = 0;
    for (i = 0; i < MAX_ENEMIES; i++) if (g->enemies[i].active) n++;
    return (double)n;
}

static int l_arena_enemy_count(tk_State *L)
{
    tk_pushnumber(L, arena_enemy_count(L));
    return 1;
}

/* Arena.spawnEnemy(kind:x:y:hp:speed:radius:) */
static int arena_spawn_enemy(tk_State *L)
{
    Game *g = get_game(L);
    const char *kstr = tkL_checkstring(L, 1);
    int kind = ENEMY_DRONE;
    float def_hp = 24.0f, def_spd = 92.0f, def_rad = 12.0f;
    float x, y, hp, spd, rad;

    if (strcmp(kstr, "drone") == 0) {
        kind = ENEMY_DRONE; def_hp = 24.0f; def_spd = 95.0f; def_rad = 12.0f;
    } else if (strcmp(kstr, "charger") == 0) {
        kind = ENEMY_CHARGER; def_hp = 40.0f; def_spd = 115.0f; def_rad = 14.0f;
    } else if (strcmp(kstr, "splitter") == 0) {
        kind = ENEMY_SPLITTER; def_hp = 56.0f; def_spd = 72.0f; def_rad = 17.0f;
    } else if (strcmp(kstr, "boss") == 0) {
        kind = ENEMY_BOSS; def_hp = 380.0f; def_spd = 58.0f; def_rad = 30.0f;
    } else {
        tkL_argerror(L, 1, "expected 'drone', 'charger', 'splitter', or 'boss'");
    }

    if (tk_isnoneornil(L, 2) || tk_isnoneornil(L, 3)) {
        float ang = randf(g) * 6.2831853f;
        x = g->px + cosf(ang) * 320.0f;
        y = g->py + sinf(ang) * 320.0f;
    } else {
        x = (float)tkL_checknumber(L, 2);
        y = (float)tkL_checknumber(L, 3);
    }
    hp = (float)tkL_optnumber(L, 4, def_hp);
    spd = (float)tkL_optnumber(L, 5, def_spd);
    rad = (float)tkL_optnumber(L, 6, def_rad);
    add_enemy(g, kind, x, y, hp, spd, rad);
    return 0;
}

/* Arena.spawnBolt(x:y:vx:vy:damage:radius:pierce:style:) */
static int arena_spawn_bolt(tk_State *L)
{
    Game *g = get_game(L);
    float x = (float)tkL_checknumber(L, 1);
    float y = (float)tkL_checknumber(L, 2);
    float vx = (float)tkL_checknumber(L, 3);
    float vy = (float)tkL_checknumber(L, 4);
    float damage = (float)tkL_optnumber(L, 5, 16.0);
    float radius = (float)tkL_optnumber(L, 6, 8.0);
    int pierce = (int)tkL_optnumber(L, 7, 1.0);
    const char *sstr = tk_isnoneornil(L, 8) ? "saw" : tkL_checkstring(L, 8);
    int style = 0;
    int i;
    if (strcmp(sstr, "plasma") == 0) style = 1;
    else if (strcmp(sstr, "nova") == 0) style = 2;

    for (i = 0; i < MAX_BOLTS; i++) {
        if (!g->bolts[i].active) {
            Bolt *b = &g->bolts[i];
            b->active = 1;
            b->x = x;
            b->y = y;
            b->vx = vx;
            b->vy = vy;
            b->damage = damage;
            b->radius = clampf(radius, 4.0f, 22.0f);
            b->pierce = pierce < 1 ? 1 : pierce;
            b->life = 1.65f;
            b->spin = randf(g) * 6.28f;
            b->style = style;
            g->sound_flags |= SND_FIRE;
            return 0;
        }
    }
    return 0;
}

/* Arena.setOrbitals(count:radius:speed:damage:) */
static int arena_set_orbitals(tk_State *L)
{
    Game *g = get_game(L);
    int count = (int)tkL_checknumber(L, 1);
    if (count < 0) count = 0;
    if (count > MAX_ORBITALS) count = MAX_ORBITALS;
    g->orb_count = count;
    if (!tk_isnoneornil(L, 2)) g->orb_radius = clampf((float)tkL_checknumber(L, 2), 28.0f, 160.0f);
    if (!tk_isnoneornil(L, 3)) g->orb_speed = clampf((float)tkL_checknumber(L, 3), -12.0f, 12.0f);
    if (!tk_isnoneornil(L, 4)) g->orb_damage = clampf((float)tkL_checknumber(L, 4), 2.0f, 200.0f);
    return 0;
}

/* Arena.burst(x:y:count:color:) */
static int arena_burst(tk_State *L)
{
    Game *g = get_game(L);
    float x = (float)tkL_checknumber(L, 1);
    float y = (float)tkL_checknumber(L, 2);
    int count = (int)tkL_optnumber(L, 3, 12.0);
    int col = (int)tkL_optnumber(L, 4, 0.0);
    emit_burst(g, x, y, count, col);
    return 0;
}

/* Arena.shake(amount) */
void arena_shake(tk_State *L, double amount)
{
    Game *g = get_game(L);
    float a = (float)amount;
    if (a > g->shake) g->shake = clampf(a, 0.0f, 24.0f);
}

static int l_arena_shake(tk_State *L)
{
    arena_shake(L, tkL_checknumber(L, 1));
    return 0;
}

static int open_arena(tk_State *L)
{
    tk_newtable(L);
    tk_pushcfunction(L, arena_set_player, "setPlayer(speed:maxHp:)");
    tk_setfield(L, -2, "setPlayer");
    tk_pushcfunction(L, l_arena_heal, "heal");
    tk_setfield(L, -2, "heal");
    tk_pushcfunction(L, arena_player_pos, "playerPos");
    tk_setfield(L, -2, "playerPos");
    tk_pushcfunction(L, arena_aim_dir, "aimDir");
    tk_setfield(L, -2, "aimDir");
    tk_pushcfunction(L, arena_nearest_enemy, "nearestEnemy");
    tk_setfield(L, -2, "nearestEnemy");
    tk_pushcfunction(L, arena_ring_pos, "ringPos");
    tk_setfield(L, -2, "ringPos");
    tk_pushcfunction(L, arena_stats, "stats");
    tk_setfield(L, -2, "stats");
    tk_pushcfunction(L, l_arena_set_wave, "setWave");
    tk_setfield(L, -2, "setWave");
    tk_pushcfunction(L, arena_announce, "announce");
    tk_setfield(L, -2, "announce");
    tk_pushcfunction(L, l_arena_enemy_count, "enemyCount");
    tk_setfield(L, -2, "enemyCount");
    tk_pushcfunction(L, arena_spawn_enemy, "spawnEnemy(kind:x:y:hp:speed:radius:)");
    tk_setfield(L, -2, "spawnEnemy");
    tk_pushcfunction(L, arena_spawn_bolt, "spawnBolt(x:y:vx:vy:damage:radius:pierce:style:)");
    tk_setfield(L, -2, "spawnBolt");
    tk_pushcfunction(L, arena_set_orbitals, "setOrbitals(count:radius:speed:damage:)");
    tk_setfield(L, -2, "setOrbitals");
    tk_pushcfunction(L, arena_burst, "burst(x:y:count:color:)");
    tk_setfield(L, -2, "burst");
    tk_pushcfunction(L, l_arena_shake, "shake");
    tk_setfield(L, -2, "shake");
    return 1;
}

static tk_State *make_state(Game *g)
{
    tk_Config cfg;
    tk_State *L;
    memset(&cfg, 0, sizeof cfg);
#ifdef __EMSCRIPTEN__
    cfg.hash_seed = (uint64_t)(emscripten_get_now() * 1000.0);
#else
    cfg.hash_seed = 0x517cc1b727220a95ULL;
#endif
    cfg.heap_limit = 16u << 20;
    L = tk_newstate(NULL, NULL, &cfg);
    if (!L) return NULL;
    tk_openlibs(L);
    tkL_openrequire(L);
    tork_open_math(L);

    tk_pushlightuserdata(L, g, 0);
    tk_setfield(L, TK_REGISTRYINDEX, REG_GAME);
    tkL_registermodule(L, "Arena", open_arena);
    return L;
}

static void call_hook_1(Game *g, const char *name, double arg)
{
    if (!g->L) return;
    tk_getfield(g->L, TK_REGISTRYINDEX, REG_MODULE);
    if (tk_istable(g->L, -1)) {
        tk_getfield(g->L, -1, name);
        if (tk_isfunction(g->L, -1)) {
            tk_pushnumber(g->L, arg);
            if (tk_pcall(g->L, 1, 0, TK_NOHANDLER) != TK_OK) {
                const char *msg = tk_tostring(g->L, -1);
                snprintf(g->error, sizeof g->error, "%s", msg ? msg : "runtime error");
                tk_pop(g->L, 1);
            }
        } else {
            tk_pop(g->L, 1);
        }
    }
    tk_pop(g->L, 1);
}

static void kill_enemy(Game *g, Enemy *e)
{
    int col = e->kind == ENEMY_CHARGER ? 1 : (e->kind == ENEMY_SPLITTER ? 2 : (e->kind == ENEMY_BOSS ? 3 : 0));
    e->active = 0;
    g->kills++;
    g->score += e->kind == ENEMY_BOSS ? 500 : (e->kind == ENEMY_SPLITTER ? 45 : (e->kind == ENEMY_CHARGER ? 30 : 15));
    g->sound_flags |= SND_KILL;
    emit_burst(g, e->x, e->y, e->kind == ENEMY_BOSS ? 32 : 12, col);
    emit_ring(g, e->x, e->y, e->radius * 2.4f, col);
    if (e->kind == ENEMY_BOSS) {
        int j;
        g->shake = 12.0f;
        for (j = 0; j < 8; j++) spawn_gem(g, e->x, e->y, 18.0f);
    } else if (e->kind == ENEMY_SPLITTER) {
        int j;
        g->shake = fmaxf(g->shake, 5.0f);
        spawn_gem(g, e->x, e->y, 16.0f);
        for (j = 0; j < 3; j++) {
            float a = (float)j * 2.094395f + randf(g);
            add_enemy(g, ENEMY_DRONE, e->x + cosf(a) * 14.0f, e->y + sinf(a) * 14.0f, 14.0f, 125.0f, 9.5f);
        }
    } else {
        spawn_gem(g, e->x, e->y, e->kind == ENEMY_CHARGER ? 14.0f : 9.0f);
    }
}

static void damage_enemy(Game *g, Enemy *e, float dmg, float kb_x, float kb_y)
{
    e->hp -= dmg;
    e->hit_flash = 0.14f;
    if (e->kind != ENEMY_BOSS) {
        e->x = clampf(e->x + kb_x, -ARENA_W + e->radius, ARENA_W - e->radius);
        e->y = clampf(e->y + kb_y, -ARENA_H + e->radius, ARENA_H - e->radius);
    }
    if (e->hp <= 0.0f) {
        kill_enemy(g, e);
    } else {
        g->sound_flags |= SND_HIT;
        emit_burst(g, e->x, e->y, 4, 0);
    }
}

static void pack_render_buffer(Game *g)
{
    float *out = g->render_buf;
    int i, ne = 0, nb = 0, no = 0, ng = 0, np = 0;
    int idx = BUF_HDR;

    for (i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &g->enemies[i];
        if (!e->active) continue;
        out[idx++] = e->x;
        out[idx++] = e->y;
        out[idx++] = e->vx;
        out[idx++] = e->vy;
        out[idx++] = e->radius;
        out[idx++] = e->max_hp > 0.0f ? clampf(e->hp / e->max_hp, 0.0f, 1.0f) : 0.0f;
        out[idx++] = (float)e->kind;
        out[idx++] = e->hit_flash;
        ne++;
    }
    for (i = 0; i < MAX_BOLTS; i++) {
        Bolt *b = &g->bolts[i];
        if (!b->active) continue;
        out[idx++] = b->x;
        out[idx++] = b->y;
        out[idx++] = b->vx;
        out[idx++] = b->vy;
        out[idx++] = b->radius;
        out[idx++] = b->spin;
        out[idx++] = (float)b->style;
        nb++;
    }
    for (i = 0; i < g->orb_count; i++) {
        float ang = g->orb_angle + ((float)i / (float)g->orb_count) * 6.2831853f;
        out[idx++] = g->px + cosf(ang) * g->orb_radius;
        out[idx++] = g->py + sinf(ang) * g->orb_radius;
        out[idx++] = 10.5f;
        out[idx++] = ang * 2.5f;
        no++;
    }
    for (i = 0; i < MAX_GEMS; i++) {
        Gem *m = &g->gems[i];
        if (!m->active) continue;
        out[idx++] = m->x;
        out[idx++] = m->y;
        out[idx++] = m->value;
        out[idx++] = m->life;
        ng++;
    }
    for (i = 0; i < MAX_PARTICLES; i++) {
        Particle *p = &g->particles[i];
        if (!p->active) continue;
        out[idx++] = p->x;
        out[idx++] = p->y;
        out[idx++] = p->size;
        out[idx++] = p->max_life > 0.0f ? clampf(p->life / p->max_life, 0.0f, 1.0f) : 0.0f;
        out[idx++] = (float)p->color_id;
        out[idx++] = (float)p->kind;
        np++;
    }

    out[0]  = g->px;
    out[1]  = g->py;
    out[2]  = g->aim_x;
    out[3]  = g->aim_y;
    out[4]  = g->hp;
    out[5]  = g->max_hp;
    out[6]  = g->xp;
    out[7]  = g->next_xp;
    out[8]  = (float)g->level;
    out[9]  = (float)g->score;
    out[10] = (float)g->kills;
    out[11] = (float)g->wave;
    out[12] = (float)g->sim_time;
    out[13] = g->shake;
    out[14] = g->dash_timer;
    out[15] = g->dash_cd;
    out[16] = g->invuln;
    out[17] = (float)g->game_over;
    out[18] = (float)g->sound_flags;
    out[19] = g->player_spin;
    out[20] = (float)ne;
    out[21] = (float)nb;
    out[22] = (float)no;
    out[23] = (float)ng;
    out[24] = (float)np;
}

/* ---- Exported WebAssembly & Native Host API ---- */

EMSCRIPTEN_KEEPALIVE int swarm_init(void)
{
    memset(&G, 0, sizeof G);
    G.rng = 0x9e3779b9u;
    reset_world(&G);
    pack_render_buffer(&G);
    return 1;
}

/* Transactional hot-reload. When keep_run != 0, player & active arena survive. */
EMSCRIPTEN_KEEPALIVE int swarm_reload(const char *src, int keep_run)
{
    tk_State *nL;
    int status;
    Game backup;
    if (!src) return 0;

    backup = G;
    backup.L = NULL;
    if (!keep_run) {
        reset_world(&G);
    } else {
        G.orb_count = 0;
    }

    nL = make_state(&G);
    if (!nL) {
        G = backup;
        G.L = backup.L;
        snprintf(G.error, sizeof G.error, "out of memory");
        return 0;
    }

#ifdef TORK_AOT_SWARM
    (void)src;
    tork_aot_mod_0_load(nL, TK_GLOBALSINDEX);
    status = TK_OK;
#else
    status = tk_loadstring(nL, "=swarm.tork", src, strlen(src), TK_GLOBALSINDEX);
#endif
    if (status == TK_OK)
        status = tk_pcall(nL, 0, 1, TK_NOHANDLER);
    if (status != TK_OK) {
        const char *msg = tk_tostring(nL, -1);
        tk_State *oldL = G.L;
        G = backup;
        G.L = oldL;
        snprintf(G.error, sizeof G.error, "%s", msg ? msg : "script error");
        tk_close(nL);
        return 0;
    }

    tk_setfield(nL, TK_REGISTRYINDEX, REG_MODULE);
    if (G.L) tk_close(G.L);
    G.L = nL;
    G.reload_count++;
    G.error[0] = '\0';
    pack_render_buffer(&G);
    return 1;
}

EMSCRIPTEN_KEEPALIVE void swarm_input(float mx, float my, float aim_x, float aim_y, int aim_active, int dash)
{
    G.in_mx = mx;
    G.in_my = my;
    G.in_aim_x = aim_x;
    G.in_aim_y = aim_y;
    G.in_aim_active = aim_active;
    if (dash) G.in_dash = 1;
}

EMSCRIPTEN_KEEPALIVE void swarm_set_paused(int paused)
{
    G.paused = paused ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int swarm_is_paused(void)
{
    return G.paused;
}

EMSCRIPTEN_KEEPALIVE int swarm_reload_count(void)
{
    return G.reload_count;
}

EMSCRIPTEN_KEEPALIVE const char *swarm_error(void)
{
    return G.error;
}

EMSCRIPTEN_KEEPALIVE const char *swarm_banner(void)
{
    return G.banner_timer > 0.0f ? G.banner : "";
}

EMSCRIPTEN_KEEPALIVE float swarm_banner_alpha(void)
{
    if (G.banner_timer <= 0.0f) return 0.0f;
    return G.banner_timer < 0.4f ? G.banner_timer / 0.4f : 1.0f;
}

EMSCRIPTEN_KEEPALIVE float *swarm_buffer(void)
{
    return G.render_buf;
}

EMSCRIPTEN_KEEPALIVE int swarm_step(float dt)
{
    Game *g = &G;
    int i, j;
    g->sound_flags = 0;

    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.05f) dt = 0.05f;
    if (g->paused || g->game_over) {
        if (g->shake > 0.0f) g->shake = fmaxf(0.0f, g->shake - dt * 28.0f);
        pack_render_buffer(g);
        return 1;
    }

    g->sim_time += (double)dt;
    g->player_spin += dt * 2.4f;
    g->orb_angle += dt * g->orb_speed;
    if (g->invuln > 0.0f) g->invuln = fmaxf(0.0f, g->invuln - dt);
    if (g->dash_cd > 0.0f) g->dash_cd = fmaxf(0.0f, g->dash_cd - dt);
    if (g->shake > 0.0f) g->shake = fmaxf(0.0f, g->shake - dt * 32.0f);
    if (g->banner_timer > 0.0f) g->banner_timer = fmaxf(0.0f, g->banner_timer - dt);

    /* Player movement & phase dash */
    {
        float mx = g->in_mx, my = g->in_my;
        float len = sqrtf(mx * mx + my * my);
        if (len > 1e-4f) { mx /= len; my /= len; }

        if (g->in_dash) {
            g->in_dash = 0;
            if (g->dash_cd <= 0.0f) {
                g->dash_timer = 0.16f;
                g->dash_cd = 1.15f;
                g->invuln = fmaxf(g->invuln, 0.24f);
                g->dash_dx = len > 1e-4f ? mx : g->aim_x;
                g->dash_dy = len > 1e-4f ? my : g->aim_y;
                g->sound_flags |= SND_DASH;
                emit_ring(g, g->px, g->py, 36.0f, 1);
            }
        }

        if (g->dash_timer > 0.0f) {
            g->dash_timer = fmaxf(0.0f, g->dash_timer - dt);
            g->pvx = g->dash_dx * g->speed * 2.75f;
            g->pvy = g->dash_dy * g->speed * 2.75f;
            spawn_particle(g, g->px, g->py, -g->pvx * 0.15f, -g->pvy * 0.15f, 5.5f, 0.22f, 1, 0);
        } else {
            g->pvx += (mx * g->speed - g->pvx) * clampf(dt * 14.0f, 0.0f, 1.0f);
            g->pvy += (my * g->speed - g->pvy) * clampf(dt * 14.0f, 0.0f, 1.0f);
        }

        g->px = clampf(g->px + g->pvx * dt, -ARENA_W + 18.0f, ARENA_W - 18.0f);
        g->py = clampf(g->py + g->pvy * dt, -ARENA_H + 18.0f, ARENA_H - 18.0f);

        g->trail_accum += dt;
        if (len > 0.2f && g->trail_accum >= 0.035f) {
            g->trail_accum = 0.0f;
            spawn_particle(g, g->px - mx * 11.0f, g->py - my * 11.0f,
                           -mx * 35.0f, -my * 35.0f, 2.8f, 0.20f, 0, 0);
        }

        if (g->in_aim_active) {
            float adx = g->in_aim_x - g->px;
            float ady = g->in_aim_y - g->py;
            float al = sqrtf(adx * adx + ady * ady);
            if (al > 1e-3f) { g->aim_x = adx / al; g->aim_y = ady / al; }
        } else {
            int best = -1;
            float best_d2 = 1e18f;
            for (i = 0; i < MAX_ENEMIES; i++) {
                float dx, dy, d2;
                if (!g->enemies[i].active) continue;
                dx = g->enemies[i].x - g->px;
                dy = g->enemies[i].y - g->py;
                d2 = dx * dx + dy * dy;
                if (d2 < best_d2) { best_d2 = d2; best = i; }
            }
            if (best >= 0 && best_d2 > 1e-3f) {
                float d = sqrtf(best_d2);
                g->aim_x = (g->enemies[best].x - g->px) / d;
                g->aim_y = (g->enemies[best].y - g->py) / d;
            }
        }
    }

    /* Drive Tork per-frame update(dt) + cooperative Task scheduler */
    call_hook_1(g, "update", (double)dt);
    if (g->L) tk_taskstep(g->L, g->sim_time, 0.004);

    /* Update bolts & bolt-vs-enemy collisions */
    for (i = 0; i < MAX_BOLTS; i++) {
        Bolt *b = &g->bolts[i];
        if (!b->active) continue;
        b->x += b->vx * dt;
        b->y += b->vy * dt;
        b->life -= dt;
        b->spin += dt * 16.0f;
        if (b->life <= 0.0f || fabsf(b->x) > ARENA_W + 40.0f || fabsf(b->y) > ARENA_H + 40.0f) {
            b->active = 0;
            continue;
        }
        for (j = 0; j < MAX_ENEMIES; j++) {
            Enemy *e = &g->enemies[j];
            float dx, dy, rr;
            if (!e->active) continue;
            dx = e->x - b->x;
            dy = e->y - b->y;
            rr = e->radius + b->radius;
            if (dx * dx + dy * dy <= rr * rr) {
                float bl = sqrtf(b->vx * b->vx + b->vy * b->vy);
                float kbx = bl > 1.0f ? (b->vx / bl) * 6.0f : 0.0f;
                float kby = bl > 1.0f ? (b->vy / bl) * 6.0f : 0.0f;
                damage_enemy(g, e, b->damage, kbx, kby);
                b->pierce--;
                if (b->pierce <= 0) {
                    b->active = 0;
                    break;
                }
            }
        }
    }

    /* Orbital saw-blades vs enemies */
    if (g->orb_count > 0) {
        for (i = 0; i < g->orb_count; i++) {
            float ang = g->orb_angle + ((float)i / (float)g->orb_count) * 6.2831853f;
            float ox = g->px + cosf(ang) * g->orb_radius;
            float oy = g->py + sinf(ang) * g->orb_radius;
            for (j = 0; j < MAX_ENEMIES; j++) {
                Enemy *e = &g->enemies[j];
                float dx, dy, rr;
                if (!e->active || e->hit_flash > 0.05f) continue;
                dx = e->x - ox;
                dy = e->y - oy;
                rr = e->radius + 11.5f;
                if (dx * dx + dy * dy <= rr * rr) {
                    float d = sqrtf(dx * dx + dy * dy);
                    float nx = d > 1e-3f ? dx / d : 1.0f;
                    float ny = d > 1e-3f ? dy / d : 0.0f;
                    damage_enemy(g, e, g->orb_damage, nx * 9.0f, ny * 9.0f);
                }
            }
        }
    }

    /* Update enemies & enemy-vs-player collisions */
    for (i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &g->enemies[i];
        float dx, dy, d, spd;
        if (!e->active) continue;
        if (e->hit_flash > 0.0f) e->hit_flash = fmaxf(0.0f, e->hit_flash - dt);
        e->timer += dt;

        dx = g->px - e->x;
        dy = g->py - e->y;
        d = sqrtf(dx * dx + dy * dy);
        spd = e->speed;
        if (e->kind == ENEMY_CHARGER) {
            float cyc = fmodf(e->timer, 2.2f);
            if (cyc > 1.55f) spd *= 2.35f;
            else if (cyc > 1.25f) spd *= 0.25f;
        }
        if (d > 1e-3f) {
            float tx = (dx / d) * spd;
            float ty = (dy / d) * spd;
            e->vx += (tx - e->vx) * clampf(dt * 6.0f, 0.0f, 1.0f);
            e->vy += (ty - e->vy) * clampf(dt * 6.0f, 0.0f, 1.0f);
        }
        e->x = clampf(e->x + e->vx * dt, -ARENA_W + e->radius, ARENA_W - e->radius);
        e->y = clampf(e->y + e->vy * dt, -ARENA_H + e->radius, ARENA_H - e->radius);

        for (j = i + 1; j < MAX_ENEMIES; j++) {
            Enemy *o = &g->enemies[j];
            float sx, sy, sd2, min_d;
            if (!o->active) continue;
            sx = o->x - e->x;
            sy = o->y - e->y;
            min_d = (e->radius + o->radius) * 0.85f;
            sd2 = sx * sx + sy * sy;
            if (sd2 > 1e-4f && sd2 < min_d * min_d) {
                float sd = sqrtf(sd2);
                float push = (min_d - sd) * 0.45f;
                float nx = sx / sd, ny = sy / sd;
                e->x -= nx * push; e->y -= ny * push;
                o->x += nx * push; o->y += ny * push;
            }
        }

        if (d < e->radius + 13.0f && g->invuln <= 0.0f) {
            float dmg = e->kind == ENEMY_BOSS ? 26.0f : (e->kind == ENEMY_CHARGER ? 16.0f : 12.0f);
            g->hp = fmaxf(0.0f, g->hp - dmg);
            g->invuln = 0.55f;
            g->shake = 10.0f;
            g->sound_flags |= SND_HURT;
            emit_burst(g, g->px, g->py, 16, 3);
            if (g->hp <= 0.0f) {
                g->game_over = 1;
                emit_ring(g, g->px, g->py, 72.0f, 3);
                emit_burst(g, g->px, g->py, 34, 0);
            }
        }
    }

    /* Update XP shards & magnetic pickup + level-up callback */
    for (i = 0; i < MAX_GEMS; i++) {
        Gem *m = &g->gems[i];
        float dx, dy, d;
        if (!m->active) continue;
        m->life -= dt;
        if (m->life <= 0.0f) { m->active = 0; continue; }
        m->vx *= powf(0.08f, dt);
        m->vy *= powf(0.08f, dt);
        dx = g->px - m->x;
        dy = g->py - m->y;
        d = sqrtf(dx * dx + dy * dy);
        if (d < 125.0f && d > 1e-3f) {
            float pull = 440.0f * (1.25f - d / 125.0f);
            m->vx += (dx / d) * pull * dt * 6.0f;
            m->vy += (dy / d) * pull * dt * 6.0f;
        }
        m->x += m->vx * dt;
        m->y += m->vy * dt;
        if (d < 18.0f) {
            m->active = 0;
            g->xp += m->value;
            g->score += (int)m->value;
            g->sound_flags |= SND_XP;
            while (g->xp >= g->next_xp) {
                g->xp -= g->next_xp;
                g->level++;
                g->next_xp = floorf(g->next_xp * 1.38f + 15.0f);
                g->sound_flags |= SND_LEVELUP;
                emit_ring(g, g->px, g->py, 68.0f, 4);
                call_hook_1(g, "onLevelUp", (double)g->level);
            }
        }
    }

    /* Update particles */
    for (i = 0; i < MAX_PARTICLES; i++) {
        Particle *p = &g->particles[i];
        if (!p->active) continue;
        p->life -= dt;
        if (p->life <= 0.0f) { p->active = 0; continue; }
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        p->vx *= powf(0.18f, dt);
        p->vy *= powf(0.18f, dt);
    }

    pack_render_buffer(g);
    return g->error[0] == '\0';
}

#ifndef __EMSCRIPTEN__
static char *read_file_all(const char *path)
{
    FILE *fp = fopen(path, "rb");
    long n;
    char *buf;
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    n = ftell(fp);
    if (n < 0 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(fp); return NULL; }
    if (n > 0 && fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    buf[n] = '\0';
    fclose(fp);
    return buf;
}

#ifndef ENGINE_HEADLESS
extern int swarm_run_interactive(const char *path);
#endif

static int run_headless(const char *path, int frames)
{
    char *src;
    int i;

    src = read_file_all(path);
    if (!src) {
        fprintf(stderr, "embed-gear-swarm: cannot read %s\n", path);
        return 1;
    }

    swarm_init();
    if (!swarm_reload(src, 0)) {
        fprintf(stderr, "embed-gear-swarm: %s\n", swarm_error());
        free(src);
        return 1;
    }
    for (i = 0; i < frames; i++) {
        if (!swarm_step(1.0f / 60.0f)) {
            fprintf(stderr, "embed-gear-swarm: %s\n", swarm_error());
            free(src);
            return 1;
        }
    }
    printf("gear swarm loaded: wave %d, %d kills, %d orbitals\n",
           G.wave, G.kills, G.orb_count);

    /* Verify mid-run transactional hot-reload preserves live state. */
    if (!swarm_reload(src, 1)) {
        fprintf(stderr, "embed-gear-swarm: hot-reload failed: %s\n", swarm_error());
        free(src);
        return 1;
    }
    for (i = 0; i < 60; i++) {
        if (!swarm_step(1.0f / 60.0f)) {
            fprintf(stderr, "embed-gear-swarm: %s\n", swarm_error());
            free(src);
            return 1;
        }
    }
    printf("gear swarm reload #%d: wave %d, %d kills, %d orbitals\n",
           G.reload_count, G.wave, G.kills, G.orb_count);

    if (G.L) { tk_close(G.L); G.L = NULL; }
    free(src);
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = "swarm.tork";
    int headless = 0, frames = 120, i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--headless") == 0) {
            headless = 1;
        } else if (argv[i][0] >= '0' && argv[i][0] <= '9') {
            frames = atoi(argv[i]);
            if (frames < 1) frames = 1;
        } else {
            path = argv[i];
        }
    }

#ifdef ENGINE_HEADLESS
    (void)headless;
    return run_headless(path, frames);
#else
    if (headless) return run_headless(path, frames);
    return swarm_run_interactive(path);
#endif
}
#endif
