/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork debug --dap (docs/toolchain/debug.md): the debugger over the Debug
** Adapter Protocol, on standard input and output. The program runs on this
** thread and a reader thread queues the requests (reader_posix.c); they are
** answered while the program is stopped, before it starts and after it
** ends, and while it runs at the interrupt each one asks for.
*/
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#endif

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#define chdir _chdir
#else
#include <unistd.h>
#endif

#include "tork.h"
#include "debug.h"

#define REFS "tork.dap.refs"
#define TABLEREF 100000 /* variablesReference of an expanded table: TABLEREF + its index */

typedef struct Dap {
    int seq;
    int nrefs;
    int launched, configured;
    int stoponentry;
    char program[CLI_MAXPATH];
    char **args;
    int nargs;
    Launch how;
    char filter[256];
    Json *pending;              /* a request put back until the next stop */
} Dap;

static Dap dap;

/* ---- Messages. ---- */

static void send(Buf *body)
{
    printf("Content-Length: %u\r\n\r\n%.*s", (unsigned)body->n, (int)body->n, body->p);
    fflush(stdout);
    buf_free(body);
}

static void addz(Buf *b, const char *s)
{
    buf_add(b, s, strlen(s));
}

/* The text built in b, terminated for reply and event. */
static const char *text(Buf *b)
{
    buf_add(b, "", 1);
    b->n--;
    return b->p;
}

static void addq(Buf *b, const char *s)
{
    json_quote(b, s, strlen(s));
}

static void addint(Buf *b, long v)
{
    char n[32];
    snprintf(n, sizeof n, "%ld", v);
    addz(b, n);
}

/* {"seq":n,"type":"response","request_seq":r,"success":ok,"command":c,"body": */
static void response(Buf *b, const Json *req, int ok)
{
    addz(b, "{\"seq\":");
    addint(b, ++dap.seq);
    addz(b, ",\"type\":\"response\",\"request_seq\":");
    addint(b, (long)json_num(req, "seq", 0));
    addz(b, ok ? ",\"success\":true,\"command\":" : ",\"success\":false,\"command\":");
    addq(b, json_str(req, "command") ? json_str(req, "command") : "");
}

static void reply(const Json *req, const char *body)
{
    Buf b = {0};
    response(&b, req, 1);
    if (body) {
        addz(&b, ",\"body\":");
        addz(&b, body);
    }
    addz(&b, "}");
    send(&b);
}

static void fail(const Json *req, const char *message)
{
    Buf b = {0};
    response(&b, req, 0);
    addz(&b, ",\"message\":");
    addq(&b, message);
    addz(&b, "}");
    send(&b);
}

static void event(const char *name, const char *body)
{
    Buf b = {0};
    addz(&b, "{\"seq\":");
    addint(&b, ++dap.seq);
    addz(&b, ",\"type\":\"event\",\"event\":");
    addq(&b, name);
    if (body) {
        addz(&b, ",\"body\":");
        addz(&b, body);
    }
    addz(&b, "}");
    send(&b);
}

/* The next request, waiting for one when wait is set; NULL at the end of
   input, or when none is queued and wait is not set. */
static Json *readmessage(int wait)
{
    if (dap.pending) {
        Json *j = dap.pending;
        dap.pending = NULL;
        return j;
    }
    for (;;) {
        size_t len = 0;
        char *body = dapq_pop(wait, &len);
        Json *j;
        if (body == NULL)
            return NULL;
        j = json_parse(body, len);
        free(body);
        if (j)
            return j;
    }
}

static int command(const Json *req, const char *name)
{
    const char *c = json_str(req, "command");
    return c && strcmp(c, name) == 0;
}

/* ---- Requests at any time. ---- */

static void initialize(const Json *req)
{
    reply(req, "{\"supportsConfigurationDoneRequest\":true,\"supportsEvaluateForHovers\":true,"
               "\"supportsConditionalBreakpoints\":true,\"supportsHitConditionalBreakpoints\":true,"
               "\"supportsLogPoints\":true,\"supportsSetVariable\":true,\"supportsTerminateRequest\":true,"
               "\"exceptionBreakpointFilters\":["
               "{\"filter\":\"uncaught\",\"label\":\"Uncaught Errors\",\"default\":true},"
               "{\"filter\":\"all\",\"label\":\"All Errors\",\"description\":"
               "\"Also errors that a do/catch, try? or pcall catches\",\"default\":false}]}");
    event("initialized", NULL);
}

