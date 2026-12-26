/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork Obby — Roblox-inspired 3D blocky obstacle course host in pure C99 + libtork.
** Provides the `Workspace` module, `Part` & `Player` tagged userdata with native
** `Vector` properties, async `part.onTouched { ... }` coroutine triggers, moving
** platform carry physics, OBB sweeper checks, and a flat HEAPF32 render stream.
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

#ifdef TORK_AOT_OBBY
extern int tork_aot_mod_0_load(tk_State *L, int env_idx);
#endif

#define REG_WORLD  "embed.obby.world"
#define REG_MODULE "embed.obby.module"
#define TAG_PART   1
#define TAG_PLAYER 2

#define MAX_PARTS  256

/* Packed float buffer layout read directly by JS WebGL renderer via HEAPF32:
   Header (24 floats):
     [0..2]   player pos (x, y, z)
     [3]      player facing yaw (rad)
     [4]      player walk phase
     [5]      grounded (0 or 1)
     [6]      shadowY (ground height beneath player, or -999)
     [7..9]   player vel (vx, vy, vz)
     [10]     checkpoint index
     [11]     coins
     [12]     deaths
     [13]     finished (0 or 1)
     [14]     run_time (seconds)
     [15..17] sky_top (r, g, b)
     [18..20] sky_bot (r, g, b)
     [21]     sound_flags bitmask
     [22]     part_count (packed visible parts)
     [23]     finish_time
   Parts starting at offset 24 (13 floats each):
     x, y, z, sx, sy, sz, r, g, b, rotY, material, shape, solid
*/
#define BUF_HDR 24
#define BUF_MAX (BUF_HDR + MAX_PARTS * 13 + 32)

enum {
    SND_JUMP       = 1 << 0,
    SND_BOUNCE     = 1 << 1,
    SND_COIN       = 1 << 2,
    SND_CHECKPOINT = 1 << 3,
    SND_RESPAWN    = 1 << 4,
    SND_FINISH     = 1 << 5
};

typedef struct Vec3 {
    float x, y, z;
} Vec3;

typedef struct Part {
    int      active;
    uint32_t generation;
    int      solid;
    int      visible;
    int      material;   /* 0=studs, 1=neon, 2=smooth */
    int      shape;      /* 0=block, 1=pad, 2=coin */
    Vec3     pos;
    Vec3     prev_pos;
    Vec3     size;
    Vec3     color;
    float    rot_y;
    int      touch_ref;  /* TK_NOREF when none */
    int      was_touching;
    float    touch_cd;
} Part;

typedef struct PartHandle {
    int      slot;
    uint32_t generation;
} PartHandle;

typedef struct PlayerHandle {
    int dummy;
} PlayerHandle;

typedef struct World {
    tk_State *L;

    Vec3  ppos;
    Vec3  pvel;
    float facing;
    float walk_phase;
    float speed;
    float jump_power;
    float gravity;
    int   grounded;
    int   standing_part;
    float coyote;
    float jump_buf;
    int   jumps_left;
    float shadow_y;

    Vec3  spawn;
    int   checkpoint;
    int   coins;
    int   deaths;
    int   finished;
    float finish_time;

    Vec3  sky_top;
    Vec3  sky_bot;

    float in_mx, in_mz;
    float cam_yaw;
    int   in_jump;

    double sim_time;
    int    paused;
    int    reload_count;
    unsigned int sound_flags;

    char  banner[96];
    float banner_timer;
    char  error[256];

    Part  parts[MAX_PARTS];
    float render_buf[BUF_MAX];
} World;

static World W;

static void clear_parts(World *w)
{
    int i;
    for (i = 0; i < MAX_PARTS; i++) {
        uint32_t gen = w->parts[i].generation + 1;
        memset(&w->parts[i], 0, sizeof w->parts[i]);
        w->parts[i].generation = gen;
        w->parts[i].touch_ref = TK_NOREF;
    }
    w->standing_part = -1;
}

static void reset_world(World *w)
{
    clear_parts(w);
    w->spawn = (Vec3){0.0f, 2.2f, 0.0f};
    w->ppos = w->spawn;
    w->pvel = (Vec3){0.0f, 0.0f, 0.0f};
    w->facing = 3.1415926f;
    w->walk_phase = 0.0f;
    w->speed = 9.5f;
    w->jump_power = 13.0f;
    w->gravity = 32.0f;
    w->grounded = 0;
    w->standing_part = -1;
    w->coyote = 0.0f;
    w->jump_buf = 0.0f;
    w->jumps_left = 2;
    w->shadow_y = -999.0f;
    w->checkpoint = 0;
    w->coins = 0;
    w->deaths = 0;
    w->finished = 0;
    w->finish_time = 0.0f;
    w->sky_top = (Vec3){0.14f, 0.36f, 0.72f};
    w->sky_bot = (Vec3){0.68f, 0.85f, 0.98f};
    w->sim_time = 0.0;
    w->paused = 0;
    w->sound_flags = 0;
    w->banner[0] = '\0';
    w->banner_timer = 0.0f;
}

