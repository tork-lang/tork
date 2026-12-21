/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork debug (docs/toolchain/debug.md). The core runs the
** program as `tork run` does, compiled for debugging, and stops it in the
** runtime's hooks (docs/embedding/c-api.md): debugbreak at a breakpoint,
** debugstep while stepping, the error handler of the program's call for an
** error it does not catch, debugprotectederror for one it catches, and the
** interrupt the front end asks for. Each stop asks the front end what to do,
** with the thread stopped where it is, so nothing is resumed or unwound
** while the front end looks at frames.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_compile.h"
#include "tork_lib.h"
#include "debug.h"

#define MAXBREAK 256
#define CHUNKS "tork.debug.chunks"

typedef struct Break {
    char file[CLI_MAXPATH];
    int line;
    int at;                     /* the line it landed on, once loaded */
    char *cond, *hit, *log;     /* NULL when not set */
    unsigned hits;              /* times the condition held */
} Break;

typedef struct Source {
    struct Source *next;
    char *name;
    char *text;
    size_t len;
} Source;

struct Dbg {
    const Front *fe;
    void *ud;
    tk_State *L;                /* the program's state */
    tk_State *T;                /* the thread stopped, while stopped */
    int top;                    /* frames of T above the program's: the handler's */
    int mode;                   /* DBG_* while running, or -1 to stop at entry */
    int depth, line;            /* where the last stop was */
    const void *fn;             /* the function it was in */
    tk_State *at;               /* its thread */
    int leaving;                /* still on that line: a breakpoint covers every
                                   instruction of its line, so they don't stop */
    int busy;                   /* in a stop: hooks do nothing */
    int nouncaught, all;        /* errors that stop the program: not the uncaught ones, every one */
    int nodebug;                /* run as tork run does: nothing stops */
    Break bp[MAXBREAK];
    int nbp;
    Source *sources;
};

static Dbg dbg;

Dbg *dbg_handle(void)
{
    return &dbg;
}

void *dbg_ud(Dbg *D)
{
    return D->ud;
}

tk_State *dbg_thread(Dbg *D)
{
    return D->T;
}

const char *dbg_file(const char *source)
{
    return source && source[0] == '@' ? source + 1 : NULL;
}

/* Whether chunk name source is file: the same path, or one ends with the
   other after a '/'. */
static int samefile(const char *source, const char *file)
{
    const char *a = dbg_file(source);
    size_t n, m;
    if (a == NULL)
        return 0;
    while (a[0] == '.' && a[1] == '/')
        a += 2;
    while (file[0] == '.' && file[1] == '/')
        file += 2;
    n = strlen(a);
    m = strlen(file);
    if (n == m)
        return strcmp(a, file) == 0;
    if (n > m)
        return a[n - m - 1] == '/' && strcmp(a + n - m, file) == 0;
    return file[m - n - 1] == '/' && strcmp(file + m - n, a) == 0;
}

/* Sets a breakpoint in each loaded chunk of file; the line it lands on,
   or 0 when none is loaded. */
static int apply(Dbg *D, const char *file, int line, int on)
{
    tk_State *L = D->L;
    int got = 0;
    if (L == NULL)
        return 0; /* not started: applied when the files load */
    tk_getfield(L, TK_REGISTRYINDEX, CHUNKS);
    tk_pushnil(L);
    while (tk_next(L, -2)) {
        if (samefile(tk_tostring(L, -2), file)) {
            int at = tk_breakpoint(L, -1, line, on);
            if (got == 0 || (at > 0 && at < got))
                got = at;
        }
        tk_pop(L, 1);
    }
    tk_pop(L, 1);
    return got;
}

static char *copy(const char *s)
{
    char *p;
    if (s == NULL || *s == 0)
        return NULL;
    p = (char *)malloc(strlen(s) + 1);
    if (p)
        strcpy(p, s);
    return p;
}

static void unset(Break *b)
{
    free(b->cond);
    free(b->hit);
    free(b->log);
    b->cond = b->hit = b->log = NULL;
}

