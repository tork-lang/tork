/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** A small software renderer for the desktop and headless builds: a lit floor,
** flat shadows, and cubes with a depth buffer. The web page draws the same
** view with WebGL.
*/
#ifndef __EMSCRIPTEN__
#include <math.h>

#include "engine.h"
#include "live_editor.h"

#define FAR_AWAY 1e9f
#define SHADOWED 9e8f

typedef struct Point {
    float x, y, z;
} Point;

static uint32_t pack(Vec3 c)
{
    float v[3];
    uint32_t out = 0xFF;
    int i;
    v[0] = c.x;
    v[1] = c.y;
    v[2] = c.z;
    for (i = 0; i < 3; i++)
        out = (out << 8) | (uint32_t)(v[i] <= 0.0f ? 0.0f : v[i] >= 1.0f ? 255.0f : v[i] * 255.0f + 0.5f);
    return out;
}

static Vec3 mix(Vec3 a, Vec3 b, float k)
{
    return (Vec3){a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k, a.z + (b.z - a.z) * k};
}

static Vec3 scaled(Vec3 a, float k) { return (Vec3){a.x * k, a.y * k, a.z * k}; }

static Point project(const View *v, float x, float y, float z, int width, int height)
{
    const float *m = v->matrix;
    float w = m[3] * x + m[7] * y + m[11] * z + m[15];
    float k = w > 0.1f ? 1.0f / w : 10.0f;
    Point p;
    p.x = ((m[0] * x + m[4] * y + m[8] * z + m[12]) * k * 0.5f + 0.5f) * (float)width;
    p.y = (0.5f - (m[1] * x + m[5] * y + m[9] * z + m[13]) * k * 0.5f) * (float)height;
    p.z = w;
    return p;
}

/* Fills a triangle at one depth and color; a cube's face is only a few pixels.
   A shadow darkens the floor below it, and each pixel only once. */
static uint32_t fill(Framebuffer *fb, int width, int height, Point a, Point b, Point c, uint32_t color, int shadow)
{
    float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    int x0, x1, y0, y1, x, y;
    float z = (a.z + b.z + c.z) / 3.0f;
    uint32_t drawn = 0;
    if (area < 0.0f) {
        Point t = b;
        b = c;
        c = t;
    }
    x0 = (int)fmaxf(0.0f, fminf(a.x, fminf(b.x, c.x)));
    y0 = (int)fmaxf(0.0f, fminf(a.y, fminf(b.y, c.y)));
    x1 = (int)fminf((float)width - 1.0f, fmaxf(a.x, fmaxf(b.x, c.x)));
    y1 = (int)fminf((float)height - 1.0f, fmaxf(a.y, fmaxf(b.y, c.y)));
    for (y = y0; y <= y1; y++) {
        float py = (float)y + 0.5f, px = (float)x0 + 0.5f;
        float e0 = (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x);
        float e1 = (c.x - b.x) * (py - b.y) - (c.y - b.y) * (px - b.x);
        float e2 = (a.x - c.x) * (py - c.y) - (a.y - c.y) * (px - c.x);
        float *depth = fb->zbuf + y * width;
        uint32_t *row = fb->pixels + y * fb->w;
        for (x = x0; x <= x1; x++) {
            if (e0 >= 0.0f && e1 >= 0.0f && e2 >= 0.0f) {
                if (shadow) {
                    if (depth[x] == FAR_AWAY) {
                        depth[x] = SHADOWED;
                        row[x] = 0xFF000000u | ((row[x] >> 1) & 0x7F7F7Fu);
                    }
                } else if (z < depth[x]) {
                    depth[x] = z;
                    row[x] = color;
                    drawn++;
                }
            }
            e0 -= b.y - a.y;
            e1 -= c.y - b.y;
            e2 -= a.y - c.y;
        }
    }
    return drawn;
}

