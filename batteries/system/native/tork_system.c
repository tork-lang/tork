/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** System battery, native part (docs/batteries/system.md): processes, pipes,
** the environment and command-line arguments on POSIX. File I/O and FileHandle
** live in the IO battery (batteries/io/include/tork_io.h).
*/
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#include "tork.h"
#include "tork_lib.h"
#include "tork_io.h"
#include "tork_system.h"

void tork_system_run(tk_State *L);

#define MAKEERROR "System.makeError"
#define ARGUMENTS "System.arguments"

/* ---- Errors and arguments. ---- */

static int fail(tk_State *L, int code, const char *path)
{
    if (tk_getfield(L, TK_REGISTRYINDEX, MAKEERROR) != TK_TFUNCTION)
        tkL_error(L, "%s%s%s", strerror(code), path ? ": " : "", path ? path : "");
    tk_pushnumber(L, code);
    if (path)
        tk_pushfstring(L, "%s: %s", strerror(code), path);
    else
        tk_pushstring(L, strerror(code));
    if (path)
        tk_pushstring(L, path);
    else
        tk_pushnil(L);
    tk_call(L, 3, 1);
    tk_error(L);
    return 0;
}

static const char *checkcstr(tk_State *L, int i)
{
    size_t len;
    const char *s = tkL_checklstring(L, i, &len);
    if (memchr(s, '\0', len) != NULL)
        fail(L, EINVAL, NULL);
    return s;
}

/* A path argument: a string or a Path (its `string` field). */
static const char *checkpath(tk_State *L, int i)
{
    if (tk_type(L, i) == TK_TTABLE) {
        tk_getfield(L, i, "string");
        tk_replace(L, i);
    }
    return checkcstr(L, i);
}

static int seterror(tk_State *L)
{
    tkL_checktype(L, 2, TK_TFUNCTION);
    tk_setfield(L, TK_REGISTRYINDEX, MAKEERROR);
    return 0;
}

/* ---- Pipes (returns two IO.FileHandle ends). ---- */

static int npipe(tk_State *L)
{
    int fds[2];
    FILE *r, *w;
#ifdef _WIN32
    if (_pipe(fds, 65536, _O_BINARY | _O_NOINHERIT) != 0)
        return fail(L, errno, NULL);
    r = _fdopen(fds[0], "rb");
    w = _fdopen(fds[1], "wb");
    if (r == NULL || w == NULL) {
        int err = errno;
        if (r) fclose(r);
        else _close(fds[0]);
        if (w) fclose(w);
        else _close(fds[1]);
        return fail(L, err, NULL);
    }
#else
    if (pipe(fds) != 0)
        return fail(L, errno, NULL);
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    r = fdopen(fds[0], "rb");
    w = fdopen(fds[1], "wb");
    if (r == NULL || w == NULL) {
        int err = errno;
        if (r)
            fclose(r);
        else
            close(fds[0]);
        if (w)
            fclose(w);
        else
            close(fds[1]);
        return fail(L, err, NULL);
    }
#endif
    tork_io_pushhandle(L, r, 1);
    tork_io_pushhandle(L, w, 1);
    return 2;
}

/* ---- Processes. ---- */

static char **strings(tk_State *L, int idx, const char *first)
{
    size_t n = tk_type(L, idx) == TK_TTABLE ? tk_objlen(L, idx) : 0, i, k = 0;
    char **v;
    idx = tk_absindex(L, idx);
    v = (char **)tk_newuserdata(L, (n + 2) * sizeof(char *));
    if (first)
        v[k++] = (char *)first;
    for (i = 1; i <= n; i++) {
        size_t slen;
        const char *s;
        tk_rawgeti(L, idx, (int64_t)i);
        if (tk_type(L, -1) != TK_TSTRING)
            tkL_error(L, "process arguments and environment must be strings");
        s = tk_tolstring(L, -1, &slen);
        if (memchr(s, '\0', slen) != NULL)
            fail(L, EINVAL, NULL);
        v[k++] = (char *)s;
        tk_pop(L, 1);
    }
    v[k] = NULL;
    return v;
}

#ifdef _WIN32
#define CHILDREN_KEY "System.children"

typedef struct ChildEntry {
    DWORD pid;
    HANDLE handle;
} ChildEntry;

typedef struct ChildTable {
    ChildEntry *items;
    size_t count;
    size_t cap;
} ChildTable;

