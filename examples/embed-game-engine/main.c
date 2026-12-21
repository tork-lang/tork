/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** embed-game-engine entry point:
**   - Interactive SDL3 window (real-time 3D viewport + in-game live Tork editor + file hot-reload)
**   - Headless verification mode (--headless [frames], or compiled with -DENGINE_HEADLESS)
**   - WebAssembly browser module (compiled with Emscripten: __EMSCRIPTEN__)
*/
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include "engine.h"

static Scene g_scene;
static Host g_host;
static Framebuffer g_fb;
static Editor g_ed;
static int g_inited = 0;

static void clamp_dims(int *w, int *h)
{
    if (*w < 160) *w = 160;
    if (*w > 1920) *w = 1920;
    if (*h < 120) *h = 120;
    if (*h > 1200) *h = 1200;
}

EMSCRIPTEN_KEEPALIVE int wasm_init(int w, int h)
{
    clamp_dims(&w, &h);
    if (g_inited) {
        fb_free(&g_fb);
        editor_free(&g_ed);
        host_shutdown(&g_host);
    }
    scene_init(&g_scene);
    host_init(&g_host, &g_scene);
    editor_init(&g_ed);
    fb_init(&g_fb, w, h);
    g_inited = 1;
    return g_fb.pixels != NULL ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE void wasm_resize(int w, int h)
{
    if (!g_inited) {
        wasm_init(w, h);
        return;
    }
    clamp_dims(&w, &h);
    if (w == g_fb.w && h == g_fb.h) return;
    fb_free(&g_fb);
    fb_init(&g_fb, w, h);
}

EMSCRIPTEN_KEEPALIVE int wasm_reload(const char *src)
{
    int ok;
    if (!g_inited) return 0;
    ok = host_reload(&g_host, src ? src : "", src ? strlen(src) : 0, "=scene.tork");
    fflush(stdout);
    fflush(stderr);
    return ok;
}

EMSCRIPTEN_KEEPALIVE const char *wasm_error(void)
{
    return g_inited ? g_host.error : "";
}

EMSCRIPTEN_KEEPALIVE int wasm_step(double dt)
{
    int ok;
    if (!g_inited) return 0;
    if (dt < 0.0) dt = 0.0;
    if (dt > 0.05) dt = 0.05;
    ok = host_step(&g_host, dt);
    fflush(stdout);
    fflush(stderr);
    return ok;
}

/* Renders the 3D scene and converts ARGB8888 to Canvas RGBA8888 (little-endian 0xAABBGGRR). */
EMSCRIPTEN_KEEPALIVE uint32_t wasm_render(double fps, int show_hud)
{
    uint32_t lit;
    size_t i, n;
    if (!g_inited || !g_fb.pixels) return 0;
    lit = render_scene(&g_fb, &g_scene, g_fb.w, g_fb.h);
    if (show_hud)
        render_hud(&g_fb, &g_scene, &g_host, &g_ed, g_fb.w, g_fb.h, fps);
    n = (size_t)g_fb.w * (size_t)g_fb.h;
    for (i = 0; i < n; i++) {
        uint32_t c = g_fb.pixels[i];
        g_fb.pixels[i] = (c & 0xFF00FF00u) | ((c & 0x000000FFu) << 16) | ((c & 0x00FF0000u) >> 16);
    }
    return lit;
}

EMSCRIPTEN_KEEPALIVE uint8_t *wasm_pixels(void)
{
    return g_inited ? (uint8_t *)g_fb.pixels : NULL;
}

EMSCRIPTEN_KEEPALIVE int wasm_width(void) { return g_inited ? g_fb.w : 0; }
EMSCRIPTEN_KEEPALIVE int wasm_height(void) { return g_inited ? g_fb.h : 0; }

EMSCRIPTEN_KEEPALIVE void wasm_orbit(float dyaw, float dpitch)
{
    if (!g_inited) return;
    g_scene.cam.yaw += dyaw;
    g_scene.cam.pitch += dpitch;
    if (g_scene.cam.pitch < -1.3f) g_scene.cam.pitch = -1.3f;
    if (g_scene.cam.pitch > 1.3f) g_scene.cam.pitch = 1.3f;
}

EMSCRIPTEN_KEEPALIVE void wasm_zoom(float delta)
{
    if (!g_inited) return;
    g_scene.cam.distance += delta;
    if (g_scene.cam.distance < 2.2f) g_scene.cam.distance = 2.2f;
    if (g_scene.cam.distance > 30.0f) g_scene.cam.distance = 30.0f;
}

EMSCRIPTEN_KEEPALIVE void wasm_pan(float forward, float right, float up)
{
    float fx, fz, rx, rz;
    if (!g_inited) return;
    fx = -sinf(g_scene.cam.yaw);
    fz = -cosf(g_scene.cam.yaw);
    rx = cosf(g_scene.cam.yaw);
    rz = -sinf(g_scene.cam.yaw);
    g_scene.cam.target.x += fx * forward + rx * right;
    g_scene.cam.target.z += fz * forward + rz * right;
    g_scene.cam.target.y += up;
}

EMSCRIPTEN_KEEPALIVE void wasm_reset_camera(void)
{
    if (!g_inited) return;
    g_scene.cam.target = (Vec3){0.0f, 0.8f, 0.0f};
    g_scene.cam.yaw = 0.65f;
    g_scene.cam.pitch = 0.42f;
    g_scene.cam.distance = 8.5f;
}

EMSCRIPTEN_KEEPALIVE void wasm_set_paused(int paused)
{
    if (g_inited) g_scene.paused = paused ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int wasm_is_paused(void)
{
    return g_inited ? g_scene.paused : 0;
}

EMSCRIPTEN_KEEPALIVE int wasm_object_count(void)
{
    return g_inited ? g_scene.active_count : 0;
}

EMSCRIPTEN_KEEPALIVE int wasm_reload_count(void)
{
    return g_inited ? g_host.reload_count : 0;
}

EMSCRIPTEN_KEEPALIVE double wasm_sim_time(void)
{
    return g_inited ? g_scene.sim_time : 0.0;
}

EMSCRIPTEN_KEEPALIVE const char *wasm_append_spawn(const char *src, const char *kind)
{
    if (!g_inited) return src ? src : "";
    editor_set_text(&g_ed, src ? src : "", src ? strlen(src) : 0);
    editor_append_spawn(&g_ed, kind ? kind : "cube");
    return g_ed.buf;
}

#else /* Native desktop (SDL3) or headless CLI */

#include <sys/stat.h>

#ifndef ENGINE_HEADLESS
#include <stdbool.h>
#include <SDL3/SDL.h>
#endif

#include "engine.h"

static char *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    long sz;
    char *buf;
    size_t n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    *out_len = n;
    return buf;
}

#ifndef ENGINE_HEADLESS
static int write_file(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return 0;
    ok = fwrite(data, 1, len, f) == len;
    fclose(f);
    return ok;
}

static time_t file_mtime(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? st.st_mtime : 0;
}
#endif

static int run_headless(const char *path, int frames)
{
    size_t len = 0;
    char *src = read_file(path, &len);
    Scene scene;
    Host host;
    Editor ed;
    Framebuffer fb;
    int i, before_count;
    uint32_t lit1, lit2;
    if (!src) {
        fprintf(stderr, "embed-game-engine: cannot read %s\n", path);
        return 1;
    }
    scene_init(&scene);
    host_init(&host, &scene);
    editor_init(&ed);
    editor_set_text(&ed, src, len);
    free(src);
    if (!host_reload(&host, ed.buf, ed.len, path)) {
        fprintf(stderr, "embed-game-engine: %s\n", host.error);
        editor_free(&ed);
        host_shutdown(&host);
        return 1;
    }
    fb_init(&fb, 640, 360);
    for (i = 0; i < frames; i++) {
        if (!host_step(&host, 1.0 / 60.0)) {
            fprintf(stderr, "embed-game-engine: %s\n", host.error);
            fb_free(&fb); editor_free(&ed); host_shutdown(&host);
            return 1;
        }
    }
    lit1 = render_scene(&fb, &scene, 640, 360);
    before_count = scene.active_count;
    /* Simulate an in-game editor live edit (+Cube) and hot-reload. */
    editor_append_spawn(&ed, "cube");
    if (!host_reload(&host, ed.buf, ed.len, path) || !host_step(&host, 1.0 / 60.0)) {
        fprintf(stderr, "embed-game-engine: hot-reload failed: %s\n", host.error);
        fb_free(&fb); editor_free(&ed); host_shutdown(&host);
        return 1;
    }
    lit2 = render_scene(&fb, &scene, 640, 360);
    printf("scene loaded: %d objects, %u shaded pixels\n", before_count, (unsigned)(lit1 > 0));
    printf("live edit reload #%d: %d objects, %u shaded pixels\n",
           host.reload_count, scene.active_count, (unsigned)(lit2 > 0));
    fb_free(&fb);
    editor_free(&ed);
    host_shutdown(&host);
    return (lit1 > 0 && lit2 > 0 && scene.active_count == before_count + 1) ? 0 : 1;
}

#ifndef ENGINE_HEADLESS

static void do_reload(Host *host, Editor *ed, const char *path)
{
    if (host_reload(host, ed->buf, ed->len, path)) {
        char msg[128];
        snprintf(msg, sizeof msg, "Reloaded #%d (%d objects)", host->reload_count, host->scene->active_count);
        editor_set_status(ed, 0, msg);
    } else {
        editor_set_status(ed, 1, host->error);
    }
}

static void handle_action(int act, Host *host, Editor *ed, const char *path, time_t *last_mtime)
{
    if (act == ED_ACT_RUN) {
        do_reload(host, ed, path);
    } else if (act == ED_ACT_SAVE) {
        if (write_file(path, ed->buf, ed->len)) {
            ed->dirty = 0;
            *last_mtime = file_mtime(path);
            do_reload(host, ed, path);
        } else {
            editor_set_status(ed, 1, "Failed to write script file");
        }
    } else if (act == ED_ACT_ADD_CUBE) {
        editor_append_spawn(ed, "cube");
        do_reload(host, ed, path);
    } else if (act == ED_ACT_ADD_PYRAMID) {
        editor_append_spawn(ed, "pyramid");
        do_reload(host, ed, path);
    } else if (act == ED_ACT_ADD_SPHERE) {
        editor_append_spawn(ed, "sphere");
        do_reload(host, ed, path);
    } else if (act == ED_ACT_RESET) {
        size_t len = 0;
        char *src = read_file(path, &len);
        if (src) {
            editor_set_text(ed, src, len);
            free(src);
            *last_mtime = file_mtime(path);
            do_reload(host, ed, path);
        }
    }
}

static int run_interactive(const char *path)
{
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    Scene scene;
    Host host;
    Editor ed;
    Framebuffer fb;
    size_t len = 0;
    char *src = read_file(path, &len);
    time_t last_mtime = file_mtime(path);
    int running = 1, dragging = 0;
    uint64_t last_ns, freq_check_ns;
    double fps = 60.0;

    if (!src) {
        fprintf(stderr, "embed-game-engine: cannot read %s\n", path);
        return 1;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        free(src);
        return 1;
    }
    win = SDL_CreateWindow("Tork 3D Live Game Engine", ENGINE_WIN_W, ENGINE_WIN_H, 0);
    ren = win ? SDL_CreateRenderer(win, NULL) : NULL;
    tex = ren ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                  ENGINE_WIN_W, ENGINE_WIN_H) : NULL;
    if (!win || !ren || !tex) {
        fprintf(stderr, "SDL window/renderer failed: %s\n", SDL_GetError());
        free(src);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(ren, 1);
    SDL_StartTextInput(win);

    scene_init(&scene);
    host_init(&host, &scene);
    editor_init(&ed);
    editor_set_text(&ed, src, len);
    free(src);
    do_reload(&host, &ed, path);
    fb_init(&fb, ENGINE_WIN_W, ENGINE_WIN_H);

    last_ns = freq_check_ns = SDL_GetTicksNS();
    while (running) {
        SDL_Event ev;
        uint64_t now_ns = SDL_GetTicksNS();
        double dt = (double)(now_ns - last_ns) * 1e-9;
        int vp_w = ed.visible ? (ENGINE_WIN_W - ENGINE_EDITOR_W) : ENGINE_WIN_W;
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
                    int act = editor_click(&ed, mx, my, vp_w, 0, ENGINE_EDITOR_W, ENGINE_WIN_H, shift);
                    if (act != ED_ACT_NONE) handle_action(act, &host, &ed, path, &last_mtime);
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
                    scene.cam.yaw -= ev.motion.xrel * 0.008f;
                    scene.cam.pitch += ev.motion.yrel * 0.008f;
                    if (scene.cam.pitch < -1.3f) scene.cam.pitch = -1.3f;
                    if (scene.cam.pitch > 1.3f) scene.cam.pitch = 1.3f;
                } else if (ed.dragging_sel || ed.dragging_vbar || ed.dragging_hbar) {
                    editor_drag(&ed, (int)ev.motion.x, (int)ev.motion.y, vp_w, 0, ENGINE_EDITOR_W, ENGINE_WIN_H);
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
                    scene.cam.distance -= ev.wheel.y * 0.6f;
                    if (scene.cam.distance < 2.2f) scene.cam.distance = 2.2f;
                    if (scene.cam.distance > 30.0f) scene.cam.distance = 30.0f;
                }
            } else if (ev.type == SDL_EVENT_TEXT_INPUT && ed.visible && ed.focused) {
                editor_insert_text(&ed, ev.text.text, strlen(ev.text.text));
            } else if (ev.type == SDL_EVENT_KEY_DOWN) {
                SDL_Keycode key = ev.key.key;
                SDL_Keymod mod = ev.key.mod;
                int cmd = (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
                int shift = (mod & SDL_KMOD_SHIFT) != 0;
                int word = (mod & SDL_KMOD_ALT) != 0;
                if (key == SDLK_ESCAPE) {
                    running = 0;
                } else if (key == SDLK_F1) {
                    ed.visible = !ed.visible;
                    ed.focused = ed.visible;
                } else if (cmd && key == SDLK_R) {
                    handle_action(ED_ACT_RUN, &host, &ed, path, &last_mtime);
                } else if (cmd && key == SDLK_S) {
                    handle_action(ED_ACT_SAVE, &host, &ed, path, &last_mtime);
                } else if (ed.visible && ed.focused) {
                    if (cmd && key == SDLK_A) {
                        editor_select_all(&ed);
                    } else if (cmd && key == SDLK_C) {
                        char *sel = editor_copy_selection(&ed);
                        if (sel) { SDL_SetClipboardText(sel); free(sel); }
                    } else if (cmd && key == SDLK_X) {
                        char *sel = editor_copy_selection(&ed);
                        if (sel) { SDL_SetClipboardText(sel); free(sel); editor_delete_selection(&ed); }
                    } else if (cmd && key == SDLK_V) {
                        char *clip = SDL_GetClipboardText();
                        if (clip) { editor_insert_text(&ed, clip, strlen(clip)); SDL_free(clip); }
                    } else if (key == SDLK_BACKSPACE) {
                        editor_backspace(&ed);
                    } else if (key == SDLK_DELETE) {
                        editor_delete(&ed);
                    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                        editor_newline(&ed);
                    } else if (key == SDLK_TAB) {
                        editor_insert_text(&ed, "    ", 4);
                    } else if (key == SDLK_LEFT) {
                        if (cmd) editor_move_home(&ed, shift);
                        else editor_move_left(&ed, shift, word);
                    } else if (key == SDLK_RIGHT) {
                        if (cmd) editor_move_end(&ed, shift);
                        else editor_move_right(&ed, shift, word);
                    } else if (key == SDLK_UP) {
                        editor_move_up(&ed, shift);
                    } else if (key == SDLK_DOWN) {
                        editor_move_down(&ed, shift);
                    } else if (key == SDLK_HOME) {
                        editor_move_home(&ed, shift);
                    } else if (key == SDLK_END) {
                        editor_move_end(&ed, shift);
                    } else if (key == SDLK_PAGEUP) {
                        editor_move_page(&ed, -15, shift);
                    } else if (key == SDLK_PAGEDOWN) {
                        editor_move_page(&ed, 15, shift);
                    }
                } else if (key == SDLK_SPACE) {
                    scene.paused = !scene.paused;
                }
            }
        }

        /* Viewport WASD/QE camera translation when editor is not focused. */
        if (!ed.focused) {
            const bool *ks = SDL_GetKeyboardState(NULL);
            float spd = (float)(dt * 4.5);
            float fx = -sinf(scene.cam.yaw), fz = -cosf(scene.cam.yaw);
            float rx = cosf(scene.cam.yaw), rz = -sinf(scene.cam.yaw);
            if (ks[SDL_SCANCODE_W]) { scene.cam.target.x += fx * spd; scene.cam.target.z += fz * spd; }
            if (ks[SDL_SCANCODE_S]) { scene.cam.target.x -= fx * spd; scene.cam.target.z -= fz * spd; }
            if (ks[SDL_SCANCODE_D]) { scene.cam.target.x += rx * spd; scene.cam.target.z += rz * spd; }
            if (ks[SDL_SCANCODE_A]) { scene.cam.target.x -= rx * spd; scene.cam.target.z -= rz * spd; }
            if (ks[SDL_SCANCODE_E]) scene.cam.target.y += spd;
            if (ks[SDL_SCANCODE_Q]) scene.cam.target.y -= spd;
        }

        /* Auto hot-reload if scene.tork was modified externally on disk. */
        if (now_ns - freq_check_ns > 250000000ULL) {
            time_t mt = file_mtime(path);
            freq_check_ns = now_ns;
            if (mt != 0 && mt != last_mtime) {
                char *nsrc = read_file(path, &len);
                last_mtime = mt;
                if (nsrc) {
                    editor_set_text(&ed, nsrc, len);
                    free(nsrc);
                    do_reload(&host, &ed, path);
                }
            }
        }

        if (!host_step(&host, dt) && host.error[0])
            editor_set_status(&ed, 1, host.error);

        vp_w = ed.visible ? (ENGINE_WIN_W - ENGINE_EDITOR_W) : ENGINE_WIN_W;
        render_scene(&fb, &scene, vp_w, ENGINE_WIN_H);
        render_hud(&fb, &scene, &host, &ed, vp_w, ENGINE_WIN_H, fps);
        if (ed.visible)
            editor_render(&fb, &ed, vp_w, 0, ENGINE_EDITOR_W, ENGINE_WIN_H);

        SDL_UpdateTexture(tex, NULL, fb.pixels, fb.w * (int)sizeof(uint32_t));
        SDL_RenderTexture(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
    }

    fb_free(&fb);
    editor_free(&ed);
    host_shutdown(&host);
    SDL_StopTextInput(win);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}

#endif

int main(int argc, char **argv)
{
    int headless = 0, frames = 15, i;
    const char *path = NULL;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--headless") == 0) {
            headless = 1;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9')
                frames = atoi(argv[++i]);
        } else {
            path = argv[i];
        }
    }
    if (!path) {
        fprintf(stderr, "usage: embed-game-engine [--headless [frames]] <scene.tork>\n");
        return 2;
    }
#ifdef ENGINE_HEADLESS
    (void)headless;
    return run_headless(path, frames);
#else
    if (headless) return run_headless(path, frames);
    return run_interactive(path);
#endif
}

#endif /* __EMSCRIPTEN__ */
