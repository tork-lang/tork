/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Interactive SDL3 desktop shell + 2D software renderer + shared live Tork
** script editor for embed-gear-swarm. Compiled only for native SDL3 builds
** (excluded when -DENGINE_HEADLESS or __EMSCRIPTEN__ is set).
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

/* Public host entry points exported by swarm.c */
int swarm_init(void);
int swarm_reload(const char *src, int keep_run);
void swarm_input(float mx, float my, float aim_x, float aim_y, int aim_active, int dash);
void swarm_set_paused(int paused);
int swarm_is_paused(void);
int swarm_reload_count(void);
const char *swarm_error(void);
const char *swarm_banner(void);
float swarm_banner_alpha(void);
float *swarm_buffer(void);
int swarm_step(float dt);

#define ARENA_W 440.0f
#define ARENA_H 270.0f
#define BUF_HDR 25

enum {
    ED_ACT_RESTART = ED_ACT_USER,
    ED_ACT_PAUSE
};

static void draw_gear(Framebuffer *fb, int cx, int cy, float outer_r, float inner_r,
                      int teeth, float angle, uint32_t fill_col, uint32_t rim_col)
{
    int xs[24], ys[24];
    int n = teeth * 2, i;
    if (n > 24) n = 24;
    for (i = 0; i < n; i++) {
        float a = angle + ((float)i / (float)n) * 6.2831853f;
        float r = (i & 1) ? inner_r : outer_r;
        xs[i] = cx + (int)lroundf(cosf(a) * r);
        ys[i] = cy + (int)lroundf(sinf(a) * r);
    }
    fb_fill_poly(fb, xs, ys, n, fill_col, 255);
    for (i = 0; i < n; i++) {
        int j = (i + 1) % n;
        fb_draw_line(fb, xs[i], ys[i], xs[j], ys[j], rim_col, 220);
    }
}

static void draw_poly_rot(Framebuffer *fb, int cx, int cy, float r, int sides,
                          float angle, uint32_t fill_col, uint32_t rim_col)
{
    int xs[16], ys[16], i;
    if (sides > 16) sides = 16;
    for (i = 0; i < sides; i++) {
        float a = angle + ((float)i / (float)sides) * 6.2831853f;
        xs[i] = cx + (int)lroundf(cosf(a) * r);
        ys[i] = cy + (int)lroundf(sinf(a) * r);
    }
    fb_fill_poly(fb, xs, ys, sides, fill_col, 255);
    if (rim_col) {
        for (i = 0; i < sides; i++) {
            int j = (i + 1) % sides;
            fb_draw_line(fb, xs[i], ys[i], xs[j], ys[j], rim_col, 220);
        }
    }
}