static int win32_sys_errno(DWORD err)
{
    switch (err) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return ENOENT;
    case ERROR_ACCESS_DENIED:
        return EACCES;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return ENOMEM;
    case ERROR_INVALID_PARAMETER:
        return EINVAL;
    default:
        return EIO;
    }
}

static void child_table_dtor(void *p)
{
    ChildTable *ct = (ChildTable *)p;
    size_t i;
    for (i = 0; i < ct->count; i++) {
        if (ct->items[i].handle)
            CloseHandle(ct->items[i].handle);
    }
    free(ct->items);
}

static ChildTable *get_children(tk_State *L)
{
    ChildTable *ct;
    if (tk_getfield(L, TK_REGISTRYINDEX, CHILDREN_KEY) == TK_TUSERDATA) {
        ct = (ChildTable *)tk_touserdata(L, -1);
        tk_pop(L, 1);
        return ct;
    }
    tk_pop(L, 1);
    ct = (ChildTable *)tk_newuserdatadtor(L, sizeof(ChildTable), child_table_dtor);
    memset(ct, 0, sizeof *ct);
    tk_setfield(L, TK_REGISTRYINDEX, CHILDREN_KEY);
    return ct;
}

static int children_add(tk_State *L, DWORD pid, HANDLE h)
{
    ChildTable *ct = get_children(L);
    if (ct->count == ct->cap) {
        size_t ncap = ct->cap ? ct->cap * 2 : 8;
        ChildEntry *ni = (ChildEntry *)realloc(ct->items, ncap * sizeof *ni);
        if (!ni)
            return 0;
        ct->items = ni;
        ct->cap = ncap;
    }
    ct->items[ct->count].pid = pid;
    ct->items[ct->count].handle = h;
    ct->count++;
    return 1;
}

static HANDLE children_find(tk_State *L, DWORD pid, int remove_entry)
{
    ChildTable *ct = get_children(L);
    size_t i;
    for (i = 0; i < ct->count; i++) {
        if (ct->items[i].pid == pid) {
            HANDLE h = ct->items[i].handle;
            if (remove_entry) {
                ct->items[i] = ct->items[ct->count - 1];
                ct->count--;
            }
            return h;
        }
    }
    return NULL;
}

static int cmdbuf_add(char **buf, size_t *len, size_t *cap, char c)
{
    if (*len + 2 > *cap) {
        size_t ncap = *cap ? (*cap) * 2 : 256;
        char *nb = (char *)realloc(*buf, ncap);
        if (!nb)
            return 0;
        *buf = nb;
        *cap = ncap;
    }
    (*buf)[(*len)++] = c;
    (*buf)[*len] = '\0';
    return 1;
}

static int append_win32_arg(char **buf, size_t *len, size_t *cap, const char *arg)
{
    int quote = (arg[0] == '\0') || strpbrk(arg, " \t\n\v\"") != NULL;
    const char *p = arg;
    if (!quote) {
        while (*p)
            if (!cmdbuf_add(buf, len, cap, *p++))
                return 0;
        return 1;
    }
    if (!cmdbuf_add(buf, len, cap, '"'))
        return 0;
    while (*p) {
        size_t bs = 0;
        while (*p == '\\') {
            bs++;
            p++;
        }
        if (*p == '\0') {
            size_t k;
            for (k = 0; k < bs * 2; k++)
                if (!cmdbuf_add(buf, len, cap, '\\'))
                    return 0;
            break;
        } else if (*p == '"') {
            size_t k;
            for (k = 0; k < bs * 2 + 1; k++)
                if (!cmdbuf_add(buf, len, cap, '\\'))
                    return 0;
            if (!cmdbuf_add(buf, len, cap, '"'))
                return 0;
            p++;
        } else {
            size_t k;
            for (k = 0; k < bs; k++)
                if (!cmdbuf_add(buf, len, cap, '\\'))
                    return 0;
            if (!cmdbuf_add(buf, len, cap, *p++))
                return 0;
        }
    }
    return cmdbuf_add(buf, len, cap, '"');
}

static char *build_cmdline(char **argv)
{
    char *buf = NULL;
    size_t len = 0, cap = 0, i;
    for (i = 0; argv[i]; i++) {
        if (i > 0 && !cmdbuf_add(&buf, &len, &cap, ' ')) {
            free(buf);
            return NULL;
        }
        if (!append_win32_arg(&buf, &len, &cap, argv[i])) {
            free(buf);
            return NULL;
        }
    }
    if (!buf) {
        buf = (char *)malloc(1);
        if (buf) buf[0] = '\0';
    }
    return buf;
}

