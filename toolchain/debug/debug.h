/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The debugger (docs/toolchain/debug.md): a core that runs the
** program in its hooks, and two front ends, the command line (debug.c)
** and the Debug Adapter Protocol (dap.c).
*/
#ifndef TORK_DEBUG_H
#define TORK_DEBUG_H

#include "tork.h"
#include "../cli/cli.h"

#ifdef DBG_CONTINUE
#undef DBG_CONTINUE
#endif
enum { DBG_CONTINUE, DBG_STEP, DBG_NEXT, DBG_FINISH, DBG_QUIT };

typedef struct Dbg Dbg;

typedef struct Front {
    /* The program stopped ("entry", "breakpoint", "step" or "exception",
       with the error's message); returns what to do next. */
    int (*stopped)(Dbg *D, const char *reason, const char *message);
    /* Text the program prints, and logpoints' messages. */
    void (*output)(Dbg *D, const char *s, size_t len);
    /* While the program runs, after an interrupt the front end asked for
       (tk_requestinterrupt on the state it was given): returns 1 to stop
       it ("pause"). May be NULL. */
    int (*interrupted)(Dbg *D);
    /* The program's state once it exists, then NULL before it is closed.
       May be NULL. */
    void (*running)(Dbg *D, tk_State *L);
} Front;

typedef struct Frame {
    int level;                  /* tk_getinfo level on the stopped thread */
    const char *name;           /* NULL for the main chunk */
    const char *source;         /* the chunk name, "@file" for files */
    int line;
    int isc;
} Frame;

/* How dbg_run runs the program: as tork run does with no hooks
   (nodebug), or as a test file of tork test, with filter. */
typedef struct Launch {
    int nodebug;
    int test;
    int check_contracts;
    const char *filter;
} Launch;

/* Starts the program (argv[0] its file) and runs it to its end; returns
   its exit status. how may be NULL. */
int dbg_run(const Front *fe, void *ud, int argc, char **argv, int stoponentry, const Launch *how);
void *dbg_ud(Dbg *D);

/* Breakpoints by file (as given, matched against chunk names by suffix)
   and line: returns the line it is set on, 0 while the file is not loaded,
   or -1 when the file has no code at or after that line. */
int dbg_break(Dbg *D, const char *file, int line);
/* The same, with a condition, a hit condition ("n", ">= n", "> n", "== n",
   "% n") and a log message whose {expr} are evaluated; each may be NULL. */
int dbg_breakwith(Dbg *D, const char *file, int line, const char *cond, const char *hit, const char *log);
void dbg_clear(Dbg *D, const char *file, int line);
/* Removes every breakpoint of a file. */
void dbg_clearfile(Dbg *D, const char *file);
/* Which errors stop the program: those it does not catch (the default),
   and those a do/catch, try? or pcall catches. */
void dbg_exceptions(Dbg *D, int uncaught, int all);

/* The frames of the stopped thread, innermost first: frame n into *f;
   0 past the last. */
int dbg_frame(Dbg *D, int n, Frame *f);
/* Pushes local or upvalue i (from 1) of frame n onto the stopped thread
   and returns its name; NULL past the last. */
const char *dbg_local(Dbg *D, int n, int i);
const char *dbg_upvalue(Dbg *D, int n, int i);
/* The stopped thread, for reading pushed values. */
tk_State *dbg_thread(Dbg *D);
/* Evaluates expr with frame n's locals and upvalues in scope: pushes its
   values and returns how many, or -1 with the message pushed. */
int dbg_eval(Dbg *D, int n, const char *expr);
/* Sets frame n's local or upvalue name to the value on top (popped);
   0 when there is none. */
int dbg_setlocal(Dbg *D, int n, const char *name);
int dbg_setupvalue(Dbg *D, int n, const char *name);
/* A source line of a file ("" when there is none). */
const char *dbg_sourceline(Dbg *D, const char *source, int line, size_t *len);
/* The file name of a chunk name: "file" for "@file", else NULL. */
const char *dbg_file(const char *source);

/* The debugger, for breakpoints set before the program starts. */
Dbg *dbg_handle(void);
int dbg_dap(void);

/* The DAP reader (reader_posix.c): a thread queues every message of
   standard input. dapq_pop takes the next body (malloc'd), waiting for
   one when wait is set, or NULL (none, or the end of input). After each
   message the reader calls the wake function, under the lock that
   dapq_wake sets it under. */
int dapq_start(void);
char *dapq_pop(int wait, size_t *len);
void dapq_wake(void (*fn)(void *arg), void *arg);

#endif
