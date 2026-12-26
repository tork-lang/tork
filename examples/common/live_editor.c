/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Shared framebuffer, original 8x8 bitmap font, 2D drawing helpers, and
** in-window live Tork script editor for interactive SDL3 examples.
*/
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef __EMSCRIPTEN__
#include <sys/stat.h>
#endif

#include "live_editor.h"

#define ED_TOOLBAR_H 34
#define ED_STATUS_H  28
#define ED_GUTTER_W  36
#define ED_SCROLL_W  11
#define ED_LINE_H    14
#define ED_PAD_X     6
#define ED_THUMB_MIN 24

/* ---- Framebuffer & 2D drawing ---- */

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

void fb_blend_pixel(Framebuffer *fb, int x, int y, uint32_t col, int alpha)
{
    uint32_t dst;
    int r, g, b, ia;
    if (x < 0 || y < 0 || x >= fb->w || y >= fb->h || alpha <= 0) return;
    if (alpha >= 255) {
        fb->pixels[y * fb->w + x] = col | 0xFF000000u;
        return;
    }
    dst = fb->pixels[y * fb->w + x];
    ia = 255 - alpha;
    r = (((int)((col >> 16) & 255) * alpha) + ((int)((dst >> 16) & 255) * ia)) / 255;
    g = (((int)((col >> 8) & 255) * alpha) + ((int)((dst >> 8) & 255) * ia)) / 255;
    b = (((int)(col & 255) * alpha) + ((int)(dst & 255) * ia)) / 255;
    fb->pixels[y * fb->w + x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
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

void fb_blend_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col, int alpha)
{
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > fb->w ? fb->w : x + w;
    int y1 = y + h > fb->h ? fb->h : y + h;
    int py, px;
    if (alpha >= 255) { fb_fill_rect(fb, x, y, w, h, col); return; }
    for (py = y0; py < y1; py++)
        for (px = x0; px < x1; px++)
            fb_blend_pixel(fb, px, py, col, alpha);
}

void fb_stroke_rect(Framebuffer *fb, int x, int y, int w, int h, uint32_t col)
{
    fb_fill_rect(fb, x, y, w, 1, col);
    fb_fill_rect(fb, x, y + h - 1, w, 1, col);
    fb_fill_rect(fb, x, y, 1, h, col);
    fb_fill_rect(fb, x + w - 1, y, 1, h, col);
}

void fb_fill_circle(Framebuffer *fb, int cx, int cy, int r, uint32_t col, int alpha)
{
    int y0, y1, dy, dx, px, x0, x1;
    if (r <= 0 || alpha <= 0) return;
    y0 = cy - r < 0 ? 0 : cy - r;
    y1 = cy + r >= fb->h ? fb->h - 1 : cy + r;
    for (dy = y0; dy <= y1; dy++) {
        int d = dy - cy;
        int rr = r * r - d * d;
        if (rr < 0) continue;
        dx = (int)sqrtf((float)rr);
        x0 = cx - dx < 0 ? 0 : cx - dx;
        x1 = cx + dx >= fb->w ? fb->w - 1 : cx + dx;
        if (alpha >= 255) {
            uint32_t *row = fb->pixels + dy * fb->w;
            for (px = x0; px <= x1; px++) row[px] = col;
        } else {
            for (px = x0; px <= x1; px++) fb_blend_pixel(fb, px, dy, col, alpha);
        }
    }
}

void fb_stroke_circle(Framebuffer *fb, int cx, int cy, int r, uint32_t col, int alpha)
{
    int x = r, y = 0, err = 1 - r;
    if (r <= 0 || alpha <= 0) return;
    while (x >= y) {
        fb_blend_pixel(fb, cx + x, cy + y, col, alpha);
        fb_blend_pixel(fb, cx + y, cy + x, col, alpha);
        fb_blend_pixel(fb, cx - y, cy + x, col, alpha);
        fb_blend_pixel(fb, cx - x, cy + y, col, alpha);
        fb_blend_pixel(fb, cx - x, cy - y, col, alpha);
        fb_blend_pixel(fb, cx - y, cy - x, col, alpha);
        fb_blend_pixel(fb, cx + y, cy - x, col, alpha);
        fb_blend_pixel(fb, cx + x, cy - y, col, alpha);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x + 1); }
    }
}