int dbg_breakwith(Dbg *D, const char *file, int line, const char *cond, const char *hit, const char *log)
{
    int i, got;
    Break *b = NULL;
    for (i = 0; i < D->nbp; i++)
        if (D->bp[i].line == line && strcmp(D->bp[i].file, file) == 0)
            b = &D->bp[i];
    if (b == NULL && D->nbp < MAXBREAK) {
        b = &D->bp[D->nbp++];
        memset(b, 0, sizeof *b);
        snprintf(b->file, CLI_MAXPATH, "%s", file);
        b->line = line;
    }
    if (b) {
        unset(b);
        b->cond = copy(cond);
        b->hit = copy(hit);
        b->log = copy(log);
        b->hits = 0;
    }
    got = apply(D, file, line, 1);
    if (b && got > 0)
        b->at = got;
    return got;
}

int dbg_break(Dbg *D, const char *file, int line)
{
    return dbg_breakwith(D, file, line, NULL, NULL, NULL);
}

void dbg_exceptions(Dbg *D, int uncaught, int all)
{
    D->nouncaught = !uncaught;
    D->all = all;
}

void dbg_clear(Dbg *D, const char *file, int line)
{
    int i;
    for (i = 0; i < D->nbp; i++)
        if (D->bp[i].line == line && strcmp(D->bp[i].file, file) == 0) {
            unset(&D->bp[i]);
            D->bp[i] = D->bp[--D->nbp];
            break;
        }
    apply(D, file, line, 0);
    /* Others on the same line of the same file stay. */
    for (i = 0; i < D->nbp; i++)
        if (strcmp(D->bp[i].file, file) == 0)
            apply(D, file, D->bp[i].line, 1);
}

void dbg_clearfile(Dbg *D, const char *file)
{
    while (D->nbp > 0) {
        int i;
        for (i = 0; i < D->nbp; i++)
            if (strcmp(D->bp[i].file, file) == 0)
                break;
        if (i == D->nbp)
            return;
        dbg_clear(D, file, D->bp[i].line);
    }
}

/* Every chunk loaded is kept by name, and gets the breakpoints of its
   file (docs/toolchain/debug.md). */
static void onload(tk_State *L, const char *chunkname)
{
    Dbg *D = &dbg;
    int i;
    tk_getfield(L, TK_REGISTRYINDEX, CHUNKS);
    tk_pushvalue(L, -2);
    tk_setfield(L, -2, chunkname);
    tk_pop(L, 1);
    for (i = 0; i < D->nbp; i++)
        if (samefile(chunkname, D->bp[i].file)) {
            int at = tk_breakpoint(L, -1, D->bp[i].line, 1);
            if (at > 0)
                D->bp[i].at = at;
        }
}

/* ---- Frames. ---- */

int dbg_frame(Dbg *D, int n, Frame *f)
{
    tk_Debug ar;
    int level;
    if (D->T == NULL || n < 0)
        return 0;
    level = D->top + n;
    if (!tk_getinfo(D->T, level, "sln", &ar))
        return 0;
    f->level = level;
    f->name = ar.name;
    f->source = ar.source;
    f->line = ar.currentline;
    f->isc = ar.what && strcmp(ar.what, "C") == 0;
    return 1;
}

/* Locals the compiler made for itself have names that are not names. */
static int realname(const char *s)
{
    return s && ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '_');
}

const char *dbg_local(Dbg *D, int n, int i)
{
    int k, seen = 0;
    if (n < 0)
        return NULL;
    for (k = 1;; k++) {
        const char *name = tk_getlocal(D->T, D->top + n, k);
        if (name == NULL)
            return NULL;
        if (realname(name) && ++seen == i)
            return name;
        tk_pop(D->T, 1);
    }
}

const char *dbg_upvalue(Dbg *D, int n, int i)
{
    tk_Debug ar;
    const char *name;
    if (n < 0 || !tk_getinfo(D->T, D->top + n, "f", &ar))
        return NULL;
    name = tk_getupvalue(D->T, -1, i);
    if (name == NULL) {
        tk_pop(D->T, 1);
        return NULL;
    }
    tk_remove(D->T, -2);
    return name;
}