/* The floor glows in the color of the cubes and fades into the sky. */
static void draw_floor(Framebuffer *fb, const View *v, int width, int height)
{
    int x, y, i, j;
    for (y = 0; y < height; y += 4) {
        float sy = (1.0f - 2.0f * ((float)y + 2.0f) / (float)height) / v->lens;
        for (x = 0; x < width; x += 4) {
            float sx = (2.0f * ((float)x + 2.0f) / (float)width - 1.0f) * v->aspect / v->lens;
            float down = v->right.y * sx + v->up.y * sy - v->back.y;
            uint32_t color = pack(v->paint.sky);
            if (down < -0.001f) {
                float t = (ENGINE_FLOOR - v->eye.y) / down;
                float fx = v->eye.x + (v->right.x * sx + v->up.x * sy - v->back.x) * t;
                float fz = v->eye.z + (v->right.z * sx + v->up.z * sy - v->back.z) * t;
                color = pack(mix(v->paint.sky, v->paint.cube, 0.3f * expf(-(fx * fx + fz * fz) * 0.055f)));
            }
            for (j = y; j < y + 4 && j < height; j++)
                for (i = x; i < x + 4 && i < width; i++) {
                    fb->pixels[j * fb->w + i] = color;
                    fb->zbuf[j * width + i] = FAR_AWAY;
                }
        }
    }
}

/* Returns the number of pixels that cubes drew. */
uint32_t render_world(struct Framebuffer *fb, const World *w, int width, int height)
{
    const View *v = &w->view;
    uint32_t drawn = 0;
    int i, axis;
    draw_floor(fb, v, width, height);
    for (i = 0; i < w->count; i++) {
        const float *p = w->pos + i * 3;
        float s = w->look[i * 2 + 1], lean = (p[1] - ENGINE_FLOOR) * 0.22f, x = p[0] + lean;
        Point a = project(v, x - s, ENGINE_FLOOR, p[2] - s, width, height);
        Point b = project(v, x + s, ENGINE_FLOOR, p[2] - s, width, height);
        Point c = project(v, x + s, ENGINE_FLOOR, p[2] + s, width, height);
        Point d = project(v, x - s, ENGINE_FLOOR, p[2] + s, width, height);
        fill(fb, width, height, a, b, c, 0, 1);
        fill(fb, width, height, a, c, d, 0, 1);
    }
    for (i = 0; i < w->count; i++) {
        static const float light[3][2] = {{0.62f, 0.36f}, {0.3f, 1.12f}, {0.74f, 0.5f}}; /* -, + side */
        const float *p = w->pos + i * 3;
        const float eye[3] = {v->eye.x, v->eye.y, v->eye.z};
        float heat = w->look[i * 2], s = w->look[i * 2 + 1];
        float dx = p[0] - eye[0], dy = p[1] - eye[1], dz = p[2] - eye[2];
        float away = (sqrtf(dx * dx + dy * dy + dz * dz) - v->reach + 2.0f) / 11.0f;
        Vec3 base = mix(v->paint.cube, v->paint.glow, heat);
        away = away < 0.0f ? 0.0f : away > 0.6f ? 0.6f : away;
        for (axis = 0; axis < 3; axis++) {
            /* Only the side of each axis that faces the eye can be seen. */
            int side = eye[axis] > p[axis], u = (axis + 1) % 3, t = (axis + 2) % 3, k;
            Point q[4];
            float lit = light[axis][side];
            uint32_t color = pack(mix(scaled(base, lit + (1.0f - lit) * heat * 0.6f), v->paint.sky, away));
            for (k = 0; k < 4; k++) {
                float at[3];
                at[axis] = p[axis] + (side ? s : -s);
                at[u] = p[u] + ((k == 1 || k == 2) ? s : -s);
                at[t] = p[t] + (k >= 2 ? s : -s);
                q[k] = project(v, at[0], at[1], at[2], width, height);
            }
            if (q[0].z < 0.5f)
                continue;
            drawn += fill(fb, width, height, q[0], q[1], q[2], color, 0);
            drawn += fill(fb, width, height, q[0], q[2], q[3], color, 0);
        }
    }
    return drawn;
}
#endif

typedef int engine_render_unit; /* ISO C needs something here in the web build */