static void setexceptions(Dbg *D, const Json *req)
{
    const Json *f = json_get(json_get(req, "arguments"), "filters");
    int uncaught = 0, all = 0;
    for (f = f && f->type == JSON_ARRAY ? f->child : NULL; f; f = f->next)
        if (f->type == JSON_STRING) {
            uncaught |= strcmp(f->str, "uncaught") == 0;
            all |= strcmp(f->str, "all") == 0;
        }
    dbg_exceptions(D, uncaught, all);
    reply(req, "{\"breakpoints\":[]}");
}

static void abspath(const char *file, char *out, size_t cap)
{
    char abs[CLI_MAXPATH];
    if (cli_realpath(file, abs, sizeof abs))
        snprintf(out, cap, "%s", abs);
    else
        snprintf(out, cap, "%s", file);
}

static void setbreakpoints(Dbg *D, const Json *req)
{
    const Json *args = json_get(req, "arguments"), *bps, *bp;
    const char *path = json_str(json_get(args, "source"), "path");
    Buf b = {0};
    int first = 1;
    if (path == NULL) {
        fail(req, "setBreakpoints needs a source path");
        return;
    }
    dbg_clearfile(D, path);
    addz(&b, "{\"breakpoints\":[");
    bps = json_get(args, "breakpoints");
    for (bp = bps && bps->type == JSON_ARRAY ? bps->child : NULL; bp; bp = bp->next) {
        int line = (int)json_num(bp, "line", 0),
            got = dbg_breakwith(D, path, line, json_str(bp, "condition"), json_str(bp, "hitCondition"),
                                json_str(bp, "logMessage"));
        if (!first)
            addz(&b, ",");
        first = 0;
        addz(&b, got < 0 ? "{\"verified\":false,\"line\":" : "{\"verified\":true,\"line\":");
        addint(&b, got > 0 ? got : line);
        addz(&b, "}");
    }
    addz(&b, "]}");
    reply(req, text(&b));
    buf_free(&b);
}

/* ---- While stopped. ---- */

static int stackframes(Dbg *D, Buf *b)
{
    Frame f;
    int n;
    for (n = 0; dbg_frame(D, n, &f); n++) {
        const char *file = dbg_file(f.source);
        if (n > 0)
            addz(b, ",");
        addz(b, "{\"id\":");
        addint(b, n);
        addz(b, ",\"name\":");
        addq(b, f.name ? f.name : f.isc ? "?" : "main chunk");
        addz(b, ",\"line\":");
        addint(b, f.line > 0 ? f.line : 0);
        addz(b, ",\"column\":1");
        if (file) {
            char abs[CLI_MAXPATH];
            const char *base = strrchr(file, '/');
            abspath(file, abs, sizeof abs);
            addz(b, ",\"source\":{\"name\":");
            addq(b, base ? base + 1 : file);
            addz(b, ",\"path\":");
            addq(b, abs);
            addz(b, "}");
        } else {
            addz(b, ",\"presentationHint\":\"subtle\"");
        }
        addz(b, "}");
    }
    return n;
}

/* Keeps a table for expanding later; its variablesReference. */
static int tableref(Dbg *D, int idx)
{
    tk_State *T = dbg_thread(D);
    idx = tk_absindex(T, idx);
    tk_getfield(T, TK_REGISTRYINDEX, REFS);
    tk_pushvalue(T, idx);
    tk_rawseti(T, -2, ++dap.nrefs);
    tk_pop(T, 1);
    return TABLEREF + dap.nrefs;
}

/* {"name":..,"value":..,"variablesReference":..} for the value on top
   (popped). */
static void variable(Dbg *D, Buf *b, const char *name, size_t namelen)
{
    tk_State *T = dbg_thread(D);
    Buf v = {0};
    int ref = tk_type(T, -1) == TK_TTABLE ? tableref(D, -1) : 0;
    cli_addvalues(T, tk_gettop(T), &v);
    addz(b, "{\"name\":");
    json_quote(b, name, namelen);
    addz(b, ",\"value\":");
    json_quote(b, v.p ? v.p : "", v.n);
    addz(b, ",\"variablesReference\":");
    addint(b, ref);
    addz(b, "}");
    buf_free(&v);
    tk_pop(T, 1);
}

