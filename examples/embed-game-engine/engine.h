/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** embed-game-engine: shared types for the 3D software renderer, in-game live
** Tork editor (examples/common/live_editor.h), and libtork hot-reload host.
*/
#ifndef EMBED_ENGINE_H
#define EMBED_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#include "tork.h"
#include "live_editor.h"

#define ENGINE_WIN_W        EX_WIN_W
#define ENGINE_WIN_H        EX_WIN_H
#define ENGINE_EDITOR_W     EX_EDITOR_W
#define ENGINE_MAX_ENTITIES 256
#define ENGINE_FONT_W       EX_FONT_W
#define ENGINE_FONT_H       EX_FONT_H

enum {
    ED_ACT_ADD_CUBE = ED_ACT_USER,
    ED_ACT_ADD_PYRAMID,
    ED_ACT_ADD_SPHERE
};

typedef enum MeshKind {
    MESH_CUBE = 0,
    MESH_PYRAMID = 1,
    MESH_SPHERE = 2
} MeshKind;

typedef struct Vec3 {
    float x, y, z;
} Vec3;

typedef struct SceneEntity {
    int active;
    uint32_t id;
    uint32_t generation;
    MeshKind kind;
    char name[32];
    Vec3 pos;
    Vec3 rot;
    Vec3 scale;
    Vec3 color;
} SceneEntity;

typedef struct Camera {
    Vec3 target;
    float yaw;
    float pitch;
    float distance;
} Camera;

typedef struct Scene {
    SceneEntity items[ENGINE_MAX_ENTITIES];
    uint32_t next_id;
    int active_count;
    Camera cam;
    Vec3 sky_top;
    Vec3 sky_bottom;
    double sim_time;
    int paused;
} Scene;

typedef struct Host {
    tk_State *L;
    Scene *scene;
    int reload_count;
    char error[512];
} Host;

/* ---- render.c ---- */
uint32_t render_scene(Framebuffer *fb, const Scene *scene, int vp_w, int vp_h);
void render_hud(Framebuffer *fb, const Scene *scene, const Host *host, const Editor *ed,
                int vp_w, int vp_h, double fps);

/* ---- main.c ---- */
void editor_append_spawn(Editor *ed, const char *kind);

/* ---- host.c ---- */
void scene_init(Scene *s);
void scene_clear(Scene *s);
void host_init(Host *h, Scene *s);
void host_shutdown(Host *h);
int host_reload(Host *h, const char *src, size_t len, const char *chunkname);
int host_step(Host *h, double dt);

#endif
