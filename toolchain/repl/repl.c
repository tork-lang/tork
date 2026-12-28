/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The REPL (docs/toolchain/repl.md): entries
** compiled one at a time, values printed as Tork literals, a line editor
** with history and completion, and the `:` commands; and the same session
** for editors with `--json`, an answer per request.
*/
#include <stdarg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_compile.h"
#include "tork_io.h"
#include "tork_lib.h"
#include "tork_inspect.h"
#include "../cli/cli.h"
#include "../check/check.h"
#include "term.h"

#define MAXLINE 4096
#define MAXHISTORY 1000

static tk_State *L;
static double t0;

/* --json (docs/toolchain/repl.md#for-editors): what the request being answered
   wrote, its values or its error, and the time it ran. */
static int json;
static Buf jout, jvalue, jerror;
static int hasvalue, haserror;
static double jseconds;

/* The REPL's own output: standard output, or the answer's. */
static void out(const char *s, size_t n)
{
    if (json)
        buf_add(&jout, s, n);
    else
        fwrite(s, 1, n, stdout);
}

static void say(const char *fmt, ...)
{
    char b[2048];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n > 0)
        out(b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1);
}

/* ---- Printing values (docs/toolchain/repl.md): as Inspect writes them
   (docs/batteries/inspect.md). ---- */

