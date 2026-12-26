/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Shared framebuffer, 8x8 bitmap font, 2D drawing primitives, and in-window
** live Tork script editor used by the interactive SDL3 examples
** (embed-game-engine, embed-gear-swarm, embed-obby).
*/
#ifndef TORK_EXAMPLES_LIVE_EDITOR_H
#define TORK_EXAMPLES_LIVE_EDITOR_H

#include <stddef.h>
#include <stdint.h>

#ifndef __EMSCRIPTEN__
#include <time.h>
#endif

#define EX_WIN_W    1280
#define EX_WIN_H    720
#define EX_EDITOR_W 540
#define EX_FONT_W   8
#define EX_FONT_H   8

typedef struct Framebuffer {
    int w, h;
    uint32_t *pixels; /* 0xAARRGGBB (SDL_PIXELFORMAT_ARGB8888) */
    float *zbuf;
    int zcap;
} Framebuffer;

typedef struct EditorButtonSpec {
    const char *label;
    int w;
    int action;
} EditorButtonSpec;

typedef struct EditorButton {
    int x, y, w, h;
    const char *label;
    int action;
} EditorButton;

enum {
    ED_ACT_NONE = 0,
    ED_ACT_RUN = 1,
    ED_ACT_SAVE = 2,
    ED_ACT_RESET = 3,
    ED_ACT_USER = 16
};

#define ED_MAX_BUTTONS 8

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
    EditorButtonSpec specs[ED_MAX_BUTTONS];
    int nspecs;
    EditorButton buttons[ED_MAX_BUTTONS];
    int nbuttons;
} Editor;

/* ---- Framebuffer & 2D drawing ---- */
void fb_init(Framebuffer *fb, int w, int h);
void fb_free(Framebuffer *fb);
void fb_blend_pixel(Framebuffer *fb, int x, int y, uint32_t col, int alpha);
void fb_fill_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col);
void fb_blend_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col, int alpha);
void fb_stroke_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col);
void fb_fill_circle(Framebuffer *fb, int cx, int cy, int r, uint32_t col, int alpha);
void fb_stroke_circle(Framebuffer *fb, int cx, int cy, int r, uint32_t col, int alpha);
void fb_draw_line(Framebuffer *fb, int x0, int y0, int x1, int y1, uint32_t col, int alpha);
void fb_fill_poly(Framebuffer *fb, const int *xs, const int *ys, int n, uint32_t col, int alpha);
void fb_draw_char(Framebuffer *fb, int x, int y, char c, uint32_t col, int scale);
void fb_draw_text(Framebuffer *fb, int x, int y, const char *s, uint32_t col, int scale);
void fb_draw_text_clipped(Framebuffer *fb, int x, int y, const char *s, size_t n, uint32_t col, int max_x);

/* ---- Live Tork script editor ---- */
void editor_init(Editor *ed);
void editor_free(Editor *ed);
void editor_set_buttons(Editor *ed, const EditorButtonSpec *specs, int count);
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
int editor_click(Editor *ed, int mx, int my, int x0, int y0, int w, int h, int extend);
void editor_drag(Editor *ed, int mx, int my, int x0, int y0, int w, int h);
void editor_release(Editor *ed);
void editor_render(Framebuffer *fb, Editor *ed, int x0, int y0, int w, int h);

/* ---- Native file helpers for hot-reload & Save ---- */
#ifndef __EMSCRIPTEN__
char *ex_read_file(const char *path, size_t *out_len);
int ex_write_file(const char *path, const char *data, size_t len);
time_t ex_file_mtime(const char *path);
#endif

#endif