static char *build_envblock(char **envp)
{
    size_t total = 1, i;
    char *block, *p;
    for (i = 0; envp[i]; i++)
        total += strlen(envp[i]) + 1;
    block = (char *)malloc(total + 1);
    if (!block)
        return NULL;
    p = block;
    for (i = 0; envp[i]; i++) {
        size_t l = strlen(envp[i]) + 1;
        memcpy(p, envp[i], l);
        p += l;
    }
    *p++ = '\0';
    *p = '\0';
    return block;
}

static int pspawn(tk_State *L)
{
    const char *path = checkpath(L, 2);
    const char *dir = tk_isnoneornil(L, 5) ? NULL : checkpath(L, 5);
    int fds[3], i;
    char **argv, **envp = NULL;
    char *cmdline = NULL, *envblock = NULL;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    HANDLE std_handles[3] = {NULL, NULL, NULL};
    int std_owned[3] = {0, 0, 0};
    DWORD std_ids[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    BOOL ok;
    DWORD last_err = 0;

    fds[0] = tork_io_checkfd(L, 6);
    fds[1] = tork_io_checkfd(L, 7);
    fds[2] = tork_io_checkfd(L, 8);
    argv = strings(L, 3, path);
    if (!tk_isnoneornil(L, 4))
        envp = strings(L, 4, NULL);
    fflush(NULL);

    cmdline = build_cmdline(argv);
    if (!cmdline)
        return fail(L, ENOMEM, path);
    if (envp) {
        envblock = build_envblock(envp);
        if (!envblock) {
            free(cmdline);
            return fail(L, ENOMEM, path);
        }
    }

    memset(&si, 0, sizeof si);
    si.cb = (DWORD)sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    for (i = 0; i < 3; i++) {
        HANDLE src = fds[i] >= 0 ? (HANDLE)_get_osfhandle(fds[i]) : GetStdHandle(std_ids[i]);
        if (src != NULL && src != INVALID_HANDLE_VALUE) {
            if (DuplicateHandle(GetCurrentProcess(), src, GetCurrentProcess(),
                                &std_handles[i], 0, TRUE, DUPLICATE_SAME_ACCESS)) {
                std_owned[i] = 1;
            } else {
                std_handles[i] = src;
            }
        }
    }
    si.hStdInput = std_handles[0];
    si.hStdOutput = std_handles[1];
    si.hStdError = std_handles[2];

    memset(&pi, 0, sizeof pi);
    ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, envblock, dir, &si, &pi);
    if (!ok)
        last_err = GetLastError();

    for (i = 0; i < 3; i++) {
        if (std_owned[i] && std_handles[i])
            CloseHandle(std_handles[i]);
    }
    free(cmdline);
    free(envblock);

    if (!ok)
        return fail(L, win32_sys_errno(last_err), path);

    CloseHandle(pi.hThread);
    if (!children_add(L, pi.dwProcessId, pi.hProcess)) {
        CloseHandle(pi.hProcess);
        return fail(L, ENOMEM, path);
    }
    tk_pushnumber(L, (double)pi.dwProcessId);
    return 1;
}

static DWORD checkpid(tk_State *L, int i)
{
    double d = tkL_checknumber(L, i);
    if (d != d || d < 1 || d > 4294967295.0 || (double)(DWORD)d != d)
        fail(L, EINVAL, NULL);
    return (DWORD)d;
}

static int pwait(tk_State *L)
{
    DWORD pid = checkpid(L, 2);
    int block = tk_toboolean(L, 3);
    int owned = 0;
    HANDLE h = children_find(L, pid, 0);
    DWORD wr, code = 0;
    if (h == NULL) {
        h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_INFORMATION, FALSE, pid);
        if (h == NULL)
            return fail(L, ECHILD, NULL);
        owned = 1;
    }
    wr = WaitForSingleObject(h, block ? INFINITE : 0);
    if (wr == WAIT_TIMEOUT) {
        if (owned) CloseHandle(h);
        tk_pushnil(L);
        return 1;
    }
    if (wr != WAIT_OBJECT_0) {
        DWORD err = GetLastError();
        if (owned) CloseHandle(h);
        return fail(L, win32_sys_errno(err), NULL);
    }
    GetExitCodeProcess(h, &code);
    if (!owned)
        children_find(L, pid, 1);
    CloseHandle(h);
    tk_pushstring(L, "exit");
    tk_pushnumber(L, (double)code);
    return 2;
}

