/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** libtork host for embed-game-engine: registers the `Engine` module and tagged
** `Entity` userdata with native Vector properties, drives per-frame `update(dt)`
** and tasks, and performs transactional hot-reload on script edits.
*/
#include <stdio.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include "tork.h"
#include "tork_compile.h"
#include "tork_lib.h"
#include "tork_math.h"

#include "engine.h"

#define ENTITY_TAG 1
#define REG_SCENE "embed.engine.scene"
#define REG_MODULE "embed.engine.module"

typedef struct EntityHandle {
    int slot;
    uint32_t generation;
} EntityHandle;

void scene_clear(Scene *s)
{
    int i;
    for (i = 0; i < ENGINE_MAX_ENTITIES; i++) {
        uint32_t gen = s->items[i].generation + 1;
        memset(&s->items[i], 0, sizeof s->items[i]);
        s->items[i].generation = gen;
    }
    s->active_count = 0;
}

void scene_init(Scene *s)
{
    memset(s, 0, sizeof *s);
    s->cam.target = (Vec3){0.0f, 0.8f, 0.0f};
    s->cam.yaw = 0.65f;
    s->cam.pitch = 0.42f;
    s->cam.distance = 8.5f;
    s->sky_top = (Vec3){0.06f, 0.10f, 0.20f};
    s->sky_bottom = (Vec3){0.18f, 0.25f, 0.38f};
}

static Scene *get_scene(tk_State *L)
{
    Scene *s;
    tk_getfield(L, TK_REGISTRYINDEX, REG_SCENE);
    s = (Scene *)tk_tolightuserdata(L, -1, NULL);
    tk_pop(L, 1);
    return s;
}