static void respawn_player(World *w, int count_death)
{
    w->ppos = w->spawn;
    w->pvel = (Vec3){0.0f, 0.0f, 0.0f};
    w->grounded = 0;
    w->standing_part = -1;
    w->coyote = 0.0f;
    w->jumps_left = 2;
    if (count_death) {
        w->deaths++;
        w->sound_flags |= SND_RESPAWN;
    }
}

/* ---- Tork C API Helpers ---- */

static World *get_world(tk_State *L)
{
    World *w;
    tk_getfield(L, TK_REGISTRYINDEX, REG_WORLD);
    w = (World *)tk_tolightuserdata(L, -1, NULL);
    tk_pop(L, 1);
    return w;
}

static Vec3 check_vec3(tk_State *L, int narg)
{
    const float *v = tkL_checkvector(L, narg);
    return (Vec3){v[0], v[1], v[2]};
}

static Vec3 opt_vec3(tk_State *L, int narg, Vec3 dflt)
{
    if (tk_isnoneornil(L, narg)) return dflt;
    return check_vec3(L, narg);
}

static Part *resolve_part(tk_State *L, int narg)
{
    PartHandle *h = (PartHandle *)tkL_checkudatatagged(L, narg, TAG_PART);
    World *w = get_world(L);
    Part *p;
    if (!w || h->slot < 0 || h->slot >= MAX_PARTS)
        tkL_error(L, "Part handle is invalid");
    p = &w->parts[h->slot];
    if (!p->active || p->generation != h->generation)
        tkL_error(L, "Part was removed");
    return p;
}

static void push_player(tk_State *L)
{
    PlayerHandle *h = (PlayerHandle *)tk_newuserdatatagged(L, sizeof *h, TAG_PLAYER);
    h->dummy = 1;
}

/* ---- Part userdata methods & properties ---- */

static int part_ontouched(tk_State *L)
{
    Part *p = resolve_part(L, 1);
    tkL_checktype(L, 2, TK_TFUNCTION);
    if (p->touch_ref != TK_NOREF) {
        tk_unref(L, p->touch_ref);
        p->touch_ref = TK_NOREF;
    }
    tk_pushvalue(L, 2);
    p->touch_ref = tk_ref(L, -1);
    tk_pop(L, 1);
    return 0;
}

static int part_remove(tk_State *L)
{
    Part *p = resolve_part(L, 1);
    if (p->touch_ref != TK_NOREF) {
        tk_unref(L, p->touch_ref);
        p->touch_ref = TK_NOREF;
    }
    p->active = 0;
    p->generation++;
    return 0;
}

static int part_index(tk_State *L)
{
    Part *p = resolve_part(L, 1);
    const char *k = tkL_checkstring(L, 2);
    if (strcmp(k, "position") == 0)
        tk_pushvector(L, p->pos.x, p->pos.y, p->pos.z);
    else if (strcmp(k, "size") == 0)
        tk_pushvector(L, p->size.x, p->size.y, p->size.z);
    else if (strcmp(k, "color") == 0)
        tk_pushvector(L, p->color.x, p->color.y, p->color.z);
    else if (strcmp(k, "solid") == 0)
        tk_pushboolean(L, p->solid);
    else if (strcmp(k, "visible") == 0)
        tk_pushboolean(L, p->visible);
    else if (strcmp(k, "rotationY") == 0)
        tk_pushnumber(L, p->rot_y);
    else if (strcmp(k, "onTouched") == 0)
        tk_pushcfunction(L, part_ontouched, "onTouched");
    else if (strcmp(k, "remove") == 0)
        tk_pushcfunction(L, part_remove, "remove");
    else
        tk_pushnil(L);
    return 1;
}

static int part_newindex(tk_State *L)
{
    Part *p = resolve_part(L, 1);
    const char *k = tkL_checkstring(L, 2);
    if (strcmp(k, "position") == 0)
        p->pos = check_vec3(L, 3);
    else if (strcmp(k, "size") == 0)
        p->size = check_vec3(L, 3);
    else if (strcmp(k, "color") == 0)
        p->color = check_vec3(L, 3);
    else if (strcmp(k, "solid") == 0)
        p->solid = tk_toboolean(L, 3);
    else if (strcmp(k, "visible") == 0)
        p->visible = tk_toboolean(L, 3);
    else if (strcmp(k, "rotationY") == 0)
        p->rot_y = (float)tkL_checknumber(L, 3);
    else
        tkL_error(L, "Part has no writable property '%s'", k);
    return 0;
}

