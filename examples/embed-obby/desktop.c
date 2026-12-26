/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Interactive SDL3 desktop shell + Z-buffered 3D blocky software renderer +
** shared live Tork script editor for embed-obby. Compiled only for native
** SDL3 builds (excluded when -DENGINE_HEADLESS or __EMSCRIPTEN__ is set).
*/
#if !defined(__EMSCRIPTEN__) && !defined(ENGINE_HEADLESS)

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "live_editor.h"
#include "sdl_editor.h"

/* Public host entry points exported by obby.c */
int obby_init(void);
int obby_reload(const char *src);
void obby_input(float mx, float mz, float cam_yaw, int jump);
void obby_respawn(void);
void obby_set_paused(int p);
int obby_is_paused(void);
int obby_reload_count(void);
const char *obby_error(void);
const char *obby_banner(void);
float obby_banner_alpha(void);
float *obby_buffer(void);
int obby_step(float dt);

#define BUF_HDR     24
#define PART_STRIDE 13

enum {
    ED_ACT_RESPAWN = ED_ACT_USER,
    ED_ACT_PAUSE
};

typedef struct V3 { float x, y, z; } V3;

static V3 v3_sub(V3 a, V3 b) { return (V3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static float v3_dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 v3_cross(V3 a, V3 b)
{
    return (V3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static V3 v3_norm(V3 v)
{
    float l = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
    return l > 1e-6f ? (V3){v.x / l, v.y / l, v.z / l} : (V3){0.0f, 1.0f, 0.0f};
}

static uint32_t pack_rgb(float r, float g, float b)
{
    int ri = (int)(r * 255.0f + 0.5f);
    int gi = (int)(g * 255.0f + 0.5f);
    int bi = (int)(b * 255.0f + 0.5f);
    if (ri < 0) ri = 0; else if (ri > 255) ri = 255;
    if (gi < 0) gi = 0; else if (gi > 255) gi = 255;
    if (bi < 0) bi = 0; else if (bi > 255) bi = 255;
    return 0xFF000000u | ((uint32_t)ri << 16) | ((uint32_t)gi << 8) | (uint32_t)bi;
}

typedef struct View3D {
    V3 eye, right, up, fwd;
    float focal;
    int vp_w, vp_h;
} View3D;

typedef struct ClipVert {
    float cx, cy, cz;
    float wx, wz;
} ClipVert;

typedef struct ProjVert {
    float sx, sy, iz;
    float wx_iz, wz_iz;
} ProjVert;

static View3D make_view(V3 eye, V3 target, int vp_w, int vp_h)
{
    View3D v;
    v.eye = eye;
    v.fwd = v3_norm(v3_sub(target, eye));
    v.right = v3_norm(v3_cross(v.fwd, (V3){0.0f, 1.0f, 0.0f}));
    v.up = v3_cross(v.right, v.fwd);
    v.focal = (float)vp_h * 0.92f;
    v.vp_w = vp_w;
    v.vp_h = vp_h;
    return v;
}

static ClipVert world_to_cam(const View3D *v, V3 w)
{
    V3 d = v3_sub(w, v->eye);
    ClipVert o;
    o.cx = v3_dot(d, v->right);
    o.cy = v3_dot(d, v->up);
    o.cz = v3_dot(d, v->fwd);
    o.wx = w.x;
    o.wz = w.z;
    return o;
}

static ProjVert project_vert(const View3D *v, ClipVert c)
{
    ProjVert p;
    p.iz = 1.0f / c.cz;
    p.sx = (float)v->vp_w * 0.5f + c.cx * p.iz * v->focal;
    p.sy = (float)v->vp_h * 0.5f - c.cy * p.iz * v->focal;
    p.wx_iz = c.wx * p.iz;
    p.wz_iz = c.wz * p.iz;
    return p;
}

static float edge_fn(float ax, float ay, float bx, float by, float cx, float cy)
{
    return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

static void raster_tri(Framebuffer *fb, int vp_w, int vp_h,
                       ProjVert a, ProjVert b, ProjVert c,
                       float cr, float cg, float cb, int studs)
{
    float area = edge_fn(a.sx, a.sy, b.sx, b.sy, c.sx, c.sy);
    int min_x, max_x, min_y, max_y, py, px;
    uint32_t flat_col = pack_rgb(cr, cg, cb);
    if (fabsf(area) < 0.25f) return;
    if (area < 0.0f) {
        ProjVert tmp = b; b = c; c = tmp;
        area = -area;
    }

    min_x = (int)floorf(fminf(a.sx, fminf(b.sx, c.sx)));
    max_x = (int)ceilf(fmaxf(a.sx, fmaxf(b.sx, c.sx)));
    min_y = (int)floorf(fminf(a.sy, fminf(b.sy, c.sy)));
    max_y = (int)ceilf(fmaxf(a.sy, fmaxf(b.sy, c.sy)));
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= vp_w) max_x = vp_w - 1;
    if (max_y >= vp_h) max_y = vp_h - 1;

    for (py = min_y; py <= max_y; py++) {
        float y = (float)py + 0.5f;
        uint32_t *prow = fb->pixels + py * fb->w;
        float *zrow = fb->zbuf + py * fb->w;
        for (px = min_x; px <= max_x; px++) {
            float x = (float)px + 0.5f;
            float w0 = edge_fn(b.sx, b.sy, c.sx, c.sy, x, y);
            float w1 = edge_fn(c.sx, c.sy, a.sx, a.sy, x, y);
            float w2 = edge_fn(a.sx, a.sy, b.sx, b.sy, x, y);
            float iz;
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
            w0 /= area; w1 /= area; w2 /= area;
            iz = w0 * a.iz + w1 * b.iz + w2 * c.iz;
            if (iz <= zrow[px]) continue;
            zrow[px] = iz;
            if (studs) {
                float wx = (w0 * a.wx_iz + w1 * b.wx_iz + w2 * c.wx_iz) / iz;
                float wz = (w0 * a.wz_iz + w1 * b.wz_iz + w2 * c.wz_iz) / iz;
                float fx = wx - floorf(wx) - 0.5f;
                float fz = wz - floorf(wz) - 0.5f;
                float d2 = fx * fx + fz * fz;
                if (d2 < 0.055f) {
                    prow[px] = pack_rgb(cr * 1.12f + 0.05f, cg * 1.12f + 0.05f, cb * 1.12f + 0.05f);
                } else if (d2 < 0.088f) {
                    prow[px] = pack_rgb(cr * 0.84f, cg * 0.84f, cb * 0.84f);
                } else {
                    prow[px] = flat_col;
                }
            } else {
                prow[px] = flat_col;
            }
        }
    }
}

static void draw_tri_3d(Framebuffer *fb, const View3D *v, V3 wa, V3 wb, V3 wc,
                        float cr, float cg, float cb, int studs)
{
    const float near_z = 0.25f;
    ClipVert in[3], out[4];
    int nout = 0, i;
    in[0] = world_to_cam(v, wa);
    in[1] = world_to_cam(v, wb);
    in[2] = world_to_cam(v, wc);

    for (i = 0; i < 3; i++) {
        ClipVert cur = in[i], nxt = in[(i + 1) % 3];
        int cin = cur.cz >= near_z, nin = nxt.cz >= near_z;
        if (cin) out[nout++] = cur;
        if (cin != nin) {
            float t = (near_z - cur.cz) / (nxt.cz - cur.cz);
            ClipVert m;
            m.cx = cur.cx + (nxt.cx - cur.cx) * t;
            m.cy = cur.cy + (nxt.cy - cur.cy) * t;
            m.cz = near_z;
            m.wx = cur.wx + (nxt.wx - cur.wx) * t;
            m.wz = cur.wz + (nxt.wz - cur.wz) * t;
            out[nout++] = m;
        }
    }
    if (nout < 3) return;
    {
        ProjVert p0 = project_vert(v, out[0]);
        for (i = 1; i + 1 < nout; i++) {
            ProjVert p1 = project_vert(v, out[i]);
            ProjVert p2 = project_vert(v, out[i + 1]);
            raster_tri(fb, v->vp_w, v->vp_h, p0, p1, p2, cr, cg, cb, studs);
        }
    }
}

static void draw_box_3d(Framebuffer *fb, const View3D *v,
                        V3 pos, V3 size, float rot_y, float rot_x,
                        V3 col, int mat)
{
    static const V3 CUBE_V[8] = {
        {-0.5f,-0.5f,-0.5f}, { 0.5f,-0.5f,-0.5f}, { 0.5f, 0.5f,-0.5f}, {-0.5f, 0.5f,-0.5f},
        {-0.5f,-0.5f, 0.5f}, { 0.5f,-0.5f, 0.5f}, { 0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}
    };
    static const int FACES[6][4] = {
        {3, 2, 6, 7}, /* +Y top */
        {4, 5, 1, 0}, /* -Y bottom */
        {4, 7, 6, 5}, /* +Z */
        {1, 2, 3, 0}, /* -Z */
        {5, 6, 2, 1}, /* +X */
        {0, 3, 7, 4}  /* -X */
    };
    static const V3 NORMALS[6] = {
        {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}
    };
    V3 wv[8];
    V3 light = v3_norm((V3){0.45f, 0.82f, 0.36f});
    float cy = cosf(rot_y), sy = sinf(rot_y);
    float cx = cosf(rot_x), sx = sinf(rot_x);
    int i;

    for (i = 0; i < 8; i++) {
        float lx = CUBE_V[i].x * size.x;
        float ly = CUBE_V[i].y * size.y;
        float lz = CUBE_V[i].z * size.z;
        /* RotX then RotY */
        float ry1 = ly * cx - lz * sx;
        float rz1 = ly * sx + lz * cx;
        float rx2 = lx * cy + rz1 * sy;
        float rz2 = -lx * sy + rz1 * cy;
        wv[i] = (V3){pos.x + rx2, pos.y + ry1, pos.z + rz2};
    }

    for (i = 0; i < 6; i++) {
        V3 n = NORMALS[i];
        float ny1 = n.y * cx - n.z * sx;
        float nz1 = n.y * sx + n.z * cx;
        V3 wn = {n.x * cy + nz1 * sy, ny1, -n.x * sy + nz1 * cy};
        V3 center = {
            (wv[FACES[i][0]].x + wv[FACES[i][2]].x) * 0.5f,
            (wv[FACES[i][0]].y + wv[FACES[i][2]].y) * 0.5f,
            (wv[FACES[i][0]].z + wv[FACES[i][2]].z) * 0.5f
        };
        if (v3_dot(wn, v3_sub(v->eye, center)) <= -0.05f) continue;
        {
            float ndl = v3_dot(wn, light);
            float hemi = 0.5f + 0.5f * wn.y;
            float shade;
            int studs = (mat == 0 && i == 0);
            if (ndl < 0.0f) ndl = 0.0f;
            shade = (mat == 1) ? (0.95f + 0.20f * ndl) : (0.34f + 0.24f * hemi + 0.62f * ndl);
            draw_tri_3d(fb, v, wv[FACES[i][0]], wv[FACES[i][1]], wv[FACES[i][2]],
                        col.x * shade, col.y * shade, col.z * shade, studs);
            draw_tri_3d(fb, v, wv[FACES[i][0]], wv[FACES[i][2]], wv[FACES[i][3]],
                        col.x * shade, col.y * shade, col.z * shade, studs);
        }
    }
}

static void draw_character(Framebuffer *fb, const View3D *v,
                           float px, float py, float pz, float facing,
                           float walk_phase, int grounded, float shadow_y)
{
    float swing = grounded ? sinf(walk_phase) * 0.55f : 0.35f;
    float arm_swing = grounded ? -sinf(walk_phase) * 0.50f : -0.80f;
    float cf = cosf(facing), sf = sinf(facing);

    #define PART(lx, ly, lz, rx, sx, sy, sz, r, g, b, mat) do { \
        V3 wp = {px + (lx) * cf + (lz) * sf, py + (ly), pz - (lx) * sf + (lz) * cf}; \
        draw_box_3d(fb, v, wp, (V3){sx, sy, sz}, facing, (rx), (V3){r, g, b}, (mat)); \
    } while (0)

    if (shadow_y > -500.0f) {
        float h = py - shadow_y;
        float s = 0.85f / (1.0f + (h > 0.0f ? h : 0.0f) * 0.14f);
        draw_box_3d(fb, v, (V3){px, shadow_y + 0.02f, pz}, (V3){s, 0.03f, s},
                    facing, 0.0f, (V3){0.08f, 0.10f, 0.14f}, 2);
    }

    PART(-0.18f, 0.36f, 0.0f,  swing,     0.30f, 0.72f, 0.32f, 0.16f, 0.22f, 0.34f, 2);
    PART( 0.18f, 0.36f, 0.0f, -swing,     0.30f, 0.72f, 0.32f, 0.16f, 0.22f, 0.34f, 2);
    PART( 0.00f, 1.02f, 0.0f,  0.0f,      0.72f, 0.66f, 0.38f, 0.91f, 0.37f, 0.14f, 2);
    PART(-0.50f, 1.02f, 0.0f,  arm_swing, 0.24f, 0.62f, 0.26f, 0.24f, 0.31f, 0.44f, 2);
    PART( 0.50f, 1.02f, 0.0f, -arm_swing, 0.24f, 0.62f, 0.26f, 0.24f, 0.31f, 0.44f, 2);
    PART( 0.00f, 1.58f, 0.0f,  0.0f,      0.46f, 0.44f, 0.46f, 0.98f, 0.84f, 0.56f, 2);
    PART( 0.00f, 1.60f, 0.22f, 0.0f,      0.36f, 0.13f, 0.06f, 0.11f, 0.15f, 0.24f, 1);

    #undef PART
}

static void render_obby(Framebuffer *fb, int vp_w, int vp_h, const Editor *ed,
                        V3 cam_target, float cam_yaw, float cam_pitch, float cam_dist,
                        double fps)
{
    const float *F = obby_buffer();
    float px = F[0], py = F[1], pz = F[2];
    float facing = F[3], walk_phase = F[4];
    int grounded = F[5] > 0.5f;
    float shadow_y = F[6];
    int checkpoint = (int)F[10], coins = (int)F[11], deaths = (int)F[12];
    int finished = F[13] > 0.5f;
    float sim_time = F[14], finish_time = F[23];
    V3 sky_top = {F[15], F[16], F[17]};
    V3 sky_bot = {F[18], F[19], F[20]};
    int part_count = (int)F[22];
    float cp = cosf(cam_pitch), sp = sinf(cam_pitch);
    V3 eye = {
        cam_target.x + sinf(cam_yaw) * cam_dist * cp,
        cam_target.y + cam_dist * sp,
        cam_target.z + cosf(cam_yaw) * cam_dist * cp
    };
    View3D view = make_view(eye, cam_target, vp_w, vp_h);
    int y, x, i;
    char hud[128];

    /* Sky gradient + clear z-buffer */
    for (y = 0; y < vp_h; y++) {
        float t = (float)y / (float)(vp_h > 1 ? vp_h - 1 : 1);
        uint32_t col = pack_rgb(sky_top.x + (sky_bot.x - sky_top.x) * t,
                                sky_top.y + (sky_bot.y - sky_top.y) * t,
                                sky_top.z + (sky_bot.z - sky_top.z) * t);
        uint32_t *prow = fb->pixels + y * fb->w;
        float *zrow = fb->zbuf + y * fb->w;
        for (x = 0; x < vp_w; x++) {
            prow[x] = col;
            zrow[x] = 0.0f;
        }
    }

    /* Draw workspace parts */
    for (i = 0; i < part_count; i++) {
        int o = BUF_HDR + i * PART_STRIDE;
        float dy = ((int)F[o + 11] == 2) ? sinf(sim_time * 3.5f + (float)i) * 0.18f : 0.0f;
        draw_box_3d(fb, &view,
                    (V3){F[o], F[o + 1] + dy, F[o + 2]},
                    (V3){F[o + 3], F[o + 4], F[o + 5]},
                    F[o + 9], 0.0f,
                    (V3){F[o + 6], F[o + 7], F[o + 8]},
                    (int)F[o + 10]);
    }

    /* Draw articulated blocky character */
    draw_character(fb, &view, px, py, pz, facing, walk_phase, grounded, shadow_y);

    if (ed->visible && vp_w < fb->w)
        fb_fill_rect(fb, vp_w, 0, fb->w - vp_w, fb->h, 0xFF141A24u);

    /* Top HUD bar */
    {
        float disp_time = (finished && finish_time > 0.0f) ? finish_time : sim_time;
        fb_blend_rect(fb, 10, 10, 370, 26, 0xFF10141Eu, 210);
        fb_stroke_rect(fb, 10, 10, 370, 26, 0xFF334056u);
        snprintf(hud, sizeof hud, "CP %d  COINS %d  TIME %.1fs  FALLS %d",
                 checkpoint, coins, disp_time, deaths);
        fb_draw_text(fb, 18, 19, hud, 0xFFF4F1ECu, 1);

        fb_blend_rect(fb, vp_w - 196, 10, 186, 26, 0xFF10141Eu, 210);
        fb_stroke_rect(fb, vp_w - 196, 10, 186, 26, 0xFF334056u);
        snprintf(hud, sizeof hud, "%.0f FPS  %d parts  #%d", fps, part_count, obby_reload_count());
        fb_draw_text(fb, vp_w - 188, 19, hud, 0xFF9BA4B8u, 1);
    }

    /* Floating announcement banner */
    if (obby_banner_alpha() > 0.05f) {
        const char *msg = obby_banner();
        int bw = (int)strlen(msg) * EX_FONT_W + 24;
        int bx = (vp_w - bw) / 2;
        fb_blend_rect(fb, bx, 48, bw, 24, 0xFF141824u, 225);
        fb_stroke_rect(fb, bx, 48, bw, 24, 0xFFE85E24u);
        fb_draw_text(fb, bx + 12, 56, msg, 0xFFFFFFFFu, 1);
    }

    /* Course Complete overlay */
    if (finished) {
        int cx = vp_w / 2 - 145, cy = vp_h / 2 - 52;
        fb_blend_rect(fb, cx, cy, 290, 104, 0xFF10141Eu, 235);
        fb_stroke_rect(fb, cx, cy, 290, 104, 0xFFFFD44Du);
        fb_draw_text(fb, cx + 48, cy + 18, "OBBY CLEARED!", 0xFFFFD44Du, 2);
        snprintf(hud, sizeof hud, "Time %.1fs  Coins %d  Falls %d",
                 finish_time > 0.0f ? finish_time : sim_time, coins, deaths);
        fb_draw_text(fb, cx + 24, cy + 52, hud, 0xFFEAF2FAu, 1);
        fb_draw_text(fb, cx + 46, cy + 74, "Press R or Reset to replay", 0xFF9BA4B8u, 1);
    }

    /* Bottom hint bar */
    fb_blend_rect(fb, 10, vp_h - 26, vp_w - 20, 18, 0xFF10141Eu, 200);
    fb_draw_text_clipped(fb, 18, vp_h - 21,
                         "WASD: Move  Space: Jump/2xJump  Drag/QE: Orbit  R: Respawn  F1: Editor  Cmd/Ctrl+R: Reload",
                         90, 0xFFB8C4D8u, vp_w - 16);
}

static void do_reload(Editor *ed)
{
    if (obby_reload(ed->buf)) {
        char msg[128];
        snprintf(msg, sizeof msg, "Reloaded #%d (%.0f parts)", obby_reload_count(), obby_buffer()[22]);
        editor_set_status(ed, 0, msg);
    } else {
        editor_set_status(ed, 1, obby_error());
    }
}

static void handle_action(int act, Editor *ed, const char *path, time_t *last_mtime)
{
    if (act == ED_ACT_RUN) {
        do_reload(ed);
    } else if (act == ED_ACT_SAVE) {
        if (ex_write_file(path, ed->buf, ed->len)) {
            ed->dirty = 0;
            *last_mtime = ex_file_mtime(path);
            do_reload(ed);
        } else {
            editor_set_status(ed, 1, "Failed to write script file");
        }
    } else if (act == ED_ACT_RESPAWN) {
        obby_respawn();
    } else if (act == ED_ACT_PAUSE) {
        obby_set_paused(!obby_is_paused());
    } else if (act == ED_ACT_RESET) {
        size_t len = 0;
        char *src = ex_read_file(path, &len);
        if (src) {
            editor_set_text(ed, src, len);
            free(src);
            *last_mtime = ex_file_mtime(path);
            do_reload(ed);
        }
    }
}

int obby_run_interactive(const char *path)
{
    static const EditorButtonSpec buttons[5] = {
        {"Run ^R", 64, ED_ACT_RUN},
        {"Save ^S", 70, ED_ACT_SAVE},
        {"Respawn", 68, ED_ACT_RESPAWN},
        {"Pause", 54, ED_ACT_PAUSE},
        {"Reset", 54, ED_ACT_RESET}
    };
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    Editor ed;
    Framebuffer fb;
    size_t len = 0;
    char *src = ex_read_file(path, &len);
    time_t last_mtime = ex_file_mtime(path);
    int running = 1, dragging = 0, jump_queued = 0;
    float cam_yaw = 0.0f, cam_pitch = 0.42f, cam_dist = 11.5f;
    V3 cam_target = {0.0f, 2.0f, 0.0f};
    uint64_t last_ns, freq_check_ns;
    double fps = 60.0;

    if (!src) {
        fprintf(stderr, "embed-obby: cannot read %s\n", path);
        return 1;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        free(src);
        return 1;
    }
    win = SDL_CreateWindow("Tork · Obby (Live Editor)", EX_WIN_W, EX_WIN_H, 0);
    ren = win ? SDL_CreateRenderer(win, NULL) : NULL;
    tex = ren ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                  EX_WIN_W, EX_WIN_H) : NULL;
    if (!win || !ren || !tex) {
        fprintf(stderr, "SDL window/renderer failed: %s\n", SDL_GetError());
        free(src);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(ren, 1);
    SDL_StartTextInput(win);

    obby_init();
    editor_init(&ed);
    editor_set_buttons(&ed, buttons, 5);
    editor_set_text(&ed, src, len);
    free(src);
    do_reload(&ed);
    fb_init(&fb, EX_WIN_W, EX_WIN_H);

    last_ns = freq_check_ns = SDL_GetTicksNS();
    while (running) {
        SDL_Event ev;
        uint64_t now_ns = SDL_GetTicksNS();
        double dt = (double)(now_ns - last_ns) * 1e-9;
        int vp_w = ed.visible ? (EX_WIN_W - EX_EDITOR_W) : EX_WIN_W;
        last_ns = now_ns;
        if (dt > 0.05) dt = 0.05;
        if (dt > 1e-5) fps = fps * 0.92 + (1.0 / dt) * 0.08;
        ed.blink += dt;

        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = 0;
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_LEFT) {
                int mx = (int)ev.button.x, my = (int)ev.button.y;
                if (ed.visible && mx >= vp_w) {
                    int shift = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                    int act = editor_click(&ed, mx, my, vp_w, 0, EX_EDITOR_W, EX_WIN_H, shift);
                    if (act != ED_ACT_NONE) handle_action(act, &ed, path, &last_mtime);
                } else {
                    ed.focused = 0;
                    editor_release(&ed);
                    dragging = 1;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT) {
                dragging = 0;
                editor_release(&ed);
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                if (dragging) {
                    cam_yaw -= ev.motion.xrel * 0.0075f;
                    cam_pitch += ev.motion.yrel * 0.006f;
                    if (cam_pitch < 0.14f) cam_pitch = 0.14f;
                    if (cam_pitch > 1.18f) cam_pitch = 1.18f;
                } else if (ed.dragging_sel || ed.dragging_vbar || ed.dragging_hbar) {
                    editor_drag(&ed, (int)ev.motion.x, (int)ev.motion.y, vp_w, 0, EX_EDITOR_W, EX_WIN_H);
                }
            } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                float mx = 0, my = 0;
                SDL_GetMouseState(&mx, &my);
                if (ed.visible && (int)mx >= vp_w) {
                    int shift = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                    int dy = ev.wheel.y != 0 ? (ev.wheel.y > 0 ? -3 : 3) : 0;
                    int dx = ev.wheel.x != 0 ? (ev.wheel.x > 0 ? 4 : -4) : 0;
                    if (shift && dy != 0 && dx == 0) { dx = dy * 2; dy = 0; }
                    editor_scroll(&ed, dy, dx);
                } else {
                    cam_dist -= ev.wheel.y * 0.8f;
                    if (cam_dist < 6.5f) cam_dist = 6.5f;
                    if (cam_dist > 22.0f) cam_dist = 22.0f;
                }
            } else if (ev.type == SDL_EVENT_TEXT_INPUT && ed.visible && ed.focused) {
                editor_insert_text(&ed, ev.text.text, strlen(ev.text.text));
            } else if (ev.type == SDL_EVENT_KEY_DOWN) {
                SDL_Keycode key = ev.key.key;
                SDL_Keymod mod = ev.key.mod;
                int cmd = (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
                if (key == SDLK_ESCAPE) {
                    running = 0;
                } else if (key == SDLK_F1) {
                    ed.visible = !ed.visible;
                    if (!ed.visible) ed.focused = 0;
                } else if (cmd && (key == SDLK_R || key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                    handle_action(ED_ACT_RUN, &ed, path, &last_mtime);
                } else if (cmd && key == SDLK_S) {
                    handle_action(ED_ACT_SAVE, &ed, path, &last_mtime);
                } else if (editor_handle_sdl_key(&ed, key, mod)) {
                    /* handled by shared live editor */
                } else if (key == SDLK_SPACE && !ev.key.repeat) {
                    jump_queued = 1;
                } else if (key == SDLK_R) {
                    if (obby_buffer()[13] > 0.5f) do_reload(&ed);
                    else obby_respawn();
                } else if (key == SDLK_P) {
                    obby_set_paused(!obby_is_paused());
                }
            }
        }

        /* Player movement & Q/E camera orbit when editor is not focused */
        {
            float mx = 0.0f, mz = 0.0f;
            if (!ed.focused) {
                const bool *ks = SDL_GetKeyboardState(NULL);
                if (ks[SDL_SCANCODE_A] || ks[SDL_SCANCODE_LEFT])  mx -= 1.0f;
                if (ks[SDL_SCANCODE_D] || ks[SDL_SCANCODE_RIGHT]) mx += 1.0f;
                if (ks[SDL_SCANCODE_W] || ks[SDL_SCANCODE_UP])    mz -= 1.0f;
                if (ks[SDL_SCANCODE_S] || ks[SDL_SCANCODE_DOWN])  mz += 1.0f;
                if (ks[SDL_SCANCODE_Q]) cam_yaw += (float)dt * 1.9f;
                if (ks[SDL_SCANCODE_E]) cam_yaw -= (float)dt * 1.9f;
            }
            obby_input(mx, mz, -cam_yaw, jump_queued);
            jump_queued = 0;
        }

        /* Auto hot-reload if obby.tork changed on disk */
        if (now_ns - freq_check_ns > 250000000ULL) {
            time_t mt = ex_file_mtime(path);
            freq_check_ns = now_ns;
            if (mt != 0 && mt != last_mtime) {
                char *nsrc = ex_read_file(path, &len);
                last_mtime = mt;
                if (nsrc) {
                    editor_set_text(&ed, nsrc, len);
                    free(nsrc);
                    do_reload(&ed);
                }
            }
        }

        if (!obby_step((float)dt) && obby_error()[0])
            editor_set_status(&ed, 1, obby_error());

        {
            const float *F = obby_buffer();
            float f = (float)dt * 9.5f;
            if (f > 1.0f) f = 1.0f;
            cam_target.x += (F[0] - cam_target.x) * f;
            cam_target.y += (F[1] + 1.5f - cam_target.y) * f;
            cam_target.z += (F[2] - cam_target.z) * f;
        }

        vp_w = ed.visible ? (EX_WIN_W - EX_EDITOR_W) : EX_WIN_W;
        render_obby(&fb, vp_w, EX_WIN_H, &ed, cam_target, cam_yaw, cam_pitch, cam_dist, fps);
        if (ed.visible)
            editor_render(&fb, &ed, vp_w, 0, EX_EDITOR_W, EX_WIN_H);

        SDL_UpdateTexture(tex, NULL, fb.pixels, fb.w * (int)sizeof(uint32_t));
        SDL_RenderTexture(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
    }

    fb_free(&fb);
    editor_free(&ed);
    SDL_StopTextInput(win);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}

#else
typedef int obby_desktop_unused_t;
#endif
