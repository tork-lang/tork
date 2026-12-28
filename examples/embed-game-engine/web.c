/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** What the web page calls. The page draws positions, looks and the view with
** WebGL and passes the pointer on; everything else happens in C and Tork.
*/
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <string.h>

#include "engine.h"

static World world;
static Host host;

EMSCRIPTEN_KEEPALIVE void engine_init(int count)
{
    world_init(&world, count);
    host_close(&host);
    host_init(&host, &world);
}

EMSCRIPTEN_KEEPALIVE int engine_load(const char *src, const char *name)
{
    return host_reload(&host, src, strlen(src), name);
}

/* An empty name returns to the VM. */
EMSCRIPTEN_KEEPALIVE int engine_native(const char *shape)
{
    return host_use_native(&host, shape[0] ? shape : NULL);
}

/* Advances the scene and returns 0 when the script failed. */
EMSCRIPTEN_KEEPALIVE int engine_frame(double dt, int width, int height)
{
    int ok;
    world.time += dt;
    ok = host_place(&host);
    world_step(&world, dt);
    world_look(&world, width, height);
    return ok;
}

/* A still picture, for a paused page. */
EMSCRIPTEN_KEEPALIVE void engine_still(int settle, int width, int height)
{
    if (settle) {
        host_place(&host);
        world_settle(&world);
    }
    world_look(&world, width, height);
}

EMSCRIPTEN_KEEPALIVE void engine_pointer(float x, float y, int on)
{
    world.pointing = on;
    if (on)
        world.pointer = world_ray(&world, x, y);
}

EMSCRIPTEN_KEEPALIVE void engine_shock(float x, float y) { world_shock(&world, world_ray(&world, x, y)); }
EMSCRIPTEN_KEEPALIVE void engine_hold(int held) { world.held = held; }
EMSCRIPTEN_KEEPALIVE void engine_drag(float dx, float dy) { world_drag(&world, dx, dy); }
EMSCRIPTEN_KEEPALIVE void engine_zoom(float by) { world.zoom *= by; }
EMSCRIPTEN_KEEPALIVE void engine_reset_view(void) { world_reset_view(&world); }
EMSCRIPTEN_KEEPALIVE void engine_set_count(int n) { world.count = n < 1 ? 1 : n > ENGINE_MAX_CUBES ? ENGINE_MAX_CUBES : n; }
EMSCRIPTEN_KEEPALIVE int engine_count(void) { return world.count; }
EMSCRIPTEN_KEEPALIVE double engine_cost(void) { return host.cost; }
EMSCRIPTEN_KEEPALIVE const char *engine_error(void) { return host.error; }
EMSCRIPTEN_KEEPALIVE float *engine_positions(void) { return world.pos; }
EMSCRIPTEN_KEEPALIVE float *engine_looks(void) { return world.look; }
EMSCRIPTEN_KEEPALIVE float *engine_view(void) { return world.view.matrix; }
#endif

typedef int engine_web_unit; /* ISO C needs something here in other builds */
