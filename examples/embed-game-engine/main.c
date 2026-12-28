/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The desktop program: an SDL3 window with the scene and a live editor beside
** it, and --headless, which loads, draws and edits every shape it is given.
*/
#ifndef __EMSCRIPTEN__
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef ENGINE_HEADLESS
#include <stdbool.h>
#include <SDL3/SDL.h>
#include "sdl_editor.h"
#endif

#include "engine.h"
#include "live_editor.h"

static World world;
static Host host;

/* "Sources/Shapes/gear.tork" is the shape "gear". */
static void shape_name(const char *path, char *out, size_t cap)
{
    const char *slash = strrchr(path, '/');
    size_t n;
    snprintf(out, cap, "%.*s", (int)cap - 1, slash ? slash + 1 : path);
    n = strlen(out);
    if (n > 5 && strcmp(out + n - 5, ".tork") == 0)
        out[n - 5] = '\0';
}

static int load_text(const char *src, size_t len) { return host_reload(&host, src, len, "=scene.tork"); }

/* Loads a script, lets it run for a second and draws it. A typo and an endless
   loop must both leave the picture alone. */
static int check_shape(const char *path, Framebuffer *fb)
{
    static const char endless[] =
        "public func place(_ i: Double, n: Double, t: Double) -> Vector {\n    while true {}\n}\n";
    char name[64];
    size_t len = 0;
    char *src = ex_read_file(path, &len);
    int i, ok, has_native;
    uint32_t drawn;
    shape_name(path, name, sizeof name);
    ok = src != NULL && load_text(src, len);
    free(src);
    if (!ok) {
        fprintf(stderr, "%s: %s\n", name, src ? host.error : "cannot read it");
        return 0;
    }
    for (i = 0; i < 60; i++) {
        world.time += 1.0 / 60.0;
        if (!host_place(&host)) {
            fprintf(stderr, "%s: %s\n", name, host.error);
            return 0;
        }
        world_step(&world, 1.0 / 60.0);
    }
    has_native = host_use_native(&host, name);
    if (has_native) {
        /* The compiled shape must put every cube where the VM puts it. */
        static float vm[ENGINE_MAX_CUBES * 3];
        memcpy(vm, world.goal, sizeof vm);
        host_place(&host);
        if (memcmp(vm, world.goal, sizeof vm) != 0) {
            fprintf(stderr, "%s: native code and the VM disagree\n", name);
            return 0;
        }
    }
    host_use_native(&host, NULL);
    world_look(&world, 640, 360);
    drawn = render_world(fb, &world, 640, 360);
    if (load_text("let =", 5) || load_text(endless, sizeof endless - 1) || !host_place(&host)) {
        fprintf(stderr, "%s: a broken edit replaced the running script\n", name);
        return 0;
    }
    printf("%s: %d cubes, %s%s\n", name, world.count, drawn > 2000 ? "drawn" : "NOT DRAWN",
           has_native ? ", native agrees" : "");
    return drawn > 2000;
}

static int run_headless(char **paths, int n)
{
    Framebuffer fb;
    int i, ok = n > 0;
    world_init(&world, ENGINE_MAX_CUBES);
    host_init(&host, &world);
    fb_init(&fb, 640, 360);
    for (i = 0; i < n && ok; i++)
        ok = check_shape(paths[i], &fb);
    if (ok)
        printf("live edits: %d loaded, broken ones ignored\n", host.reloads);
    fb_free(&fb);
    host_close(&host);
    return ok ? 0 : 1;
}

#ifndef ENGINE_HEADLESS

static const char *const shapes[] = {"gear", "galaxy", "knot", "ocean", "planet", "storm"};
enum { NSHAPES = 6, ACT_NEXT = ED_ACT_USER, ACT_NATIVE };

typedef struct App {
    Editor ed;
    char path[512];
    time_t mtime;
    int native;
} App;

/* Native code belongs to the shape on disk: an edited script runs in the VM. */
static void choose_code(App *app)
{
    char name[64];
    shape_name(app->path, name, sizeof name);
    if (app->native && !app->ed.dirty && host_use_native(&host, name))
        return;
    host_use_native(&host, NULL);
}

static void reload(App *app)
{
    if (load_text(app->ed.buf, app->ed.len)) {
        choose_code(app);
        editor_set_status(&app->ed, 0, host.native >= 0 ? "Running native code" : "Running in the Tork VM");
    } else {
        editor_set_status(&app->ed, 1, host.error);
    }
}

