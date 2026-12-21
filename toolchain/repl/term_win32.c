/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The REPL's terminal (Win32): raw console input and key reading.
** Mirrors term_posix.c behind term.h.
*/
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>

#include "term.h"

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif

static DWORD saved_in;
static DWORD saved_out;
static int israw;
static int has_out;

int term_raw(int on)
{
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
    if (on && !israw) {
        DWORD mode;
        if (hin == INVALID_HANDLE_VALUE || !GetConsoleMode(hin, &saved_in))
            return 0;
        mode = saved_in & ~(DWORD)(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT);
        if (!SetConsoleMode(hin, mode))
            return 0;
        has_out = 0;
        if (hout != INVALID_HANDLE_VALUE && GetConsoleMode(hout, &saved_out)) {
            has_out = 1;
            SetConsoleMode(hout, saved_out | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
        israw = 1;
    } else if (!on && israw) {
        if (hin != INVALID_HANDLE_VALUE)
            SetConsoleMode(hin, saved_in);
        if (has_out && hout != INVALID_HANDLE_VALUE)
            SetConsoleMode(hout, saved_out);
        israw = 0;
        has_out = 0;
    }
    return 1;
}

int term_key(void)
{
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    if (hin == INVALID_HANDLE_VALUE)
        return -1;
    for (;;) {
        INPUT_RECORD rec;
        DWORD n = 0;
        if (!ReadConsoleInputA(hin, &rec, 1, &n) || n == 0)
            return -1;
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown)
            continue;
        switch (rec.Event.KeyEvent.wVirtualKeyCode) {
        case VK_UP:     return KEY_UP;
        case VK_DOWN:   return KEY_DOWN;
        case VK_LEFT:   return KEY_LEFT;
        case VK_RIGHT:  return KEY_RIGHT;
        case VK_HOME:   return KEY_HOME;
        case VK_END:    return KEY_END;
        case VK_DELETE: return KEY_DELETE;
        default: {
            unsigned char ch = (unsigned char)rec.Event.KeyEvent.uChar.AsciiChar;
            if (ch != 0)
                return (int)ch;
            break;
        }
        }
    }
}

int term_columns(void)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hout != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo(hout, &info)) {
        int cols = (int)(info.srWindow.Right - info.srWindow.Left + 1);
        if (cols > 0)
            return cols;
    }
    return 80;
}

void term_write(const char *s, size_t len)
{
    while (len > 0) {
        unsigned chunk = len > 65536u ? 65536u : (unsigned)len;
        int n = _write(1, s, chunk);
        if (n <= 0)
            return;
        s += n;
        len -= (size_t)n;
    }
}
