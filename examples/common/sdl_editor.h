/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Shared SDL3 keyboard-editing dispatcher for the in-window live Tork editor.
** Include only in native SDL3 translation units (after <SDL3/SDL.h>).
*/
#ifndef TORK_EXAMPLES_SDL_EDITOR_H
#define TORK_EXAMPLES_SDL_EDITOR_H

#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "live_editor.h"

/* Handles standard editing keys when the editor is visible and focused.
   Returns 1 if the key was consumed by the editor, 0 otherwise. */
static int editor_handle_sdl_key(Editor *ed, SDL_Keycode key, SDL_Keymod mod)
{
    int cmd = (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
    int shift = (mod & SDL_KMOD_SHIFT) != 0;
    int word = (mod & SDL_KMOD_ALT) != 0;

    if (!ed->visible || !ed->focused) return 0;

    if (cmd && key == SDLK_A) {
        editor_select_all(ed);
    } else if (cmd && key == SDLK_C) {
        char *sel = editor_copy_selection(ed);
        if (sel) { SDL_SetClipboardText(sel); free(sel); }
    } else if (cmd && key == SDLK_X) {
        char *sel = editor_copy_selection(ed);
        if (sel) { SDL_SetClipboardText(sel); free(sel); editor_delete_selection(ed); }
    } else if (cmd && key == SDLK_V) {
        char *clip = SDL_GetClipboardText();
        if (clip) { editor_insert_text(ed, clip, strlen(clip)); SDL_free(clip); }
    } else if (key == SDLK_BACKSPACE) {
        editor_backspace(ed);
    } else if (key == SDLK_DELETE) {
        editor_delete(ed);
    } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
        editor_newline(ed);
    } else if (key == SDLK_TAB) {
        editor_insert_text(ed, "    ", 4);
    } else if (key == SDLK_LEFT) {
        if (cmd) editor_move_home(ed, shift);
        else editor_move_left(ed, shift, word);
    } else if (key == SDLK_RIGHT) {
        if (cmd) editor_move_end(ed, shift);
        else editor_move_right(ed, shift, word);
    } else if (key == SDLK_UP) {
        editor_move_up(ed, shift);
    } else if (key == SDLK_DOWN) {
        editor_move_down(ed, shift);
    } else if (key == SDLK_HOME) {
        editor_move_home(ed, shift);
    } else if (key == SDLK_END) {
        editor_move_end(ed, shift);
    } else if (key == SDLK_PAGEUP) {
        editor_move_page(ed, -15, shift);
    } else if (key == SDLK_PAGEDOWN) {
        editor_move_page(ed, 15, shift);
    } else {
        return 0;
    }
    return 1;
}

#endif
