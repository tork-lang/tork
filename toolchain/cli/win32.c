/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The tork command's platform calls (Win32): files, folders, the clock and
** the terminal check. Mirrors posix.c behind cli.h.
*/
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <errno.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif

char *cli_readfile(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    size_t cap = 0, n = 0;
    if (f == NULL)
        return NULL;
    for (;;) {
        size_t got;
        if (cap - n < 65536) {
            char *nb;
            cap = cap ? cap * 2 : 65536;
            nb = (char *)realloc(buf, cap);
            if (nb == NULL) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
        }
        got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (got == 0)
            break;
    }
    if (ferror(f)) { free(buf); fclose(f); return NULL; }
    if (fclose(f) != 0) { free(buf); return NULL; }
    buf[n] = '\0';
    *len = n;
    return buf;
}

int cli_writefile(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (f == NULL)
        return 0;
    ok = fwrite(data, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

int cli_writefile_atomic(const char *path, const char *data, size_t len)
{
    char tmp[CLI_MAXPATH];
    HANDLE h = INVALID_HANDLE_VALUE;
    int i, ok = 1;
    size_t off = 0;
    for (i = 0; i < 64; i++) {
        int n = snprintf(tmp, sizeof tmp, "%s.tork.tmp.%lu.%d", path,
                         (unsigned long)GetCurrentProcessId(), i);
        if (n < 0 || (size_t)n >= sizeof tmp)
            return cli_writefile(path, data, len);
        h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_FILE_EXISTS)
            return 0;
    }
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    while (off < len) {
        size_t rem = len - off;
        DWORD chunk = rem > 0x7fffffffu ? 0x7fffffffu : (DWORD)rem;
        DWORD wrote = 0;
        if (!WriteFile(h, data + off, chunk, &wrote, NULL) || wrote == 0) {
            ok = 0;
            break;
        }
        off += (size_t)wrote;
    }
    if (!CloseHandle(h))
        ok = 0;
    if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(tmp);
        return 0;
    }
    return 1;
}

void cli_restrictfile(const char *path)
{
    (void)path;
}

int cli_isdir(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

int cli_isfile(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

int cli_exists(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    DWORD err;
    if (a != INVALID_FILE_ATTRIBUTES)
        return 1;
    err = GetLastError();
    return err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND;
}

int cli_filekind(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES)
        return -1;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? 2 : 1;
}

int cli_mkdirs(const char *path)
{
    char tmp[CLI_MAXPATH];
    size_t i, n = strlen(path);
    if (n == 0 || n >= sizeof tmp)
        return 0;
    memcpy(tmp, path, n + 1);
    for (i = 1; i <= n; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\' || tmp[i] == 0) {
            char c = tmp[i];
            if (i == 2 && tmp[1] == ':')
                continue;
            if (i == 1 && (tmp[0] == '/' || tmp[0] == '\\'))
                continue;
            tmp[i] = 0;
            if (_mkdir(tmp) != 0 && errno != EEXIST && !cli_isdir(tmp))
                return 0;
            tmp[i] = c;
        }
    }
    return 1;
}

static int bystring(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char **cli_listdir(const char *path, int *n)
{
    char pat[CLI_MAXPATH];
    size_t plen = strlen(path);
    WIN32_FIND_DATAA fd;
    HANDLE h;
    char **names = NULL;
    int cap = 0;
    *n = 0;
    if (plen == 0 || plen + 3 >= sizeof pat)
        return NULL;
    if (path[plen - 1] == '/' || path[plen - 1] == '\\')
        snprintf(pat, sizeof pat, "%s*", path);
    else
        snprintf(pat, sizeof pat, "%s\\*", path);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND && cli_isdir(path))
            return (char **)malloc(sizeof *names);
        return NULL;
    }
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        if (*n == cap) {
            char **nn;
            cap = cap ? cap * 2 : 16;
            nn = (char **)realloc(names, (size_t)cap * sizeof *names);
            if (nn == NULL)
                goto bad;
            names = nn;
        }
        names[*n] = (char *)malloc(strlen(fd.cFileName) + 1);
        if (names[*n] == NULL)
            goto bad;
        strcpy(names[(*n)++], fd.cFileName);
    } while (FindNextFileA(h, &fd));
    if (GetLastError() != ERROR_NO_MORE_FILES)
        goto bad;
    FindClose(h);
    if (names == NULL)
        names = (char **)malloc(sizeof *names);
    if (*n > 1)
        qsort(names, (size_t)*n, sizeof *names, bystring);
    return names;
bad:
    FindClose(h);
    cli_freelist(names, *n);
    *n = 0;
    return NULL;
}

int cli_realpath(const char *path, char *out, size_t cap)
{
    char resolved[CLI_MAXPATH];
    size_t i, n;
    if (path == NULL || path[0] == '\0')
        return 0;
    if (_fullpath(resolved, path, sizeof resolved) == NULL)
        return 0;
    if (GetFileAttributesA(resolved) == INVALID_FILE_ATTRIBUTES)
        return 0;
    n = strlen(resolved);
    for (i = 0; i < n; i++) {
        if (resolved[i] == '\\')
            resolved[i] = '/';
    }
    while (n > 1 && resolved[n - 1] == '/') {
        if (n == 3 && resolved[1] == ':')
            break;
        resolved[--n] = '\0';
    }
    if (n >= cap)
        return 0;
    memcpy(out, resolved, n + 1);
    return 1;
}

static volatile LONG interrupted;

static BOOL WINAPI onctrl(DWORD type)
{
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
        InterlockedExchange(&interrupted, 1);
        return TRUE;
    }
    return FALSE;
}

void cli_checksignals(int start)
{
    SetConsoleCtrlHandler(onctrl, start ? TRUE : FALSE);
    if (start)
        InterlockedExchange(&interrupted, 0);
}

int cli_cancelled(void *ud)
{
    (void)ud;
    return InterlockedCompareExchange(&interrupted, 0, 0) != 0;
}

void cli_clearcancel(void)
{
    InterlockedExchange(&interrupted, 0);
}

void cli_freelist(char **names, int n)
{
    int i;
    for (i = 0; i < n; i++)
        free(names[i]);
    free(names);
}

double cli_monotonic(tk_State *L)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    (void)L;
    if (freq.QuadPart == 0)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return freq.QuadPart ? (double)now.QuadPart / (double)freq.QuadPart : 0.0;
}

int cli_pid(void)
{
    return (int)GetCurrentProcessId();
}

void cli_sleep(double seconds)
{
    DWORD ms;
    if (seconds <= 0.0)
        return;
    ms = (DWORD)(seconds * 1000.0);
    if (ms == 0)
        ms = 1;
    Sleep(ms);
}

int cli_isatty(int fd)
{
    return _isatty(fd) != 0;
}

int cli_color(void)
{
    const char *no = getenv("NO_COLOR");
    HANDLE hout;
    DWORD mode;
    if (!_isatty(1) || (no && *no))
        return 0;
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hout != INVALID_HANDLE_VALUE && GetConsoleMode(hout, &mode)) {
        if (!(mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING))
            SetConsoleMode(hout, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
    return 1;
}

const char *cli_home(void)
{
    const char *h = getenv("USERPROFILE");
    if (h && *h)
        return h;
    return getenv("HOME");
}