int dbg_eval(Dbg *D, int n, const char *expr)
{
    tk_State *T = D->T;
    Buf b = {0};
    int env, base, i, status;
    const char *name;
    /* An environment of the frame's upvalues, then its locals (the later
       hide the earlier), falling back to the globals. */
    tk_createtable(T, 0, 0);
    env = tk_gettop(T);
    for (i = 1; (name = dbg_upvalue(D, n, i)) != NULL; i++)
        tk_setfield(T, env, name);
    for (i = 1; (name = dbg_local(D, n, i)) != NULL; i++)
        tk_setfield(T, env, name);
    tk_createtable(T, 0, 1);
    tk_pushvalue(T, TK_GLOBALSINDEX);
    tk_setfield(T, -2, "__index");
    tk_setmetatable(T, env);
    buf_add(&b, "return ", 7);
    buf_add(&b, expr, strlen(expr));
    status = tk_loadstring(T, "=print", b.p, b.n, env);
    buf_free(&b);
    tk_remove(T, env);
    if (status != TK_OK)
        return -1;
    base = tk_gettop(T);
    if (tk_pcall(T, 0, TK_MULTRET, TK_NOHANDLER) != TK_OK)
        return -1;
    return tk_gettop(T) - base + 1;
}

int dbg_setlocal(Dbg *D, int n, const char *name)
{
    tk_State *T = D->T;
    int k, found = 0;
    const char *nm;
    if (n < 0) {
        tk_pop(T, 1);
        return 0;
    }
    /* The innermost of that name: the last in scope. */
    for (k = 1; (nm = tk_getlocal(T, D->top + n, k)) != NULL; k++) {
        tk_pop(T, 1);
        if (strcmp(nm, name) == 0)
            found = k;
    }
    if (found == 0 || tk_setlocal(T, D->top + n, found) == NULL) {
        tk_pop(T, 1);
        return 0;
    }
    return 1;
}

int dbg_setupvalue(Dbg *D, int n, const char *name)
{
    tk_State *T = D->T;
    tk_Debug ar;
    int i;
    const char *nm;
    if (n < 0 || !tk_getinfo(T, D->top + n, "f", &ar)) {
        tk_pop(T, 1);
        return 0;
    }
    for (i = 1; (nm = tk_getupvalue(T, -1, i)) != NULL; i++) {
        tk_pop(T, 1);
        if (strcmp(nm, name) == 0) {
            tk_pushvalue(T, -2);
            tk_setupvalue(T, -2, i);
            tk_pop(T, 2);
            return 1;
        }
    }
    tk_pop(T, 2);
    return 0;
}

const char *dbg_sourceline(Dbg *D, const char *source, int line, size_t *len)
{
    const char *file = dbg_file(source), *p, *end;
    Source *s;
    *len = 0;
    if (file == NULL || line < 1)
        return "";
    for (s = D->sources; s; s = s->next)
        if (strcmp(s->name, file) == 0)
            break;
    if (s == NULL) {
        s = (Source *)calloc(1, sizeof *s);
        if (s == NULL)
            return "";
        s->name = (char *)malloc(strlen(file) + 1);
        if (s->name == NULL) {
            free(s);
            return "";
        }
        strcpy(s->name, file);
        s->text = cli_readfile(file, &s->len);
        s->next = D->sources;
        D->sources = s;
    }
    if (s->text == NULL)
        return "";
    for (p = s->text, end = p + s->len; p < end && line > 1; p++)
        if (*p == '\n')
            line--;
    if (line > 1)
        return "";
    file = p;
    while (p < end && *p != '\n' && *p != '\r')
        p++;
    *len = (size_t)(p - file);
    return file;
}

/* ---- Running. ---- */

/* Whether the thread runs a function other than the one a step began
   in, at the same depth: a call returned and another began. */
static int otherfunction(Dbg *D, tk_State *T)
{
    tk_Debug fr;
    const void *fn;
    if (!tk_getinfo(T, 0, "f", &fr))
        return 0;
    fn = tk_topointer(T, -1);
    tk_pop(T, 1);
    return fn != D->fn;
}