/* ---- Player userdata methods & properties ---- */

static int player_jump_fn(tk_State *L)
{
    World *w = get_world(L);
    float power = (float)tkL_optnumber(L, 2, w->jump_power);
    w->pvel.y = power;
    w->grounded = 0;
    w->standing_part = -1;
    w->coyote = 0.0f;
    w->sound_flags |= (power > w->jump_power + 1.0f ? SND_BOUNCE : SND_JUMP);
    return 0;
}

static int player_respawn_fn(tk_State *L)
{
    respawn_player(get_world(L), 1);
    return 0;
}

static int player_set_checkpoint(tk_State *L)
{
    World *w = get_world(L);
    int idx = (int)tkL_checknumber(L, 2);
    Vec3 pos = check_vec3(L, 3);
    if (idx > w->checkpoint) {
        w->checkpoint = idx;
        w->spawn = pos;
        w->sound_flags |= SND_CHECKPOINT;
    }
    return 0;
}

static int player_add_coin(tk_State *L)
{
    World *w = get_world(L);
    int n = (int)tkL_optnumber(L, 2, 1.0);
    w->coins += n;
    w->sound_flags |= SND_COIN;
    return 0;
}

static int player_finish(tk_State *L)
{
    World *w = get_world(L);
    if (!w->finished) {
        w->finished = 1;
        w->finish_time = (float)w->sim_time;
        w->sound_flags |= SND_FINISH;
    }
    return 0;
}

static int player_index(tk_State *L)
{
    World *w = get_world(L);
    const char *k = tkL_checkstring(L, 2);
    (void)tkL_checkudatatagged(L, 1, TAG_PLAYER);
    if (strcmp(k, "position") == 0)
        tk_pushvector(L, w->ppos.x, w->ppos.y, w->ppos.z);
    else if (strcmp(k, "velocity") == 0)
        tk_pushvector(L, w->pvel.x, w->pvel.y, w->pvel.z);
    else if (strcmp(k, "speed") == 0)
        tk_pushnumber(L, w->speed);
    else if (strcmp(k, "jumpPower") == 0)
        tk_pushnumber(L, w->jump_power);
    else if (strcmp(k, "checkpoint") == 0)
        tk_pushnumber(L, w->checkpoint);
    else if (strcmp(k, "coins") == 0)
        tk_pushnumber(L, w->coins);
    else if (strcmp(k, "jump") == 0)
        tk_pushcfunction(L, player_jump_fn, "jump");
    else if (strcmp(k, "respawn") == 0)
        tk_pushcfunction(L, player_respawn_fn, "respawn");
    else if (strcmp(k, "setCheckpoint") == 0)
        tk_pushcfunction(L, player_set_checkpoint, "setCheckpoint");
    else if (strcmp(k, "addCoin") == 0)
        tk_pushcfunction(L, player_add_coin, "addCoin");
    else if (strcmp(k, "finish") == 0)
        tk_pushcfunction(L, player_finish, "finish");
    else
        tk_pushnil(L);
    return 1;
}

static int player_newindex(tk_State *L)
{
    World *w = get_world(L);
    const char *k = tkL_checkstring(L, 2);
    (void)tkL_checkudatatagged(L, 1, TAG_PLAYER);
    if (strcmp(k, "position") == 0)
        w->ppos = check_vec3(L, 3);
    else if (strcmp(k, "velocity") == 0)
        w->pvel = check_vec3(L, 3);
    else if (strcmp(k, "speed") == 0)
        w->speed = (float)tkL_checknumber(L, 3);
    else if (strcmp(k, "jumpPower") == 0)
        w->jump_power = (float)tkL_checknumber(L, 3);
    else
        tkL_error(L, "Player has no writable property '%s'", k);
    return 0;
}

/* ---- Workspace Module Functions ---- */

