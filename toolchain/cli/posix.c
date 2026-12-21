/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The tork command's platform calls (POSIX): files, folders, the clock and
** the terminal check. Everything else in the toolchain is portable C99.
*/
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE /* F_GETPATH */
#endif

#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cli.h"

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
    buf[n] = '\0'; /* the last read left room: hosts pass the text on as a C string */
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
    struct stat st;
    int hasmode = stat(path, &st) == 0;
    int fd = -1, i;
    FILE *f;
    int ok;
    for (i = 0; i < 64; i++) {
        int n = snprintf(tmp, sizeof tmp, "%s.tork.tmp.%d.%d", path, (int)getpid(), i);
        if (n < 0 || (size_t)n >= sizeof tmp)
            return cli_writefile(path, data, len);
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, hasmode ? (st.st_mode & 0777) : 0666);
        if (fd >= 0)
            break;
        if (errno != EEXIST)
            return 0;
    }
    if (fd < 0)
        return 0;
    if (hasmode)
        (void)fchmod(fd, st.st_mode & 0777);
    f = fdopen(fd, "wb");
    if (f == NULL) {
        close(fd);
        unlink(tmp);
        return 0;
    }
    ok = fwrite(data, 1, len, f) == len;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return 0;
    }
    return 1;
}

void cli_restrictfile(const char *path)
{
    (void)chmod(path, 0600);
}

int cli_isdir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int cli_isfile(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

int cli_exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0 || errno != ENOENT;
}

int cli_filekind(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return S_ISDIR(st.st_mode) ? 2 : S_ISREG(st.st_mode) ? 1 : 0;
}

int cli_mkdirs(const char *path)
{
    char tmp[CLI_MAXPATH];
    size_t i, n = strlen(path);
    if (n >= sizeof tmp)
        return 0;
    memcpy(tmp, path, n + 1);
    for (i = 1; i <= n; i++) {
        if (tmp[i] == '/' || tmp[i] == 0) {
            char c = tmp[i];
            tmp[i] = 0;
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST)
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
    DIR *d = opendir(path);
    struct dirent *e;
    char **names = NULL;
    int cap = 0;
    *n = 0;
    if (d == NULL)
        return NULL;
    errno = 0;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (*n == cap) {
            char **nn;
            cap = cap ? cap * 2 : 16;
            nn = (char **)realloc(names, (size_t)cap * sizeof *names);
            if (nn == NULL) goto bad;
            names = nn;
        }
        names[*n] = (char *)malloc(strlen(e->d_name) + 1);
        if (names[*n] == NULL) goto bad;
        strcpy(names[(*n)++], e->d_name);
        errno = 0;
    }
    if (errno) goto bad;
    if (closedir(d) != 0) { cli_freelist(names, *n); *n = 0; return NULL; }
    if (names == NULL)
        names = (char **)malloc(sizeof *names);
    if (*n > 1)
        qsort(names, (size_t)*n, sizeof *names, bystring);
    return names;
bad:
    closedir(d);
    cli_freelist(names, *n);
    *n = 0;
    return NULL;
}

int cli_realpath(const char *path, char *out, size_t cap)
{
    char resolved[PATH_MAX];
    size_t n;
#if defined(__APPLE__) && defined(F_GETPATH)
    /* realpath of a relative path searches the folder tree for the working
       directory on every call; the open directory knows its own path. */
    if (path[0] != '/') {
        char cwd[PATH_MAX], joined[PATH_MAX];
        int fd = open(".", O_RDONLY), ok = fd >= 0 && fcntl(fd, F_GETPATH, cwd) != -1;
        if (fd >= 0) close(fd);
        if (ok && snprintf(joined, sizeof joined, "%s/%s", cwd, path) < (int)sizeof joined) path = joined;
        if (!realpath(path, resolved)) return 0;
        n = strlen(resolved);
        if (n >= cap) return 0;
        memcpy(out, resolved, n + 1);
        return 1;
    }
#endif
    if (!realpath(path, resolved)) return 0;
    n = strlen(resolved);
    if (n >= cap) return 0;
    memcpy(out, resolved, n + 1);
    return 1;
}

static volatile sig_atomic_t interrupted;
static void oninterrupt(int sig) { (void)sig; interrupted = 1; }
static struct sigaction previousint, previouspipe;

void cli_checksignals(int start)
{
    struct sigaction action;
    if (!start) {
        sigaction(SIGINT, &previousint, NULL);
        sigaction(SIGPIPE, &previouspipe, NULL);
        return;
    }
    memset(&action, 0, sizeof action);
    sigemptyset(&action.sa_mask);
    action.sa_handler = oninterrupt;
    sigaction(SIGINT, &action, &previousint);
    action.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &action, &previouspipe);
    interrupted = 0;
}
int cli_cancelled(void *ud) { (void)ud; return interrupted != 0; }
void cli_clearcancel(void) { interrupted = 0; }

void cli_freelist(char **names, int n)
{
    int i;
    for (i = 0; i < n; i++)
        free(names[i]);
    free(names);
}

/* Seconds from the system's monotonic clock, for os.clock. */
double cli_monotonic(tk_State *L)
{
    struct timespec ts;
    (void)L;
#ifdef CLOCK_UPTIME_RAW
    clock_gettime(CLOCK_UPTIME_RAW, &ts); /* nanoseconds on macOS, as steady_clock */
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

int cli_pid(void)
{
    return (int)getpid();
}

void cli_sleep(double seconds)
{
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

int cli_isatty(int fd)
{
    return isatty(fd);
}

int cli_color(void)
{
    const char *no = getenv("NO_COLOR");
    return isatty(1) && !(no && *no);
}

const char *cli_home(void)
{
    return getenv("HOME");
}