/* Runs on from a stop with action: past the rest of the line first. */
static void resume(Dbg *D, tk_State *T, int top, int action)
{
    tk_Debug ar;
    D->mode = action;
    D->at = T;
    D->depth = tk_stackdepth(T) - top;
    if (tk_getinfo(T, top, "lf", &ar)) {
        D->line = ar.currentline;
        D->fn = tk_topointer(T, -1);
        tk_pop(T, 1);
    } else {
        D->line = -1;
        D->fn = NULL;
    }
    /* Step until the line is left, then as the action says. */
    D->leaving = top == 0;
    tk_singlestep(T, action != DBG_CONTINUE || D->leaving);
}

/* Asks the front end, and sets up what it chose. */
static void stop(Dbg *D, tk_State *T, int top, const char *reason, const char *message)
{
    int action;
    tk_State *prevT = D->T;
    int prevtop = D->top;
    D->busy = 1;
    D->T = T;
    D->top = top;
    action = D->fe->stopped(D, reason, message);
    if (action == DBG_QUIT) {
        fflush(stdout);
        exit(0);
    }
    resume(D, T, top, action);
    D->T = prevT;
    D->top = prevtop;
    D->busy = 0;
}

/* Whether the values at base.. are a true condition (not false or nil). */
static int truthy(tk_State *T, int base, int n)
{
    return n > 0 && tk_toboolean(T, base);
}

/* Whether hits satisfies a hit condition: "n" or ">= n", "> n", "== n",
   "% n". */
static int hitok(const char *h, unsigned hits)
{
    unsigned long n;
    int op = 0;
    while (*h == ' ')
        h++;
    if (h[0] == '>' && h[1] == '=')
        h += 2;
    else if (h[0] == '>')
        op = '>', h++;
    else if (h[0] == '=' && h[1] == '=')
        op = '=', h += 2;
    else if (h[0] == '%')
        op = '%', h++;
    n = strtoul(h, NULL, 10);
    switch (op) {
    case '>': return hits > n;
    case '=': return hits == n;
    case '%': return n > 0 && hits % n == 0;
    default: return hits >= n;
    }
}

static int tostringprotected(tk_State *L)
{
    tkL_tolstring(L, 1, NULL);
    return 1;
}

/* A logpoint's message, each {expr} replaced by its values, {{ and }} by
   braces. */
static void logmessage(Dbg *D, tk_State *T, const char *m)
{
    Buf b = {0};
    while (*m) {
        if ((m[0] == '{' && m[1] == '{') || (m[0] == '}' && m[1] == '}')) {
            buf_add(&b, m, 1);
            m += 2;
        } else if (m[0] == '{' && strchr(m, '}')) {
            const char *end = strchr(m, '}');
            char *expr = (char *)malloc((size_t)(end - m));
            int base = tk_gettop(T) + 1, n, i;
            if (expr) {
                memcpy(expr, m + 1, (size_t)(end - m - 1));
                expr[end - m - 1] = 0;
                n = dbg_eval(D, 0, expr);
                for (i = 0; i < (n < 0 ? 1 : n); i++) {
                    size_t len = 0;
                    const char *s = NULL;
                    tk_pushcfunction(T, tostringprotected, "logpoint");
                    tk_pushvalue(T, base + i);
                    if (tk_pcall(T, 1, 1, TK_NOHANDLER) == TK_OK)
                        s = tk_tolstring(T, -1, &len);
                    else if (tk_type(T, -1) == TK_TSTRING)
                        s = tk_tolstring(T, -1, &len);
                    if (i)
                        buf_add(&b, ", ", 2);
                    if (s)
                        buf_add(&b, s, len);
                    else
                        buf_add(&b, "<error>", 7);
                    tk_pop(T, 1);
                }
                free(expr);
            }
            tk_settop(T, base - 1);
            m = end + 1;
        } else {
            buf_add(&b, m++, 1);
        }
    }
    buf_add(&b, "\n", 1);
    D->fe->output(D, b.p, b.n);
    buf_free(&b);
}