/* Workspace.addPart(position:size:color:material:solid:shape:) */
static int ws_add_part(tk_State *L)
{
    World *w = get_world(L);
    Vec3 pos = check_vec3(L, 1);
    Vec3 sz = opt_vec3(L, 2, (Vec3){3.0f, 0.8f, 3.0f});
    Vec3 col = opt_vec3(L, 3, (Vec3){0.85f, 0.82f, 0.78f});
    const char *mstr = tk_isnoneornil(L, 4) ? "studs" : tkL_checkstring(L, 4);
    int solid = tk_isnoneornil(L, 5) ? 1 : tk_toboolean(L, 5);
    const char *sstr = tk_isnoneornil(L, 6) ? "block" : tkL_checkstring(L, 6);
    int mat = 0, shp = 0, i, slot = -1;
    Part *p;
    PartHandle *h;

    if (strcmp(mstr, "neon") == 0) mat = 1;
    else if (strcmp(mstr, "smooth") == 0) mat = 2;
    if (strcmp(sstr, "pad") == 0) shp = 1;
    else if (strcmp(sstr, "coin") == 0) shp = 2;

    for (i = 0; i < MAX_PARTS; i++) {
        if (!w->parts[i].active) { slot = i; break; }
    }
    if (slot < 0) tkL_error(L, "workspace part limit (%d) reached", MAX_PARTS);

    p = &w->parts[slot];
    p->active = 1;
    p->solid = solid;
    p->visible = 1;
    p->material = mat;
    p->shape = shp;
    p->pos = pos;
    p->prev_pos = pos;
    p->size = sz;
    p->color = col;
    p->rot_y = 0.0f;
    p->touch_ref = TK_NOREF;
    p->was_touching = 0;
    p->touch_cd = 0.0f;

    h = (PartHandle *)tk_newuserdatatagged(L, sizeof *h, TAG_PART);
    h->slot = slot;
    h->generation = p->generation;
    return 1;
}

static int ws_set_spawn(tk_State *L)
{
    World *w = get_world(L);
    w->spawn = check_vec3(L, 1);
    if (w->checkpoint == 0) w->ppos = w->spawn;
    return 0;
}

static int ws_set_gravity(tk_State *L)
{
    World *w = get_world(L);
    w->gravity = (float)tkL_checknumber(L, 1);
    if (w->gravity < 2.0f) w->gravity = 2.0f;
    return 0;
}

static int ws_set_sky(tk_State *L)
{
    World *w = get_world(L);
    w->sky_top = check_vec3(L, 1);
    w->sky_bot = check_vec3(L, 2);
    return 0;
}

static int ws_announce(tk_State *L)
{
    World *w = get_world(L);
    snprintf(w->banner, sizeof w->banner, "%s", tkL_checkstring(L, 1));
    w->banner_timer = 2.4f;
    return 0;
}

static int ws_player(tk_State *L)
{
    push_player(L);
    return 1;
}

static int ws_time(tk_State *L)
{
    tk_pushnumber(L, get_world(L)->sim_time);
    return 1;
}

static int ws_part_count(tk_State *L)
{
    World *w = get_world(L);
    int i, n = 0;
    for (i = 0; i < MAX_PARTS; i++) if (w->parts[i].active) n++;
    tk_pushnumber(L, n);
    return 1;
}

static int ws_clear(tk_State *L)
{
    clear_parts(get_world(L));
    return 0;
}

static int open_workspace(tk_State *L)
{
    tk_newtable(L);
    tk_pushcfunction(L, ws_add_part, "addPart(position:size:color:material:solid:shape:)");
    tk_setfield(L, -2, "addPart");
    tk_pushcfunction(L, ws_set_spawn, "setSpawn");
    tk_setfield(L, -2, "setSpawn");
    tk_pushcfunction(L, ws_set_gravity, "setGravity");
    tk_setfield(L, -2, "setGravity");
    tk_pushcfunction(L, ws_set_sky, "setSky(top:bottom:)");
    tk_setfield(L, -2, "setSky");
    tk_pushcfunction(L, ws_announce, "announce");
    tk_setfield(L, -2, "announce");
    tk_pushcfunction(L, ws_player, "player");
    tk_setfield(L, -2, "player");
    tk_pushcfunction(L, ws_time, "time");
    tk_setfield(L, -2, "time");
    tk_pushcfunction(L, ws_part_count, "partCount");
    tk_setfield(L, -2, "partCount");
    tk_pushcfunction(L, ws_clear, "clear");
    tk_setfield(L, -2, "clear");
    return 1;
}

