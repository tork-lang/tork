/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** embed-game-engine: shared types for the 3D software renderer, in-game live
** Tork editor, and libtork hot-reload host.
*/
#ifndef EMBED_ENGINE_H
#define EMBED_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#include "tork.h"

#define ENGINE_WIN_W 1280
#define ENGINE_WIN_H 720
#define ENGINE_EDITOR_W 540
#define ENGINE_MAX_ENTITIES 256
#define ENGINE_FONT_W 8
#define ENGINE_FONT_H 8

typedef enum MeshKind {
    MESH_CUBE = 0,
    MESH_PYRAMID = 1,
    MESH_SPHERE = 2
} MeshKind;

typedef struct Vec3 {
    float x, y, z;
} Vec3;

typedef struct SceneEntity {
    int active;
    uint32_t id;
    uint32_t generation;
    MeshKind kind;
    char name[32];
    Vec3 pos;
    Vec3 rot;
    Vec3 scale;
    Vec3 color;
} SceneEntity;

typedef struct Camera {
    Vec3 target;
    float yaw;
    float pitch;
    float distance;
} Camera;

typedef struct Scene {
    SceneEntity items[ENGINE_MAX_ENTITIES];
    uint32_t next_id;
    int active_count;
    Camera cam;
    Vec3 sky_top;
    Vec3 sky_bottom;
    double sim_time;
    int paused;
} Scene;

typedef struct Framebuffer {
    int w, h;
    uint32_t *pixels; /* 0xAARRGGBB (SDL_PIXELFORMAT_ARGB8888) */
    float *zbuf;
    int zcap;
} Framebuffer;

typedef struct EditorButton {
    int x, y, w, h;
    const char *label;
    int action;
} EditorButton;

enum {
    ED_ACT_NONE = 0,
    ED_ACT_RUN,
    ED_ACT_SAVE,
    ED_ACT_ADD_CUBE,
    ED_ACT_ADD_PYRAMID,
    ED_ACT_ADD_SPHERE,
    ED_ACT_RESET
};

typedef struct Editor {
    char *buf;
    size_t len, cap;
    size_t cursor;
    size_t sel_anchor;
    int scroll_line;
    int scroll_col;
    int follow_cursor;
    int visible;
    int focused;
    int dragging_sel;
    int dragging_vbar;
    int dragging_hbar;
    int drag_grab;
    int dirty;
    int spawn_seq;
    double blink;
    char status[256];
    int status_err;
    EditorButton buttons[6];
    int nbuttons;
} Editor;

typedef struct Host {
    tk_State *L;
    Scene *scene;
    int reload_count;
    char error[512];
} Host;

/* ---- render.c ---- */
void fb_init(Framebuffer *fb, int w, int h);
void fb_free(Framebuffer *fb);
void fb_fill_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col);
void fb_stroke_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col);
void fb_draw_char(Framebuffer *fb, int x, int y, char c, uint32_t col, int scale);
void fb_draw_text(Framebuffer *fb, int x, int y, const char *s, uint32_t col, int scale);
void fb_draw_text_clipped(Framebuffer *fb, int x, int y, const char *s, size_t n, uint32_t col, int max_x);
uint32_t render_scene(Framebuffer *fb, const Scene *scene, int vp_w, int vp_h);
void render_hud(Framebuffer *fb, const Scene *scene, const Host *host, const Editor *ed,
                int vp_w, int vp_h, double fps);

/* ---- editor.c ---- */
void editor_init(Editor *ed);
void editor_free(Editor *ed);
void editor_set_text(Editor *ed, const char *text, size_t len);
void editor_set_status(Editor *ed, int is_err, const char *msg);
void editor_insert_text(Editor *ed, const char *text, size_t len);
void editor_backspace(Editor *ed);
void editor_delete(Editor *ed);
void editor_newline(Editor *ed);
void editor_move_left(Editor *ed, int extend, int by_word);
void editor_move_right(Editor *ed, int extend, int by_word);
void editor_move_up(Editor *ed, int extend);
void editor_move_down(Editor *ed, int extend);
void editor_move_home(Editor *ed, int extend);
void editor_move_end(Editor *ed, int extend);
void editor_move_page(Editor *ed, int delta_lines, int extend);
void editor_select_all(Editor *ed);
char *editor_copy_selection(const Editor *ed);
int editor_delete_selection(Editor *ed);
void editor_scroll(Editor *ed, int delta_lines, int delta_cols);
void editor_append_spawn(Editor *ed, const char *kind);
int editor_click(Editor *ed, int mx, int my, int x0, int y0, int w, int h, int extend);
void editor_drag(Editor *ed, int mx, int my, int x0, int y0, int w, int h);
void editor_release(Editor *ed);
void editor_render(Framebuffer *fb, Editor *ed, int x0, int y0, int w, int h);

/* ---- host.c ---- */
void scene_init(Scene *s);
void scene_clear(Scene *s);
void host_init(Host *h, Scene *s);
void host_shutdown(Host *h);
int host_reload(Host *h, const char *src, size_t len, const char *chunkname);
int host_step(Host *h, double dt);

#endif