/* At a breakpoint of line: whether it stops. A breakpoint stops unless its
   condition is false or fails its hit condition; a logpoint prints instead.
   An error in a condition stops, with the error in *err (malloc'd). */
static int breaks(Dbg *D, tk_State *T, int line, char **err)
{
    tk_Debug ar;
    int i, any = 0, stopit = 0;
    if (!tk_getinfo(T, 0, "s", &ar))
        return 1;
    D->busy = 1;
    D->T = T;
    D->top = 0;
    for (i = 0; i < D->nbp; i++) {
        Break *b = &D->bp[i];
        if ((b->at ? b->at : b->line) != line || !samefile(ar.source, b->file))
            continue;
        any = 1;
        if (b->cond) {
            int base = tk_gettop(T) + 1, n = dbg_eval(D, 0, b->cond), ok = n >= 0 && truthy(T, base, n);
            if (n < 0 && *err == NULL)
                *err = copy(tk_tostring(T, -1) ? tk_tostring(T, -1) : "error in the condition");
            tk_settop(T, base - 1);
            if (n < 0) {
                stopit = 1;
                continue;
            }
            if (!ok)
                continue;
        }
        b->hits++;
        if (b->hit && !hitok(b->hit, b->hits))
            continue;
        if (b->log) {
            logmessage(D, T, b->log);
            continue;
        }
        stopit = 1;
    }
    D->T = NULL;
    D->busy = 0;
    return !any || stopit;
}

static void onbreak(tk_State *T, tk_Debug *ar)
{
    Dbg *D = &dbg;
    if (D->busy)
        return;
    if (D->leaving && T == D->at && tk_stackdepth(T) == D->depth && ar->currentline == D->line &&
        !otherfunction(D, T))
        return;
    D->leaving = 0;
    {
        char *err = NULL;
        if (breaks(D, T, ar->currentline, &err)) {
            stop(D, T, 0, "breakpoint", err);
        } else {
            /* Not stopping: past the rest of the line, as after a stop. */
            resume(D, T, 0, D->mode == -1 ? DBG_CONTINUE : D->mode);
        }
        free(err);
    }
}

static void onstep(tk_State *T, tk_Debug *ar)
{
    Dbg *D = &dbg;
    int depth, line = ar->currentline, stopnow = 0;
    if (D->busy || line < 0)
        return;
    depth = tk_stackdepth(T);
    if (D->leaving) {
        if (T == D->at && depth == D->depth && line == D->line && !otherfunction(D, T))
            return;
        D->leaving = 0;
        if (D->mode == DBG_CONTINUE) {
            tk_singlestep(T, 0);
            return;
        }
    }
    switch (D->mode) {
    case -1:
        stopnow = 1;
        break;
    case DBG_STEP:
        stopnow = depth != D->depth || line != D->line || otherfunction(D, T);
        break;
    case DBG_NEXT:
        stopnow = depth < D->depth || (depth == D->depth && (line != D->line || otherfunction(D, T)));
        break;
    case DBG_FINISH:
        stopnow = depth < D->depth;
        break;
    }
    if (stopnow)
        stop(D, T, 0, D->mode == -1 ? "entry" : "step", NULL);
}

/* The error handler of the program's call: stops before the stack
   unwinds, with the error's frames still there. */
static int onerror(tk_State *L)
{
    const char *msg = tk_tostring(L, 1);
    tk_Debug ar;
    int top = 1;
    /* Skip this handler and the C function that raised (error, assert). */
    while (tk_getinfo(L, top, "s", &ar) && ar.what && strcmp(ar.what, "C") == 0)
        top++;
    if (!dbg.busy && !dbg.nouncaught && !dbg.nodebug)
        stop(&dbg, L, top, "exception", msg ? msg : "(error object is not a string)");
    return 1;
}

/* An error a do/catch, try? or pcall catches, before its frames unwind. */
static void onprotected(tk_State *L)
{
    const char *msg;
    tk_Debug ar;
    int top = 0;
    if (dbg.busy || !dbg.all)
        return;
    msg = tk_tostring(L, -1);
    while (tk_getinfo(L, top, "s", &ar) && ar.what && strcmp(ar.what, "C") == 0)
        top++;
    stop(&dbg, L, top, "exception", msg ? msg : "(error object is not a string)");
}