static tk_State *make_state(World *w)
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

    tk_pushlightuserdata(L, w, 0);
    tk_setfield(L, TK_REGISTRYINDEX, REG_WORLD);

    /* Part metatable */
    tk_newtable(L);
    tk_pushcfunction(L, part_index, "__index");
    tk_setfield(L, -2, "__index");
    tk_pushcfunction(L, part_newindex, "__newindex");
    tk_setfield(L, -2, "__newindex");
    tk_pushstring(L, "Part");
    tk_setfield(L, -2, "__type");
    tk_setuserdatametatable(L, TAG_PART);

    /* Player metatable */
    tk_newtable(L);
    tk_pushcfunction(L, player_index, "__index");
    tk_setfield(L, -2, "__index");
    tk_pushcfunction(L, player_newindex, "__newindex");
    tk_setfield(L, -2, "__newindex");
    tk_pushstring(L, "Player");
    tk_setfield(L, -2, "__type");
    tk_setuserdatametatable(L, TAG_PLAYER);

    tkL_registermodule(L, "Workspace", open_workspace);
    return L;
}

/* Dispatch part.onTouched handler inside a Tork Task coroutine so it can `await Task.sleep(...)`. */
static void fire_touched(World *w, Part *p)
{
    if (!w->L || p->touch_ref == TK_NOREF) return;
    tk_getglobal(w->L, "Task");
    if (!tk_istable(w->L, -1)) {
        tk_pop(w->L, 1);
        return;
    }
    tk_rawgeti(w->L, TK_REGISTRYINDEX, p->touch_ref);
    push_player(w->L);
    if (tk_pcall(w->L, 2, 0, TK_NOHANDLER) != TK_OK) {
        const char *msg = tk_tostring(w->L, -1);
        snprintf(w->error, sizeof w->error, "%s", msg ? msg : "onTouched error");
        tk_pop(w->L, 1);
    }
}

/* Check overlap between player cylinder/box and a (possibly Y-rotated) Part. */
static int player_overlaps_part(const World *w, const Part *p, float expand)
{
    float p_half_w = 0.42f + expand;
    float p_half_h = 0.90f + expand;
    float p_cy = w->ppos.y + 0.90f;
    float dy = fabsf(p_cy - p->pos.y);
    float dx, dz, lx, lz;
    if (dy > p_half_h + p->size.y * 0.5f) return 0;

    dx = w->ppos.x - p->pos.x;
    dz = w->ppos.z - p->pos.z;
    if (fabsf(p->rot_y) > 1e-4f) {
        float c = cosf(-p->rot_y);
        float s = sinf(-p->rot_y);
        lx = dx * c - dz * s;
        lz = dx * s + dz * c;
    } else {
        lx = dx;
        lz = dz;
    }
    return fabsf(lx) <= p->size.x * 0.5f + p_half_w &&
           fabsf(lz) <= p->size.z * 0.5f + p_half_w;
}

static void pack_render_buffer(World *w)
{
    float *out = w->render_buf;
    int i, np = 0, idx = BUF_HDR;

    for (i = 0; i < MAX_PARTS; i++) {
        Part *p = &w->parts[i];
        if (!p->active || !p->visible) continue;
        out[idx++] = p->pos.x;
        out[idx++] = p->pos.y;
        out[idx++] = p->pos.z;
        out[idx++] = p->size.x;
        out[idx++] = p->size.y;
        out[idx++] = p->size.z;
        out[idx++] = p->color.x;
        out[idx++] = p->color.y;
        out[idx++] = p->color.z;
        out[idx++] = p->rot_y;
        out[idx++] = (float)p->material;
        out[idx++] = (float)p->shape;
        out[idx++] = (float)p->solid;
        np++;
    }

    out[0]  = w->ppos.x;
    out[1]  = w->ppos.y;
    out[2]  = w->ppos.z;
    out[3]  = w->facing;
    out[4]  = w->walk_phase;
    out[5]  = (float)w->grounded;
    out[6]  = w->shadow_y;
    out[7]  = w->pvel.x;
    out[8]  = w->pvel.y;
    out[9]  = w->pvel.z;
    out[10] = (float)w->checkpoint;
    out[11] = (float)w->coins;
    out[12] = (float)w->deaths;
    out[13] = (float)w->finished;
    out[14] = (float)w->sim_time;
    out[15] = w->sky_top.x;
    out[16] = w->sky_top.y;
    out[17] = w->sky_top.z;
    out[18] = w->sky_bot.x;
    out[19] = w->sky_bot.y;
    out[20] = w->sky_bot.z;
    out[21] = (float)w->sound_flags;
    out[22] = (float)np;
    out[23] = w->finish_time;
}

/* ---- Exported WebAssembly & Native API ---- */

EMSCRIPTEN_KEEPALIVE int obby_init(void)
{
    memset(&W, 0, sizeof W);
    reset_world(&W);
    pack_render_buffer(&W);
    return 1;
}