static void variables(Dbg *D, const Json *req)
{
    int ref = (int)json_num(json_get(req, "arguments"), "variablesReference", 0), i, first = 1;
    tk_State *T = dbg_thread(D);
    const char *name;
    Buf b = {0};
    addz(&b, "{\"variables\":[");
    if (ref > TABLEREF) {
        int t;
        tk_getfield(T, TK_REGISTRYINDEX, REFS);
        tk_rawgeti(T, -1, ref - TABLEREF);
        t = tk_gettop(T);
        if (tk_type(T, t) == TK_TTABLE) {
            tk_pushnil(T);
            while (tk_next(T, t)) {
                Buf k = {0};
                tk_pushvalue(T, -2);
                if (tk_type(T, -1) == TK_TSTRING) {
                    size_t len;
                    const char *s = tk_tolstring(T, -1, &len);
                    buf_add(&k, s, len);
                } else {
                    buf_add(&k, "[", 1);
                    cli_addvalues(T, tk_gettop(T), &k);
                    buf_add(&k, "]", 1);
                }
                tk_pop(T, 1);
                if (!first)
                    addz(&b, ",");
                first = 0;
                variable(D, &b, k.p, k.n);
                buf_free(&k);
            }
        }
        tk_settop(T, t - 2);
    } else if (ref > 0) {
        int frame = (ref - 1) / 2, upvalues = (ref - 1) % 2;
        for (i = 1; (name = upvalues ? dbg_upvalue(D, frame, i) : dbg_local(D, frame, i)) != NULL; i++) {
            if (!first)
                addz(&b, ",");
            first = 0;
            variable(D, &b, name, strlen(name));
        }
    }
    addz(&b, "]}");
    reply(req, text(&b));
    buf_free(&b);
}

static void evaluate(Dbg *D, const Json *req)
{
    const Json *args = json_get(req, "arguments");
    const char *expr = json_str(args, "expression");
    int frame = (int)json_num(args, "frameId", 0), base, n;
    tk_State *T = dbg_thread(D);
    Buf b = {0}, v = {0};
    if (expr == NULL) {
        fail(req, "evaluate needs an expression");
        return;
    }
    base = tk_gettop(T) + 1;
    n = dbg_eval(D, frame, expr);
    if (n < 0) {
        fail(req, tk_tostring(T, -1) ? tk_tostring(T, -1) : "error");
        tk_settop(T, base - 1);
        return;
    }
    if (n > 0)
        cli_addvalues(T, base, &v);
    addz(&b, "{\"result\":");
    json_quote(&b, v.p ? v.p : "", v.n);
    addz(&b, ",\"variablesReference\":");
    addint(&b, n == 1 && tk_type(T, base) == TK_TTABLE ? tableref(D, base) : 0);
    addz(&b, "}");
    tk_settop(T, base - 1);
    reply(req, text(&b));
    buf_free(&b);
    buf_free(&v);
}

static int rawsetprotected(tk_State *L)
{
    tk_rawset(L, 1);
    return 0;
}

/* Sets a local, an upvalue or a table's key to the value of an
   expression (docs/toolchain/debug.md). */
static void setvariable(Dbg *D, const Json *req)
{
    const Json *args = json_get(req, "arguments");
    int ref = (int)json_num(args, "variablesReference", 0), frame = ref > 0 && ref <= TABLEREF ? (ref - 1) / 2 : 0;
    const char *name = json_str(args, "name"), *value = json_str(args, "value");
    tk_State *T = dbg_thread(D);
    int base = tk_gettop(T) + 1, n, ok = 1, sub = 0;
    Buf b = {0}, v = {0};
    if (name == NULL || value == NULL || ref <= 0) {
        fail(req, "setVariable needs a variable and a value");
        return;
    }
    n = dbg_eval(D, frame, value);
    if (n < 0) {
        fail(req, tk_tostring(T, -1) ? tk_tostring(T, -1) : "error");
        tk_settop(T, base - 1);
        return;
    }
    if (n == 0)
        tk_pushnil(T);
    tk_settop(T, base);
    if (ref > TABLEREF) {
        int t;
        tk_getfield(T, TK_REGISTRYINDEX, REFS);
        tk_rawgeti(T, -1, ref - TABLEREF);
        t = tk_gettop(T);
        ok = tk_type(T, t) == TK_TTABLE && !tk_getreadonly(T, t);
        if (ok && name[0] == '[' && strlen(name) > 2) {
            /* A key that is not a string, shown as [value]. */
            char *expr = (char *)malloc(strlen(name));
            if (expr) {
                memcpy(expr, name + 1, strlen(name) - 2);
                expr[strlen(name) - 2] = 0;
                ok = dbg_eval(D, frame, expr) > 0;
                free(expr);
            } else {
                ok = 0;
            }
            if (ok)
                tk_settop(T, t + 1);
        } else if (ok) {
            tk_pushstring(T, name);
        }
        if (ok) {
            /* Run tk_rawset protected so readonly tables / NaN keys / OOM never longjmp out of a debug hook. */
            int key = tk_gettop(T);
            tk_pushcfunction(T, rawsetprotected, "setVariable");
            tk_pushvalue(T, t);
            tk_pushvalue(T, key);
            tk_pushvalue(T, base);
            ok = tk_pcall(T, 3, 0, TK_NOHANDLER) == TK_OK;
        }
    } else {
        tk_pushvalue(T, base);
        ok = (ref - 1) % 2 ? dbg_setupvalue(D, frame, name) : dbg_setlocal(D, frame, name);
    }
    tk_settop(T, base);
    if (!ok) {
        tk_settop(T, base - 1);
        fail(req, "no such variable");
        return;
    }
    cli_addvalues(T, base, &v);
    if (tk_type(T, base) == TK_TTABLE)
        sub = tableref(D, base);
    addz(&b, "{\"value\":");
    json_quote(&b, v.p ? v.p : "", v.n);
    addz(&b, ",\"variablesReference\":");
    addint(&b, sub);
    addz(&b, "}");
    tk_settop(T, base - 1);
    reply(req, text(&b));
    buf_free(&b);
    buf_free(&v);
}

