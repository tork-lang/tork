/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** embed-game-engine: thousands of cubes, and a Tork script that says where
** each one goes. The host asks the script for every cube, every frame; springs
** carry the cubes there, so a new script turns one shape into the next.
*/
#ifndef EMBED_ENGINE_H
#define EMBED_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#include "tork.h"

#define ENGINE_MAX_CUBES 12000
#define ENGINE_FLOOR (-2.2f)

typedef struct Vec3 {
    float x, y, z;
} Vec3;

typedef struct Palette {
    Vec3 cube, glow, sky;
} Palette;

/* What a renderer needs to draw a frame. The web page reads it as floats. */
typedef struct View {
    float matrix[16];
    Vec3 eye;
    float reach;
    Palette paint;
    Vec3 right, up, back;
    float lens, aspect;
} View;

typedef struct Ray {
    Vec3 from, dir;
} Ray;

typedef struct World {
    int count;
    float goal[ENGINE_MAX_CUBES * 3];
    float pos[ENGINE_MAX_CUBES * 3];
    float vel[ENGINE_MAX_CUBES * 3];
    float look[ENGINE_MAX_CUBES * 2]; /* glow in 0...1, half the side */
    float pull[ENGINE_MAX_CUBES];     /* spring strength */
    float grain[ENGINE_MAX_CUBES];    /* relative size */
    double time;
    float yaw, pitch, zoom, spin;
    int held;                         /* the camera is being dragged */
    int pointing;
    Ray pointer;
    Palette paint;                    /* what the script asked for */
    View view;
} World;

typedef struct Host {
    tk_State *L;
    World *world;
    Palette staged;      /* colors of a script that is still loading */
    int native;          /* a shape compiled by run.sh --aot, or -1 for the VM */
    int broken;          /* the script failed while running */
    int reloads;
    double cost;         /* milliseconds to place every cube, smoothed */
    char error[256];
} Host;

/* ---- world.c ---- */
void world_init(World *w, int count);
void world_step(World *w, double dt);
void world_settle(World *w);
void world_look(World *w, int width, int height);
Ray world_ray(const World *w, float x, float y); /* x, y in -1...1 */
void world_shock(World *w, Ray ray);
void world_drag(World *w, float dx, float dy);
void world_reset_view(World *w);

/* ---- host.c ---- */
void host_init(Host *h, World *w);
void host_close(Host *h);
int host_reload(Host *h, const char *src, size_t len, const char *chunkname);
int host_place(Host *h);
int host_use_native(Host *h, const char *shape); /* NULL returns to the VM */

/* ---- render.c: the software renderer of the desktop build ---- */
#ifndef __EMSCRIPTEN__
struct Framebuffer;
uint32_t render_world(struct Framebuffer *fb, const World *w, int width, int height);
#endif

#endif