void fb_draw_line(Framebuffer *fb, int x0, int y0, int x1, int y1, uint32_t col, int alpha)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    int steps = dx + abs(y1 - y0) + 1;
    if (steps > 8192) steps = 8192;
    while (steps-- > 0) {
        int e2;
        fb_blend_pixel(fb, x0, y0, col, alpha);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void fb_fill_poly(Framebuffer *fb, const int *xs, const int *ys, int n, uint32_t col, int alpha)
{
    int min_y, max_y, i, y, nodes[32];
    if (n < 3 || n > 32 || alpha <= 0) return;
    min_y = max_y = ys[0];
    for (i = 1; i < n; i++) {
        if (ys[i] < min_y) min_y = ys[i];
        if (ys[i] > max_y) max_y = ys[i];
    }
    if (min_y < 0) min_y = 0;
    if (max_y >= fb->h) max_y = fb->h - 1;
    for (y = min_y; y <= max_y; y++) {
        int nn = 0, j = n - 1, k;
        for (i = 0; i < n; i++) {
            if ((ys[i] < y && ys[j] >= y) || (ys[j] < y && ys[i] >= y)) {
                if (nn < 32)
                    nodes[nn++] = xs[i] + (y - ys[i]) * (xs[j] - xs[i]) / (ys[j] - ys[i]);
            }
            j = i;
        }
        for (i = 0; i < nn - 1; i++) {
            for (k = i + 1; k < nn; k++) {
                if (nodes[k] < nodes[i]) {
                    int t = nodes[i];
                    nodes[i] = nodes[k];
                    nodes[k] = t;
                }
            }
        }
        for (i = 0; i + 1 < nn; i += 2) {
            int x0 = nodes[i] < 0 ? 0 : nodes[i];
            int x1 = nodes[i + 1] >= fb->w ? fb->w - 1 : nodes[i + 1];
            for (k = x0; k <= x1; k++) fb_blend_pixel(fb, k, y, col, alpha);
        }
    }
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
        cx += EX_FONT_W * scale;
    }
}

void fb_draw_text_clipped(Framebuffer *fb, int x, int y, const char *s, size_t n, uint32_t col, int max_x)
{
    size_t i;
    int cx = x;
    for (i = 0; i < n && cx + EX_FONT_W <= max_x; i++) {
        fb_draw_char(fb, cx, y, s[i], col, 1);
        cx += EX_FONT_W;
    }
}

/* ---- Live Tork code editor ---- */

typedef struct EdLayout {
    int code_x, code_y, code_w, code_h;
    int vbar_x, vbar_y, vbar_w, vbar_h;
    int hbar_x, hbar_y, hbar_w, hbar_h;
    int vis_lines, vis_cols;
    int total_lines, max_cols;
    int max_scroll_line, max_scroll_col;
    int vthumb_y, vthumb_h;
    int hthumb_x, hthumb_w;
} EdLayout;

static void ensure_cap(Editor *ed, size_t need)
{
    size_t ncap;
    if (need <= ed->cap) return;
    ncap = ed->cap ? ed->cap * 2 : 4096;
    while (ncap < need) ncap *= 2;
    ed->buf = (char *)realloc(ed->buf, ncap);
    ed->cap = ncap;
}

static void sel_bounds(const Editor *ed, size_t *start, size_t *end)
{
    if (ed->sel_anchor <= ed->cursor) {
        *start = ed->sel_anchor;
        *end = ed->cursor;
    } else {
        *start = ed->cursor;
        *end = ed->sel_anchor;
    }
}

static void doc_metrics(const Editor *ed, int *total_lines_out, int *max_cols_out)
{
    int lines = 1, max_cols = 0, cur = 0;
    size_t i;
    for (i = 0; i < ed->len; i++) {
        if (ed->buf[i] == '\n') {
            if (cur > max_cols) max_cols = cur;
            cur = 0;
            lines++;
        } else {
            cur++;
        }
    }
    if (cur > max_cols) max_cols = cur;
    *total_lines_out = lines;
    *max_cols_out = max_cols;
}