static SceneEntity *resolve_entity(tk_State *L, int narg)
{
    EntityHandle *h = (EntityHandle *)tkL_checkudatatagged(L, narg, ENTITY_TAG);
    Scene *s = get_scene(L);
    SceneEntity *e;
    if (!s || h->slot < 0 || h->slot >= ENGINE_MAX_ENTITIES)
        tkL_error(L, "entity handle is no longer valid");
    e = &s->items[h->slot];
    if (!e->active || e->generation != h->generation)
        tkL_error(L, "entity was removed");
    return e;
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

static int entity_move(tk_State *L)
{
    SceneEntity *e = resolve_entity(L, 1);
    Vec3 d = check_vec3(L, 2);
    e->pos.x += d.x;
    e->pos.y += d.y;
    e->pos.z += d.z;
    return 0;
}

static int entity_rotate(tk_State *L)
{
    SceneEntity *e = resolve_entity(L, 1);
    Vec3 d = check_vec3(L, 2);
    e->rot.x += d.x;
    e->rot.y += d.y;
    e->rot.z += d.z;
    return 0;
}

static int entity_remove(tk_State *L)
{
    Scene *s = get_scene(L);
    SceneEntity *e = resolve_entity(L, 1);
    e->active = 0;
    e->generation++;
    if (s->active_count > 0) s->active_count--;
    return 0;
}

static int entity_index(tk_State *L)
{
    SceneEntity *e = resolve_entity(L, 1);
    const char *key = tkL_checkstring(L, 2);
    if (strcmp(key, "position") == 0)
        tk_pushvector(L, e->pos.x, e->pos.y, e->pos.z);
    else if (strcmp(key, "rotation") == 0)
        tk_pushvector(L, e->rot.x, e->rot.y, e->rot.z);
    else if (strcmp(key, "scale") == 0)
        tk_pushvector(L, e->scale.x, e->scale.y, e->scale.z);
    else if (strcmp(key, "color") == 0)
        tk_pushvector(L, e->color.x, e->color.y, e->color.z);
    else if (strcmp(key, "name") == 0)
        tk_pushstring(L, e->name);
    else if (strcmp(key, "move") == 0)
        tk_pushcfunction(L, entity_move, "move");
    else if (strcmp(key, "rotate") == 0)
        tk_pushcfunction(L, entity_rotate, "rotate");
    else if (strcmp(key, "remove") == 0)
        tk_pushcfunction(L, entity_remove, "remove");
    else
        tk_pushnil(L);
    return 1;
}

static int entity_newindex(tk_State *L)
{
    SceneEntity *e = resolve_entity(L, 1);
    const char *key = tkL_checkstring(L, 2);
    if (strcmp(key, "position") == 0)
        e->pos = check_vec3(L, 3);
    else if (strcmp(key, "rotation") == 0)
        e->rot = check_vec3(L, 3);
    else if (strcmp(key, "scale") == 0)
        e->scale = check_vec3(L, 3);
    else if (strcmp(key, "color") == 0)
        e->color = check_vec3(L, 3);
    else if (strcmp(key, "name") == 0)
        snprintf(e->name, sizeof e->name, "%s", tkL_checkstring(L, 3));
    else
        tkL_error(L, "Entity has no writable property '%s'", key);
    return 0;
}

/* Engine.spawn(kind:position:color:scale:name:) -> Entity */
static int engine_spawn(tk_State *L)
{
    Scene *s = get_scene(L);
    const char *kind = tkL_checkstring(L, 1);
    Vec3 pos = opt_vec3(L, 2, (Vec3){0.0f, 1.0f, 0.0f});
    Vec3 col = opt_vec3(L, 3, (Vec3){0.85f, 0.55f, 0.25f});
    Vec3 scl = opt_vec3(L, 4, (Vec3){1.0f, 1.0f, 1.0f});
    const char *name = tk_isnoneornil(L, 5) ? kind : tkL_checkstring(L, 5);
    MeshKind mk = MESH_CUBE;
    int i, slot = -1;
    EntityHandle *h;
    if (strcmp(kind, "cube") == 0) mk = MESH_CUBE;
    else if (strcmp(kind, "pyramid") == 0) mk = MESH_PYRAMID;
    else if (strcmp(kind, "sphere") == 0) mk = MESH_SPHERE;
    else tkL_argerror(L, 1, "expected 'cube', 'pyramid', or 'sphere'");
    for (i = 0; i < ENGINE_MAX_ENTITIES; i++)
        if (!s->items[i].active) { slot = i; break; }
    if (slot < 0) tkL_error(L, "scene entity limit (%d) reached", ENGINE_MAX_ENTITIES);
    s->items[slot].active = 1;
    s->items[slot].id = ++s->next_id;
    s->items[slot].kind = mk;
    s->items[slot].pos = pos;
    s->items[slot].rot = (Vec3){0.0f, 0.0f, 0.0f};
    s->items[slot].scale = scl;
    s->items[slot].color = col;
    snprintf(s->items[slot].name, sizeof s->items[slot].name, "%s", name);
    s->active_count++;
    h = (EntityHandle *)tk_newuserdatatagged(L, sizeof *h, ENTITY_TAG);
    h->slot = slot;
    h->generation = s->items[slot].generation;
    return 1;
}

static int engine_clear(tk_State *L)
{
    scene_clear(get_scene(L));
    return 0;
}

static int engine_count(tk_State *L)
{
    tk_pushnumber(L, get_scene(L)->active_count);
    return 1;
}

static int engine_time(tk_State *L)
{
    tk_pushnumber(L, get_scene(L)->sim_time);
    return 1;
}

/* Engine.setCamera(target:yaw:pitch:distance:) */
static int engine_setcamera(tk_State *L)
{
    Scene *s = get_scene(L);
    s->cam.target = check_vec3(L, 1);
    if (!tk_isnoneornil(L, 2)) s->cam.yaw = (float)tkL_checknumber(L, 2);
    if (!tk_isnoneornil(L, 3)) s->cam.pitch = (float)tkL_checknumber(L, 3);
    if (!tk_isnoneornil(L, 4)) s->cam.distance = (float)tkL_checknumber(L, 4);
    if (s->cam.distance < 2.0f) s->cam.distance = 2.0f;
    return 0;
}

/* Engine.setSky(top:bottom:) */
static int engine_setsky(tk_State *L)
{
    Scene *s = get_scene(L);
    s->sky_top = check_vec3(L, 1);
    s->sky_bottom = check_vec3(L, 2);
    return 0;
}

static int open_engine(tk_State *L)
{
    tk_newtable(L);
    tk_pushcfunction(L, engine_spawn, "spawn(kind:position:color:scale:name:)");
    tk_setfield(L, -2, "spawn");
    tk_pushcfunction(L, engine_clear, "clear");
    tk_setfield(L, -2, "clear");
    tk_pushcfunction(L, engine_count, "count");
    tk_setfield(L, -2, "count");
    tk_pushcfunction(L, engine_time, "time");
    tk_setfield(L, -2, "time");
    tk_pushcfunction(L, engine_setcamera, "setCamera(target:yaw:pitch:distance:)");
    tk_setfield(L, -2, "setCamera");
    tk_pushcfunction(L, engine_setsky, "setSky(top:bottom:)");
    tk_setfield(L, -2, "setSky");
    return 1;
}

static tk_State *make_state(Scene *s)
{
#ifdef __EMSCRIPTEN__
    tk_Config cfg;
    tk_State *L;
    memset(&cfg, 0, sizeof cfg);
    cfg.hash_seed = (uint64_t)(emscripten_get_now() * 1000.0);
    cfg.heap_limit = 20u << 20;
    L = tk_newstate(NULL, NULL, &cfg);
#else
    tk_State *L = tkL_newstate();
#endif
    if (!L) return NULL;
    tk_openlibs(L);
    tkL_openrequire(L);
    tork_open_math(L);

    tk_pushlightuserdata(L, s, 0);
    tk_setfield(L, TK_REGISTRYINDEX, REG_SCENE);

    tk_newtable(L);
    tk_pushcfunction(L, entity_index, "__index");
    tk_setfield(L, -2, "__index");
    tk_pushcfunction(L, entity_newindex, "__newindex");
    tk_setfield(L, -2, "__newindex");
    tk_pushstring(L, "Entity");
    tk_setfield(L, -2, "__type");
    tk_setuserdatametatable(L, ENTITY_TAG);

    tkL_registermodule(L, "Engine", open_engine);
    return L;
}

void host_init(Host *h, Scene *s)
{
    memset(h, 0, sizeof *h);
    h->scene = s;
}

void host_shutdown(Host *h)
{
    if (h->L) {
        tk_close(h->L);
        h->L = NULL;
    }
}

int host_reload(Host *h, const char *src, size_t len, const char *chunkname)
{
    Scene staging = *h->scene;
    tk_State *nL;
    int status;
    scene_clear(&staging);
    nL = make_state(&staging);
    if (!nL) {
        snprintf(h->error, sizeof h->error, "out of memory");
        return 0;
    }
    status = tk_loadstring(nL, chunkname ? chunkname : "=scene.tork", src, len, TK_GLOBALSINDEX);
    if (status == TK_OK)
        status = tk_pcall(nL, 0, 1, TK_NOHANDLER);
    if (status != TK_OK) {
        const char *msg = tk_tostring(nL, -1);
        snprintf(h->error, sizeof h->error, "%s", msg ? msg : "script error");
        tk_close(nL);
        return 0;
    }
    /* Commit staged scene and swap active VM state atomically. */
    *h->scene = staging;
    tk_pushlightuserdata(nL, h->scene, 0);
    tk_setfield(nL, TK_REGISTRYINDEX, REG_SCENE);
    tk_setfield(nL, TK_REGISTRYINDEX, REG_MODULE);
    if (h->L) tk_close(h->L);
    h->L = nL;
    h->reload_count++;
    h->error[0] = '\0';
    return 1;
}

int host_step(Host *h, double dt)
{
    int status = TK_OK;
    if (!h->L || h->scene->paused) return 1;
    h->scene->sim_time += dt;
    tk_getfield(h->L, TK_REGISTRYINDEX, REG_MODULE);
    if (tk_istable(h->L, -1)) {
        tk_getfield(h->L, -1, "update");
        if (tk_isfunction(h->L, -1)) {
            tk_pushnumber(h->L, dt);
            status = tk_pcall(h->L, 1, 0, TK_NOHANDLER);
            if (status != TK_OK) {
                const char *msg = tk_tostring(h->L, -1);
                snprintf(h->error, sizeof h->error, "%s", msg ? msg : "runtime error");
                tk_pop(h->L, 1);
            }
        } else {
            tk_pop(h->L, 1);
        }
    }
    tk_pop(h->L, 1);
    if (status == TK_OK)
        tk_taskstep(h->L, h->scene->sim_time, 0);
    return status == TK_OK;
}