static void stoppedevent(const char *reason, const char *message)
{
    Buf b = {0};
    addz(&b, "{\"reason\":");
    addq(&b, reason);
    addz(&b, ",\"threadId\":1,\"allThreadsStopped\":true");
    if (message) {
        addz(&b, ",\"description\":\"error\",\"text\":");
        addq(&b, message);
    }
    addz(&b, "}");
    event("stopped", text(&b));
    buf_free(&b);
}

static int stopped(Dbg *D, const char *reason, const char *message)
{
    tk_State *T = dbg_thread(D);
    tk_createtable(T, 0, 0);
    tk_setfield(T, TK_REGISTRYINDEX, REFS);
    dap.nrefs = 0;
    stoppedevent(reason, message);
    for (;;) {
        Json *req = readmessage(1);
        int action = -1;
        if (req == NULL)
            return DBG_QUIT;
        if (command(req, "threads")) {
            reply(req, "{\"threads\":[{\"id\":1,\"name\":\"main\"}]}");
        } else if (command(req, "stackTrace")) {
            Buf b = {0};
            int n;
            addz(&b, "{\"stackFrames\":[");
            n = stackframes(D, &b);
            addz(&b, "],\"totalFrames\":");
            addint(&b, n);
            addz(&b, "}");
            reply(req, text(&b));
            buf_free(&b);
        } else if (command(req, "scopes")) {
            int f = (int)json_num(json_get(req, "arguments"), "frameId", 0);
            char body[256];
            if (f < 0 || f >= TABLEREF / 2) {
                fail(req, "invalid frameId");
            } else {
                snprintf(body, sizeof body,
                         "{\"scopes\":[{\"name\":\"Locals\",\"variablesReference\":%d,\"expensive\":false},"
                         "{\"name\":\"Upvalues\",\"variablesReference\":%d,\"expensive\":false}]}",
                         2 * f + 1, 2 * f + 2);
                reply(req, body);
            }
        } else if (command(req, "variables")) {
            variables(D, req);
        } else if (command(req, "evaluate")) {
            evaluate(D, req);
        } else if (command(req, "setBreakpoints")) {
            setbreakpoints(D, req);
        } else if (command(req, "setExceptionBreakpoints")) {
            setexceptions(D, req);
        } else if (command(req, "setVariable")) {
            setvariable(D, req);
        } else if (command(req, "pause")) {
            reply(req, NULL);
        } else if (command(req, "continue")) {
            reply(req, "{\"allThreadsContinued\":true}");
            action = DBG_CONTINUE;
        } else if (command(req, "next")) {
            reply(req, NULL);
            action = DBG_NEXT;
        } else if (command(req, "stepIn")) {
            reply(req, NULL);
            action = DBG_STEP;
        } else if (command(req, "stepOut")) {
            reply(req, NULL);
            action = DBG_FINISH;
        } else if (command(req, "disconnect") || command(req, "terminate")) {
            reply(req, NULL);
            action = DBG_QUIT;
        } else {
            fail(req, "not supported while stopped");
        }
        json_free(req);
        if (action >= 0)
            return action;
    }
}

static void output(Dbg *D, const char *s, size_t len)
{
    Buf b = {0};
    (void)D;
    addz(&b, "{\"category\":\"stdout\",\"output\":");
    json_quote(&b, s, len);
    addz(&b, "}");
    event("output", text(&b));
    buf_free(&b);
}

/* ---- While running. ---- */

static void wake(void *L)
{
    tk_requestinterrupt((tk_State *)L);
}

/* The program's state, for the reader's interrupts. */
static void running(Dbg *D, tk_State *L)
{
    (void)D;
    dapq_wake(L ? wake : NULL, L);
}