static void render_swarm(Framebuffer *fb, int vp_w, int vp_h, const Editor *ed,
                         float cam_x, float cam_y, float scale, double fps)
{
    const float *F = swarm_buffer();
    float px = F[0], py = F[1], aim_x = F[2], aim_y = F[3];
    float hp = F[4], max_hp = F[5], xp = F[6], next_xp = F[7];
    int level = (int)F[8], score = (int)F[9], kills = (int)F[10], wave = (int)F[11];
    float sim_time = F[12], shake = F[13], dash_cd = F[15], invuln = F[16];
    int game_over = (int)F[17];
    float pspin = F[19];
    int nE = (int)F[20], nB = (int)F[21], nO = (int)F[22], nG = (int)F[23], nP = (int)F[24];
    int offE = BUF_HDR;
    int offB = offE + nE * 8;
    int offO = offB + nB * 7;
    int offG = offO + nO * 4;
    int offP = offG + nG * 4;
    float ox = (float)vp_w * 0.5f + (shake > 0.2f ? sinf(sim_time * 90.0f) * shake * 0.5f : 0.0f);
    float oy = (float)vp_h * 0.5f + (shake > 0.2f ? cosf(sim_time * 75.0f) * shake * 0.5f : 0.0f);
    int i, gx, gy;
    char hud[128];

    #define WX(x) ((int)lroundf(ox + ((x) - cam_x) * scale))
    #define WY(y) ((int)lroundf(oy + ((y) - cam_y) * scale))

    /* Arena background */
    fb_fill_rect(fb, 0, 0, vp_w, vp_h, 0xFF0E121Bu);

    /* Subtle engineering grid */
    for (gx = -(int)ARENA_W; gx <= (int)ARENA_W; gx += 44) {
        int sx = WX((float)gx);
        int sy0 = WY(-ARENA_H), sy1 = WY(ARENA_H);
        if (sx >= 0 && sx < vp_w) fb_draw_line(fb, sx, sy0, sx, sy1, 0xFF1D2638u, 180);
    }
    for (gy = -(int)ARENA_H; gy <= (int)ARENA_H; gy += 45) {
        int sy = WY((float)gy);
        int sx0 = WX(-ARENA_W), sx1 = WX(ARENA_W);
        if (sy >= 0 && sy < vp_h) {
            if (sx0 < 0) sx0 = 0;
            if (sx1 >= vp_w) sx1 = vp_w - 1;
            if (sx1 > sx0) fb_draw_line(fb, sx0, sy, sx1, sy, 0xFF1D2638u, 180);
        }
    }

    /* Arena perimeter wall */
    {
        int ax0 = WX(-ARENA_W), ay0 = WY(-ARENA_H);
        int ax1 = WX(ARENA_W), ay1 = WY(ARENA_H);
        fb_stroke_rect(fb, ax0, ay0, ax1 - ax0, ay1 - ay0, 0xFFE85E24u);
        fb_stroke_rect(fb, ax0 + 1, ay0 + 1, ax1 - ax0 - 2, ay1 - ay0 - 2, 0xFF8A3A18u);
    }

    /* XP Gems */
    for (i = 0; i < nG; i++) {
        int gi = offG + i * 4;
        int sx = WX(F[gi]), sy = WY(F[gi + 1]);
        float r = (F[gi + 2] > 13.0f ? 6.0f : 4.5f) * scale;
        if (sx >= -12 && sx < vp_w + 12)
            draw_poly_rot(fb, sx, sy, r, 4, 0.785f + sim_time * 2.5f, 0xFF3DE3A6u, 0xFFB8FFE5u);
    }

    /* Particles & shockwaves */
    {
        static const uint32_t PCOLS[5] = {
            0xFFFF8842u, 0xFF47D9FFu, 0xFFC47BFFu, 0xFFFF4F5Eu, 0xFF52F29Bu
        };
        for (i = 0; i < nP; i++) {
            int pi = offP + i * 6;
            int sx = WX(F[pi]), sy = WY(F[pi + 1]);
            float sz = F[pi + 2] * scale, pa = F[pi + 3];
            uint32_t pcol = PCOLS[(int)F[pi + 4] % 5];
            int pkind = (int)F[pi + 5];
            int al = (int)(pa * 255.0f);
            if (sx < -60 || sx >= vp_w + 60) continue;
            if (pkind == 1)
                fb_stroke_circle(fb, sx, sy, (int)(sz * (1.25f - pa * 0.75f)), pcol, al);
            else
                fb_fill_circle(fb, sx, sy, (int)(sz * pa + 1.0f), pcol, al);
        }
    }

    /* Orbital blades */
    for (i = 0; i < nO; i++) {
        int oi = offO + i * 4;
        int sx = WX(F[oi]), sy = WY(F[oi + 1]);
        float r = F[oi + 2] * scale;
        if (sx >= -30 && sx < vp_w + 30)
            draw_gear(fb, sx, sy, r, r * 0.62f, 7, F[oi + 3], 0xFFFF8438u, 0xFFFFE0B8u);
    }

    /* Bolts */
    for (i = 0; i < nB; i++) {
        int bi = offB + i * 7;
        int sx = WX(F[bi]), sy = WY(F[bi + 1]);
        float br = F[bi + 4] * scale, bspin = F[bi + 5];
        int bstyle = (int)F[bi + 6];
        if (sx < -30 || sx >= vp_w + 30) continue;
        if (bstyle == 1) {
            float ang = atan2f(F[bi + 3], F[bi + 2]);
            int x0 = sx - (int)(cosf(ang) * br * 1.6f), y0 = sy - (int)(sinf(ang) * br * 1.6f);
            int x1 = sx + (int)(cosf(ang) * br * 1.6f), y1 = sy + (int)(sinf(ang) * br * 1.6f);
            fb_fill_circle(fb, sx, sy, (int)(br * 0.7f) + 1, 0xFF5BE2FFu, 220);
            fb_draw_line(fb, x0, y0, x1, y1, 0xFFFFFFFFu, 255);
        } else if (bstyle == 2) {
            draw_gear(fb, sx, sy, br * 1.15f, br * 0.5f, 6, bspin, 0xFFFF5FA2u, 0xFFFFD4EAu);
        } else {
            draw_gear(fb, sx, sy, br * 1.15f, br * 0.68f, 8, bspin, 0xFFFF7B29u, 0xFFFFE2BDu);
        }
    }

    /* Enemies */
    for (i = 0; i < nE; i++) {
        int ei = offE + i * 8;
        int sx = WX(F[ei]), sy = WY(F[ei + 1]);
        float er = F[ei + 4] * scale, ehp = F[ei + 5];
        int ekind = (int)F[ei + 6];
        int flash = F[ei + 7] > 0.02f;
        float eang = atan2f(F[ei + 3], F[ei + 2]);
        if (sx < -50 || sx >= vp_w + 50) continue;
        if (ekind == 0) {
            draw_poly_rot(fb, sx, sy, er * 1.1f, 3, eang, flash ? 0xFFFFFFFFu : 0xFFFF4F5Eu, 0xFFFFC0C6u);
        } else if (ekind == 1) {
            draw_poly_rot(fb, sx, sy, er * 1.15f, 4, eang, flash ? 0xFFFFFFFFu : 0xFF2CCFFFu, 0xFFCAF4FFu);
        } else if (ekind == 2) {
            draw_poly_rot(fb, sx, sy, er, 6, sim_time * 2.0f + (float)i, flash ? 0xFFFFFFFFu : 0xFFA85CFFu, 0xFFEAD2FFu);
        } else {
            draw_gear(fb, sx, sy, er * 1.12f, er * 0.88f, 8, sim_time * 1.2f, flash ? 0xFFFFFFFFu : 0xFFD92B4Bu, 0xFFFFD27Du);
            fb_fill_circle(fb, sx, sy, (int)(er * 0.45f), 0xFF1C0D16u, 255);
            fb_fill_rect(fb, sx - 24, sy - (int)er - 10, 48, 5, 0xFF281822u);
            fb_fill_rect(fb, sx - 24, sy - (int)er - 10, (int)(48.0f * ehp), 5, 0xFFFFB84Du);
        }
    }

    /* Player clockwork core */
    if (!game_over) {
        int sx = WX(px), sy = WY(py);
        int blink = invuln > 0.0f && ((int)(invuln * 18.0f) & 1) == 0;
        fb_stroke_circle(fb, sx, sy, (int)(21.0f * scale), dash_cd <= 0.0f ? 0xFF5BE2FFu : 0xFF3A4458u, 180);
        draw_gear(fb, sx, sy, 15.0f * scale, 10.5f * scale, 8, pspin,
                  blink ? 0xFFFFFFFFu : 0xFFE85E24u, 0xFFFFD9B8u);
        fb_fill_circle(fb, sx, sy, (int)(6.5f * scale), 0xFF121622u, 255);
        fb_fill_circle(fb, sx, sy, (int)(3.5f * scale), 0xFF5BE2FFu, 255);
        fb_draw_line(fb, sx, sy, sx + (int)(aim_x * 22.0f * scale), sy + (int)(aim_y * 22.0f * scale), 0xFFFFE0B8u, 210);
    }

    /* Clip any overdraw past viewport width (editor divider) */
    if (ed->visible && vp_w < fb->w)
        fb_fill_rect(fb, vp_w, 0, fb->w - vp_w, fb->h, 0xFF141A24u);

    /* Top HUD bars */
    fb_blend_rect(fb, 10, 10, 210, 38, 0xFF0D111Bu, 215);
    fb_stroke_rect(fb, 10, 10, 210, 38, 0xFF313B50u);
    fb_fill_rect(fb, 18, 17, 194, 9, 0xFF231820u);
    fb_fill_rect(fb, 18, 17, (int)(194.0f * (max_hp > 0.0f ? hp / max_hp : 0.0f)), 9, 0xFFE85E24u);
    fb_fill_rect(fb, 18, 31, 194, 6, 0xFF18262Eu);
    fb_fill_rect(fb, 18, 31, (int)(194.0f * (next_xp > 0.0f ? xp / next_xp : 0.0f)), 6, 0xFF3DE3A6u);
    snprintf(hud, sizeof hud, "HP %.0f/%.0f", hp, max_hp);
    fb_draw_text(fb, 22, 18, hud, 0xFFFFFFFFu, 1);

    fb_blend_rect(fb, vp_w - 270, 10, 260, 38, 0xFF0D111Bu, 215);
    fb_stroke_rect(fb, vp_w - 270, 10, 260, 38, 0xFF313B50u);
    snprintf(hud, sizeof hud, "W%d LV%d  SCR %d", wave, level, score);
    fb_draw_text(fb, vp_w - 260, 17, hud, 0xFFF4F1ECu, 1);
    snprintf(hud, sizeof hud, "KILLS %d  %.0f FPS  #%d", kills, fps, swarm_reload_count());
    fb_draw_text(fb, vp_w - 260, 31, hud, 0xFF9BA4B8u, 1);

    /* Announcement banner */
    if (swarm_banner_alpha() > 0.05f) {
        const char *msg = swarm_banner();
        int bw = (int)strlen(msg) * EX_FONT_W + 24;
        int bx = (vp_w - bw) / 2;
        fb_blend_rect(fb, bx, 56, bw, 24, 0xFF141824u, 220);
        fb_stroke_rect(fb, bx, 56, bw, 24, 0xFFE85E24u);
        fb_draw_text(fb, bx + 12, 64, msg, 0xFFFFFFFFu, 1);
    }

    /* Game Over overlay */
    if (game_over) {
        int cx = vp_w / 2 - 140, cy = vp_h / 2 - 52;
        fb_blend_rect(fb, cx, cy, 280, 104, 0xFF0D111Bu, 235);
        fb_stroke_rect(fb, cx, cy, 280, 104, 0xFFE85E24u);
        fb_draw_text(fb, cx + 68, cy + 18, "RUN COMPLETE", 0xFFFFB07Au, 2);
        snprintf(hud, sizeof hud, "Wave %d  Score %d  Kills %d", wave, score, kills);
        fb_draw_text(fb, cx + 28, cy + 52, hud, 0xFFEAF2FAu, 1);
        fb_draw_text(fb, cx + 52, cy + 74, "Press R or Restart", 0xFF9BA4B8u, 1);
    }

    /* Bottom hint bar */
    fb_blend_rect(fb, 10, vp_h - 26, vp_w - 20, 18, 0xFF0D111Bu, 200);
    fb_draw_text_clipped(fb, 18, vp_h - 21,
                         "WASD: Move  Mouse: Aim  Space/Click: Dash  R: Restart  F1: Editor  Cmd/Ctrl+R: Hot-Reload",
                         89, 0xFFB8C4D8u, vp_w - 16);

    #undef WX
    #undef WY
}

