/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Pure-C99 Z-buffered 3D software rasterizer + original 8x8 bitmap font.
*/
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"

#define PI_F 3.14159265f

static uint32_t pack_argb(int r, int g, int b)
{
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static uint32_t pack_rgb_f(float r, float g, float b)
{
    return pack_argb((int)(r * 255.0f + 0.5f), (int)(g * 255.0f + 0.5f), (int)(b * 255.0f + 0.5f));
}

void fb_init(Framebuffer *fb, int w, int h)
{
    memset(fb, 0, sizeof *fb);
    fb->w = w;
    fb->h = h;
    fb->pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    fb->zcap = w * h;
    fb->zbuf = (float *)malloc((size_t)fb->zcap * sizeof(float));
}

void fb_free(Framebuffer *fb)
{
    free(fb->pixels);
    free(fb->zbuf);
    memset(fb, 0, sizeof *fb);
}

void fb_fill_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col)
{
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > fb->w ? fb->w : x + w;
    int y1 = y + h > fb->h ? fb->h : y + h;
    int py, px;
    for (py = y0; py < y1; py++) {
        uint32_t *row = fb->pixels + py * fb->w;
        for (px = x0; px < x1; px++)
            row[px] = col;
    }
}

void fb_stroke_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col)
{
    fb_fill_rect(fb, x, y, w, 1, col);
    fb_fill_rect(fb, x, y + h - 1, w, 1, col);
    fb_fill_rect(fb, x, y, 1, h, col);
    fb_fill_rect(fb, x + w - 1, y, 1, h, col);
}