/* The interrupt the front end asked for: the callback runs as a C function
   the interrupted frame called, at level 0. */
static void oninterrupt(tk_State *L, int gc)
{
    Dbg *D = &dbg;
    if (gc >= 0 || D->busy || D->fe->interrupted == NULL)
        return;
    D->busy = 1;
    if (D->fe->interrupted(D)) {
        D->busy = 0;
        stop(D, L, 1, "pause", NULL);
        return;
    }
    D->busy = 0;
}

/* print, sent to the front end. */
static int print(tk_State *L)
{
    Buf b = {0};
    int i, n = tk_gettop(L);
    for (i = 1; i <= n; i++) {
        size_t len;
        const char *s = tkL_tolstring(L, i, &len);
        if (i > 1)
            buf_add(&b, "\t", 1);
        buf_add(&b, s, len);
        tk_pop(L, 1);
    }
    buf_add(&b, "\n", 1);
    dbg.fe->output(&dbg, b.p, b.n);
    buf_free(&b);
    return 0;
}

/* The error on top, as one line of output. */
static void message(Dbg *D, tk_State *L)
{
    Buf b = {0};
    const char *msg = tk_tostring(L, -1);
    buf_add(&b, msg ? msg : "(error object is not a string)", strlen(msg ? msg : "(error object is not a string)"));
    buf_add(&b, "\n", 1);
    D->fe->output(D, b.p, b.n);
    buf_free(&b);
}

int dbg_run(const Front *fe, void *ud, int argc, char **argv, int stoponentry, const Launch *how)
{
    Dbg *D = &dbg;
    tk_State *L;
    int status, i, nodebug = how && how->nodebug;
    int prev_contracts = cli_checkcontracts;
    D->fe = fe;
    D->ud = ud;
    D->nodebug = nodebug;
    cli_debugging = !nodebug;
    cli_checkcontracts = how && how->check_contracts ? 1 : 0;
    cli_onload = nodebug ? NULL : onload;
    L = D->L = how && how->test ? cli_teststate(argv[0]) : cli_newstate(argc, argv, 1);
    tk_createtable(L, 0, 0);
    tk_setfield(L, TK_REGISTRYINDEX, CHUNKS);
    if (!nodebug) {
        tk_callbacks(L)->debugbreak = onbreak;
        tk_callbacks(L)->debugstep = onstep;
        tk_callbacks(L)->debugprotectederror = onprotected;
    }
    tk_setinterrupt(L, oninterrupt);
    tk_pushcfunction(L, print, "print");
    tk_setglobal(L, "print");
    if (fe->running)
        fe->running(D, L);
    if (how && how->test) {
        if (stoponentry && !nodebug) {
            D->mode = -1;
            tk_singlestep(L, 1);
        }
        status = cli_testfile(L, argv[0], how->filter);
        if (fe->running)
            fe->running(D, NULL);
        tk_close(L);
        D->L = NULL;
        cli_checkcontracts = prev_contracts;
        return status;
    }
    tk_pushcfunction(L, onerror, "onerror");
    status = cli_loadfile(L, argv[0], 0);
    if (status != TK_OK) {
        message(D, L);
        if (fe->running)
            fe->running(D, NULL);
        tk_close(L);
        D->L = NULL;
        cli_checkcontracts = prev_contracts;
        return 1;
    }
    for (i = 1; i < argc; i++)
        tk_pushstring(L, argv[i]);
    if (stoponentry && !nodebug) {
        D->mode = -1;
        tk_singlestep(L, 1);
    }
    status = tk_pcall(L, argc - 1, 0, 1);
    if (status == TK_OK) {
        cli_runtasks(L);
    } else {
        message(D, L);
    }
    if (fe->running)
        fe->running(D, NULL);
    tk_close(L);
    D->L = NULL;
    cli_checkcontracts = prev_contracts;
    return status == TK_OK ? 0 : 1;
}