static void do_reload(Editor *ed, int keep_run)
{
    if (swarm_reload(ed->buf, keep_run)) {
        char msg[128];
        snprintf(msg, sizeof msg, "%s #%d", keep_run ? "Hot-reloaded" : "Restarted", swarm_reload_count());
        editor_set_status(ed, 0, msg);
    } else {
        editor_set_status(ed, 1, swarm_error());
    }
}

static void handle_action(int act, Editor *ed, const char *path, time_t *last_mtime)
{
    if (act == ED_ACT_RUN) {
        do_reload(ed, 1);
    } else if (act == ED_ACT_SAVE) {
        if (ex_write_file(path, ed->buf, ed->len)) {
            ed->dirty = 0;
            *last_mtime = ex_file_mtime(path);
            do_reload(ed, 1);
        } else {
            editor_set_status(ed, 1, "Failed to write script file");
        }
    } else if (act == ED_ACT_RESTART) {
        do_reload(ed, 0);
    } else if (act == ED_ACT_PAUSE) {
        swarm_set_paused(!swarm_is_paused());
    } else if (act == ED_ACT_RESET) {
        size_t len = 0;
        char *src = ex_read_file(path, &len);
        if (src) {
            editor_set_text(ed, src, len);
            free(src);
            *last_mtime = ex_file_mtime(path);
            do_reload(ed, 0);
        }
    }
}