static EdLayout compute_layout(const Editor *ed, int x0, int y0, int w, int h)
{
    EdLayout L;
    memset(&L, 0, sizeof L);
    L.code_x = x0 + ED_GUTTER_W;
    L.code_y = y0 + ED_TOOLBAR_H;
    L.code_w = w - ED_GUTTER_W - ED_SCROLL_W;
    L.code_h = h - ED_TOOLBAR_H - ED_STATUS_H - ED_SCROLL_W;
    if (L.code_w < 16) L.code_w = 16;
    if (L.code_h < 16) L.code_h = 16;

    L.vbar_x = x0 + w - ED_SCROLL_W;
    L.vbar_y = L.code_y;
    L.vbar_w = ED_SCROLL_W;
    L.vbar_h = L.code_h;

    L.hbar_x = L.code_x;
    L.hbar_y = L.code_y + L.code_h;
    L.hbar_w = L.code_w;
    L.hbar_h = ED_SCROLL_W;

    L.vis_lines = (L.code_h - 8) / ED_LINE_H;
    if (L.vis_lines < 1) L.vis_lines = 1;
    L.vis_cols = (L.code_w - 2 * ED_PAD_X) / EX_FONT_W;
    if (L.vis_cols < 1) L.vis_cols = 1;

    doc_metrics(ed, &L.total_lines, &L.max_cols);
    L.max_scroll_line = L.total_lines > L.vis_lines ? L.total_lines - L.vis_lines : 0;
    L.max_scroll_col = (L.max_cols + 4) > L.vis_cols ? (L.max_cols + 4) - L.vis_cols : 0;

    if (L.max_scroll_line == 0) {
        L.vthumb_h = L.vbar_h;
        L.vthumb_y = L.vbar_y;
    } else {
        int s = ed->scroll_line;
        if (s < 0) s = 0;
        if (s > L.max_scroll_line) s = L.max_scroll_line;
        L.vthumb_h = (L.vbar_h * L.vis_lines) / L.total_lines;
        if (L.vthumb_h < ED_THUMB_MIN) L.vthumb_h = ED_THUMB_MIN;
        if (L.vthumb_h > L.vbar_h) L.vthumb_h = L.vbar_h;
        L.vthumb_y = L.vbar_y + ((L.vbar_h - L.vthumb_h) * s) / L.max_scroll_line;
    }

    if (L.max_scroll_col == 0) {
        L.hthumb_w = L.hbar_w;
        L.hthumb_x = L.hbar_x;
    } else {
        int s = ed->scroll_col;
        int span = L.max_cols + 4;
        if (s < 0) s = 0;
        if (s > L.max_scroll_col) s = L.max_scroll_col;
        L.hthumb_w = (L.hbar_w * L.vis_cols) / span;
        if (L.hthumb_w < ED_THUMB_MIN) L.hthumb_w = ED_THUMB_MIN;
        if (L.hthumb_w > L.hbar_w) L.hthumb_w = L.hbar_w;
        L.hthumb_x = L.hbar_x + ((L.hbar_w - L.hthumb_w) * s) / L.max_scroll_col;
    }
    return L;
}

void editor_init(Editor *ed)
{
    static const EditorButtonSpec defaults[3] = {
        {"Run ^R", 64, ED_ACT_RUN},
        {"Save ^S", 70, ED_ACT_SAVE},
        {"Reset", 54, ED_ACT_RESET}
    };
    memset(ed, 0, sizeof *ed);
    ed->visible = 1;
    ed->focused = 0;
    ed->follow_cursor = 1;
    editor_set_buttons(ed, defaults, 3);
    ensure_cap(ed, 4096);
    ed->buf[0] = '\0';
}

void editor_set_buttons(Editor *ed, const EditorButtonSpec *specs, int count)
{
    int i;
    if (count > ED_MAX_BUTTONS) count = ED_MAX_BUTTONS;
    if (count < 0) count = 0;
    ed->nspecs = count;
    for (i = 0; i < count; i++) ed->specs[i] = specs[i];
}

void editor_free(Editor *ed)
{
    free(ed->buf);
    memset(ed, 0, sizeof *ed);
}

void editor_set_text(Editor *ed, const char *text, size_t len)
{
    size_t i, out = 0;
    ensure_cap(ed, len + 1);
    for (i = 0; i < len; i++) {
        if (text[i] == '\r') continue;
        ed->buf[out++] = text[i];
    }
    ed->buf[out] = '\0';
    ed->len = out;
    if (ed->cursor > ed->len) ed->cursor = ed->len;
    ed->sel_anchor = ed->cursor;
    ed->dirty = 0;
    ed->follow_cursor = 1;
}

void editor_set_status(Editor *ed, int is_err, const char *msg)
{
    ed->status_err = is_err;
    snprintf(ed->status, sizeof ed->status, "%s", msg ? msg : "");
}

