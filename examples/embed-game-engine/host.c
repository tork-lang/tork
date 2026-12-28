/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The Tork side of the host. A script is a whole program with one public
** function, place(i, n, t), that returns where cube i of n is at t seconds.
** A new script replaces the running one only after it compiles, runs and
** places every cube once, so a typo never stops the picture.
*/
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include "engine.h"
#include "tork_compile.h"
#include "tork_lib.h"
#include "tork_math.h"

#ifdef ENGINE_NATIVE
#include "shapes.h"
#endif

#define HEAP_LIMIT ((size_t)16 << 20)
#define BUDGET_MS 250.0
#define REACH 40.0

static double deadline;

static double now_ms(void)
{
#ifdef __EMSCRIPTEN__
    return emscripten_get_now();
#else
    return (double)clock() * 1000.0 / CLOCKS_PER_SEC;
#endif
}

static Host *get_host(tk_State *L)
{
    Host *h;
    tk_getfield(L, TK_REGISTRYINDEX, "engine.host");
    h = (Host *)tk_tolightuserdata(L, -1, NULL);
    tk_pop(L, 1);
    return h;
}

static Vec3 check_vec3(tk_State *L, int arg)
{
    const float *v = tkL_checkvector(L, arg);
    return (Vec3){v[0], v[1], v[2]};
}

/* Engine.paint(cube:glow:sky:) */
static int engine_paint(tk_State *L)
{
    Host *h = get_host(L);
    Vec3 cube = check_vec3(L, 1), glow = check_vec3(L, 2), sky = check_vec3(L, 3);
    h->staged = (Palette){cube, glow, sky};
    return 0;
}

static int open_engine(tk_State *L)
{
    tk_newtable(L);
    tk_pushcfunction(L, engine_paint, "paint(cube:glow:sky:)");
    tk_setfield(L, -2, "paint");
    return 1;
}

/* Stops a script that never returns. Tork calls this at the next loop or call
   after a request, so it asks again until the script ends or time is up. */
static void watchdog(tk_State *L, int gc)
{
    static unsigned ticks;
    if (gc >= 0)
        return;
    if ((++ticks & 255) == 0 && now_ms() > deadline)
        tkL_error(L, "this script takes too long");
    tk_requestinterrupt(L);
}

static int guarded(tk_State *L, int args, int results)
{
    deadline = now_ms() + BUDGET_MS;
    tk_requestinterrupt(L);
    return tk_pcall(L, args, results, TK_NOHANDLER);
}

static float inside(double v)
{
    return !(v > -REACH) ? (float)-REACH : v > REACH ? (float)REACH : (float)v;
}

/* Calls place(i, n, t) for every cube. Runs under guarded(). */
static int place_all(tk_State *L)
{
    World *w = get_host(L)->world;
    float *out = w->goal;
    int i;
    tk_getfield(L, TK_REGISTRYINDEX, "engine.script");
    if (tk_istable(L, -1))
        tk_getfield(L, -1, "place");
    if (!tk_isfunction(L, -1))
        tkL_error(L, "the script needs a public func place(i, n, t)");
    for (i = 0; i < w->count; i++, out += 3) {
        const float *v;
        tk_pushvalue(L, -1);
        tk_pushnumber(L, i);
        tk_pushnumber(L, w->count);
        tk_pushnumber(L, w->time);
        tk_call(L, 3, 1);
        v = tk_tovector(L, -1);
        if (!v)
            tkL_error(L, "place must return a Vector");
        out[0] = inside(v[0]);
        out[1] = inside(v[1]);
        out[2] = inside(v[2]);
        tk_pop(L, 1);
    }
    return 0;
}

static int run_place(tk_State *L)
{
    tk_pushcfunction(L, place_all, "place_all");
    return guarded(L, 0, 0);
}

static void take_error(Host *h, tk_State *L)
{
    const char *m = tk_tostring(L, -1);
    snprintf(h->error, sizeof h->error, "%s", m ? m : "unknown error");
}

#ifdef ENGINE_NATIVE
static const struct {
    const char *name;
    tka_Vec3 (*place)(double i, double n, double t);
} natives[] = {
    {"gear", tork_gear_place},     {"galaxy", tork_galaxy_place}, {"knot", tork_knot_place},
    {"ocean", tork_ocean_place},   {"planet", tork_planet_place}, {"storm", tork_storm_place},
};

/* The same loop with a compiled shape: place() is a plain C function here. */
static void place_native(World *w, int which)
{
    tka_Vec3 (*place)(double, double, double) = natives[which].place;
    float *out = w->goal;
    int i;
    for (i = 0; i < w->count; i++, out += 3) {
        tka_Vec3 v = place(i, w->count, w->time);
        out[0] = inside(v.x);
        out[1] = inside(v.y);
        out[2] = inside(v.z);
    }
}
#endif

int host_use_native(Host *h, const char *shape)
{
    h->native = -1;
    h->cost = 0.0;
#ifdef ENGINE_NATIVE
    if (shape) {
        size_t i;
        for (i = 0; i < sizeof natives / sizeof natives[0]; i++)
            if (strcmp(natives[i].name, shape) == 0)
                h->native = (int)i;
    }
#endif
    return shape == NULL || h->native >= 0;
}

void host_init(Host *h, World *w)
{
    memset(h, 0, sizeof *h);
    h->world = w;
    h->native = -1;
}

void host_close(Host *h)
{
    if (h->L)
        tk_close(h->L);
    h->L = NULL;
}

int host_reload(Host *h, const char *src, size_t len, const char *chunkname)
{
    tk_Config cfg;
    tk_State *L;
    Palette before = h->world->paint;
    memset(&cfg, 0, sizeof cfg);
    cfg.hash_seed = (uint64_t)(now_ms() * 1000.0) + 1;
    cfg.heap_limit = HEAP_LIMIT;
    L = tk_newstate(NULL, NULL, &cfg);
    if (!L) {
        snprintf(h->error, sizeof h->error, "out of memory");
        return 0;
    }
    tk_openlibs(L);
    tkL_openrequire(L);
    tork_open_math(L);
    tkL_registermodule(L, "Engine", open_engine);
    tk_pushlightuserdata(L, h, 0);
    tk_setfield(L, TK_REGISTRYINDEX, "engine.host");
    tk_setinterrupt(L, watchdog);

    h->staged = before;
    if (tk_loadstring(L, chunkname, src, len, TK_GLOBALSINDEX) == TK_OK && guarded(L, 0, 1) == TK_OK) {
        tk_setfield(L, TK_REGISTRYINDEX, "engine.script"); /* what the script marked public */
        if (run_place(L) == TK_OK) {
            host_close(h);
            h->L = L;
            h->world->paint = h->staged;
            h->broken = 0;
            h->cost = 0.0;
            h->reloads++;
            h->error[0] = '\0';
            return 1;
        }
    }
    take_error(h, L);
    tk_close(L);
    return 0;
}

/* Asks where every cube goes now. Returns 0 when the script fails; the cubes
   then keep their last places until a new script loads. */
int host_place(Host *h)
{
    double start = now_ms(), ms;
    if (!h->L || h->broken)
        return 0;
#ifdef ENGINE_NATIVE
    if (h->native >= 0)
        place_native(h->world, h->native);
    else
#endif
    if (run_place(h->L) != TK_OK) {
        take_error(h, h->L);
        tk_settop(h->L, 0);
        h->broken = 1;
        return 0;
    }
    ms = now_ms() - start;
    h->cost = h->cost > 0.0 ? h->cost * 0.95 + ms * 0.05 : ms;
    return 1;
}