EMSCRIPTEN_KEEPALIVE int obby_reload(const char *src)
{
    World backup = W;
    tk_State *nL;
    int status;
    if (!src) return 0;

    backup.L = NULL;
    reset_world(&W);

    nL = make_state(&W);
    if (!nL) {
        W = backup;
        snprintf(W.error, sizeof W.error, "out of memory");
        return 0;
    }

#ifdef TORK_AOT_OBBY
    (void)src;
    tork_aot_mod_0_load(nL, TK_GLOBALSINDEX);
    status = TK_OK;
#else
    status = tk_loadstring(nL, "=obby.tork", src, strlen(src), TK_GLOBALSINDEX);
#endif
    if (status == TK_OK)
        status = tk_pcall(nL, 0, 1, TK_NOHANDLER);
    if (status != TK_OK) {
        const char *msg = tk_tostring(nL, -1);
        tk_State *oldL = W.L;
        W = backup;
        W.L = oldL;
        snprintf(W.error, sizeof W.error, "%s", msg ? msg : "script error");
        tk_close(nL);
        return 0;
    }

    tk_setfield(nL, TK_REGISTRYINDEX, REG_MODULE);
    if (W.L) tk_close(W.L);
    W.L = nL;
    W.reload_count++;
    W.error[0] = '\0';
    pack_render_buffer(&W);
    return 1;
}

EMSCRIPTEN_KEEPALIVE void obby_input(float mx, float mz, float cam_yaw, int jump)
{
    W.in_mx = mx;
    W.in_mz = mz;
    W.cam_yaw = cam_yaw;
    if (jump) W.in_jump = 1;
}

EMSCRIPTEN_KEEPALIVE void obby_respawn(void)
{
    respawn_player(&W, 0);
}