static void open_file(App *app, const char *path)
{
    size_t len = 0;
    char *src = ex_read_file(path, &len);
    if (!src) {
        editor_set_status(&app->ed, 1, "Cannot read the script");
        return;
    }
    if (path != app->path)
        snprintf(app->path, sizeof app->path, "%s", path);
    app->mtime = ex_file_mtime(path);
    editor_set_text(&app->ed, src, len);
    app->ed.dirty = 0;
    free(src);
    reload(app);
}

static void next_shape(App *app)
{
    char name[64], path[512];
    const char *slash = strrchr(app->path, '/');
    int i, at = 0, folder = slash ? (int)(slash - app->path) + 1 : 0;
    if (app->ed.dirty) {
        editor_set_status(&app->ed, 1, "Save or reset your changes first");
        return;
    }
    shape_name(app->path, name, sizeof name);
    for (i = 0; i < NSHAPES; i++)
        if (strcmp(shapes[i], name) == 0)
            at = i + 1;
    snprintf(path, sizeof path, "%.*s%s.tork", folder, app->path, shapes[at % NSHAPES]);
    open_file(app, path);
}

static void act(App *app, int action)
{
    if (action == ED_ACT_RUN) {
        reload(app);
    } else if (action == ED_ACT_SAVE) {
        if (ex_write_file(app->path, app->ed.buf, app->ed.len)) {
            app->mtime = ex_file_mtime(app->path);
            reload(app);
        } else {
            editor_set_status(&app->ed, 1, "Cannot write the script");
        }
    } else if (action == ED_ACT_RESET) {
        open_file(app, app->path);
    } else if (action == ACT_NEXT) {
        next_shape(app);
    } else if (action == ACT_NATIVE) {
        app->native = !app->native;
        choose_code(app);
        if (app->native && host.native < 0)
            editor_set_status(&app->ed, 1, app->ed.dirty ? "An edited script runs in the VM until it is compiled"
                                                         : "Start with ./run.sh --aot to compile the shapes");
        else
            editor_set_status(&app->ed, 0, host.native >= 0 ? "Running native code" : "Running in the Tork VM");
    }
}

static void draw_hud(Framebuffer *fb, int width, int height, double fps)
{
    char line[160];
    snprintf(line, sizeof line, "%.1f ms", host.cost);
    fb_draw_text(fb, 20, 20, line, 0xFFFF8A4Du, 3);
    snprintf(line, sizeof line, "to run place() %d times, every frame, %s", world.count,
             host.native >= 0 ? "as native code" : "in the Tork VM");
    fb_draw_text_clipped(fb, 20, 52, line, strlen(line), 0xFFF3EEE8u, width - 20);
    snprintf(line, sizeof line, "%d fps   Drag: turn   Click: burst   Wheel: zoom   Space: pause   F1: editor", (int)(fps + 0.5));
    fb_draw_text_clipped(fb, 20, height - 24, line, strlen(line), 0xFFB0A59Bu, width - 20);
}

