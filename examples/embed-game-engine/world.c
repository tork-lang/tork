/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The cubes, their springs and the camera. Nothing here knows about Tork.
*/
#include <math.h>
#include <string.h>

#include "engine.h"

static float noise(unsigned *seed)
{
    *seed = *seed * 1664525u + 1013904223u;
    return (float)(*seed >> 8) / 16777216.0f;
}

static float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

static Vec3 toward(Vec3 a, Vec3 b, float k)
{
    a.x += (b.x - a.x) * k;
    a.y += (b.y - a.y) * k;
    a.z += (b.z - a.z) * k;
    return a;
}

void world_reset_view(World *w)
{
    w->yaw = 0.0f;
    w->pitch = 0.42f;
    w->zoom = 1.0f;
    w->spin = 0.0f;
}

/* Starts with every cube scattered on a loose sphere. */
void world_init(World *w, int count)
{
    unsigned seed = 7;
    int i;
    memset(w, 0, sizeof *w);
    w->count = count < 1 ? 1 : count > ENGINE_MAX_CUBES ? ENGINE_MAX_CUBES : count;
    for (i = 0; i < ENGINE_MAX_CUBES; i++) {
        float y = 1.0f - 2.0f * noise(&seed), a = noise(&seed) * 6.28319f;
        float r = 3.5f + noise(&seed) * 3.5f, s = sqrtf(1.0f - y * y);
        float *p = w->pos + i * 3;
        p[0] = cosf(a) * s * r;
        p[1] = y * r * 0.6f;
        p[2] = sinf(a) * s * r;
        w->pull[i] = 14.0f + noise(&seed) * 40.0f;
        w->grain[i] = 0.6f + noise(&seed) * 0.8f;
    }
    memcpy(w->goal, w->pos, sizeof w->goal);
    w->paint.cube = (Vec3){1.0f, 0.32f, 0.04f};
    w->paint.glow = (Vec3){1.0f, 0.86f, 0.45f};
    w->paint.sky = (Vec3){0.075f, 0.062f, 0.056f};
    w->view.paint = w->paint;
    world_reset_view(w);
}

/* Fast cubes glow, and so do those near the middle. */
static void shade(World *w)
{
    float side = 0.043f * sqrtf((float)ENGINE_MAX_CUBES / (float)w->count);
    int i;
    for (i = 0; i < w->count; i++) {
        const float *p = w->pos + i * 3, *v = w->vel + i * 3;
        float speed = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        float inner = 1.3f - sqrtf(p[0] * p[0] + p[2] * p[2] + p[1] * p[1] * 0.3f) * 0.6f;
        float heat = (inner > 0.0f ? inner : 0.0f) + (speed > 1.4f ? (speed - 1.4f) * 0.2f : 0.0f);
        w->look[i * 2] = heat > 1.0f ? 1.0f : heat;
        w->look[i * 2 + 1] = side * w->grain[i];
    }
}

void world_step(World *w, double seconds)
{
    float dt = seconds > 0.04 ? 0.04f : (float)seconds, ease = 1.0f - expf(-dt * 3.0f);
    int i;
    for (i = 0; i < w->count; i++) {
        float *p = w->pos + i * 3, *v = w->vel + i * 3;
        const float *g = w->goal + i * 3;
        float k = w->pull[i], c = 1.5f * sqrtf(k);
        float ax = (g[0] - p[0]) * k - v[0] * c;
        float ay = (g[1] - p[1]) * k - v[1] * c;
        float az = (g[2] - p[2]) * k - v[2] * c;
        if (w->pointing) {
            /* Push away from the line between the eye and the pointer. */
            const Ray *r = &w->pointer;
            Vec3 d = {p[0] - r->from.x, p[1] - r->from.y, p[2] - r->from.z};
            float along = dot(d, r->dir), far;
            d.x -= r->dir.x * along;
            d.y -= r->dir.y * along;
            d.z -= r->dir.z * along;
            far = sqrtf(dot(d, d)) + 0.001f;
            if (far < 0.9f) {
                float push = (0.9f - far) * 110.0f / far;
                ax += d.x * push;
                ay += d.y * push;
                az += d.z * push;
            }
        }
        v[0] += ax * dt;
        v[1] += ay * dt;
        v[2] += az * dt;
        p[0] += v[0] * dt;
        p[1] += v[1] * dt;
        p[2] += v[2] * dt;
    }
    if (!w->held) {
        /* Sways in front of the shape, so a flat one never shows only its edge. */
        w->yaw += (0.15f * cosf((float)w->time * 0.25f) + w->spin) * dt;
        w->spin *= expf(-dt * 2.5f);
    }
    w->view.paint.cube = toward(w->view.paint.cube, w->paint.cube, ease);
    w->view.paint.glow = toward(w->view.paint.glow, w->paint.glow, ease);
    w->view.paint.sky = toward(w->view.paint.sky, w->paint.sky, ease);
    shade(w);
}