static void cursor_line_col(const Editor *ed, int *line_out, int *col_out)
{
    int line = 0, col = 0;
    size_t i;
    for (i = 0; i < ed->cursor && i < ed->len; i++) {
        if (ed->buf[i] == '\n') { line++; col = 0; }
        else col++;
    }
    *line_out = line;
    *col_out = col;
}

static size_t offset_for_line_col(const Editor *ed, int target_line, int target_col)
{
    int line = 0, col = 0;
    size_t i;
    if (target_line < 0) target_line = 0;
    if (target_col < 0) target_col = 0;
    for (i = 0; i < ed->len; i++) {
        if (line == target_line) {
            if (col == target_col || ed->buf[i] == '\n') return i;
            col++;
        } else if (ed->buf[i] == '\n') {
            line++;
        }
    }
    return ed->len;
}

static void clamp_scroll(Editor *ed, const EdLayout *L)
{
    if (ed->scroll_line < 0) ed->scroll_line = 0;
    if (ed->scroll_line > L->max_scroll_line) ed->scroll_line = L->max_scroll_line;
    if (ed->scroll_col < 0) ed->scroll_col = 0;
    if (ed->scroll_col > L->max_scroll_col) ed->scroll_col = L->max_scroll_col;
}

static void keep_cursor_visible(Editor *ed, const EdLayout *L)
{
    int line, col;
    cursor_line_col(ed, &line, &col);
    if (line < ed->scroll_line) ed->scroll_line = line;
    if (line >= ed->scroll_line + L->vis_lines) ed->scroll_line = line - L->vis_lines + 1;
    if (col < ed->scroll_col) ed->scroll_col = col;
    if (col >= ed->scroll_col + L->vis_cols) ed->scroll_col = col - L->vis_cols + 1;
    clamp_scroll(ed, L);
}

int editor_delete_selection(Editor *ed)
{
    size_t a, b;
    sel_bounds(ed, &a, &b);
    if (a == b) return 0;
    memmove(ed->buf + a, ed->buf + b, ed->len - b + 1);
    ed->len -= (b - a);
    ed->cursor = ed->sel_anchor = a;
    ed->dirty = 1;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
    return 1;
}