/* ---- The command line (docs/toolchain/debug.md). ---- */

typedef struct Cli {
    int tty;
    int frame;                  /* selected frame */
    char last[64];              /* the last step command, for an empty line */
    int ended;                  /* input ended: run to the end */
} Cli;

static void say(const char *fmt, const char *a)
{
    printf(fmt, a);
}

static void where(Dbg *D, int n)
{
    Frame f;
    size_t len;
    const char *text;
    if (!dbg_frame(D, n, &f))
        return;
    text = dbg_sourceline(D, f.source, f.line, &len);
    while (len > 0 && (*text == ' ' || *text == '\t'))
        text++, len--;
    printf("%s:%d: %.*s\n", dbg_file(f.source) ? dbg_file(f.source) : f.source, f.line, (int)len, text);
}

static void values(Dbg *D, int idx)
{
    Buf b = {0};
    cli_addvalues(dbg_thread(D), idx, &b);
    printf("%.*s\n", (int)b.n, b.p ? b.p : "");
    buf_free(&b);
}

static void listvars(Dbg *D, int n, int upvalues)
{
    tk_State *T = dbg_thread(D);
    int i, any = 0;
    const char *name;
    for (i = 1; (name = upvalues ? dbg_upvalue(D, n, i) : dbg_local(D, n, i)) != NULL; i++) {
        Buf b = {0};
        cli_addvalues(T, tk_gettop(T), &b);
        printf("%s = %.*s\n", name, (int)b.n, b.p ? b.p : "");
        buf_free(&b);
        tk_pop(T, 1);
        any = 1;
    }
    if (!any)
        printf(upvalues ? "no upvalues\n" : "no locals\n");
}

static void backtrace(Dbg *D)
{
    Frame f;
    int n;
    for (n = 0; dbg_frame(D, n, &f); n++) {
        const char *file = dbg_file(f.source);
        if (f.isc)
            printf("#%d %s [C]\n", n, f.name ? f.name : "?");
        else
            printf("#%d %s at %s:%d\n", n, f.name ? f.name : "main chunk", file ? file : f.source, f.line);
    }
}

static void list(Dbg *D, int n)
{
    Frame f;
    int l;
    if (!dbg_frame(D, n, &f))
        return;
    for (l = f.line - 2; l <= f.line + 2; l++) {
        size_t len;
        const char *text = dbg_sourceline(D, f.source, l, &len);
        if (l < 1 || (len == 0 && l > f.line))
            continue;
        printf("%s%4d  %.*s\n", l == f.line ? "->" : "  ", l, (int)len, text);
    }
}

/* break [file:]line: the file defaults to the one stopped in. */
static void setbreak(Dbg *D, int n, const char *arg, int on)
{
    char file[CLI_MAXPATH];
    const char *colon = strrchr(arg, ':');
    int line, got;
    Frame f;
    if (colon) {
        snprintf(file, sizeof file, "%.*s", (int)(colon - arg), arg);
        line = atoi(colon + 1);
    } else {
        int k;
        file[0] = 0;
        for (k = n; dbg_frame(D, k, &f); k++)
            if (dbg_file(f.source)) {
                snprintf(file, sizeof file, "%s", dbg_file(f.source));
                break;
            }
        line = atoi(arg);
    }
    if (line < 1 || file[0] == 0) {
        printf("usage: break [file:]line\n");
        return;
    }
    if (!on) {
        dbg_clear(D, file, line);
        printf("deleted %s:%d\n", file, line);
        return;
    }
    got = dbg_break(D, file, line);
    if (got > 0)
        printf("breakpoint at %s:%d\n", file, got);
    else if (got == 0)
        printf("breakpoint at %s:%d, when the file loads\n", file, line);
    else
        printf("no code at or after %s:%d\n", file, line);
}

static int cmdis(const char *line, const char *a, const char *b)
{
    size_t n = strcspn(line, " \t");
    return (strlen(a) == n && strncmp(line, a, n) == 0) || (b && strlen(b) == n && strncmp(line, b, n) == 0);
}