/* The requests queued while the program runs; 1 for a pause. The first
   that needs a stop (and those after it) wait for one. */
static int interrupted(Dbg *D)
{
    Json *req;
    while (dap.pending == NULL && (req = readmessage(0)) != NULL) {
        int pause = 0;
        if (command(req, "setBreakpoints"))
            setbreakpoints(D, req);
        else if (command(req, "setExceptionBreakpoints"))
            setexceptions(D, req);
        else if (command(req, "threads"))
            reply(req, "{\"threads\":[{\"id\":1,\"name\":\"main\"}]}");
        else if (command(req, "pause")) {
            reply(req, NULL);
            pause = !dap.how.nodebug;
        } else if (command(req, "disconnect") || command(req, "terminate")) {
            reply(req, NULL);
            fflush(stdout);
            _exit(0);
        } else {
            dap.pending = req;
            return 0;
        }
        json_free(req);
        if (pause)
            return 1;
    }
    return 0;
}

/* ---- The session. ---- */

static void launch(const Json *req)
{
    const Json *args = json_get(req, "arguments"), *a;
    const char *program = json_str(args, "program"), *cwd = json_str(args, "cwd");
    int n = 0;
    if (program == NULL) {
        fail(req, "launch needs a program");
        return;
    }
    if (cwd && chdir(cwd) != 0) {
        fail(req, "cannot change to the launch's cwd");
        return;
    }
    snprintf(dap.program, sizeof dap.program, "%s", program);
    dap.stoponentry = json_get(args, "stopOnEntry") && json_num(args, "stopOnEntry", 0) != 0;
    dap.how.nodebug = json_get(args, "noDebug") && json_num(args, "noDebug", 0) != 0;
    dap.how.test = json_get(args, "test") && json_num(args, "test", 0) != 0;
    dap.how.check_contracts = json_get(args, "checkContracts") && json_num(args, "checkContracts", 0) != 0;
    if (json_str(args, "filter")) {
        snprintf(dap.filter, sizeof dap.filter, "%s", json_str(args, "filter"));
        dap.how.filter = dap.filter;
    }
    a = json_get(args, "args");
    for (a = a && a->type == JSON_ARRAY ? a->child : NULL; a; a = a->next)
        n++;
    free(dap.args);
    dap.args = (char **)calloc((size_t)n + 2, sizeof *dap.args);
    if (dap.args == NULL) {
        fail(req, "not enough memory");
        return;
    }
    dap.args[0] = dap.program;
    a = json_get(args, "args");
    for (a = a && a->type == JSON_ARRAY ? a->child : NULL, n = 1; a; a = a->next)
        if (a->type == JSON_STRING)
            dap.args[n++] = a->str;
    dap.nargs = n;
    dap.launched = 1;
    reply(req, NULL);
}

int dbg_dap(void)
{
    static const Front fe = {stopped, output, interrupted, running};
    Json *req, *launchreq = NULL;
    int status;
    char body[64];
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (!dapq_start())
        return 1;
    /* Until launch and configurationDone have both come. */
    while (!(dap.launched && dap.configured)) {
        req = readmessage(1);
        if (req == NULL)
            return 1;
        if (command(req, "initialize"))
            initialize(req);
        else if (command(req, "launch")) {
            json_free(launchreq);
            free(dap.args);
            dap.args = NULL;
            launch(req);
            launchreq = req;
            continue;
        } else if (command(req, "setBreakpoints"))
            setbreakpoints(dbg_handle(), req);
        else if (command(req, "setExceptionBreakpoints"))
            setexceptions(dbg_handle(), req);
        else if (command(req, "configurationDone")) {
            dap.configured = 1;
            reply(req, NULL);
        } else if (command(req, "threads"))
            reply(req, "{\"threads\":[{\"id\":1,\"name\":\"main\"}]}");
        else if (command(req, "disconnect")) {
            reply(req, NULL);
            json_free(req);
            return 0;
        } else
            fail(req, "not supported before the program starts");
        json_free(req);
    }
    status = dbg_run(&fe, NULL, dap.nargs, dap.args, dap.stoponentry, &dap.how);
    snprintf(body, sizeof body, "{\"exitCode\":%d}", status);
    event("exited", body);
    event("terminated", NULL);
    /* Until the client disconnects. */
    while ((req = readmessage(1)) != NULL) {
        int done = command(req, "disconnect") || command(req, "terminate");
        if (done)
            reply(req, NULL);
        else
            fail(req, "the program has ended");
        json_free(req);
        if (done)
            break;
    }
    json_free(launchreq);
    free(dap.args);
    dap.args = NULL;
    return status;
}
