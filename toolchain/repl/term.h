/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The REPL's terminal calls, implemented per platform (term_posix.c).
*/
#ifndef TORK_TERM_H
#define TORK_TERM_H

#include <stddef.h>

/* Keys beyond bytes. */
enum {
    KEY_NONE = 1000,
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_DELETE
};

/* Raw mode on or off; 0 when the terminal refuses. */
int term_raw(int on);
/* The next byte or KEY_*, or -1 at the end of input. */
int term_key(void);
int term_columns(void);
void term_write(const char *s, size_t len);

#endif
