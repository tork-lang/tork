/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Simple in-game live Tork code editor rendered directly into the framebuffer.
** Supports Shift+arrow/Home/End/PageUp/PageDown selection, word navigation,
** mouse-drag selection, Cmd/Ctrl+A/C/X/V, auto-indent, syntax highlighting,
** and interactive vertical & horizontal scrollbars.
*/
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"

#define ED_TOOLBAR_H 34
#define ED_STATUS_H 28
#define ED_GUTTER_W 36
#define ED_SCROLL_W 11
#define ED_LINE_H 14
#define ED_PAD_X 6
#define ED_THUMB_MIN 24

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
    if (need <= ed->cap) return;
    size_t ncap = ed->cap ? ed->cap * 2 : 4096;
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
    L.vis_cols = (L.code_w - 2 * ED_PAD_X) / ENGINE_FONT_W;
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
    memset(ed, 0, sizeof *ed);
    ed->visible = 1;
    ed->focused = 1;
    ed->follow_cursor = 1;
    ensure_cap(ed, 4096);
    ed->buf[0] = '\0';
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

/* Inserts a fresh Engine.spawn(...) line right before `public func update` (or at EOF). */
void editor_append_spawn(Editor *ed, const char *kind)
{
    char snippet[256];
    float angle, r, x, y, z, cr, cg, cb;
    const char *anchor;
    size_t pos;
    ed->spawn_seq++;
    angle = (float)ed->spawn_seq * 1.15f;
    r = 1.6f + (float)(ed->spawn_seq % 4) * 0.65f;
    x = cosf(angle) * r;
    z = sinf(angle) * r;
    y = 0.6f + (float)(ed->spawn_seq % 3) * 0.7f;
    cr = 0.35f + 0.60f * fabsf(sinf(angle * 1.3f));
    cg = 0.35f + 0.60f * fabsf(cosf(angle * 0.9f));
    cb = 0.35f + 0.60f * fabsf(sinf(angle * 0.7f + 1.1f));
    snprintf(snippet, sizeof snippet,
             "Engine.spawn(kind: \"%s\", position: Vector(%.1f, %.1f, %.1f), color: Vector(%.2f, %.2f, %.2f))\n",
             kind, x, y, z, cr, cg, cb);
    anchor = strstr(ed->buf, "/// Animates");
    if (!anchor) anchor = strstr(ed->buf, "public func update");
    pos = anchor ? (size_t)(anchor - ed->buf) : ed->len;
    ed->cursor = ed->sel_anchor = pos;
    if (pos > 0 && ed->buf[pos - 1] != '\n') {
        editor_insert_text(ed, "\n", 1);
        pos++;
    }
    ed->cursor = ed->sel_anchor = pos;
    editor_insert_text(ed, snippet, strlen(snippet));
}

static void layout_buttons(Editor *ed, int x0, int y0)
{
    static const struct { const char *label; int w; int act; } specs[6] = {
        {"Run ^R", 64, ED_ACT_RUN},
        {"Save ^S", 70, ED_ACT_SAVE},
        {"+Cube", 56, ED_ACT_ADD_CUBE},
        {"+Pyr", 48, ED_ACT_ADD_PYRAMID},
        {"+Sphere", 72, ED_ACT_ADD_SPHERE},
        {"Reset", 54, ED_ACT_RESET}
    };
    int bx = x0 + 8, i;
    ed->nbuttons = 6;
    for (i = 0; i < 6; i++) {
        ed->buttons[i].x = bx;
        ed->buttons[i].y = y0 + 6;
        ed->buttons[i].w = specs[i].w;
        ed->buttons[i].h = 22;
        ed->buttons[i].label = specs[i].label;
        ed->buttons[i].action = specs[i].act;
        bx += specs[i].w + 6;
    }
}