static int run_window(const char *path)
{
    static const EditorButtonSpec buttons[5] = {
        {"Run ^R", 64, ED_ACT_RUN}, {"Save ^S", 70, ED_ACT_SAVE}, {"Reset", 54, ED_ACT_RESET},
        {"Next", 48, ACT_NEXT},     {"Native", 62, ACT_NATIVE}};
    static App app;
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    Framebuffer fb;
    int running = 1, paused = 0;
    float moved = 0.0f;
    uint64_t last, checked;
    double fps = 60.0;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    win = SDL_CreateWindow("Tork: every cube asks a script", EX_WIN_W, EX_WIN_H, 0);
    ren = win ? SDL_CreateRenderer(win, NULL) : NULL;
    tex = ren ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, EX_WIN_W, EX_WIN_H) : NULL;
    if (!tex) {
        fprintf(stderr, "SDL window failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(ren, 1);
    SDL_StartTextInput(win);

    world_init(&world, ENGINE_MAX_CUBES);
    host_init(&host, &world);
    editor_init(&app.ed);
    editor_set_buttons(&app.ed, buttons, 5);
    app.ed.focused = 1;
    snprintf(app.path, sizeof app.path, "%s", path);
    open_file(&app, app.path);
    fb_init(&fb, EX_WIN_W, EX_WIN_H);

    last = checked = SDL_GetTicksNS();
    while (running) {
        SDL_Event ev;
        uint64_t now = SDL_GetTicksNS();
        double dt = (double)(now - last) * 1e-9;
        int width = app.ed.visible ? EX_WIN_W - EX_EDITOR_W : EX_WIN_W;
        last = now;
        if (dt > 1e-5)
            fps = fps * 0.95 + 0.05 / dt;
        if (dt > 0.04)
            dt = 0.04;
        app.ed.blink += dt;

        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = 0;
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_LEFT) {
                if (app.ed.visible && (int)ev.button.x >= width) {
                    int shift = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                    act(&app, editor_click(&app.ed, (int)ev.button.x, (int)ev.button.y, width, 0, EX_EDITOR_W, EX_WIN_H, shift));
                } else {
                    app.ed.focused = 0;
                    world.held = 1;
                    moved = 0.0f;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT) {
                if (world.held && moved < 5.0f)
                    world_shock(&world, world_ray(&world, ev.button.x / (float)width * 2.0f - 1.0f,
                                                  1.0f - ev.button.y / (float)EX_WIN_H * 2.0f));
                world.held = 0;
                editor_release(&app.ed);
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                Editor *ed = &app.ed;
                world.pointing = !world.held && ev.motion.x < (float)width;
                if (world.pointing)
                    world.pointer = world_ray(&world, ev.motion.x / (float)width * 2.0f - 1.0f,
                                              1.0f - ev.motion.y / (float)EX_WIN_H * 2.0f);
                if (world.held) {
                    moved += SDL_fabsf(ev.motion.xrel) + SDL_fabsf(ev.motion.yrel);
                    world_drag(&world, ev.motion.xrel * 0.008f, ev.motion.yrel * 0.008f);
                } else if (ed->dragging_sel || ed->dragging_vbar || ed->dragging_hbar) {
                    editor_drag(ed, (int)ev.motion.x, (int)ev.motion.y, width, 0, EX_EDITOR_W, EX_WIN_H);
                }
            } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                float mx = 0.0f, my = 0.0f;
                SDL_GetMouseState(&mx, &my);
                if (app.ed.visible && (int)mx >= width)
                    editor_scroll(&app.ed, ev.wheel.y > 0 ? -3 : ev.wheel.y < 0 ? 3 : 0,
                                  ev.wheel.x > 0 ? 4 : ev.wheel.x < 0 ? -4 : 0);
                else
                    world.zoom *= 1.0f - ev.wheel.y * 0.06f;
            } else if (ev.type == SDL_EVENT_TEXT_INPUT && app.ed.visible && app.ed.focused) {
                editor_insert_text(&app.ed, ev.text.text, strlen(ev.text.text));
            } else if (ev.type == SDL_EVENT_KEY_DOWN) {
                SDL_Keycode key = ev.key.key;
                int cmd = (ev.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
                if (key == SDLK_ESCAPE)
                    running = 0;
                else if (key == SDLK_F1)
                    app.ed.visible = app.ed.focused = !app.ed.visible;
                else if (cmd && (key == SDLK_R || key == SDLK_RETURN))
                    act(&app, ED_ACT_RUN);
                else if (cmd && key == SDLK_S)
                    act(&app, ED_ACT_SAVE);
                else if (!editor_handle_sdl_key(&app.ed, key, ev.key.mod) && key == SDLK_SPACE)
                    paused = !paused;
            }
        }

        /* Another editor saved the file. */
        if (now - checked > 250000000ULL) {
            checked = now;
            if (!app.ed.dirty && ex_file_mtime(app.path) != app.mtime)
                open_file(&app, app.path);
        }

        width = app.ed.visible ? EX_WIN_W - EX_EDITOR_W : EX_WIN_W;
        if (!paused) {
            world.time += dt;
            if (!host_place(&host) && host.error[0])
                editor_set_status(&app.ed, 1, host.error);
            world_step(&world, dt);
        }
        world_look(&world, width, EX_WIN_H);
        render_world(&fb, &world, width, EX_WIN_H);
        draw_hud(&fb, width, EX_WIN_H, fps);
        if (app.ed.visible)
            editor_render(&fb, &app.ed, width, 0, EX_EDITOR_W, EX_WIN_H);
        SDL_UpdateTexture(tex, NULL, fb.pixels, fb.w * (int)sizeof(uint32_t));
        SDL_RenderTexture(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
    }

    fb_free(&fb);
    editor_free(&app.ed);
    host_close(&host);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
#endif

int main(int argc, char **argv)
{
    if (argc > 2 && strcmp(argv[1], "--headless") == 0)
        return run_headless(argv + 2, argc - 2);
#ifndef ENGINE_HEADLESS
    if (argc == 2)
        return run_window(argv[1]);
#endif
    fprintf(stderr, "usage: embed-game-engine <shape.tork> | --headless <shape.tork>...\n");
    return 2;
}
#endif

typedef int engine_main_unit; /* ISO C needs something here in the web build */