static int pkill(tk_State *L)
{
    DWORD pid = checkpid(L, 2);
    int owned = 0;
    HANDLE h = children_find(L, pid, 0);
    BOOL ok;
    if (h == NULL) {
        h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (h == NULL) {
            tk_pushboolean(L, 0);
            return 1;
        }
        owned = 1;
    }
    ok = TerminateProcess(h, 1);
    if (owned) CloseHandle(h);
    tk_pushboolean(L, ok != 0);
    return 1;
}

/* ---- Environment, arguments, exit. ---- */

static int egetenv(tk_State *L)
{
    const char *v = getenv(checkcstr(L, 2));
    if (v)
        tk_pushstring(L, v);
    else
        tk_pushnil(L);
    return 1;
}

static int esetenv(tk_State *L)
{
    const char *name = checkcstr(L, 2);
    errno_t r = tk_isnoneornil(L, 3) ? _putenv_s(name, "") : _putenv_s(name, checkcstr(L, 3));
    if (r != 0)
        return fail(L, (int)r, NULL);
    return 0;
}

static int eall(tk_State *L)
{
    LPCH env = GetEnvironmentStringsA();
    tk_createtable(L, 0, 0);
    if (env) {
        const char *p = (const char *)env;
        while (*p) {
            const char *eq = strchr(p, '=');
            if (eq != NULL && eq > p) {
                tk_pushlstring(L, p, (size_t)(eq - p));
                tk_pushstring(L, eq + 1);
                tk_rawset(L, -3);
            }
            p += strlen(p) + 1;
        }
        FreeEnvironmentStringsA(env);
    }
    return 1;
}

static int earguments(tk_State *L)
{
    if (tk_getfield(L, TK_REGISTRYINDEX, ARGUMENTS) != TK_TTABLE) {
        tk_pop(L, 1);
        tk_createtable(L, 0, 0);
    }
    return 1;
}

static int eexit(tk_State *L)
{
    int code = tkL_optint(L, 2, 0);
    fflush(NULL);
    exit(code);
    return 0;
}

static int epid(tk_State *L)
{
    tk_pushnumber(L, (double)GetCurrentProcessId());
    return 1;
}
#else
static int pspawn(tk_State *L)
{
    const char *path = checkpath(L, 2);
    const char *dir = tk_isnoneornil(L, 5) ? NULL : checkpath(L, 5);
    int fds[3], report[2], err = 0, i;
    char **argv, **envp = NULL;
    pid_t pid;
    ssize_t got;
    fds[0] = tork_io_checkfd(L, 6);
    fds[1] = tork_io_checkfd(L, 7);
    fds[2] = tork_io_checkfd(L, 8);
    argv = strings(L, 3, path);
    if (!tk_isnoneornil(L, 4))
        envp = strings(L, 4, NULL);
    fflush(NULL);
    if (pipe(report) != 0)
        return fail(L, errno, NULL);
    fcntl(report[0], F_SETFD, FD_CLOEXEC);
    fcntl(report[1], F_SETFD, FD_CLOEXEC);
    pid = fork();
    if (pid < 0) {
        err = errno;
        close(report[0]);
        close(report[1]);
        return fail(L, err, path);
    }
    if (pid == 0) {
        int j;
        if (report[1] < 3) {
            int nfd = fcntl(report[1], F_DUPFD_CLOEXEC, 3);
            if (nfd < 0)
                goto failed;
            close(report[1]);
            report[1] = nfd;
        }
        for (i = 0; i < 3; i++) {
            if (fds[i] >= 0 && fds[i] < 3) {
                int moved = fcntl(fds[i], F_DUPFD_CLOEXEC, 3);
                if (moved < 0)
                    goto failed;
                for (j = i + 1; j < 3; j++)
                    if (fds[j] == fds[i])
                        fds[j] = moved;
                fds[i] = moved;
            }
        }
        for (i = 0; i < 3; i++) {
            if (fds[i] >= 0) {
                if (dup2(fds[i], i) < 0)
                    goto failed;
                fcntl(i, F_SETFD, 0);
            }
        }
        if (dir && chdir(dir) != 0)
            goto failed;
        if (envp)
            environ = envp;
        if (strchr(path, '/'))
            execv(path, argv);
        else
            execvp(path, argv);
    failed:
        err = errno;
        if (write(report[1], &err, sizeof err) < 0)
            _exit(126);
        _exit(127);
    }
    close(report[1]);
    do
        got = read(report[0], &err, sizeof err);
    while (got < 0 && errno == EINTR);
    close(report[0]);
    if (got == (ssize_t)sizeof err) {
        int st;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
            ;
        return fail(L, err, path);
    }
    tk_pushnumber(L, (double)pid);
    return 1;
}