void editor_insert_text(Editor *ed, const char *text, size_t len)
{
    size_t i, clean_len = 0;
    if (len == 0) return;
    editor_delete_selection(ed);
    ensure_cap(ed, ed->len + len + 1);
    for (i = 0; i < len; i++)
        if (text[i] != '\r') clean_len++;
    if (clean_len == 0) return;
    memmove(ed->buf + ed->cursor + clean_len, ed->buf + ed->cursor, ed->len - ed->cursor + 1);
    for (i = 0; i < len; i++) {
        if (text[i] == '\r') continue;
        ed->buf[ed->cursor++] = text[i];
    }
    ed->sel_anchor = ed->cursor;
    ed->len += clean_len;
    ed->dirty = 1;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_backspace(Editor *ed)
{
    if (editor_delete_selection(ed)) return;
    if (ed->cursor == 0) return;
    memmove(ed->buf + ed->cursor - 1, ed->buf + ed->cursor, ed->len - ed->cursor + 1);
    ed->cursor--;
    ed->sel_anchor = ed->cursor;
    ed->len--;
    ed->dirty = 1;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_delete(Editor *ed)
{
    if (editor_delete_selection(ed)) return;
    if (ed->cursor >= ed->len) return;
    memmove(ed->buf + ed->cursor, ed->buf + ed->cursor + 1, ed->len - ed->cursor);
    ed->len--;
    ed->dirty = 1;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_newline(Editor *ed)
{
    size_t start, indent = 0;
    char tmp[68];
    editor_delete_selection(ed);
    start = ed->cursor;
    while (start > 0 && ed->buf[start - 1] != '\n') start--;
    while (start + indent < ed->cursor && ed->buf[start + indent] == ' ' && indent < 64) indent++;
    if (ed->cursor > 0 && ed->buf[ed->cursor - 1] == '{' && indent + 4 <= 64) indent += 4;
    tmp[0] = '\n';
    if (indent > 0) memset(tmp + 1, ' ', indent);
    editor_insert_text(ed, tmp, 1 + indent);
}

static int is_word_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

void editor_move_left(Editor *ed, int extend, int by_word)
{
    size_t a, b;
    sel_bounds(ed, &a, &b);
    if (!extend && a != b) {
        ed->cursor = ed->sel_anchor = a;
        ed->follow_cursor = 1;
        ed->blink = 0.0;
        return;
    }
    if (ed->cursor > 0) {
        if (by_word) {
            ed->cursor--;
            while (ed->cursor > 0 && isspace((unsigned char)ed->buf[ed->cursor])) ed->cursor--;
            if (is_word_char(ed->buf[ed->cursor])) {
                while (ed->cursor > 0 && is_word_char(ed->buf[ed->cursor - 1])) ed->cursor--;
            }
        } else {
            ed->cursor--;
        }
    }
    if (!extend) ed->sel_anchor = ed->cursor;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_move_right(Editor *ed, int extend, int by_word)
{
    size_t a, b;
    sel_bounds(ed, &a, &b);
    if (!extend && a != b) {
        ed->cursor = ed->sel_anchor = b;
        ed->follow_cursor = 1;
        ed->blink = 0.0;
        return;
    }
    if (ed->cursor < ed->len) {
        if (by_word) {
            if (is_word_char(ed->buf[ed->cursor])) {
                while (ed->cursor < ed->len && is_word_char(ed->buf[ed->cursor])) ed->cursor++;
            } else {
                ed->cursor++;
            }
            while (ed->cursor < ed->len && ed->buf[ed->cursor] != '\n' && isspace((unsigned char)ed->buf[ed->cursor]))
                ed->cursor++;
        } else {
            ed->cursor++;
        }
    }
    if (!extend) ed->sel_anchor = ed->cursor;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_move_up(Editor *ed, int extend)
{
    int line, col;
    cursor_line_col(ed, &line, &col);
    ed->cursor = offset_for_line_col(ed, line - 1, col);
    if (!extend) ed->sel_anchor = ed->cursor;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_move_down(Editor *ed, int extend)
{
    int line, col;
    cursor_line_col(ed, &line, &col);
    ed->cursor = offset_for_line_col(ed, line + 1, col);
    if (!extend) ed->sel_anchor = ed->cursor;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_move_home(Editor *ed, int extend)
{
    while (ed->cursor > 0 && ed->buf[ed->cursor - 1] != '\n') ed->cursor--;
    if (!extend) ed->sel_anchor = ed->cursor;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_move_end(Editor *ed, int extend)
{
    while (ed->cursor < ed->len && ed->buf[ed->cursor] != '\n') ed->cursor++;
    if (!extend) ed->sel_anchor = ed->cursor;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_move_page(Editor *ed, int delta_lines, int extend)
{
    int line, col;
    cursor_line_col(ed, &line, &col);
    ed->cursor = offset_for_line_col(ed, line + delta_lines, col);
    if (!extend) ed->sel_anchor = ed->cursor;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_select_all(Editor *ed)
{
    ed->sel_anchor = 0;
    ed->cursor = ed->len;
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

char *editor_copy_selection(const Editor *ed)
{
    size_t a, b, n;
    char *out;
    sel_bounds(ed, &a, &b);
    if (a == b) return NULL;
    n = b - a;
    out = (char *)malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, ed->buf + a, n);
    out[n] = '\0';
    return out;
}

void editor_scroll(Editor *ed, int delta_lines, int delta_cols)
{
    ed->scroll_line += delta_lines;
    ed->scroll_col += delta_cols;
    if (ed->scroll_line < 0) ed->scroll_line = 0;
    if (ed->scroll_col < 0) ed->scroll_col = 0;
    ed->follow_cursor = 0;
}

static void layout_buttons(Editor *ed, int x0, int y0)
{
    int bx = x0 + 8, i;
    ed->nbuttons = ed->nspecs;
    for (i = 0; i < ed->nspecs; i++) {
        ed->buttons[i].x = bx;
        ed->buttons[i].y = y0 + 6;
        ed->buttons[i].w = ed->specs[i].w;
        ed->buttons[i].h = 22;
        ed->buttons[i].label = ed->specs[i].label;
        ed->buttons[i].action = ed->specs[i].action;
        bx += ed->specs[i].w + 6;
    }
}

static size_t offset_from_mouse(const Editor *ed, int mx, int my, const EdLayout *L)
{
    int line = ed->scroll_line + (my - L->code_y - 4) / ED_LINE_H;
    int col = ed->scroll_col + (mx - (L->code_x + ED_PAD_X) + EX_FONT_W / 2) / EX_FONT_W;
    return offset_for_line_col(ed, line, col);
}

static void set_vscroll_from_thumb(Editor *ed, int thumb_y, const EdLayout *L)
{
    int track = L->vbar_h - L->vthumb_h;
    if (track <= 0 || L->max_scroll_line <= 0) {
        ed->scroll_line = 0;
        return;
    }
    ed->scroll_line = ((thumb_y - L->vbar_y) * L->max_scroll_line + track / 2) / track;
    clamp_scroll(ed, L);
}

static void set_hscroll_from_thumb(Editor *ed, int thumb_x, const EdLayout *L)
{
    int track = L->hbar_w - L->hthumb_w;
    if (track <= 0 || L->max_scroll_col <= 0) {
        ed->scroll_col = 0;
        return;
    }
    ed->scroll_col = ((thumb_x - L->hbar_x) * L->max_scroll_col + track / 2) / track;
    clamp_scroll(ed, L);
}

int editor_click(Editor *ed, int mx, int my, int x0, int y0, int w, int h, int extend)
{
    EdLayout L;
    int i;
    if (!ed->visible || mx < x0 || mx >= x0 + w || my < y0 || my >= y0 + h)
        return ED_ACT_NONE;
    ed->focused = 1;
    layout_buttons(ed, x0, y0);
    for (i = 0; i < ed->nbuttons; i++) {
        const EditorButton *b = &ed->buttons[i];
        if (mx >= b->x && mx < b->x + b->w && my >= b->y && my < b->y + b->h)
            return b->action;
    }
    L = compute_layout(ed, x0, y0, w, h);
    if (mx >= L.vbar_x && mx < L.vbar_x + L.vbar_w && my >= L.vbar_y && my < L.vbar_y + L.vbar_h) {
        ed->follow_cursor = 0;
        ed->dragging_vbar = 1;
        if (my >= L.vthumb_y && my < L.vthumb_y + L.vthumb_h) {
            ed->drag_grab = my - L.vthumb_y;
        } else {
            ed->drag_grab = L.vthumb_h / 2;
            set_vscroll_from_thumb(ed, my - ed->drag_grab, &L);
        }
        return ED_ACT_NONE;
    }
    if (mx >= L.hbar_x && mx < L.hbar_x + L.hbar_w && my >= L.hbar_y && my < L.hbar_y + L.hbar_h) {
        ed->follow_cursor = 0;
        ed->dragging_hbar = 1;
        if (mx >= L.hthumb_x && mx < L.hthumb_x + L.hthumb_w) {
            ed->drag_grab = mx - L.hthumb_x;
        } else {
            ed->drag_grab = L.hthumb_w / 2;
            set_hscroll_from_thumb(ed, mx - ed->drag_grab, &L);
        }
        return ED_ACT_NONE;
    }
    if (my >= L.code_y && my < L.code_y + L.code_h && mx < L.vbar_x) {
        ed->cursor = offset_from_mouse(ed, mx, my, &L);
        if (!extend) ed->sel_anchor = ed->cursor;
        ed->dragging_sel = 1;
        ed->follow_cursor = 1;
        ed->blink = 0.0;
    }
    return ED_ACT_NONE;
}

void editor_drag(Editor *ed, int mx, int my, int x0, int y0, int w, int h)
{
    EdLayout L;
    if (!ed->visible) return;
    L = compute_layout(ed, x0, y0, w, h);
    if (ed->dragging_vbar) {
        set_vscroll_from_thumb(ed, my - ed->drag_grab, &L);
        return;
    }
    if (ed->dragging_hbar) {
        set_hscroll_from_thumb(ed, mx - ed->drag_grab, &L);
        return;
    }
    if (!ed->dragging_sel) return;
    if (my < L.code_y) my = L.code_y;
    if (my >= L.code_y + L.code_h) my = L.code_y + L.code_h - 1;
    ed->cursor = offset_from_mouse(ed, mx, my, &L);
    ed->follow_cursor = 1;
    ed->blink = 0.0;
}

void editor_release(Editor *ed)
{
    ed->dragging_sel = 0;
    ed->dragging_vbar = 0;
    ed->dragging_hbar = 0;
}

static int is_keyword(const char *s, size_t n)
{
    static const char *const kws[] = {
        "import", "let", "var", "func", "public", "private", "class", "enum", "switch", "case",
        "for", "in", "if", "else", "guard", "while", "return", "true", "false", "nil",
        "effect", "async", "await"
    };
    size_t i;
    for (i = 0; i < sizeof kws / sizeof kws[0]; i++)
        if (strlen(kws[i]) == n && memcmp(s, kws[i], n) == 0)
            return 1;
    return 0;
}

static void draw_code_line(Framebuffer *fb, int x, int y, const char *s, size_t n, int scroll_col, int max_x)
{
    size_t i = 0;
    while (i < n) {
        uint32_t col = 0xFFDCE4F0u;
        size_t len = 1, k;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') {
            col = 0xFF6B7F99u;
            len = n - i;
        } else if (s[i] == '"') {
            col = 0xFF98E2A0u;
            while (i + len < n) {
                if (s[i + len] == '\\' && i + len + 1 < n) { len += 2; continue; }
                len++;
                if (s[i + len - 1] == '"') break;
            }
        } else if (s[i] == '@') {
            col = 0xFFE5B567u;
            while (i + len < n && (isalnum((unsigned char)s[i + len]) || s[i + len] == '_')) len++;
        } else if (isdigit((unsigned char)s[i])) {
            col = 0xFFF29E74u;
            while (i + len < n && (isdigit((unsigned char)s[i + len]) || s[i + len] == '.')) len++;
        } else if (isalpha((unsigned char)s[i]) || s[i] == '_') {
            while (i + len < n && (isalnum((unsigned char)s[i + len]) || s[i + len] == '_')) len++;
            if (is_keyword(s + i, len)) col = 0xFF7CC4FAu;
            else if (isupper((unsigned char)s[i])) col = 0xFFD4A8FFu;
        }
        for (k = 0; k < len; k++) {
            int vc = (int)(i + k) - scroll_col;
            if (vc < 0) continue;
            if (x + vc * EX_FONT_W + EX_FONT_W > max_x) return;
            fb_draw_char(fb, x + vc * EX_FONT_W, y, s[i + k], col, 1);
        }
        i += len;
    }
}

void editor_render(Framebuffer *fb, Editor *ed, int x0, int y0, int w, int h)
{
    EdLayout L;
    int cur_line, cur_col, line = 0, i;
    size_t p = 0, sel_a, sel_b;

    if (!ed->visible) return;
    layout_buttons(ed, x0, y0);
    L = compute_layout(ed, x0, y0, w, h);
    if (ed->follow_cursor) {
        keep_cursor_visible(ed, &L);
        ed->follow_cursor = 0;
    } else {
        clamp_scroll(ed, &L);
    }
    L = compute_layout(ed, x0, y0, w, h);
    cursor_line_col(ed, &cur_line, &cur_col);
    sel_bounds(ed, &sel_a, &sel_b);

    fb_fill_rect(fb, x0, y0, w, h, 0xFF141A24u);
    fb_fill_rect(fb, x0, y0, 2, h, ed->focused ? 0xFFE85E24u : 0xFF2B3748u);

    fb_fill_rect(fb, x0 + 2, y0, w - 2, ED_TOOLBAR_H, 0xFF1B2330u);
    fb_fill_rect(fb, x0 + 2, y0 + ED_TOOLBAR_H - 1, w - 2, 1, 0xFF2C384Au);
    for (i = 0; i < ed->nbuttons; i++) {
        const EditorButton *b = &ed->buttons[i];
        uint32_t bg = b->action == ED_ACT_RUN ? 0xFF265C3Au :
                      b->action == ED_ACT_SAVE && ed->dirty ? 0xFF5A4520u : 0xFF253144u;
        uint32_t bd = b->action == ED_ACT_RUN ? 0xFF42A865u : 0xFF3A4C66u;
        fb_fill_rect(fb, b->x, b->y, b->w, b->h, bg);
        fb_stroke_rect(fb, b->x, b->y, b->w, b->h, bd);
        fb_draw_text(fb, b->x + 6, b->y + 7, b->label, 0xFFEAF2FAu, 1);
    }

    fb_fill_rect(fb, x0 + 2, L.code_y, ED_GUTTER_W - 2, L.code_h + ED_SCROLL_W, 0xFF10151Eu);

    while (p <= ed->len) {
        size_t eol = p;
        while (eol < ed->len && ed->buf[eol] != '\n') eol++;
        if (line >= ed->scroll_line && line < ed->scroll_line + L.vis_lines) {
            int ly = L.code_y + 4 + (line - ed->scroll_line) * ED_LINE_H;
            int text_x = L.code_x + ED_PAD_X;
            int max_x = L.vbar_x - 2;
            char num[16];
            if (line == cur_line && ed->focused && sel_a == sel_b)
                fb_fill_rect(fb, L.code_x, ly - 2, L.code_w, ED_LINE_H, 0xFF1E2838u);
            if (sel_a < sel_b && sel_b > p && sel_a <= eol) {
                int hs = (int)(sel_a > p ? sel_a - p : 0) - ed->scroll_col;
                int he = (int)((sel_b < eol ? sel_b - p : (eol - p) + (sel_b > eol ? 1 : 0))) - ed->scroll_col;
                if (hs < 0) hs = 0;
                if (he > hs) {
                    int sx = text_x + hs * EX_FONT_W;
                    int ex = text_x + he * EX_FONT_W;
                    if (sx < max_x) {
                        if (ex > max_x) ex = max_x;
                        if (ex > sx)
                            fb_fill_rect(fb, sx, ly - 2, ex - sx, ED_LINE_H, 0xFF2B5282u);
                    }
                }
            }
            snprintf(num, sizeof num, "%3d", line + 1);
            fb_draw_text(fb, x0 + 6, ly, num, line == cur_line ? 0xFFAEC8E8u : 0xFF4D6078u, 1);
            draw_code_line(fb, text_x, ly, ed->buf + p, eol - p, ed->scroll_col, max_x);
            if (line == cur_line && ed->focused && fmod(ed->blink, 1.0) < 0.55) {
                int vc = cur_col - ed->scroll_col;
                if (vc >= 0) {
                    int cx = text_x + vc * EX_FONT_W;
                    if (cx + 2 < max_x)
                        fb_fill_rect(fb, cx, ly - 1, 2, ED_LINE_H - 2, 0xFF7CC4FAu);
                }
            }
        }
        if (eol == ed->len) break;
        p = eol + 1;
        line++;
    }

    fb_fill_rect(fb, L.vbar_x, L.vbar_y, L.vbar_w, L.vbar_h, 0xFF0E131Cu);
    fb_fill_rect(fb, L.vbar_x, L.vbar_y, 1, L.vbar_h, 0xFF222D3Eu);
    fb_fill_rect(fb, L.vbar_x + 2, L.vthumb_y + 1, L.vbar_w - 4,
                 L.vthumb_h > 2 ? L.vthumb_h - 2 : L.vthumb_h,
                 ed->dragging_vbar ? 0xFF5FA3EAu : (L.max_scroll_line > 0 ? 0xFF394C66u : 0xFF202A38u));

    fb_fill_rect(fb, L.hbar_x, L.hbar_y, L.hbar_w, L.hbar_h, 0xFF0E131Cu);
    fb_fill_rect(fb, L.hbar_x, L.hbar_y, L.hbar_w, 1, 0xFF222D3Eu);
    fb_fill_rect(fb, L.hthumb_x + 1, L.hbar_y + 2,
                 L.hthumb_w > 2 ? L.hthumb_w - 2 : L.hthumb_w, L.hbar_h - 4,
                 ed->dragging_hbar ? 0xFF5FA3EAu : (L.max_scroll_col > 0 ? 0xFF394C66u : 0xFF202A38u));

    fb_fill_rect(fb, L.vbar_x, L.hbar_y, L.vbar_w, L.hbar_h, 0xFF101620u);

    fb_fill_rect(fb, x0 + 2, y0 + h - ED_STATUS_H, w - 2, ED_STATUS_H,
                 ed->status_err ? 0xFF4A1820u : 0xFF192330u);
    fb_fill_rect(fb, x0 + 2, y0 + h - ED_STATUS_H, w - 2, 1,
                 ed->status_err ? 0xFFD9534Fu : 0xFF2C384Au);
    fb_draw_text_clipped(fb, x0 + 10, y0 + h - ED_STATUS_H + 10, ed->status, strlen(ed->status),
                         ed->status_err ? 0xFFFFD4D4u : 0xFF8BE2A8u, x0 + w - 10);
}

#ifndef __EMSCRIPTEN__
char *ex_read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    long sz;
    char *buf;
    size_t n;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    n = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

int ex_write_file(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return 0;
    ok = fwrite(data, 1, len, f) == len;
    fclose(f);
    return ok;
}

time_t ex_file_mtime(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? st.st_mtime : 0;
}
#endif