/* A completion: a name that is not a keyword. */
static int isname(const char *s, size_t len)
{
    static const char *const reserved[] = {
        "as", "async", "await", "break", "case", "catch", "class", "continue", "default", "deinit", "do",
        "else", "enum", "extension", "false", "for", "func", "guard", "if", "import", "in", "init", "is",
        "let", "nil", "override", "prefix", "private", "protocol", "public", "repeat", "return", "self",
        "static", "struct", "subscript", "super", "switch", "throw", "true", "try", "typealias", "var",
        "where", "while", NULL};
    size_t i;
    if (len == 0 || (s[0] >= '0' && s[0] <= '9'))
        return 0;
    for (i = 0; i < len; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    for (i = 0; reserved[i]; i++)
        if (strlen(reserved[i]) == len && memcmp(reserved[i], s, len) == 0)
            return 0;
    return 1;
}

void cli_addvalues(tk_State *L, int idx, Buf *b)
{
    size_t len;
    const char *s = tork_inspect_describe(L, idx, tk_gettop(L), &len);
    buf_add(b, s, len);
    tk_pop(L, 1);
}

/* Prints the values from idx to the top, one line. */
static void printvalues(int idx)
{
    Buf b = {0};
    if (idx > tk_gettop(L))
        return;
    if (json) {
        cli_addvalues(L, idx, &jvalue);
        hasvalue = 1;
        return;
    }
    cli_addvalues(L, idx, &b);
    buf_add(&b, "\n", 1);
    fwrite(b.p, 1, b.n, stdout);
    fflush(stdout);
    buf_free(&b);
}

/* ---- Entries (docs/toolchain/repl.md). ---- */

static void printerror(void)
{
    if (json) {
        const char *msg = tk_tostring(L, -1);
        msg = msg ? msg : "(error object is not a string)";
        jerror.n = 0;
        buf_add(&jerror, msg, strlen(msg));
        haserror = 1;
        tk_pop(L, 1);
        return;
    }
    fflush(stdout);
    cli_printerror(L);
    fflush(stderr);
    tk_pop(L, 1);
}

/* Whether a compile error means the entry is unfinished. */
static int unfinished(const char *msg)
{
    return cli_endswith(msg, "found the end of the file") || strstr(msg, "unfinished string") != NULL ||
           strstr(msg, "unfinished comment") != NULL;
}

/* Runs ready tasks without waiting for timers. */
static void steptasks(void)
{
    while (tk_taskstep(L, cli_monotonic(L) - t0, 0) > 0) {
        tork_io_poll(L, 0);
        if (tk_tasknext(L) == 0) continue;
        if (tork_io_pending(L) > 0) {
            tork_io_poll(L, -1);
            continue;
        }
        break;
    }
}

/* Types and imports of earlier entries: later entries call through them
   plainly, as through an import (docs/toolchain/repl.md). NULL-terminated. */
static char **plain;
static int nplain, plaincap;

static char **pendingimports;
static int npending;

static void rememberplain(const char *name)
{
    int i;
    for (i = 0; i < nplain; i++)
        if (strcmp(plain[i], name) == 0)
            return;
    if (nplain + 2 > plaincap) {
        plaincap = plaincap ? plaincap * 2 : 16;
        plain = (char **)realloc(plain, (size_t)plaincap * sizeof *plain);
        if (plain == NULL)
            exit(1);
    }
    plain[nplain] = (char *)malloc(strlen(name) + 1);
    if (plain[nplain] == NULL)
        exit(1);
    strcpy(plain[nplain++], name);
    plain[nplain] = NULL;
}

/* Selections are committed only after an entry runs successfully: the
   parser probes several candidate forms of an entry before running it. */
static void declared(void *ud, const char *name, int isplain)
{
    char *s = (char *)malloc(strlen(name) + 1);
    (void)ud;
    pendingimports = (char **)realloc(pendingimports, (size_t)(npending + 1) * sizeof *pendingimports);
    if (s == NULL || pendingimports == NULL)
        exit(1);
    strcpy(s, name);
    pendingimports[npending++] = s;
    if (isplain && !strchr(name, '.'))
        rememberplain(name);
}

static void commitimports(void)
{
    int i, j;
    for (i = 0; i < npending; i++) {
        char *s = pendingimports[i], *dot = strchr(s, '.');
        const char *name = dot ? dot + 1 : s;
        for (j = 0; j < nplain; j++) {
            const char *old = strchr(plain[j], '.');
            if (old && strcmp(old + 1, name) == 0) {
                free(plain[j]);
                plain[j] = plain[--nplain];
                plain[nplain] = NULL;
                break;
            }
        }
        if (dot)
            rememberplain(s);
        free(s);
    }
    npending = 0;
}

/* Loads head and the entry as one chunk, in the compiler's REPL mode:
   top-level declarations are also globals, so later entries see them. */
static int load(const char *head, const char *src, size_t len)
{
    Buf b = {0};
    tkc_Options opt;
    char *bc;
    size_t size;
    int status;
    while (npending)
        free(pendingimports[--npending]);
    buf_add(&b, head, strlen(head));
    buf_add(&b, src, len);
    memset(&opt, 0, sizeof opt);
    opt.optimize = 1;
    opt.debuginfo = 1;
    opt.repl = 1;
    opt.plainnames = (const char *const *)plain;
    opt.declared = declared;
    bc = tkc_compile(b.p, b.n, "@stdin", &opt, &size);
    buf_free(&b);
    if (bc == NULL) {
        tk_pushstring(L, "not enough memory");
        return TK_ERRMEM;
    }
    status = tk_load(L, "@stdin", bc, size, TK_GLOBALSINDEX);
    tkc_free(bc);
    return status;
}

/* --json: where the entry's last statement, an expression list, starts
   (docs/toolchain/repl.md#for-editors); the entry returns it. */
static size_t lastexpr;

/* Whether src compiles with head before it and tail after it (nothing
   runs). */
static int compiles(const char *head, const char *src, size_t len, const char *tail)
{
    Buf b = {0};
    int status;
    while (npending)
        free(pendingimports[--npending]);
    buf_add(&b, head, strlen(head));
    buf_add(&b, src, len);
    buf_add(&b, tail, strlen(tail));
    status = load("", b.p, b.n);
    tk_pop(L, 1);
    buf_free(&b);
    return status == TK_OK;
}

/* --json: the last line where statements end and an expression list
   starts, up to the end of src; (size_t)-1 when there is none. */
static size_t splitexpr(const char *src, size_t len)
{
    size_t at = len, tried = 0;
    while (at > 0 && tried < 200) {
        do
            at--;
        while (at > 0 && src[at - 1] != '\n');
        if (at == 0)
            break;
        tried++;
        /* The rest is an expression list: it compiles as a call's arguments. */
        if (compiles("return print(", src + at, len - at, "\n)") && compiles("", src, at, ""))
            return at;
    }
    return (size_t)-1;
}

/* Compiles an entry: 1 with the function on top, 0 when it is unfinished
   (nothing pushed), -1 on an error (printed). *expr tells whether it is an
   expression list: 1, or with --json 2 for statements that end with one
   (a call too), returned from lastexpr on. */
static int compile(const char *src, size_t len, int *expr)
{
    if (load("return ", src, len) == TK_OK) {
        *expr = 1;
        return 1;
    }
    tk_pop(L, 1);
    *expr = 0;
    if (json) {
        size_t at = splitexpr(src, len);
        if (at != (size_t)-1) {
            Buf b = {0};
            int status;
            buf_add(&b, src, at);
            buf_add(&b, "return ", 7);
            buf_add(&b, src + at, len - at);
            status = load("", b.p, b.n);
            buf_free(&b);
            if (status == TK_OK) {
                lastexpr = at;
                *expr = 2;
                return 1;
            }
            tk_pop(L, 1);
        }
    }
    if (load("", src, len) == TK_OK)
        return 1;
    return unfinished(tk_tostring(L, -1)) ? (tk_pop(L, 1), 0) : (printerror(), -1);
}

/* Runs the function on top and prints its values when expr. */
static double run(int expr)
{
    int base = tk_gettop(L);
    double start = cli_monotonic(L), took;
    if (tk_pcall(L, 0, TK_MULTRET, TK_NOHANDLER) != TK_OK) {
        took = cli_monotonic(L) - start;
        printerror();
        tk_settop(L, base - 1);
        return took;
    }
    commitimports();
    took = cli_monotonic(L) - start;
    jseconds = took;
    if (expr)
        printvalues(base);
    tk_settop(L, base - 1);
    steptasks();
    fflush(stdout);
    return took;
}

/* ---- :type (docs/toolchain/repl.md): the entries that compiled, checked in
   order by a session made at the first :type. ---- */

static Buf *entries;
static int nentries, capentries;
static tkt_Checker *checker;
static int checked;             /* entries the checker has seen */

static void keepentry(const char *src, size_t len, int expr)
{
    Buf b = {0};
    if (nentries == capentries) {
        int cap = capentries ? capentries * 2 : 16;
        Buf *p = (Buf *)realloc(entries, (size_t)cap * sizeof *p);
        if (p == NULL)
            return;
        entries = p;
        capentries = cap;
    }
    if (expr == 2) {
        buf_add(&b, src, lastexpr);
        buf_add(&b, "return ", 7);
        buf_add(&b, src + lastexpr, len - lastexpr);
    } else {
        if (expr)
            buf_add(&b, "return ", 7);
        buf_add(&b, src, len);
    }
    entries[nentries++] = b;
}

static void typewrite(void *ud, const char *s, size_t n)
{
    (void)ud;
    say("%.*s", (int)n, s);
}

static void typereport(void *ud, const tkt_Diagnostic *diagnostic)
{
    tkt_Diagnostic d = *diagnostic;
    (void)ud;
    d.chunk = "stdin";
    if (d.col > 8 && d.start >= 8 && d.end >= 8 && d.len >= 8) {
        d.col -= 8;
        d.start -= 8;
        d.end -= 8;
        d.src += 8;
        d.len -= 8;
        if (d.len && d.src[d.len - 1] == ')') d.len--;
    }
    tkt_renderdiagnostic(&d, d.line, d.col, NULL, cli_color(), typewrite, NULL);
}

static void showtype(const char *expr)
{
    char type[1000];
    if (checker == NULL)
        checker = check_session(typereport, NULL);
    if (checker == NULL) {
        say("not enough memory\n");
        return;
    }
    for (; checked < nentries; checked++)
        tkt_replentry(checker, entries[checked].p, entries[checked].n);
    if (tkt_repltype(checker, expr, strlen(expr), type, sizeof type) >= 0)
        say("%s\n", type);
}

static void evalnow(const char *src, int timed)
{
    int expr, r = compile(src, strlen(src), &expr);
    double took;
    if (r > 0)
        keepentry(src, strlen(src), expr);
    if (r == 0) {
        /* Unfinished even at the end: show why. */
        load("", src, strlen(src));
        printerror();
        return;
    }
    if (r < 0)
        return;
    took = run(expr);
    if (timed) {
        say("(%.3f ms)\n", took * 1e3);
        fflush(stdout);
    }
}

/* ---- Commands. ---- */

static const char help[] =
    "Enter Tork code: an expression prints its values; statements run.\n"
    "Declarations (let, var, func, class, enum, import) stay for\n"
    "later entries. Foundation, IO, System and Testing are imported.\n"
    "\n"
    "  :help           this list\n"
    "  :type expr      the type of expr, from the type checker\n"
    "  :disasm expr    the bytecode of a function\n"
    "  :load file      run a file in the session\n"
    "  :time expr      evaluate expr and show the time it took\n"
    "  :mem            the memory in use\n"
    "  :quit           leave (also Ctrl-D)\n";

static const char *arg(const char *line, const char *cmd)
{
    size_t n = strlen(cmd);
    if (strncmp(line, cmd, n) != 0 || (line[n] != 0 && line[n] != ' '))
        return NULL;
    line += n;
    while (*line == ' ')
        line++;
    return line;
}

/* Returns 0 to quit. */
static int command(const char *line)
{
    const char *a;
    if (arg(line, ":quit") || arg(line, ":q")) {
        return 0;
    } else if (arg(line, ":help")) {
        say("%s", help);
    } else if ((a = arg(line, ":type")) != NULL) {
        if (*a == 0)
            say(":type needs an expression\n");
        else
            showtype(a);
    } else if ((a = arg(line, ":disasm")) != NULL) {
        int expr = 0, r;
        if (*a == 0) {
            say(":disasm needs an expression\n");
        } else if ((r = compile(a, strlen(a), &expr)) <= 0 || !expr) {
            if (r > 0)
                tk_pop(L, 1);
            if (!expr)
                say(":disasm needs an expression\n");
        } else if (tk_pcall(L, 0, 1, TK_NOHANDLER) != TK_OK) {
            printerror();
        } else if (tk_type(L, -1) != TK_TFUNCTION || tk_iscfunction(L, -1)) {
            say(":disasm needs a Tork function, not %s\n", tk_iscfunction(L, -1) ? "a C function" : tkL_typename(L, -1));
            tk_pop(L, 1);
        } else {
            size_t n;
            const char *text;
            tk_disasm(L, -1);
            text = tk_tolstring(L, -1, &n);
            out(text, n);
            tk_pop(L, 2);
        }
    } else if ((a = arg(line, ":load")) != NULL) {
        if (*a == 0)
            say(":load needs a file\n");
        else if (cli_loadfile(L, a, 0) != TK_OK)
            printerror();
        else
            run(0);
    } else if ((a = arg(line, ":time")) != NULL) {
        evalnow(a, 1);
    } else if (arg(line, ":mem")) {
        say("%.1f KB in use\n", (double)tk_totalbytes(L, -1) / 1024);
    } else {
        say("unknown command %s (:help lists them)\n", line);
    }
    fflush(stdout);
    return 1;
}

/* ---- History. ---- */

static char *history[MAXHISTORY];
static int nhistory;
static char histpath[CLI_MAXPATH];

static void remember(const char *line, int save)
{
    FILE *f;
    if (*line == 0 || (nhistory > 0 && strcmp(history[nhistory - 1], line) == 0))
        return;
    if (nhistory == MAXHISTORY) {
        free(history[0]);
        memmove(history, history + 1, (MAXHISTORY - 1) * sizeof *history);
        nhistory--;
    }
    history[nhistory] = (char *)malloc(strlen(line) + 1);
    if (history[nhistory] == NULL)
        return;
    strcpy(history[nhistory++], line);
    if (save && histpath[0] && (f = fopen(histpath, "a")) != NULL) {
        fprintf(f, "%s\n", line);
        fclose(f);
        cli_restrictfile(histpath);
    }
}

static void loadhistory(void)
{
    const char *home = cli_home();
    size_t len;
    char *src, *p;
    int lines = 0, i;
    if (home == NULL)
        return;
    snprintf(histpath, sizeof histpath, "%s/.tork_history", home);
    src = cli_readfile(histpath, &len);
    if (src == NULL)
        return;
    for (p = src; p < src + len;) {
        char *e = memchr(p, '\n', (size_t)(src + len - p));
        if (e == NULL)
            e = src + len;
        *e = 0;
        remember(p, 0);
        lines++;
        p = e + 1;
    }
    free(src);
    if (lines > MAXHISTORY) {
        /* Keep the file to its last entries. */
        FILE *f = fopen(histpath, "w");
        if (f) {
            for (i = 0; i < nhistory; i++)
                fprintf(f, "%s\n", history[i]);
            fclose(f);
            cli_restrictfile(histpath);
        }
    }
}

/* ---- Completion. ---- */

static const char *const keywords[] = {
    "break", "case", "catch", "class", "continue", "default", "do", "else", "enum",
    "extension", "false", "for", "func", "guard", "if", "import", "in", "let", "nil", "protocol",
    "public", "repeat", "return", "self", "static", "struct", "switch", "throw", "true", "try",
    "var", "while", NULL};

typedef struct Matches {
    char **s;
    int n, cap;
} Matches;

static void match(Matches *m, const char *s, size_t len, const char *part, size_t plen)
{
    char *c;
    int i;
    if (len < plen || memcmp(s, part, plen) != 0)
        return;
    for (i = 0; i < m->n; i++)
        if (strlen(m->s[i]) == len && memcmp(m->s[i], s, len) == 0)
            return;
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 32;
        m->s = (char **)realloc(m->s, (size_t)m->cap * sizeof *m->s);
        if (m->s == NULL)
            exit(1);
    }
    c = (char *)malloc(len + 1);
    if (c == NULL)
        exit(1);
    memcpy(c, s, len);
    c[len] = 0;
    m->s[m->n++] = c;
}