static pid_t checkpid(tk_State *L, int i)
{
    double d = tkL_checknumber(L, i);
    if (d != d || d < 1 || d > 2147483647.0 || (double)(pid_t)d != d)
        fail(L, EINVAL, NULL);
    return (pid_t)d;
}

static int pwait(tk_State *L)
{
    pid_t pid = checkpid(L, 2);
    int st, block = tk_toboolean(L, 3);
    pid_t r;
    do
        r = waitpid(pid, &st, block ? 0 : WNOHANG);
    while (r < 0 && errno == EINTR);
    if (r == 0) {
        tk_pushnil(L);
        return 1;
    }
    if (r < 0)
        return fail(L, errno, NULL);
    if (WIFSIGNALED(st)) {
        tk_pushstring(L, "uncaughtSignal");
        tk_pushnumber(L, WTERMSIG(st));
    } else {
        tk_pushstring(L, "exit");
        tk_pushnumber(L, WEXITSTATUS(st));
    }
    return 2;
}

static int pkill(tk_State *L)
{
    pid_t pid = checkpid(L, 2);
    tk_pushboolean(L, kill(pid, SIGTERM) == 0);
    return 1;
}

/* ---- Environment, arguments, exit. ---- */

static int egetenv(tk_State *L)
{
    const char *v = getenv(checkcstr(L, 2));
    if (v)
        tk_pushstring(L, v);
    else
        tk_pushnil(L);
    return 1;
}

static int esetenv(tk_State *L)
{
    const char *name = checkcstr(L, 2);
    int r = tk_isnoneornil(L, 3) ? unsetenv(name) : setenv(name, checkcstr(L, 3), 1);
    if (r != 0)
        return fail(L, errno, NULL);
    return 0;
}

static int eall(tk_State *L)
{
    char **e;
    tk_createtable(L, 0, 0);
    if (environ) {
        for (e = environ; *e; e++) {
            const char *eq = strchr(*e, '=');
            if (eq == NULL)
                continue;
            tk_pushlstring(L, *e, (size_t)(eq - *e));
            tk_pushstring(L, eq + 1);
            tk_rawset(L, -3);
        }
    }
    return 1;
}

static int earguments(tk_State *L)
{
    if (tk_getfield(L, TK_REGISTRYINDEX, ARGUMENTS) != TK_TTABLE) {
        tk_pop(L, 1);
        tk_createtable(L, 0, 0);
    }
    return 1;
}

static int eexit(tk_State *L)
{
    int code = tkL_optint(L, 2, 0);
    fflush(NULL);
    exit(code);
    return 0;
}

static int epid(tk_State *L)
{
    tk_pushnumber(L, (double)getpid());
    return 1;
}
#endif

void tork_system_setarguments(tk_State *L, int argc, char **argv)
{
    int i;
    tk_createtable(L, argc, 0);
    for (i = 0; i < argc; i++) {
        tk_pushstring(L, argv[i]);
        tk_rawseti(L, -2, i + 1);
    }
    tk_setfield(L, TK_REGISTRYINDEX, ARGUMENTS);
}

/* ---- Loading. ---- */

static const tkL_Reg native[] = {
    {"seterror", seterror},
    {"pipe", npipe},
    {"spawn", pspawn},
    {"wait", pwait},
    {"kill", pkill},
    {"getenv", egetenv},
    {"setenv", esetenv},
    {"environment", eall},
    {"arguments", earguments},
    {"exit", eexit},
    {"pid", epid},
    {NULL, NULL},
};

static int load(tk_State *L)
{
    tk_createtable(L, 0, 12); /* the module */
    tk_createtable(L, 0, 12); /* the native functions */
    tkL_register(L, NULL, native);
    tork_system_run(L);
    tk_pop(L, 1);
    return 1;
}

void tork_open_system(tk_State *L)
{
    tkL_registermodule(L, "System", load);
}