int swarm_run_interactive(const char *path)
{
    static const EditorButtonSpec buttons[5] = {
        {"Run ^R", 64, ED_ACT_RUN},
        {"Save ^S", 70, ED_ACT_SAVE},
        {"Restart", 68, ED_ACT_RESTART},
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
    int running = 1, dash_queued = 0, aim_active = 0;
    float cam_x = 0.0f, cam_y = 0.0f, aim_wx = 1.0f, aim_wy = 0.0f;
    uint64_t last_ns, freq_check_ns;
    double fps = 60.0;

    if (!src) {
        fprintf(stderr, "embed-gear-swarm: cannot read %s\n", path);
        return 1;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        free(src);
        return 1;
    }
    win = SDL_CreateWindow("Tork · Gear Swarm (Live Editor)", EX_WIN_W, EX_WIN_H, 0);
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

    swarm_init();
    editor_init(&ed);
    editor_set_buttons(&ed, buttons, 5);
    editor_set_text(&ed, src, len);
    free(src);
    do_reload(&ed, 0);
    fb_init(&fb, EX_WIN_W, EX_WIN_H);

    last_ns = freq_check_ns = SDL_GetTicksNS();
    while (running) {
        SDL_Event ev;
        uint64_t now_ns = SDL_GetTicksNS();
        double dt = (double)(now_ns - last_ns) * 1e-9;
        int vp_w = ed.visible ? (EX_WIN_W - EX_EDITOR_W) : EX_WIN_W;
        float scale = (float)vp_w / 720.0f;
        last_ns = now_ns;
        if (dt > 0.05) dt = 0.05;
        if (dt > 1e-5) fps = fps * 0.92 + (1.0 / dt) * 0.08;
        if (scale < 0.85f) scale = 0.85f;
        if (scale > 1.35f) scale = 1.35f;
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
                    dash_queued = 1;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT) {
                editor_release(&ed);
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                if (ed.dragging_sel || ed.dragging_vbar || ed.dragging_hbar) {
                    editor_drag(&ed, (int)ev.motion.x, (int)ev.motion.y, vp_w, 0, EX_EDITOR_W, EX_WIN_H);
                } else if (ev.motion.x < (float)vp_w) {
                    aim_wx = (ev.motion.x - (float)vp_w * 0.5f) / scale + cam_x;
                    aim_wy = (ev.motion.y - (float)EX_WIN_H * 0.5f) / scale + cam_y;
                    aim_active = 1;
                } else {
                    aim_active = 0;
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
                } else if (key == SDLK_SPACE) {
                    dash_queued = 1;
                } else if (key == SDLK_R) {
                    do_reload(&ed, 0);
                } else if (key == SDLK_P) {
                    swarm_set_paused(!swarm_is_paused());
                }
            }
        }

        /* Player movement when editor is not focused */
        {
            float mx = 0.0f, my = 0.0f;
            if (!ed.focused) {
                const bool *ks = SDL_GetKeyboardState(NULL);
                if (ks[SDL_SCANCODE_A] || ks[SDL_SCANCODE_LEFT])  mx -= 1.0f;
                if (ks[SDL_SCANCODE_D] || ks[SDL_SCANCODE_RIGHT]) mx += 1.0f;
                if (ks[SDL_SCANCODE_W] || ks[SDL_SCANCODE_UP])    my -= 1.0f;
                if (ks[SDL_SCANCODE_S] || ks[SDL_SCANCODE_DOWN])  my += 1.0f;
            }
            swarm_input(mx, my, aim_wx, aim_wy, aim_active, dash_queued);
            dash_queued = 0;
        }

        /* Auto hot-reload if swarm.tork changed on disk */
        if (now_ns - freq_check_ns > 250000000ULL) {
            time_t mt = ex_file_mtime(path);
            freq_check_ns = now_ns;
            if (mt != 0 && mt != last_mtime) {
                char *nsrc = ex_read_file(path, &len);
                last_mtime = mt;
                if (nsrc) {
                    editor_set_text(&ed, nsrc, len);
                    free(nsrc);
                    do_reload(&ed, 1);
                }
            }
        }

        if (!swarm_step((float)dt) && swarm_error()[0])
            editor_set_status(&ed, 1, swarm_error());

        {
            const float *F = swarm_buffer();
            float f = (float)dt * 7.5f;
            if (f > 1.0f) f = 1.0f;
            cam_x += (F[0] - cam_x) * f;
            cam_y += (F[1] - cam_y) * f;
        }

        vp_w = ed.visible ? (EX_WIN_W - EX_EDITOR_W) : EX_WIN_W;
        render_swarm(&fb, vp_w, EX_WIN_H, &ed, cam_x, cam_y, scale, fps);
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
typedef int swarm_desktop_unused_t;
#endif
