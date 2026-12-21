/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The REPL's terminal (POSIX): raw mode and key reading. The line editor
** itself is portable (repl.c).
*/
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "term.h"

static struct termios saved;
static int israw;

int term_raw(int on)
{
    if (on && !israw) {
        struct termios t;
        if (tcgetattr(STDIN_FILENO, &saved) != 0)
            return 0;
        t = saved;
        t.c_iflag &= (tcflag_t) ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
        t.c_cflag |= CS8;
        t.c_lflag &= (tcflag_t) ~(ECHO | ICANON | IEXTEN | ISIG);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSADRAIN, &t) != 0)
            return 0;
        israw = 1;
    } else if (!on && israw) {
        tcsetattr(STDIN_FILENO, TCSADRAIN, &saved);
        israw = 0;
    }
    return 1;
}

static int byte(void)
{
    unsigned char c;
    return read(STDIN_FILENO, &c, 1) == 1 ? c : -1;
}

int term_key(void)
{
    int c = byte(), d, e;
    if (c != 27)
        return c;
    d = byte();
    if (d != '[' && d != 'O')
        return d < 0 ? -1 : KEY_NONE;
    e = byte();
    if (e >= '0' && e <= '9') {
        int f = byte();
        if (f != '~')
            return KEY_NONE;
        switch (e) {
        case '1': case '7': return KEY_HOME;
        case '4': case '8': return KEY_END;
        case '3': return KEY_DELETE;
        default: return KEY_NONE;
        }
    }
    switch (e) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    default: return KEY_NONE;
    }
}

int term_columns(void)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return ws.ws_col;
    return 80;
}

void term_write(const char *s, size_t len)
{
    while (len > 0) {
        ssize_t n = write(STDOUT_FILENO, s, len);
        if (n <= 0)
            return;
        s += n;
        len -= (size_t)n;
    }
}