/* Original 8x8 monochrome bitmap font for ASCII 32..126 (row-major, bit 7 = leftmost). */
static const uint8_t FONT_8X8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x18,0x18,0x18,0x18,0x18,0x00,0x18,0x00}, /* '!' */
    {0x66,0x66,0x24,0x00,0x00,0x00,0x00,0x00}, /* '"' */
    {0x36,0x7F,0x36,0x36,0x7F,0x36,0x00,0x00}, /* '#' */
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, /* '$' */
    {0x62,0x64,0x08,0x10,0x26,0x46,0x00,0x00}, /* '%' */
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, /* '&' */
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, /* '\'' */
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* '(' */
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* ')' */
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* '*' */
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* ',' */
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* '.' */
    {0x02,0x04,0x08,0x10,0x20,0x40,0x00,0x00}, /* '/' */
    {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}, /* '0' */
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, /* '1' */
    {0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}, /* '2' */
    {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}, /* '3' */
    {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}, /* '4' */
    {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}, /* '5' */
    {0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}, /* '6' */
    {0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}, /* '7' */
    {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, /* '8' */
    {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}, /* '9' */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00}, /* ':' */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x30,0x00}, /* ';' */
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, /* '<' */
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, /* '=' */
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, /* '>' */
    {0x3C,0x66,0x06,0x1C,0x18,0x00,0x18,0x00}, /* '?' */
    {0x3C,0x66,0x6E,0x6E,0x60,0x62,0x3C,0x00}, /* '@' */
    {0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}, /* 'A' */
    {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, /* 'B' */
    {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}, /* 'C' */
    {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, /* 'D' */
    {0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00}, /* 'E' */
    {0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00}, /* 'F' */
    {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}, /* 'G' */
    {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, /* 'H' */
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'I' */
    {0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}, /* 'J' */
    {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}, /* 'K' */
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}, /* 'L' */
    {0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00}, /* 'M' */
    {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}, /* 'N' */
    {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 'O' */
    {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}, /* 'P' */
    {0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}, /* 'Q' */
    {0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}, /* 'R' */
    {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}, /* 'S' */
    {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* 'T' */
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 'U' */
    {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 'V' */
    {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}, /* 'W' */
    {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}, /* 'X' */
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}, /* 'Y' */
    {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}, /* 'Z' */
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* '[' */
    {0x40,0x20,0x10,0x08,0x04,0x02,0x00,0x00}, /* '\\' */
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* ']' */
    {0x18,0x3C,0x66,0x00,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00}, /* '_' */
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, /* '`' */
    {0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00}, /* 'a' */
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}, /* 'b' */
    {0x00,0x00,0x3C,0x60,0x60,0x60,0x3C,0x00}, /* 'c' */
    {0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}, /* 'd' */
    {0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00}, /* 'e' */
    {0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}, /* 'f' */
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C}, /* 'g' */
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00}, /* 'h' */
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, /* 'i' */
    {0x0C,0x00,0x1C,0x0C,0x0C,0x0C,0x6C,0x38}, /* 'j' */
    {0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00}, /* 'k' */
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'l' */
    {0x00,0x00,0x66,0x7F,0x7F,0x6B,0x63,0x00}, /* 'm' */
    {0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}, /* 'n' */
    {0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00}, /* 'o' */
    {0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0x60}, /* 'p' */
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x06}, /* 'q' */
    {0x00,0x00,0x7C,0x66,0x60,0x60,0x60,0x00}, /* 'r' */
    {0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00}, /* 's' */
    {0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00}, /* 't' */
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00}, /* 'u' */
    {0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 'v' */
    {0x00,0x00,0x63,0x6B,0x7F,0x3E,0x36,0x00}, /* 'w' */
    {0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00}, /* 'x' */
    {0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C}, /* 'y' */
    {0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00}, /* 'z' */
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, /* '{' */
    {0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* '|' */
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, /* '}' */
    {0x32,0x4C,0x00,0x00,0x00,0x00,0x00,0x00}  /* '~' */
};

void fb_draw_char(Framebuffer *fb, int x, int y, char c, uint32_t col, int scale)
{
    int idx = (unsigned char)c - 32;
    int r, b, sy, sx;
    if (idx < 0 || idx >= 95 || scale <= 0) return;
    for (r = 0; r < 8; r++) {
        uint8_t row = FONT_8X8[idx][r];
        if (!row) continue;
        for (b = 0; b < 8; b++) {
            if (!(row & (0x80u >> b))) continue;
            for (sy = 0; sy < scale; sy++) {
                int py = y + r * scale + sy;
                if (py < 0 || py >= fb->h) continue;
                for (sx = 0; sx < scale; sx++) {
                    int px = x + b * scale + sx;
                    if (px >= 0 && px < fb->w)
                        fb->pixels[py * fb->w + px] = col;
                }
            }
        }
    }
}

void fb_draw_text(Framebuffer *fb, int x, int y, const char *s, uint32_t col, int scale)
{
    int cx = x;
    for (; *s; s++) {
        fb_draw_char(fb, cx, y, *s, col, scale);
        cx += ENGINE_FONT_W * scale;
    }
}

void fb_draw_text_clipped(Framebuffer *fb, int x, int y, const char *s, size_t n, uint32_t col, int max_x)
{
    size_t i;
    int cx = x;
    for (i = 0; i < n && cx + ENGINE_FONT_W <= max_x; i++) {
        fb_draw_char(fb, cx, y, s[i], col, 1);
        cx += ENGINE_FONT_W;
    }
}

/* ---- 3D Vector math & projection ---- */

static Vec3 v3_sub(Vec3 a, Vec3 b) { return (Vec3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static Vec3 v3_add(Vec3 a, Vec3 b) { return (Vec3){a.x + b.x, a.y + b.y, a.z + b.z}; }
static float v3_dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static Vec3 v3_cross(Vec3 a, Vec3 b)
{
    return (Vec3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static Vec3 v3_norm(Vec3 v)
{
    float l = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
    return l > 1e-6f ? (Vec3){v.x / l, v.y / l, v.z / l} : (Vec3){0, 1, 0};
}

typedef struct ViewBasis {
    Vec3 eye, right, up, fwd;
    float focal;
    int vp_w, vp_h;
} ViewBasis;

static ViewBasis make_view(const Camera *cam, int vp_w, int vp_h)
{
    ViewBasis v;
    float cy = cosf(cam->yaw), sy = sinf(cam->yaw);
    float cp = cosf(cam->pitch), sp = sinf(cam->pitch);
    v.eye.x = cam->target.x + cam->distance * cp * sy;
    v.eye.y = cam->target.y + cam->distance * sp;
    v.eye.z = cam->target.z + cam->distance * cp * cy;
    v.fwd = v3_norm(v3_sub(cam->target, v.eye));
    v.right = v3_norm(v3_cross(v.fwd, (Vec3){0, 1, 0}));
    v.up = v3_cross(v.right, v.fwd);
    v.vp_w = vp_w;
    v.vp_h = vp_h;
    v.focal = (float)vp_h * 0.92f;
    return v;
}

static Vec3 world_to_view(const ViewBasis *v, Vec3 p)
{
    Vec3 d = v3_sub(p, v->eye);
    return (Vec3){v3_dot(d, v->right), v3_dot(d, v->up), v3_dot(d, v->fwd)};
}

static Vec3 view_to_screen(const ViewBasis *v, Vec3 p)
{
    float invz = 1.0f / p.z;
    return (Vec3){
        (float)v->vp_w * 0.5f + p.x * v->focal * invz,
        (float)v->vp_h * 0.5f - p.y * v->focal * invz,
        p.z
    };
}

static Vec3 transform_vertex(const SceneEntity *e, Vec3 p)
{
    float cx = cosf(e->rot.x), sx = sinf(e->rot.x);
    float cy = cosf(e->rot.y), sy = sinf(e->rot.y);
    float cz = cosf(e->rot.z), sz = sinf(e->rot.z);
    float x = p.x * e->scale.x, y = p.y * e->scale.y, z = p.z * e->scale.z;
    float y1 = y * cx - z * sx, z1 = y * sx + z * cx;
    float x2 = x * cy + z1 * sy, z2 = -x * sy + z1 * cy;
    float x3 = x2 * cz - y1 * sz, y3 = x2 * sz + y1 * cz;
    return v3_add((Vec3){x3, y3, z2}, e->pos);
}

static void draw_line_3d(Framebuffer *fb, const ViewBasis *v, Vec3 wa, Vec3 wb, uint32_t col)
{
    Vec3 a = world_to_view(v, wa), b = world_to_view(v, wb);
    const float near_z = 0.2f;
    Vec3 sa, sb;
    float dx, dy, steps;
    int i, n;
    if (a.z < near_z && b.z < near_z) return;
    if (a.z < near_z) {
        float t = (near_z - a.z) / (b.z - a.z);
        a = (Vec3){a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, near_z};
    } else if (b.z < near_z) {
        float t = (near_z - b.z) / (a.z - b.z);
        b = (Vec3){b.x + (a.x - b.x) * t, b.y + (a.y - b.y) * t, near_z};
    }
    sa = view_to_screen(v, a);
    sb = view_to_screen(v, b);
    dx = sb.x - sa.x;
    dy = sb.y - sa.y;
    steps = fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy);
    if (steps < 1.0f) steps = 1.0f;
    if (steps > (float)(v->vp_w + v->vp_h)) steps = (float)(v->vp_w + v->vp_h);
    n = (int)steps;
    for (i = 0; i <= n; i++) {
        float t = (float)i / (float)n;
        int px = (int)(sa.x + dx * t);
        int py = (int)(sa.y + dy * t);
        float z = sa.z + (sb.z - sa.z) * t;
        if (px >= 0 && px < v->vp_w && py >= 0 && py < v->vp_h) {
            int idx = py * v->vp_w + px;
            if (z < fb->zbuf[idx]) {
                fb->zbuf[idx] = z;
                fb->pixels[py * fb->w + px] = col;
            }
        }
    }
}

static float edge_fn(Vec3 a, Vec3 b, float px, float py)
{
    return (px - a.x) * (b.y - a.y) - (py - a.y) * (b.x - a.x);
}

static uint32_t raster_tri(Framebuffer *fb, const ViewBasis *v, Vec3 w0, Vec3 w1, Vec3 w2, Vec3 base_col)
{
    Vec3 c0 = world_to_view(v, w0), c1 = world_to_view(v, w1), c2 = world_to_view(v, w2);
    Vec3 s0, s1, s2, wn, light;
    float area, ndotl, shade;
    int minx, miny, maxx, maxy, px, py;
    uint32_t col, lit = 0;
    if (c0.z < 0.2f || c1.z < 0.2f || c2.z < 0.2f) return 0;
    s0 = view_to_screen(v, c0);
    s1 = view_to_screen(v, c1);
    s2 = view_to_screen(v, c2);
    area = edge_fn(s0, s1, s2.x, s2.y);
    if (area <= 0.5f) return 0; /* backface culled */

    wn = v3_norm(v3_cross(v3_sub(w1, w0), v3_sub(w2, w0)));
    light = v3_norm((Vec3){0.55f, 0.85f, 0.45f});
    ndotl = v3_dot(wn, light);
    if (ndotl < 0.0f) ndotl = 0.0f;
    shade = 0.30f + 0.12f * (wn.y * 0.5f + 0.5f) + 0.65f * ndotl;
    col = pack_rgb_f(base_col.x * shade, base_col.y * shade, base_col.z * shade);

    minx = (int)floorf(fminf(s0.x, fminf(s1.x, s2.x)));
    miny = (int)floorf(fminf(s0.y, fminf(s1.y, s2.y)));
    maxx = (int)ceilf(fmaxf(s0.x, fmaxf(s1.x, s2.x)));
    maxy = (int)ceilf(fmaxf(s0.y, fmaxf(s1.y, s2.y)));
    if (minx < 0) minx = 0;
    if (miny < 0) miny = 0;
    if (maxx >= v->vp_w) maxx = v->vp_w - 1;
    if (maxy >= v->vp_h) maxy = v->vp_h - 1;

    for (py = miny; py <= maxy; py++) {
        for (px = minx; px <= maxx; px++) {
            float fx = (float)px + 0.5f, fy = (float)py + 0.5f;
            float e0 = edge_fn(s1, s2, fx, fy);
            float e1 = edge_fn(s2, s0, fx, fy);
            float e2 = edge_fn(s0, s1, fx, fy);
            if (e0 >= 0.0f && e1 >= 0.0f && e2 >= 0.0f) {
                float inva = 1.0f / area;
                float z = (e0 * s0.z + e1 * s1.z + e2 * s2.z) * inva;
                int idx = py * v->vp_w + px;
                if (z < fb->zbuf[idx]) {
                    fb->zbuf[idx] = z;
                    fb->pixels[py * fb->w + px] = col;
                    lit++;
                }
            }
        }
    }
    return lit;
}

static uint32_t draw_cube(Framebuffer *fb, const ViewBasis *v, const SceneEntity *e)
{
    static const Vec3 verts[8] = {
        {-0.5f,-0.5f,-0.5f}, { 0.5f,-0.5f,-0.5f}, { 0.5f, 0.5f,-0.5f}, {-0.5f, 0.5f,-0.5f},
        {-0.5f,-0.5f, 0.5f}, { 0.5f,-0.5f, 0.5f}, { 0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}
    };
    static const int tris[12][3] = {
        {4,5,6},{4,6,7}, {1,0,3},{1,3,2}, {0,4,7},{0,7,3},
        {5,1,2},{5,2,6}, {3,7,6},{3,6,2}, {0,1,5},{0,5,4}
    };
    Vec3 w[8];
    int i;
    uint32_t lit = 0;
    for (i = 0; i < 8; i++) w[i] = transform_vertex(e, verts[i]);
    for (i = 0; i < 12; i++)
        lit += raster_tri(fb, v, w[tris[i][0]], w[tris[i][1]], w[tris[i][2]], e->color);
    return lit;
}

static uint32_t draw_pyramid(Framebuffer *fb, const ViewBasis *v, const SceneEntity *e)
{
    static const Vec3 verts[5] = {
        {-0.55f,-0.5f,-0.55f}, { 0.55f,-0.5f,-0.55f},
        { 0.55f,-0.5f, 0.55f}, {-0.55f,-0.5f, 0.55f},
        { 0.0f,  0.65f, 0.0f}
    };
    static const int tris[6][3] = {
        {3,2,4}, {2,1,4}, {1,0,4}, {0,3,4}, {0,1,2}, {0,2,3}
    };
    Vec3 w[5];
    int i;
    uint32_t lit = 0;
    for (i = 0; i < 5; i++) w[i] = transform_vertex(e, verts[i]);
    for (i = 0; i < 6; i++)
        lit += raster_tri(fb, v, w[tris[i][0]], w[tris[i][1]], w[tris[i][2]], e->color);
    return lit;
}

static uint32_t draw_sphere(Framebuffer *fb, const ViewBasis *v, const SceneEntity *e)
{
    const int stacks = 6, slices = 10;
    int st, sl;
    uint32_t lit = 0;
    for (st = 0; st < stacks; st++) {
        float phi0 = -PI_F * 0.5f + PI_F * (float)st / (float)stacks;
        float phi1 = -PI_F * 0.5f + PI_F * (float)(st + 1) / (float)stacks;
        float y0 = 0.55f * sinf(phi0), r0 = 0.55f * cosf(phi0);
        float y1 = 0.55f * sinf(phi1), r1 = 0.55f * cosf(phi1);
        for (sl = 0; sl < slices; sl++) {
            float th0 = 2.0f * PI_F * (float)sl / (float)slices;
            float th1 = 2.0f * PI_F * (float)(sl + 1) / (float)slices;
            Vec3 p00 = transform_vertex(e, (Vec3){r0 * cosf(th0), y0, r0 * sinf(th0)});
            Vec3 p10 = transform_vertex(e, (Vec3){r0 * cosf(th1), y0, r0 * sinf(th1)});
            Vec3 p11 = transform_vertex(e, (Vec3){r1 * cosf(th1), y1, r1 * sinf(th1)});
            Vec3 p01 = transform_vertex(e, (Vec3){r1 * cosf(th0), y1, r1 * sinf(th0)});
            if (st > 0) lit += raster_tri(fb, v, p00, p01, p10, e->color);
            if (st + 1 < stacks) lit += raster_tri(fb, v, p10, p01, p11, e->color);
        }
    }
    return lit;
}

uint32_t render_scene(Framebuffer *fb, const Scene *scene, int vp_w, int vp_h)
{
    ViewBasis view = make_view(&scene->cam, vp_w, vp_h);
    int y, x, i;
    uint32_t lit = 0;
    /* Sky gradient + Z-buffer reset */
    for (y = 0; y < vp_h; y++) {
        float t = (float)y / (float)(vp_h > 1 ? vp_h - 1 : 1);
        float r = scene->sky_top.x + (scene->sky_bottom.x - scene->sky_top.x) * t;
        float g = scene->sky_top.y + (scene->sky_bottom.y - scene->sky_top.y) * t;
        float b = scene->sky_top.z + (scene->sky_bottom.z - scene->sky_top.z) * t;
        uint32_t sky = pack_rgb_f(r, g, b);
        uint32_t *row = fb->pixels + y * fb->w;
        float *zrow = fb->zbuf + y * vp_w;
        for (x = 0; x < vp_w; x++) {
            row[x] = sky;
            zrow[x] = 1e9f;
        }
    }
    /* Ground grid on y = 0 */
    for (i = -8; i <= 8; i++) {
        uint32_t gx = i == 0 ? 0xFF3E6A9Eu : 0xFF283548u;
        uint32_t gz = i == 0 ? 0xFF9E4444u : 0xFF283548u;
        draw_line_3d(fb, &view, (Vec3){(float)i, 0.0f, -8.0f}, (Vec3){(float)i, 0.0f, 8.0f}, gx);
        draw_line_3d(fb, &view, (Vec3){-8.0f, 0.0f, (float)i}, (Vec3){8.0f, 0.0f, (float)i}, gz);
    }
    /* Entities */
    for (i = 0; i < ENGINE_MAX_ENTITIES; i++) {
        const SceneEntity *e = &scene->items[i];
        if (!e->active) continue;
        if (e->kind == MESH_CUBE) lit += draw_cube(fb, &view, e);
        else if (e->kind == MESH_PYRAMID) lit += draw_pyramid(fb, &view, e);
        else lit += draw_sphere(fb, &view, e);
    }
    return lit;
}

void render_hud(Framebuffer *fb, const Scene *scene, const Host *host, const Editor *ed,
                int vp_w, int vp_h, double fps)
{
    char line[160];
    int ifps = (fps >= 0.0 && fps < 1000000.0) ? (int)(fps + 0.5) : 0;
    fb_fill_rect(fb, 10, 10, vp_w - 20, 40, 0xFF101622u);
    fb_stroke_rect(fb, 10, 10, vp_w - 20, 40, 0xFF2B3A52u);
    snprintf(line, sizeof line, "TORK 3D LIVE DEMO   FPS: %d   OBJECTS: %d   RELOADS: %d%s",
             ifps, scene->active_count, host->reload_count, scene->paused ? "  [PAUSED]" : "");
    fb_draw_text_clipped(fb, 20, 18, line, strlen(line), 0xFFE6EDF7u, vp_w - 20);
    snprintf(line, sizeof line, "Drag: Orbit | Wheel: Zoom | WASD/QE: Move | Space: Pause | F1: %s Editor",
             ed->visible ? "Hide" : "Show");
    fb_draw_text_clipped(fb, 20, 34, line, strlen(line), 0xFF8FA3BFu, vp_w - 20);

    if (host->error[0] != '\0' && !ed->visible) {
        fb_fill_rect(fb, 10, vp_h - 34, vp_w - 20, 24, 0xFF4A161Cu);
        fb_stroke_rect(fb, 10, vp_h - 34, vp_w - 20, 24, 0xFFD9534Fu);
        fb_draw_text_clipped(fb, 18, vp_h - 26, host->error, strlen(host->error), 0xFFFFD6D6u, vp_w - 18);
    }
}