static size_t offset_from_mouse(const Editor *ed, int mx, int my, const EdLayout *L)
{
    int line = ed->scroll_line + (my - L->code_y - 4) / ED_LINE_H;
    int col = ed->scroll_col + (mx - (L->code_x + ED_PAD_X) + ENGINE_FONT_W / 2) / ENGINE_FONT_W;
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
    /* Vertical scrollbar hit */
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
    /* Horizontal scrollbar hit */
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
    /* Code area hit */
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
        "import", "let", "var", "func", "public", "private", "class", "for", "in",
        "if", "else", "guard", "while", "return", "true", "false", "nil", "effect"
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
            if (x + vc * ENGINE_FONT_W + ENGINE_FONT_W > max_x) return;
            fb_draw_char(fb, x + vc * ENGINE_FONT_W, y, s[i + k], col, 1);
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
    /* Recompute thumb positions after scroll clamp. */
    L = compute_layout(ed, x0, y0, w, h);
    cursor_line_col(ed, &cur_line, &cur_col);
    sel_bounds(ed, &sel_a, &sel_b);

    /* Panel background + left divider */
    fb_fill_rect(fb, x0, y0, w, h, 0xFF141A24u);
    fb_fill_rect(fb, x0, y0, 2, h, ed->focused ? 0xFF4A8FD9u : 0xFF2B3748u);

    /* Toolbar */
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

    /* Gutter */
    fb_fill_rect(fb, x0 + 2, L.code_y, ED_GUTTER_W - 2, L.code_h + ED_SCROLL_W, 0xFF10151Eu);

    /* Lines */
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
            /* Selection highlight on this line */
            if (sel_a < sel_b && sel_b > p && sel_a <= eol) {
                int hs = (int)(sel_a > p ? sel_a - p : 0) - ed->scroll_col;
                int he = (int)((sel_b < eol ? sel_b - p : (eol - p) + (sel_b > eol ? 1 : 0))) - ed->scroll_col;
                if (hs < 0) hs = 0;
                if (he > hs) {
                    int sx = text_x + hs * ENGINE_FONT_W;
                    int ex = text_x + he * ENGINE_FONT_W;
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
                    int cx = text_x + vc * ENGINE_FONT_W;
                    if (cx + 2 < max_x)
                        fb_fill_rect(fb, cx, ly - 1, 2, ED_LINE_H - 2, 0xFF7CC4FAu);
                }
            }
        }
        if (eol == ed->len) break;
        p = eol + 1;
        line++;
    }

    /* Vertical scrollbar */
    fb_fill_rect(fb, L.vbar_x, L.vbar_y, L.vbar_w, L.vbar_h, 0xFF0E131Cu);
    fb_fill_rect(fb, L.vbar_x, L.vbar_y, 1, L.vbar_h, 0xFF222D3Eu);
    fb_fill_rect(fb, L.vbar_x + 2, L.vthumb_y + 1, L.vbar_w - 4,
                 L.vthumb_h > 2 ? L.vthumb_h - 2 : L.vthumb_h,
                 ed->dragging_vbar ? 0xFF5FA3EAu : (L.max_scroll_line > 0 ? 0xFF394C66u : 0xFF202A38u));

    /* Horizontal scrollbar */
    fb_fill_rect(fb, L.hbar_x, L.hbar_y, L.hbar_w, L.hbar_h, 0xFF0E131Cu);
    fb_fill_rect(fb, L.hbar_x, L.hbar_y, L.hbar_w, 1, 0xFF222D3Eu);
    fb_fill_rect(fb, L.hthumb_x + 1, L.hbar_y + 2,
                 L.hthumb_w > 2 ? L.hthumb_w - 2 : L.hthumb_w, L.hbar_h - 4,
                 ed->dragging_hbar ? 0xFF5FA3EAu : (L.max_scroll_col > 0 ? 0xFF394C66u : 0xFF202A38u));

    /* Scrollbar corner */
    fb_fill_rect(fb, L.vbar_x, L.hbar_y, L.vbar_w, L.hbar_h, 0xFF101620u);

    /* Status / error bar */
    fb_fill_rect(fb, x0 + 2, y0 + h - ED_STATUS_H, w - 2, ED_STATUS_H,
                 ed->status_err ? 0xFF4A1820u : 0xFF192330u);
    fb_fill_rect(fb, x0 + 2, y0 + h - ED_STATUS_H, w - 2, 1,
                 ed->status_err ? 0xFFD9534Fu : 0xFF2C384Au);
    fb_draw_text_clipped(fb, x0 + 10, y0 + h - ED_STATUS_H + 10, ed->status, strlen(ed->status),
                         ed->status_err ? 0xFFFFD4D4u : 0xFF8BE2A8u, x0 + w - 10);
}