/* Puts every cube where the script wants it at once, for a still picture. */
void world_settle(World *w)
{
    memcpy(w->pos, w->goal, sizeof w->pos);
    memset(w->vel, 0, sizeof w->vel);
    w->view.paint = w->paint;
    shade(w);
}

/* A click throws the cubes around the clicked point outward. */
void world_shock(World *w, Ray r)
{
    Vec3 back = {-r.from.x, -r.from.y, -r.from.z}, at;
    float along = dot(back, r.dir);
    int i;
    at.x = r.from.x + r.dir.x * along;
    at.y = r.from.y + r.dir.y * along;
    at.z = r.from.z + r.dir.z * along;
    for (i = 0; i < w->count; i++) {
        const float *p = w->pos + i * 3;
        float *v = w->vel + i * 3;
        Vec3 d = {p[0] - at.x, p[1] - at.y, p[2] - at.z};
        float far = sqrtf(dot(d, d)) + 0.05f;
        float kick = 55.0f * expf(-far * 0.55f) / far * w->grain[i];
        v[0] += d.x * kick;
        v[1] += d.y * kick + kick * far * 0.35f;
        v[2] += d.z * kick;
    }
}

void world_drag(World *w, float dx, float dy)
{
    w->yaw -= dx;
    w->spin = -dx * 30.0f;
    w->pitch += dy;
    if (w->pitch < 0.04f) w->pitch = 0.04f;
    if (w->pitch > 1.45f) w->pitch = 1.45f;
}

void world_look(World *w, int width, int height)
{
    const float near = 0.5f, far = 60.0f, lens = 2.1f;
    const Vec3 middle = {0.0f, -0.5f, 0.0f};
    View *v = &w->view;
    float aspect = (float)width / (float)(height > 0 ? height : 1);
    float cy = cosf(w->yaw), sy = sinf(w->yaw), cp = cosf(w->pitch), sp = sinf(w->pitch);
    float a = (far + near) / (near - far), b = 2.0f * far * near / (near - far);
    float *m = v->matrix;
    if (w->zoom < 0.45f) w->zoom = 0.45f;
    if (w->zoom > 2.2f) w->zoom = 2.2f;
    v->lens = lens;
    v->aspect = aspect;
    v->reach = 11.0f / (aspect < 1.25f ? aspect / 1.25f : 1.0f) * w->zoom;
    v->right = (Vec3){cy, 0.0f, -sy};
    v->up = (Vec3){-sy * sp, cp, -cy * sp};
    v->back = (Vec3){sy * cp, sp, cy * cp};
    v->eye = (Vec3){middle.x + v->back.x * v->reach, middle.y + v->back.y * v->reach,
                    middle.z + v->back.z * v->reach};
    m[0] = v->right.x * lens / aspect; m[4] = v->right.y * lens / aspect; m[8] = v->right.z * lens / aspect;
    m[1] = v->up.x * lens;             m[5] = v->up.y * lens;             m[9] = v->up.z * lens;
    m[2] = v->back.x * a;              m[6] = v->back.y * a;              m[10] = v->back.z * a;
    m[3] = -v->back.x;                 m[7] = -v->back.y;                 m[11] = -v->back.z;
    m[12] = -dot(v->right, v->eye) * lens / aspect;
    m[13] = -dot(v->up, v->eye) * lens;
    m[14] = -dot(v->back, v->eye) * a + b;
    m[15] = dot(v->back, v->eye);
}

Ray world_ray(const World *w, float x, float y)
{
    const View *v = &w->view;
    float sx = x * v->aspect / v->lens, sy = y / v->lens, l;
    Ray r;
    r.from = v->eye;
    r.dir.x = v->right.x * sx + v->up.x * sy - v->back.x;
    r.dir.y = v->right.y * sx + v->up.y * sy - v->back.y;
    r.dir.z = v->right.z * sx + v->up.z * sy - v->back.z;
    l = sqrtf(dot(r.dir, r.dir));
    r.dir.x /= l;
    r.dir.y /= l;
    r.dir.z /= l;
    return r;
}