static const char *rest(const char *line)
{
    line += strcspn(line, " \t");
    while (*line == ' ' || *line == '\t')
        line++;
    return line;
}

static int clistopped(Dbg *D, const char *reason, const char *message)
{
    Cli *C = (Cli *)dbg_ud(D);
    char line[4096];
    C->frame = 0;
    if (C->ended)
        return DBG_CONTINUE;
    if (message)
        printf("error: %s\n", message);
    else if (strcmp(reason, "breakpoint") == 0)
        printf("breakpoint ");
    where(D, 0);
    for (;;) {
        size_t n;
        if (C->tty) {
            fputs("(tork) ", stdout);
        }
        fflush(stdout);
        if (fgets(line, sizeof line, stdin) == NULL) {
            C->ended = 1;
            return DBG_CONTINUE;
        }
        n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' '))
            line[--n] = 0;
        if (n == 0) {
            if (C->last[0] == 0)
                continue;
            snprintf(line, sizeof line, "%s", C->last);
        }
        if (cmdis(line, "continue", "c"))
            return DBG_CONTINUE;
        if (cmdis(line, "step", "s")) {
            strcpy(C->last, "step");
            return DBG_STEP;
        }
        if (cmdis(line, "next", "n")) {
            strcpy(C->last, "next");
            return DBG_NEXT;
        }
        if (cmdis(line, "finish", NULL)) {
            strcpy(C->last, "finish");
            return DBG_FINISH;
        }
        if (cmdis(line, "quit", "q"))
            return DBG_QUIT;
        if (cmdis(line, "break", "b"))
            setbreak(D, C->frame, rest(line), 1);
        else if (cmdis(line, "delete", NULL))
            setbreak(D, C->frame, rest(line), 0);
        else if (cmdis(line, "backtrace", "bt"))
            backtrace(D);
        else if (cmdis(line, "frame", NULL)) {
            Frame f;
            int k = atoi(rest(line));
            if (dbg_frame(D, k, &f)) {
                C->frame = k;
                where(D, k);
            } else {
                printf("no frame %d\n", k);
            }
        } else if (cmdis(line, "locals", NULL))
            listvars(D, C->frame, 0);
        else if (cmdis(line, "upvalues", NULL))
            listvars(D, C->frame, 1);
        else if (cmdis(line, "list", NULL))
            list(D, C->frame);
        else if (cmdis(line, "print", "p")) {
            tk_State *T = dbg_thread(D);
            int base = tk_gettop(T) + 1, k = dbg_eval(D, C->frame, rest(line));
            if (k < 0)
                say("%s\n", tk_tostring(T, -1) ? tk_tostring(T, -1) : "error");
            else if (k > 0)
                values(D, base);
            else
                printf("no values\n");
            tk_settop(T, base - 1);
        } else if (cmdis(line, "help", "h"))
            printf("break [file:]line, delete [file:]line, continue, step, next, finish, backtrace, frame n,\n"
                   "locals, upvalues, print expr, list, quit\n");
        else
            printf("unknown command '%s' (help lists them)\n", line);
    }
}

static void clioutput(Dbg *D, const char *s, size_t len)
{
    (void)D;
    fwrite(s, 1, len, stdout);
}

int cmd_debug(int argc, char **argv)
{
    static const Front cli = {clistopped, clioutput, NULL, NULL};
    Cli C;
    Launch how = {0, 0, 0, NULL};
    int status;
    if (argc == 1 && strcmp(argv[0], "--dap") == 0)
        return dbg_dap();
    if (argc >= 1 && strcmp(argv[0], "--check-contracts") == 0) {
        how.check_contracts = 1;
        argc--;
        argv++;
    }
    if (argc < 1 || argv[0][0] == '-') {
        fprintf(stderr, "usage: tork debug [--check-contracts] <file.tork> [args...] | tork debug --dap\n");
        return 2;
    }
    memset(&C, 0, sizeof C);
    C.tty = cli_isatty(0);
    status = dbg_run(&cli, &C, argc, argv, 1, &how);
    printf("exited with status %d\n", status);
    fflush(stdout);
    return status;
}