static int bystr(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The names that complete word (a name or a dotted path), read with rawget
   so no code runs. Returns the length of the part being completed. */
static size_t complete(const char *word, size_t wlen, Matches *m)
{
    const char *dot = NULL, *p;
    size_t plen;
    int top = tk_gettop(L), i;
    for (p = word; p < word + wlen; p++)
        if (*p == '.')
            dot = p;
    tk_pushvalue(L, TK_GLOBALSINDEX);
    if (dot) {
        const char *s = word;
        while (s < dot) {
            const char *e = memchr(s, '.', (size_t)(dot - s));
            if (e == NULL)
                e = dot;
            if (!tk_istable(L, -1)) {
                tk_settop(L, top);
                return 0;
            }
            if (s == word) {
                for (i = 0; i < nplain; i++) {
                    const char *sep = strchr(plain[i], '.');
                    if (sep && strlen(sep + 1) == (size_t)(e - s) && memcmp(sep + 1, s, (size_t)(e - s)) == 0) {
                        tk_pushstring(L, "@");
                        tk_pushlstring(L, plain[i], (size_t)(sep - plain[i]));
                        tk_concat(L, 2);
                        tk_rawget(L, -2);
                        tk_remove(L, -2);
                        if (!tk_istable(L, -1)) {
                            tk_settop(L, top);
                            return 0;
                        }
                        break;
                    }
                }
            }
            tk_pushlstring(L, s, (size_t)(e - s));
            tk_rawget(L, -2);
            tk_remove(L, -2);
            s = e + 1;
        }
        p = dot + 1;
    } else {
        p = word;
        for (i = 0; keywords[i]; i++)
            match(m, keywords[i], strlen(keywords[i]), word, wlen);
        for (i = 0; i < nplain; i++) {
            const char *name = strchr(plain[i], '.');
            if (name)
                match(m, name + 1, strlen(name + 1), word, wlen);
        }
    }
    plen = (size_t)(word + wlen - p);
    if (tk_istable(L, -1)) {
        tk_pushnil(L);
        while (tk_next(L, -2)) {
            size_t kl;
            const char *k;
            tk_pop(L, 1);
            if (tk_type(L, -1) == TK_TSTRING && (k = tk_tolstring(L, -1, &kl)) != NULL && isname(k, kl))
                match(m, k, kl, p, plen);
        }
        /* Names a module loads on first use, listed in its metatable's
           __members (docs/batteries/foundation.md); read raw, so nothing loads. */
        if (tk_getmetatable(L, -1)) {
            tk_pushstring(L, "__members");
            if (tk_rawget(L, -2) == TK_TTABLE) {
                int j, n = (int)tk_objlen(L, -1);
                for (j = 1; j <= n; j++) {
                    size_t kl;
                    const char *k;
                    if (tk_rawgeti(L, -1, j) == TK_TSTRING && (k = tk_tolstring(L, -1, &kl)) != NULL)
                        match(m, k, kl, p, plen);
                    tk_pop(L, 1);
                }
            }
        }
    }
    tk_settop(L, top);
    if (m->n > 1)
        qsort(m->s, (size_t)m->n, sizeof *m->s, bystr);
    return plen;
}

/* ---- The line editor. ---- */

typedef struct Line {
    char buf[MAXLINE];
    size_t len, pos;
    const char *prompt;
} Line;

static size_t width(const char *s, size_t n)
{
    size_t i, w = 0;
    for (i = 0; i < n; i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80)
            w++;
    return w;
}

static void refresh(Line *l)
{
    Buf b = {0};
    char seq[32];
    int n;
    buf_add(&b, "\r", 1);
    buf_add(&b, l->prompt, strlen(l->prompt));
    buf_add(&b, l->buf, l->len);
    buf_add(&b, "\x1b[K\r", 4);
    n = snprintf(seq, sizeof seq, "\x1b[%uC", (unsigned)(width(l->prompt, strlen(l->prompt)) + width(l->buf, l->pos)));
    if (width(l->prompt, strlen(l->prompt)) + width(l->buf, l->pos) > 0)
        buf_add(&b, seq, (size_t)n);
    term_write(b.p, b.n);
    buf_free(&b);
}

static void insert(Line *l, const char *s, size_t n)
{
    if (l->len + n >= MAXLINE)
        return;
    memmove(l->buf + l->pos + n, l->buf + l->pos, l->len - l->pos);
    memcpy(l->buf + l->pos, s, n);
    l->len += n;
    l->pos += n;
}

static void erase(Line *l, size_t from, size_t to)
{
    memmove(l->buf + from, l->buf + to, l->len - to);
    l->len -= to - from;
    l->pos = from;
}

static size_t prevchar(const Line *l, size_t i)
{
    while (i > 0 && ((unsigned char)l->buf[--i] & 0xC0) == 0x80) {
    }
    return i;
}

static size_t nextchar(const Line *l, size_t i)
{
    if (i < l->len)
        i++;
    while (i < l->len && ((unsigned char)l->buf[i] & 0xC0) == 0x80)
        i++;
    return i;
}

static void tab(Line *l)
{
    Matches m = {NULL, 0, 0};
    size_t start = l->pos, plen;
    int i;
    while (start > 0) {
        char c = l->buf[start - 1];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.'))
            break;
        start--;
    }
    plen = complete(l->buf + start, l->pos - start, &m);
    if (m.n == 1) {
        insert(l, m.s[0] + plen, strlen(m.s[0]) - plen);
    } else if (m.n > 1) {
        size_t common = strlen(m.s[0]);
        for (i = 1; i < m.n; i++) {
            size_t j = 0;
            while (j < common && m.s[i][j] == m.s[0][j])
                j++;
            common = j;
        }
        if (common > plen) {
            insert(l, m.s[0] + plen, common - plen);
        } else {
            Buf b = {0};
            buf_add(&b, "\r\n", 2);
            for (i = 0; i < m.n; i++) {
                buf_add(&b, m.s[i], strlen(m.s[i]));
                buf_add(&b, i + 1 < m.n ? "  " : "\r\n", 2);
            }
            term_write(b.p, b.n);
            buf_free(&b);
        }
    }
    for (i = 0; i < m.n; i++)
        free(m.s[i]);
    free(m.s);
}

/* Reads a line into out; 0 at the end of input. */
static int editline(const char *prompt, char *out)
{
    Line l;
    int hist = nhistory, key;
    char saved[MAXLINE] = "";
    memset(&l, 0, sizeof l);
    l.prompt = prompt;
    term_write(prompt, strlen(prompt));
    for (;;) {
        key = term_key();
        switch (key) {
        case -1:
            return 0;
        case 4: /* Ctrl-D */
            if (l.len == 0) {
                term_write("\r\n", 2);
                return 0;
            }
            if (l.pos < l.len)
                erase(&l, l.pos, nextchar(&l, l.pos));
            break;
        case '\r':
        case '\n':
            l.buf[l.len] = 0;
            memcpy(out, l.buf, l.len + 1);
            term_write("\r\n", 2);
            return 1;
        case 3: /* Ctrl-C */
            term_write("^C\r\n", 4);
            l.len = l.pos = 0;
            out[0] = 0;
            term_write(prompt, strlen(prompt));
            continue;
        case 127:
        case 8:
            if (l.pos > 0)
                erase(&l, prevchar(&l, l.pos), l.pos);
            break;
        case KEY_DELETE:
            if (l.pos < l.len)
                erase(&l, l.pos, nextchar(&l, l.pos));
            break;
        case KEY_LEFT: case 2:
            l.pos = prevchar(&l, l.pos);
            break;
        case KEY_RIGHT: case 6:
            l.pos = nextchar(&l, l.pos);
            break;
        case KEY_HOME: case 1:
            l.pos = 0;
            break;
        case KEY_END: case 5:
            l.pos = l.len;
            break;
        case 11: /* Ctrl-K */
            l.len = l.pos;
            break;
        case 21: /* Ctrl-U */
            erase(&l, 0, l.pos);
            break;
        case 23: { /* Ctrl-W */
            size_t i = l.pos;
            while (i > 0 && l.buf[i - 1] == ' ')
                i--;
            while (i > 0 && l.buf[i - 1] != ' ')
                i--;
            erase(&l, i, l.pos);
            break;
        }
        case KEY_UP:
        case KEY_DOWN:
            if (key == KEY_UP && hist > 0) {
                if (hist == nhistory) {
                    memcpy(saved, l.buf, l.len);
                    saved[l.len] = 0;
                }
                hist--;
            } else if (key == KEY_DOWN && hist < nhistory) {
                hist++;
            } else {
                break;
            }
            snprintf(l.buf, sizeof l.buf, "%s", hist == nhistory ? saved : history[hist]);
            l.len = l.pos = strlen(l.buf);
            break;
        case '\t':
            tab(&l);
            break;
        default:
            if (key >= 32 && key < 256) {
                char c = (char)key;
                insert(&l, &c, 1);
            }
            break;
        }
        refresh(&l);
    }
}

/* ---- The loop. ---- */

static int readline(int tty, const char *prompt, char *out)
{
    size_t n;
    if (tty) {
        int ok;
        fflush(stdout);
        term_raw(1);
        ok = editline(prompt, out);
        term_raw(0);
        return ok;
    }
    if (fgets(out, MAXLINE, stdin) == NULL)
        return 0;
    n = strlen(out);
    if (n > 0 && out[n - 1] == '\n')
        out[--n] = 0;
    return 1;
}

/* ---- For editors (docs/toolchain/repl.md#for-editors). ---- */

/* print, into the answer's output. */
static int jprint(tk_State *T)
{
    int i, n = tk_gettop(T);
    for (i = 1; i <= n; i++) {
        size_t len;
        const char *s = tkL_tolstring(T, i, &len);
        if (i > 1)
            buf_add(&jout, "\t", 1);
        buf_add(&jout, s, len);
        tk_pop(T, 1);
    }
    buf_add(&jout, "\n", 1);
    return 0;
}

#define REPL_MAX_REQ (16u * 1024u * 1024u)

/* One line of standard input, bounded to REPL_MAX_REQ bytes; NULL at the end. */
static char *readrequest(void)
{
    Buf b = {0};
    char chunk[4096];
    int overflow = 0;
    while (fgets(chunk, sizeof chunk, stdin)) {
        size_t n = strlen(chunk);
        if (!overflow) {
            if (b.n + n > REPL_MAX_REQ)
                overflow = 1;
            else
                buf_add(&b, chunk, n);
        }
        if (n > 0 && chunk[n - 1] == '\n')
            break;
    }
    if (overflow) {
        buf_free(&b);
        return NULL;
    }
    if (b.n == 0) {
        buf_free(&b);
        return NULL;
    }
    buf_add(&b, "", 1);
    return b.p;
}

static void answer(const Json *id)
{
    Buf b = {0};
    char num[64];
    buf_add(&b, "{\"id\":", 6);
    if (id && id->type == JSON_STRING) {
        json_quote(&b, id->str, id->len);
    } else if (id && id->type == JSON_NUMBER && isfinite(id->num)) {
        snprintf(num, sizeof num, "%.17g", id->num);
        buf_add(&b, num, strlen(num));
    } else {
        buf_add(&b, "0", 1);
    }
    if (hasvalue) {
        buf_add(&b, ",\"value\":", 9);
        json_quote(&b, jvalue.p ? jvalue.p : "", jvalue.n);
    }
    if (haserror) {
        buf_add(&b, ",\"error\":", 9);
        json_quote(&b, jerror.p ? jerror.p : "", jerror.n);
    }
    buf_add(&b, ",\"output\":", 10);
    json_quote(&b, jout.p ? jout.p : "", jout.n);
    snprintf(num, sizeof num, ",\"seconds\":%.9g}\n", jseconds);
    buf_add(&b, num, strlen(num));
    fwrite(b.p, 1, b.n, stdout);
    fflush(stdout);
    buf_free(&b);
}

static void serve(void)
{
    char *line;
    int going = 1;
    tk_pushcfunction(L, jprint, "print");
    tk_setglobal(L, "print");
    while (going && (line = readrequest()) != NULL) {
        Json *req = json_parse(line, strlen(line));
        const char *code = req ? json_str(req, "code") : NULL;
        jout.n = jvalue.n = jerror.n = 0;
        hasvalue = haserror = 0;
        jseconds = 0;
        if (req == NULL || code == NULL) {
            static const char usage[] = "a request is {\"id\": ..., \"code\": \"...\"}";
            buf_add(&jerror, usage, sizeof usage - 1);
            haserror = 1;
        } else {
            const char *p = code;
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
                p++;
            if (*p == ':')
                going = command(p);
            else if (*p)
                evalnow(code, 0);
        }
        answer(req ? json_get(req, "id") : NULL);
        json_free(req);
        free(line);
    }
    buf_free(&jout);
    buf_free(&jvalue);
    buf_free(&jerror);
}

int cmd_repl(int argc, char **argv)
{
    static const char *const batteries[] = {"Foundation", "IO", "System", "Testing", NULL};
    char *args[1], line[MAXLINE];
    Buf entry = {0};
    int tty = cli_isatty(0) && cli_isatty(1), i;
    if (argc > 1 || (argc == 1 && strcmp(argv[0], "--json") != 0)) {
        fprintf(stderr, "usage: tork repl [--json]\n");
        return 2;
    }
    json = argc == 1;
    args[0] = (char *)"tork";
    L = cli_newstate(1, args, 1);
    t0 = cli_monotonic(L);
    for (i = 0; batteries[i]; i++) {
        if (tkL_findmodule(L, batteries[i])) {
            tk_setglobal(L, batteries[i]);
            declared(NULL, batteries[i], 1); /* called as through an import */
        }
    }
    if (json) {
        serve();
        tty = 0;
        goto done;
    }
    if (tty) {
        loadhistory();
        printf("Tork REPL. :help lists the commands, Ctrl-D leaves.\n");
    }
    while (readline(tty, entry.n ? "... " : "> ", line)) {
        int expr, r;
        if (entry.n == 0) {
            const char *p = line;
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p == 0)
                continue;
            if (tty)
                remember(line, 1);
            if (*p == ':') {
                if (!command(p))
                    break;
                continue;
            }
        } else {
            if (tty)
                remember(line, 1);
            if (line[0] == 0) {
                /* An empty line ends a continuation. */
                buf_add(&entry, "", 1);
                evalnow(entry.p, 0);
                entry.n = 0;
                continue;
            }
            buf_add(&entry, "\n", 1);
        }
        buf_add(&entry, line, strlen(line));
        r = compile(entry.p, entry.n, &expr);
        if (r == 0)
            continue;
        if (r > 0) {
            keepentry(entry.p, entry.n, expr);
            run(expr);
        }
        entry.n = 0;
    }
    if (entry.n > 0) {
        buf_add(&entry, "", 1);
        evalnow(entry.p, 0);
    }
done:
    buf_free(&entry);
    for (i = 0; i < nhistory; i++)
        free(history[i]);
    for (i = 0; i < nplain; i++)
        free(plain[i]);
    free(plain);
    while (npending)
        free(pendingimports[--npending]);
    free(pendingimports);
    tk_close(L);
    return 0;
}