EMSCRIPTEN_KEEPALIVE void obby_set_paused(int p)
{
    W.paused = p ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int obby_is_paused(void)
{
    return W.paused;
}

EMSCRIPTEN_KEEPALIVE int obby_reload_count(void)
{
    return W.reload_count;
}

EMSCRIPTEN_KEEPALIVE const char *obby_error(void)
{
    return W.error;
}

EMSCRIPTEN_KEEPALIVE const char *obby_banner(void)
{
    return W.banner_timer > 0.0f ? W.banner : "";
}

EMSCRIPTEN_KEEPALIVE float obby_banner_alpha(void)
{
    if (W.banner_timer <= 0.0f) return 0.0f;
    return W.banner_timer < 0.4f ? W.banner_timer / 0.4f : 1.0f;
}

EMSCRIPTEN_KEEPALIVE float *obby_buffer(void)
{
    return W.render_buf;
}

EMSCRIPTEN_KEEPALIVE int obby_step(float dt)
{
    World *w = &W;
    int i;
    float p_half_w = 0.42f;
    float p_h = 1.80f;

    w->sound_flags = 0;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.05f) dt = 0.05f;
    if (w->paused) {
        pack_render_buffer(w);
        return 1;
    }

    w->sim_time += (double)dt;
    if (w->banner_timer > 0.0f) w->banner_timer = fmaxf(0.0f, w->banner_timer - dt);

    /* Snapshot part positions before scripts update moving platforms */
    for (i = 0; i < MAX_PARTS; i++) {
        if (w->parts[i].active) {
            w->parts[i].prev_pos = w->parts[i].pos;
            if (w->parts[i].touch_cd > 0.0f)
                w->parts[i].touch_cd = fmaxf(0.0f, w->parts[i].touch_cd - dt);
        }
    }

    /* Drive Tork update(dt) + cooperative Task coroutines */
    if (w->L) {
        tk_getfield(w->L, TK_REGISTRYINDEX, REG_MODULE);
        if (tk_istable(w->L, -1)) {
            tk_getfield(w->L, -1, "update");
            if (tk_isfunction(w->L, -1)) {
                tk_pushnumber(w->L, dt);
                if (tk_pcall(w->L, 1, 0, TK_NOHANDLER) != TK_OK) {
                    const char *msg = tk_tostring(w->L, -1);
                    snprintf(w->error, sizeof w->error, "%s", msg ? msg : "runtime error");
                    tk_pop(w->L, 1);
                }
            } else {
                tk_pop(w->L, 1);
            }
        }
        tk_pop(w->L, 1);
        tk_taskstep(w->L, w->sim_time, 0.004);
    }

    /* Carry player with moving platform they were standing on */
    if (w->grounded && w->standing_part >= 0 && w->standing_part < MAX_PARTS) {
        Part *sp = &w->parts[w->standing_part];
        if (sp->active && sp->solid) {
            w->ppos.x += sp->pos.x - sp->prev_pos.x;
            w->ppos.y += sp->pos.y - sp->prev_pos.y;
            w->ppos.z += sp->pos.z - sp->prev_pos.z;
        }
    }

    /* Camera-relative horizontal movement */
    {
        float mx = w->in_mx, mz = w->in_mz;
        float ml = sqrtf(mx * mx + mz * mz);
        float c = cosf(w->cam_yaw), s = sinf(w->cam_yaw);
        float wx = 0.0f, wz = 0.0f;
        float accel = w->grounded ? 16.0f : 7.5f;
        if (ml > 1e-4f) {
            mx /= ml; mz /= ml;
            wx = mx * c - mz * s;
            wz = mx * s + mz * c;
            w->facing = atan2f(wx, wz);
            if (w->grounded) w->walk_phase += dt * 11.5f;
        } else if (w->grounded) {
            w->walk_phase *= 0.8f;
        }
        w->pvel.x += (wx * w->speed - w->pvel.x) * fminf(1.0f, dt * accel);
        w->pvel.z += (wz * w->speed - w->pvel.z) * fminf(1.0f, dt * accel);
    }

    /* Coyote time + jump buffering + double jump */
    if (w->grounded) {
        w->coyote = 0.12f;
        w->jumps_left = 2;
    } else if (w->coyote > 0.0f) {
        w->coyote = fmaxf(0.0f, w->coyote - dt);
    }
    if (w->in_jump) {
        w->in_jump = 0;
        w->jump_buf = 0.12f;
    } else if (w->jump_buf > 0.0f) {
        w->jump_buf = fmaxf(0.0f, w->jump_buf - dt);
    }
    if (w->jump_buf > 0.0f) {
        if (w->coyote > 0.0f) {
            w->pvel.y = w->jump_power;
            w->grounded = 0;
            w->standing_part = -1;
            w->coyote = 0.0f;
            w->jump_buf = 0.0f;
            w->jumps_left = 1;
            w->sound_flags |= SND_JUMP;
        } else if (w->jumps_left > 0) {
            w->pvel.y = w->jump_power * 0.92f;
            w->jumps_left--;
            w->jump_buf = 0.0f;
            w->sound_flags |= SND_JUMP;
        }
    }

    /* Gravity & Y-axis swept collision */
    w->pvel.y -= w->gravity * dt;
    if (w->pvel.y < -48.0f) w->pvel.y = -48.0f;

    {
        float prev_y = w->ppos.y;
        w->ppos.y += w->pvel.y * dt;
        w->grounded = 0;
        w->standing_part = -1;

        for (i = 0; i < MAX_PARTS; i++) {
            Part *p = &w->parts[i];
            float top, bot;
            if (!p->active || !p->solid) continue;
            if (fabsf(w->ppos.x - p->pos.x) >= p->size.x * 0.5f + p_half_w) continue;
            if (fabsf(w->ppos.z - p->pos.z) >= p->size.z * 0.5f + p_half_w) continue;
            top = p->pos.y + p->size.y * 0.5f;
            bot = p->pos.y - p->size.y * 0.5f;
            if (w->pvel.y <= 0.0f && prev_y >= top - 0.35f && w->ppos.y <= top) {
                w->ppos.y = top;
                w->pvel.y = 0.0f;
                w->grounded = 1;
                w->standing_part = i;
            } else if (w->pvel.y > 0.0f && prev_y + p_h <= bot + 0.25f && w->ppos.y + p_h >= bot) {
                w->ppos.y = bot - p_h;
                w->pvel.y = 0.0f;
            }
        }
    }

    /* X-axis collision */
    w->ppos.x += w->pvel.x * dt;
    for (i = 0; i < MAX_PARTS; i++) {
        Part *p = &w->parts[i];
        float top, bot, min_x, max_x;
        if (!p->active || !p->solid) continue;
        top = p->pos.y + p->size.y * 0.5f;
        bot = p->pos.y - p->size.y * 0.5f;
        if (w->ppos.y >= top - 0.08f || w->ppos.y + p_h <= bot + 0.08f) continue;
        if (fabsf(w->ppos.z - p->pos.z) >= p->size.z * 0.5f + p_half_w - 0.02f) continue;
        min_x = p->pos.x - p->size.x * 0.5f - p_half_w;
        max_x = p->pos.x + p->size.x * 0.5f + p_half_w;
        if (w->ppos.x > min_x && w->ppos.x < max_x) {
            if (w->ppos.x < p->pos.x) w->ppos.x = min_x;
            else w->ppos.x = max_x;
            w->pvel.x = 0.0f;
        }
    }

    /* Z-axis collision */
    w->ppos.z += w->pvel.z * dt;
    for (i = 0; i < MAX_PARTS; i++) {
        Part *p = &w->parts[i];
        float top, bot, min_z, max_z;
        if (!p->active || !p->solid) continue;
        top = p->pos.y + p->size.y * 0.5f;
        bot = p->pos.y - p->size.y * 0.5f;
        if (w->ppos.y >= top - 0.08f || w->ppos.y + p_h <= bot + 0.08f) continue;
        if (fabsf(w->ppos.x - p->pos.x) >= p->size.x * 0.5f + p_half_w - 0.02f) continue;
        min_z = p->pos.z - p->size.z * 0.5f - p_half_w;
        max_z = p->pos.z + p->size.z * 0.5f + p_half_w;
        if (w->ppos.z > min_z && w->ppos.z < max_z) {
            if (w->ppos.z < p->pos.z) w->ppos.z = min_z;
            else w->ppos.z = max_z;
            w->pvel.z = 0.0f;
        }
    }

    /* Fall-out-of-world respawn */
    if (w->ppos.y < -14.0f) {
        respawn_player(w, 1);
    }

    /* Compute drop-shadow ground height directly under player */
    {
        float best_y = -999.0f;
        for (i = 0; i < MAX_PARTS; i++) {
            Part *p = &w->parts[i];
            float top;
            if (!p->active || !p->solid || !p->visible) continue;
            if (fabsf(w->ppos.x - p->pos.x) > p->size.x * 0.5f + 0.3f) continue;
            if (fabsf(w->ppos.z - p->pos.z) > p->size.z * 0.5f + 0.3f) continue;
            top = p->pos.y + p->size.y * 0.5f;
            if (top <= w->ppos.y + 0.15f && top > best_y) best_y = top;
        }
        w->shadow_y = best_y;
    }

    /* Evaluate Part.onTouched triggers */
    for (i = 0; i < MAX_PARTS; i++) {
        Part *p = &w->parts[i];
        int touching;
        if (!p->active || p->touch_ref == TK_NOREF) continue;
        if (!p->visible && !p->solid) { p->was_touching = 0; continue; }
        touching = player_overlaps_part(w, p, 0.08f);
        if (touching && (!p->was_touching || p->touch_cd <= 0.0f)) {
            p->was_touching = 1;
            p->touch_cd = 0.30f;
            fire_touched(w, p);
        } else if (!touching) {
            p->was_touching = 0;
        }
    }

    pack_render_buffer(w);
    return w->error[0] == '\0';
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
extern int obby_run_interactive(const char *path);
#endif

static int run_headless(const char *path, int frames)
{
    char *src;
    int i, parts = 0;

    src = read_file_all(path);
    if (!src) {
        fprintf(stderr, "embed-obby: cannot read %s\n", path);
        return 1;
    }

    obby_init();
    if (!obby_reload(src)) {
        fprintf(stderr, "embed-obby: %s\n", obby_error());
        free(src);
        return 1;
    }
    /* Simulate standing + jumping forward onto the first stepping stone. */
    for (i = 0; i < frames; i++) {
        obby_input(0.0f, i > 20 ? -1.0f : 0.0f, 0.0f, i == 30 ? 1 : 0);
        if (!obby_step(1.0f / 60.0f)) {
            fprintf(stderr, "embed-obby: %s\n", obby_error());
            free(src);
            return 1;
        }
    }
    for (i = 0; i < MAX_PARTS; i++) if (W.parts[i].active) parts++;
    printf("obby loaded: %d parts, grounded=%d, coins=%d\n", parts, W.grounded, W.coins);

    /* Verify live hot-reload resets the world cleanly and lands on the start pad. */
    if (!obby_reload(src)) {
        fprintf(stderr, "embed-obby reload: %s\n", obby_error());
        free(src);
        return 1;
    }
    for (i = 0; i < 20; i++) {
        obby_input(0.0f, 0.0f, 0.0f, 0);
        if (!obby_step(1.0f / 60.0f)) {
            fprintf(stderr, "embed-obby reload step: %s\n", obby_error());
            free(src);
            return 1;
        }
    }
    parts = 0;
    for (i = 0; i < MAX_PARTS; i++) if (W.parts[i].active) parts++;
    printf("obby reload #%d: %d parts, grounded=%d\n", obby_reload_count(), parts, W.grounded);

    if (W.L) { tk_close(W.L); W.L = NULL; }
    free(src);
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = "obby.tork";
    int headless = 0, frames = 90, i;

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
    return obby_run_interactive(path);
#endif
}
#endif
