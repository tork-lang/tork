/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** IO battery, synchronous core and POSIX primitives (docs/batteries/io.md).
** Tork calls native entries as N.f(...), a method call, so argument 1 is the
** native table itself (or the receiver, for FileManager and FileHandle methods).
*/
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <stddef.h>
#else
#include <dirent.h>
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#include <unistd.h>
#endif

#include "io_internal.h"

/* ---- Errors and path extraction. ---- */

void io_push_error(tk_State *L, int code, const char *message, const char *path)
{
    const char *desc = message ? message : strerror(code);
    if (tk_getfield(L, TK_REGISTRYINDEX, IO_MAKEERROR) != TK_TFUNCTION) {
        tk_pop(L, 1);
        if (path)
            tk_pushfstring(L, "%s: %s", desc, path);
        else
            tk_pushstring(L, desc);
        return;
    }
    tk_pushnumber(L, code);
    if (path && !message)
        tk_pushfstring(L, "%s: %s", desc, path);
    else if (path && message && !strstr(message, path))
        tk_pushfstring(L, "%s: %s", desc, path);
    else
        tk_pushstring(L, desc);
    if (path)
        tk_pushstring(L, path);
    else
        tk_pushnil(L);
    tk_call(L, 3, 1);
}

int io_fail(tk_State *L, int code, const char *path)
{
    io_push_error(L, code, NULL, path);
    tk_error(L);
    return 0;
}

const char *io_checkcstr(tk_State *L, int i)
{
    size_t len;
    const char *s = tkL_checklstring(L, i, &len);
    if (memchr(s, '\0', len) != NULL)
        io_fail(L, EINVAL, NULL);
    return s;
}

/* A path argument: a string or a Path (its `string` field). */
const char *io_checkpath(tk_State *L, int i)
{
    if (tk_type(L, i) == TK_TTABLE) {
        tk_getfield(L, i, "string");
        tk_replace(L, i);
    }
    return io_checkcstr(L, i);
}

static int seterror(tk_State *L)
{
    tkL_checktype(L, 2, TK_TFUNCTION);
    tk_setfield(L, TK_REGISTRYINDEX, IO_MAKEERROR);
    return 0;
}

/* ---- Pure OS primitives (safe to call from worker threads: no tk_State). ---- */

static int cmpnames(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

#ifdef _WIN32
static int win32_to_errno(DWORD err)
{
    switch (err) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
        return ENOENT;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return EACCES;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return EEXIST;
    case ERROR_DIR_NOT_EMPTY:
        return ENOTEMPTY;
    case ERROR_DIRECTORY:
        return ENOTDIR;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return ENOMEM;
    case ERROR_INVALID_HANDLE:
        return EBADF;
    case ERROR_INVALID_PARAMETER:
    case ERROR_INVALID_NAME:
        return EINVAL;
    case ERROR_FILENAME_EXCED_RANGE:
        return ENAMETOOLONG;
    default:
        return EIO;
    }
}

static ptrdiff_t io_getline(char **lineptr, size_t *n, FILE *stream)
{
    size_t len = 0;
    int c;
    if (!lineptr || !n || !stream) {
        errno = EINVAL;
        return -1;
    }
    if (*lineptr == NULL || *n == 0) {
        *n = 128;
        *lineptr = (char *)malloc(*n);
        if (!*lineptr) {
            *n = 0;
            errno = ENOMEM;
            return -1;
        }
    }
    while ((c = fgetc(stream)) != EOF) {
        if (len + 2 > *n) {
            size_t nc = (*n) * 2;
            char *nb = (char *)realloc(*lineptr, nc);
            if (!nb) {
                errno = ENOMEM;
                return -1;
            }
            *lineptr = nb;
            *n = nc;
        }
        (*lineptr)[len++] = (char)c;
        if (c == '\n')
            break;
    }
    if (len == 0)
        return -1;
    (*lineptr)[len] = '\0';
    return (ptrdiff_t)len;
}

FILE *io_os_open(const char *path, const char *mode, int *out_err)
{
    int flags, fd;
    const char *fmode;
    FILE *f;
    if (strcmp(mode, "r") == 0) {
        flags = _O_RDONLY | _O_BINARY | _O_NOINHERIT;
        fmode = "rb";
    } else if (strcmp(mode, "w") == 0) {
        flags = _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY | _O_NOINHERIT;
        fmode = "wb";
    } else if (strcmp(mode, "r+") == 0) {
        flags = _O_RDWR | _O_BINARY | _O_NOINHERIT;
        fmode = "r+b";
    } else if (strcmp(mode, "a") == 0) {
        flags = _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY | _O_NOINHERIT;
        fmode = "ab";
    } else {
        *out_err = EINVAL;
        return NULL;
    }
    fd = _open(path, flags, _S_IREAD | _S_IWRITE);
    if (fd < 0) {
        *out_err = errno;
        return NULL;
    }
    f = _fdopen(fd, fmode);
    if (f == NULL) {
        *out_err = errno;
        _close(fd);
        return NULL;
    }
    *out_err = 0;
    return f;
}

int io_os_mkdir(const char *path, int parents, char *err_path, size_t err_cap)
{
    char buf[IO_MAXPATH];
    size_t i, len = strlen(path);
    if (!parents) {
        if (_mkdir(path) != 0) {
            if (err_path && err_cap) snprintf(err_path, err_cap, "%s", path);
            return errno;
        }
        return 0;
    }
    if (len == 0) {
        if (err_path && err_cap) snprintf(err_path, err_cap, "%s", path);
        return ENOENT;
    }
    if (len >= sizeof buf) {
        if (err_path && err_cap) snprintf(err_path, err_cap, "%s", path);
        return ENAMETOOLONG;
    }
    memcpy(buf, path, len + 1);
    for (i = 1; i <= len; i++) {
        if (buf[i] == '/' || buf[i] == '\\' || buf[i] == 0) {
            char c = buf[i];
            if (i == 2 && buf[1] == ':')
                continue;
            if (i == 1 && (buf[0] == '/' || buf[0] == '\\'))
                continue;
            buf[i] = 0;
            if (_mkdir(buf) != 0) {
                DWORD attr = GetFileAttributesA(buf);
                if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                    int err = errno == EEXIST ? ENOTDIR : errno;
                    if (err_path && err_cap) snprintf(err_path, err_cap, "%s", buf);
                    return err;
                }
            }
            buf[i] = c;
        }
    }
    return 0;
}

static int removetree_win32(const char *path, int depth)
{
    DWORD attr;
    if (depth > 256)
        return ELOOP;
    attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES)
        return win32_to_errno(GetLastError());
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        if (attr & FILE_ATTRIBUTE_DIRECTORY)
            return RemoveDirectoryA(path) ? 0 : win32_to_errno(GetLastError());
        return DeleteFileA(path) ? 0 : win32_to_errno(GetLastError());
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        if (attr & FILE_ATTRIBUTE_READONLY)
            SetFileAttributesA(path, attr & ~(DWORD)FILE_ATTRIBUTE_READONLY);
        return DeleteFileA(path) ? 0 : win32_to_errno(GetLastError());
    }
    {
        char pat[IO_MAXPATH], child[IO_MAXPATH];
        WIN32_FIND_DATAA fd;
        HANDLE h;
        int err = 0;
        if (snprintf(pat, sizeof pat, "%s\\*", path) >= (int)sizeof pat)
            return ENAMETOOLONG;
        h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
                    continue;
                if (snprintf(child, sizeof child, "%s\\%s", path, fd.cFileName) >= (int)sizeof child) {
                    err = ENAMETOOLONG;
                    break;
                }
                err = removetree_win32(child, depth + 1);
                if (err != 0)
                    break;
            } while (FindNextFileA(h, &fd));
            if (err == 0 && GetLastError() != ERROR_NO_MORE_FILES)
                err = win32_to_errno(GetLastError());
            FindClose(h);
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            return win32_to_errno(GetLastError());
        }
        if (err != 0)
            return err;
        return RemoveDirectoryA(path) ? 0 : win32_to_errno(GetLastError());
    }
}

int io_os_remove(const char *path)
{
    char buf[IO_MAXPATH];
    size_t len = strlen(path);
    if (len == 0)
        return ENOENT;
    if (len >= sizeof buf)
        return ENAMETOOLONG;
    memcpy(buf, path, len + 1);
    while (len > 1 && (buf[len - 1] == '/' || buf[len - 1] == '\\')) {
        if (len == 3 && buf[1] == ':')
            break;
        buf[--len] = 0;
    }
    return removetree_win32(buf, 0);
}

int io_os_move(const char *from, const char *to)
{
    if (!MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING))
        return win32_to_errno(GetLastError());
    return 0;
}

int io_os_sync(FILE *f)
{
    if (fflush(f) != 0)
        return errno ? errno : EIO;
    if (_commit(_fileno(f)) != 0 && errno != EINVAL && errno != EBADF)
        return errno ? errno : EIO;
    return 0;
}

static int copytree_win32(const char *from, const char *to, int depth)
{
    DWORD src_attr;
    if (depth > 128)
        return ELOOP;
    src_attr = GetFileAttributesA(from);
    if (src_attr == INVALID_FILE_ATTRIBUTES)
        return win32_to_errno(GetLastError());
    if (GetFileAttributesA(to) != INVALID_FILE_ATTRIBUTES)
        return EEXIST;
    if (!(src_attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return CopyFileA(from, to, TRUE) ? 0 : win32_to_errno(GetLastError());
    }
    if (!CreateDirectoryA(to, NULL))
        return win32_to_errno(GetLastError());
    {
        char pat[IO_MAXPATH], cf[IO_MAXPATH], ct[IO_MAXPATH];
        WIN32_FIND_DATAA fd;
        HANDLE h;
        int err = 0;
        if (snprintf(pat, sizeof pat, "%s\\*", from) >= (int)sizeof pat)
            return ENAMETOOLONG;
        h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
                    continue;
                if (snprintf(cf, sizeof cf, "%s\\%s", from, fd.cFileName) >= (int)sizeof cf ||
                    snprintf(ct, sizeof ct, "%s\\%s", to, fd.cFileName) >= (int)sizeof ct) {
                    err = ENAMETOOLONG;
                    break;
                }
                err = copytree_win32(cf, ct, depth + 1);
                if (err != 0)
                    break;
            } while (FindNextFileA(h, &fd));
            if (err == 0 && GetLastError() != ERROR_NO_MORE_FILES)
                err = win32_to_errno(GetLastError());
            FindClose(h);
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            return win32_to_errno(GetLastError());
        }
        return err;
    }
}

int io_os_copy(const char *from, const char *to, int *err_on_dst)
{
    int err;
    *err_on_dst = 0;
    err = copytree_win32(from, to, 0);
    if (err == EEXIST)
        *err_on_dst = 1;
    return err;
}

int io_os_stat(const char *path, double *out_size, double *out_mtime, const char **out_type)
{
    DWORD attr = GetFileAttributesA(path);
    struct __stat64 st;
    if (attr == INVALID_FILE_ATTRIBUTES)
        return win32_to_errno(GetLastError());
    if (_stat64(path, &st) != 0)
        return errno;
    *out_size = (double)st.st_size;
    *out_mtime = (double)st.st_mtime;
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT)
        *out_type = "symbolicLink";
    else if (attr & FILE_ATTRIBUTE_DIRECTORY)
        *out_type = "directory";
    else if (st.st_mode & _S_IFREG)
        *out_type = "file";
    else
        *out_type = "other";
    return 0;
}
#else
FILE *io_os_open(const char *path, const char *mode, int *out_err)
{
    int flags, fd;
    const char *fmode;
    FILE *f;
    if (strcmp(mode, "r") == 0) {
        flags = O_RDONLY | O_CLOEXEC;
        fmode = "rb";
    } else if (strcmp(mode, "w") == 0) {
        flags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC;
        fmode = "wb";
    } else if (strcmp(mode, "r+") == 0) {
        flags = O_RDWR | O_CLOEXEC;
        fmode = "r+b";
    } else if (strcmp(mode, "a") == 0) {
        flags = O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC;
        fmode = "ab";
    } else {
        *out_err = EINVAL;
        return NULL;
    }
    fd = open(path, flags, 0666);
    if (fd < 0) {
        *out_err = errno;
        return NULL;
    }
    f = fdopen(fd, fmode);
    if (f == NULL) {
        *out_err = errno;
        close(fd);
        return NULL;
    }
    *out_err = 0;
    return f;
}

int io_os_mkdir(const char *path, int parents, char *err_path, size_t err_cap)
{
    char buf[IO_MAXPATH];
    struct stat st;
    size_t i, len = strlen(path);
    if (!parents) {
        if (mkdir(path, 0777) != 0) {
            if (err_path && err_cap) snprintf(err_path, err_cap, "%s", path);
            return errno;
        }
        return 0;
    }
    if (len == 0) {
        if (err_path && err_cap) snprintf(err_path, err_cap, "%s", path);
        return ENOENT;
    }
    if (len >= sizeof buf) {
        if (err_path && err_cap) snprintf(err_path, err_cap, "%s", path);
        return ENAMETOOLONG;
    }
    memcpy(buf, path, len + 1);
    for (i = 1; i <= len; i++) {
        if (buf[i] == '/' || buf[i] == 0) {
            char c = buf[i];
            buf[i] = 0;
            if (mkdir(buf, 0777) != 0 &&
                ((errno != EEXIST && errno != EISDIR) || stat(buf, &st) != 0 || !S_ISDIR(st.st_mode))) {
                int err = errno == EEXIST ? ENOTDIR : errno;
                if (err_path && err_cap) snprintf(err_path, err_cap, "%s", buf);
                return err;
            }
            buf[i] = c;
        }
    }
    return 0;
}

/* Removes name inside dirfd without following symlinks (TOCTOU-safe). */
static int removetree_fd(int dirfd, const char *name, int depth)
{
    struct stat st;
    int fd, err = 0;
    DIR *d;
    struct dirent *e;
    if (depth > 256)
        return ELOOP;
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno;
    if (!S_ISDIR(st.st_mode))
        return unlinkat(dirfd, name, 0) == 0 ? 0 : errno;
    fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno;
    d = fdopendir(fd);
    if (d == NULL) {
        err = errno;
        close(fd);
        return err;
    }
    for (;;) {
        errno = 0;
        e = readdir(d);
        if (e == NULL) {
            if (errno != 0)
                err = errno;
            break;
        }
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        err = removetree_fd(fd, e->d_name, depth + 1);
        if (err != 0)
            break;
    }
    closedir(d);
    if (err == 0 && unlinkat(dirfd, name, AT_REMOVEDIR) != 0)
        err = errno;
    return err;
}

int io_os_remove(const char *path)
{
    char buf[IO_MAXPATH];
    size_t len = strlen(path);
    if (len == 0)
        return ENOENT;
    if (len >= sizeof buf)
        return ENAMETOOLONG;
    memcpy(buf, path, len + 1);
    while (len > 1 && buf[len - 1] == '/')
        buf[--len] = 0;
    return removetree_fd(AT_FDCWD, buf, 0);
}

int io_os_move(const char *from, const char *to)
{
    return rename(from, to) == 0 ? 0 : errno;
}

int io_os_sync(FILE *f)
{
    if (fflush(f) != 0 || (fsync(fileno(f)) != 0 && errno != EINVAL && errno != ENOTSUP))
        return errno ? errno : EIO;
    return 0;
}

static int copyfile_os(const char *from, const char *to, mode_t mode)
{
    char chunk[16384];
    int in = open(from, O_RDONLY | O_NOFOLLOW | O_CLOEXEC), out, err = 0;
    struct stat st;
    ssize_t got;
    if (in < 0)
        return errno;
    if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {
        err = S_ISREG(st.st_mode) ? errno : EINVAL;
        close(in);
        return err;
    }
    out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode & 0777);
    if (out < 0) {
        err = errno;
        close(in);
        return err;
    }
    while ((got = read(in, chunk, sizeof chunk)) != 0) {
        ssize_t done = 0;
        if (got < 0) {
            if (errno == EINTR)
                continue;
            err = errno;
            break;
        }
        while (done < got) {
            ssize_t w = write(out, chunk + done, (size_t)(got - done));
            if (w < 0 && errno != EINTR) {
                err = errno;
                break;
            }
            if (w > 0)
                done += w;
        }
        if (err)
            break;
    }
    close(in);
    if (close(out) != 0 && err == 0)
        err = errno;
    return err;
}

static int copytree_os(char *from, size_t flen, char *to, size_t tlen,
                       dev_t dstdev, ino_t dstino, int hasdst, int depth)
{
    struct stat st, dstst;
    DIR *d;
    struct dirent *e;
    int fd, err = 0;
    if (depth > 128)
        return ELOOP;
    if (lstat(from, &st) != 0)
        return errno;
    if (hasdst && st.st_dev == dstdev && st.st_ino == dstino)
        return EINVAL;
    if (lstat(to, &dstst) == 0)
        return EEXIST;
    if (S_ISLNK(st.st_mode)) {
        char linkbuf[IO_MAXPATH];
        ssize_t ln = readlink(from, linkbuf, sizeof linkbuf - 1);
        if (ln < 0)
            return errno;
        linkbuf[ln] = 0;
        return symlink(linkbuf, to) == 0 ? 0 : errno;
    }
    if (S_ISREG(st.st_mode))
        return copyfile_os(from, to, st.st_mode);
    if (!S_ISDIR(st.st_mode))
        return EINVAL;
    if (mkdir(to, (st.st_mode & 0777) | 0700) != 0)
        return errno;
    if (!hasdst && lstat(to, &dstst) == 0) {
        dstdev = dstst.st_dev;
        dstino = dstst.st_ino;
        hasdst = 1;
    }
    fd = open(from, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno;
    d = fdopendir(fd);
    if (d == NULL) {
        err = errno;
        close(fd);
        return err;
    }
    for (;;) {
        size_t l;
        errno = 0;
        e = readdir(d);
        if (e == NULL) {
            if (errno != 0)
                err = errno;
            break;
        }
        l = strlen(e->d_name);
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (flen + l + 2 > IO_MAXPATH || tlen + l + 2 > IO_MAXPATH) {
            err = ENAMETOOLONG;
            break;
        }
        from[flen] = '/';
        memcpy(from + flen + 1, e->d_name, l + 1);
        to[tlen] = '/';
        memcpy(to + tlen + 1, e->d_name, l + 1);
        err = copytree_os(from, flen + 1 + l, to, tlen + 1 + l, dstdev, dstino, hasdst, depth + 1);
        from[flen] = 0;
        to[tlen] = 0;
        if (err != 0)
            break;
    }
    closedir(d);
    if (err == 0 && (st.st_mode & 0700) != 0700)
        (void)chmod(to, st.st_mode & 0777);
    return err;
}

int io_os_copy(const char *from, const char *to, int *err_on_dst)
{
    char a[IO_MAXPATH], b[IO_MAXPATH];
    size_t la = strlen(from), lb = strlen(to);
    int err;
    *err_on_dst = 0;
    if (la >= sizeof a || lb >= sizeof b)
        return ENAMETOOLONG;
    memcpy(a, from, la + 1);
    memcpy(b, to, lb + 1);
    while (la > 1 && a[la - 1] == '/')
        a[--la] = 0;
    while (lb > 1 && b[lb - 1] == '/')
        b[--lb] = 0;
    err = copytree_os(a, la, b, lb, 0, 0, 0, 0);
    if (err == EEXIST)
        *err_on_dst = 1;
    return err;
}

int io_os_stat(const char *path, double *out_size, double *out_mtime, const char **out_type)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return errno;
    *out_size = (double)st.st_size;
    *out_mtime = (double)st.st_mtime;
    *out_type = S_ISREG(st.st_mode) ? "file"
              : S_ISDIR(st.st_mode) ? "directory"
              : S_ISLNK(st.st_mode) ? "symbolicLink"
              : "other";
    return 0;
}
#endif

int io_os_read_all(FILE *f, char **out_buf, size_t *out_len)
{
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return ENOMEM;
    for (;;) {
        size_t got;
        if (cap - len < 16384) {
            size_t ncap = cap * 2;
            char *nb;
            if (ncap < len + 16384) ncap = len + 16384;
            nb = (char *)realloc(buf, ncap);
            if (!nb) { free(buf); return ENOMEM; }
            buf = nb;
            cap = ncap;
        }
        errno = 0;
        got = fread(buf + len, 1, cap - len, f);
        len += got;
        if (got == 0) {
            if (ferror(f)) {
                int err = errno ? errno : EIO;
                free(buf);
                return err;
            }
            break;
        }
    }
    *out_buf = buf;
    *out_len = len;
    return 0;
}

int io_os_read_chunk(FILE *f, size_t want, char **out_buf, size_t *out_len, int *out_eof)
{
    char *buf;
    size_t total = 0;
    *out_eof = 0;
    if (want == 0) {
        *out_buf = NULL;
        *out_len = 0;
        return 0;
    }
    buf = (char *)malloc(want);
    if (!buf) return ENOMEM;
    while (total < want) {
        size_t rem = want - total;
        size_t got;
        errno = 0;
        got = fread(buf + total, 1, rem, f);
        total += got;
        if (got < rem) {
            if (ferror(f)) {
                int err = errno ? errno : EIO;
                free(buf);
                return err;
            }
            break;
        }
    }
    if (total == 0) {
        free(buf);
        *out_buf = NULL;
        *out_len = 0;
        *out_eof = 1;
        return 0;
    }
    *out_buf = buf;
    *out_len = total;
    return 0;
}

int io_os_read_line(FILE *f, char **out_buf, size_t *out_len, int *out_eof)
{
    char *line = NULL;
    size_t cap = 0;
#ifdef _WIN32
    ptrdiff_t n;
#else
    ssize_t n;
#endif
    *out_eof = 0;
    errno = 0;
#ifdef _WIN32
    n = io_getline(&line, &cap, f);
#else
    n = getline(&line, &cap, f);
#endif
    if (n < 0) {
        int err = ferror(f) ? (errno ? errno : EIO) : 0;
        free(line);
        if (err) return err;
        *out_buf = NULL;
        *out_len = 0;
        *out_eof = 1;
        return 0;
    }
    if (n > 0 && line[n - 1] == '\n')
        n--;
    *out_buf = line;
    *out_len = (size_t)n;
    return 0;
}

int io_os_list_dir(const char *path, char ***out_names, size_t *out_count)
{
#ifdef _WIN32
    char pat[IO_MAXPATH];
    size_t plen = strlen(path);
    WIN32_FIND_DATAA fd;
    HANDLE h;
    char **names = NULL;
    size_t n = 0, cap = 0, i;
    DWORD attr;
    attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES)
        return win32_to_errno(GetLastError());
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY))
        return ENOTDIR;
    if (plen == 0 || plen + 3 >= sizeof pat)
        return ENAMETOOLONG;
    if (path[plen - 1] == '/' || path[plen - 1] == '\\')
        snprintf(pat, sizeof pat, "%s*", path);
    else
        snprintf(pat, sizeof pat, "%s\\*", path);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) {
            *out_names = NULL;
            *out_count = 0;
            return 0;
        }
        return win32_to_errno(err);
    }
    do {
        size_t len;
        char *copy;
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        if (n == cap) {
            size_t ncap = cap ? cap * 2 : 16;
            char **nn = (char **)realloc(names, ncap * sizeof(char *));
            if (!nn) {
                FindClose(h);
                for (i = 0; i < n; i++) free(names[i]);
                free(names);
                return ENOMEM;
            }
            names = nn;
            cap = ncap;
        }
        len = strlen(fd.cFileName);
        copy = (char *)malloc(len + 1);
        if (!copy) {
            FindClose(h);
            for (i = 0; i < n; i++) free(names[i]);
            free(names);
            return ENOMEM;
        }
        memcpy(copy, fd.cFileName, len + 1);
        names[n++] = copy;
    } while (FindNextFileA(h, &fd));
    if (GetLastError() != ERROR_NO_MORE_FILES) {
        int err = win32_to_errno(GetLastError());
        FindClose(h);
        for (i = 0; i < n; i++) free(names[i]);
        free(names);
        return err;
    }
    FindClose(h);
    if (n > 1)
        qsort(names, n, sizeof(char *), cmpnames);
    *out_names = names;
    *out_count = n;
    return 0;
#else
    DIR *d = opendir(path);
    struct dirent *e;
    char **names = NULL;
    size_t n = 0, cap = 0, i;
    if (!d) return errno;
    for (;;) {
        size_t len;
        char *copy;
        errno = 0;
        e = readdir(d);
        if (!e) {
            if (errno != 0) {
                int err = errno;
                closedir(d);
                for (i = 0; i < n; i++) free(names[i]);
                free(names);
                return err;
            }
            break;
        }
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (n == cap) {
            size_t ncap = cap ? cap * 2 : 16;
            char **nn = (char **)realloc(names, ncap * sizeof(char *));
            if (!nn) {
                closedir(d);
                for (i = 0; i < n; i++) free(names[i]);
                free(names);
                return ENOMEM;
            }
            names = nn;
            cap = ncap;
        }
        len = strlen(e->d_name);
        copy = (char *)malloc(len + 1);
        if (!copy) {
            closedir(d);
            for (i = 0; i < n; i++) free(names[i]);
            free(names);
            return ENOMEM;
        }
        memcpy(copy, e->d_name, len + 1);
        names[n++] = copy;
    }
    closedir(d);
    if (n > 1)
        qsort(names, n, sizeof(char *), cmpnames);
    *out_names = names;
    *out_count = n;
    return 0;
#endif
}

/* ---- FileManager sync methods (argument 1 is self). ---- */

static int fexists(tk_State *L)
{
#ifdef _WIN32
    tk_pushboolean(L, GetFileAttributesA(io_checkpath(L, 2)) != INVALID_FILE_ATTRIBUTES);
#else
    struct stat st;
    tk_pushboolean(L, stat(io_checkpath(L, 2), &st) == 0);
#endif
    return 1;
}

static int fisdir(tk_State *L)
{
#ifdef _WIN32
    DWORD a = GetFileAttributesA(io_checkpath(L, 2));
    tk_pushboolean(L, a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0);
#else
    struct stat st;
    tk_pushboolean(L, stat(io_checkpath(L, 2), &st) == 0 && S_ISDIR(st.st_mode));
#endif
    return 1;
}

/* Fast stack-buffered readAll for sync hot paths. */
static int readall_stack(tk_State *L, FILE *f)
{
    tkL_Strbuf b;
    tkL_buffinit(L, &b);
    for (;;) {
        char *p = tkL_prepbuffsize(&b, 65536);
        size_t got = fread(p, 1, 65536, f);
        b.p += got;
        if (got < 65536)
            break;
    }
    tkL_pushresult(&b);
    return !ferror(f);
}

static int fcontents(tk_State *L)
{
    FILE *f = fopen(io_checkpath(L, 2), "rb");
    if (f == NULL) {
        tk_pushnil(L);
        return 1;
    }
    if (!readall_stack(L, f)) {
        tk_pop(L, 1);
        tk_pushnil(L);
    }
    fclose(f);
    return 1;
}

static int fcreate(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    size_t len;
    const char *s = tkL_optlstring(L, 3, "", &len);
    FILE *f = fopen(path, "wb");
    int ok = f != NULL && fwrite(s, 1, len, f) == len;
    if (f && fclose(f) != 0)
        ok = 0;
    tk_pushboolean(L, ok);
    return 1;
}

static int flist(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    char **names = NULL;
    size_t n = 0, i;
    int err = io_os_list_dir(path, &names, &n);
    if (err)
        return io_fail(L, err, path);
    tk_createtable(L, (int)n, 0);
    for (i = 0; i < n; i++) {
        tk_pushstring(L, names[i]);
        tk_rawseti(L, -2, (int64_t)(i + 1));
        free(names[i]);
    }
    free(names);
    return 1;
}

static int fmkdir(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    int parents = tk_toboolean(L, 3);
    char ep[IO_MAXPATH];
    int err = io_os_mkdir(path, parents, ep, sizeof ep);
    if (err)
        return io_fail(L, err, ep[0] ? ep : path);
    return 0;
}

static int fremove(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    int err = io_os_remove(path);
    if (err)
        return io_fail(L, err, path);
    return 0;
}

static int fmove(tk_State *L)
{
    const char *from = io_checkpath(L, 2), *to = io_checkpath(L, 3);
    int err = io_os_move(from, to);
    if (err != 0)
        return io_fail(L, err, from);
    return 0;
}

static int fcopy(tk_State *L)
{
    const char *from = io_checkpath(L, 2), *to = io_checkpath(L, 3);
    int on_dst = 0;
    int err = io_os_copy(from, to, &on_dst);
    if (err)
        return io_fail(L, err, on_dst ? to : from);
    return 0;
}

static int fattributes(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    double size = 0, mtime = 0;
    const char *type = "other";
    int err = io_os_stat(path, &size, &mtime, &type);
    if (err)
        return io_fail(L, err, path);
    tk_createtable(L, 0, 3);
    tk_pushnumber(L, size);
    tk_setfield(L, -2, "size");
    tk_pushnumber(L, mtime);
    tk_setfield(L, -2, "modificationDate");
    tk_pushstring(L, type);
    tk_setfield(L, -2, "type");
    return 1;
}

static int fcwd(tk_State *L)
{
    char buf[IO_MAXPATH];
#ifdef _WIN32
    char *p;
    if (_getcwd(buf, (int)sizeof buf) == NULL)
        return io_fail(L, errno, NULL);
    for (p = buf; *p; p++)
        if (*p == '\\')
            *p = '/';
#else
    if (getcwd(buf, sizeof buf) == NULL)
        return io_fail(L, errno, NULL);
#endif
    tk_pushstring(L, buf);
    return 1;
}

static int fsetcwd(tk_State *L)
{
#ifdef _WIN32
    tk_pushboolean(L, _chdir(io_checkpath(L, 2)) == 0);
#else
    tk_pushboolean(L, chdir(io_checkpath(L, 2)) == 0);
#endif
    return 1;
}

static int ftmp(tk_State *L)
{
#ifdef _WIN32
    char buf[IO_MAXPATH];
    DWORD len = GetTempPathA((DWORD)sizeof buf, buf);
    if (len == 0 || len >= sizeof buf) {
        const char *t = getenv("TEMP");
        if (t == NULL || *t == 0) t = getenv("TMP");
        if (t == NULL || *t == 0) t = "C:/Temp";
        snprintf(buf, sizeof buf, "%s", t);
        len = (DWORD)strlen(buf);
    }
    {
        DWORD i;
        for (i = 0; i < len; i++)
            if (buf[i] == '\\')
                buf[i] = '/';
    }
    while (len > 1 && buf[len - 1] == '/') {
        if (len == 3 && buf[1] == ':')
            break;
        len--;
    }
    tk_pushlstring(L, buf, (size_t)len);
    return 1;
#else
    const char *t = getenv("TMPDIR");
    size_t len;
    if (t == NULL || *t == 0)
        t = "/tmp";
    len = strlen(t);
    while (len > 1 && t[len - 1] == '/')
        len--;
    tk_pushlstring(L, t, len);
    return 1;
#endif
}

/* ---- FileHandle userdata. ---- */

static void handledtor(void *p)
{
    IOHandle *h = (IOHandle *)p;
    if (h->f && h->owned)
        fclose(h->f);
    free(h->scratch);
}

IOHandle *io_checkhandle_raw(tk_State *L, int idx)
{
    return (IOHandle *)tkL_checkudata(L, idx, IO_HANDLE_MT);
}

IOHandle *io_checkhandle(tk_State *L, int idx)
{
    IOHandle *h = io_checkhandle_raw(L, idx);
    if (h->f == NULL)
        io_fail(L, EBADF, NULL);
    if (h->in_flight)
        io_fail(L, EBUSY, NULL);
    return h;
}

static int hopen(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    const char *mode = tkL_checkstring(L, 3);
    int err = 0;
    FILE *f = io_os_open(path, mode, &err);
    if (!f)
        return io_fail(L, err, path);
    io_new_handle(L, f, 1);
    return 1;
}

static int hread(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    double n = tkL_checknumber(L, 2);
    size_t want, total = 0;
    tkL_Strbuf b;
    if (n != n || n < 0 || n >= (double)SIZE_MAX)
        return io_fail(L, EINVAL, NULL);
    want = (size_t)n;
    if (want == 0) {
        tk_pushlstring(L, "", 0);
        return 1;
    }
    tkL_buffinit(L, &b);
    while (total < want) {
        size_t take = want - total;
        size_t got;
        char *p;
        if (take > 65536)
            take = 65536;
        p = tkL_prepbuffsize(&b, take);
        errno = 0;
        got = fread(p, 1, take, h->f);
        b.p += got;
        total += got;
        if (got < take) {
            if (ferror(h->f))
                return io_fail(L, errno ? errno : EIO, NULL);
            break;
        }
    }
    if (total == 0) {
        tk_pushnil(L);
        return 1;
    }
    tkL_pushresult(&b);
    return 1;
}

static int hreadall(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    if (!readall_stack(L, h->f))
        return io_fail(L, errno ? errno : EIO, NULL);
    return 1;
}

static int hreadline(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
#ifdef _WIN32
    ptrdiff_t n;
    errno = 0;
    n = io_getline(&h->scratch, &h->cap, h->f);
#else
    ssize_t n;
    errno = 0;
    n = getline(&h->scratch, &h->cap, h->f);
#endif
    if (n < 0) {
        if (ferror(h->f))
            return io_fail(L, errno ? errno : EIO, NULL);
        tk_pushnil(L);
        return 1;
    }
    if (n > 0 && h->scratch[n - 1] == '\n')
        n--;
    tk_pushlstring(L, h->scratch, (size_t)n);
    return 1;
}

static int hwrite(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    size_t len;
    const char *s = tkL_checklstring(L, 2, &len);
    errno = 0;
    if (fwrite(s, 1, len, h->f) != len)
        return io_fail(L, errno ? errno : EIO, NULL);
    return 0;
}

static int hoffset(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
#ifdef _WIN32
    __int64 at = _ftelli64(h->f);
#else
    off_t at = ftello(h->f);
#endif
    if (at < 0)
        return io_fail(L, errno, NULL);
    tk_pushnumber(L, (double)at);
    return 1;
}

static int hseek(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    double pos = tkL_checknumber(L, 2);
    if (pos != pos || pos < 0 || pos >= 9223372036854775808.0)
        return io_fail(L, EINVAL, NULL);
#ifdef _WIN32
    if (_fseeki64(h->f, (__int64)pos, SEEK_SET) != 0)
#else
    if (fseeko(h->f, (off_t)pos, SEEK_SET) != 0)
#endif
        return io_fail(L, errno, NULL);
    return 0;
}

static int hseekend(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
#ifdef _WIN32
    if (_fseeki64(h->f, 0, SEEK_END) != 0)
#else
    if (fseeko(h->f, 0, SEEK_END) != 0)
#endif
        return io_fail(L, errno, NULL);
    return hoffset(L);
}

static int hsync(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    int err = io_os_sync(h->f);
    if (err != 0)
        return io_fail(L, err, NULL);
    return 0;
}

static int hclose(tk_State *L)
{
    IOHandle *h = io_checkhandle_raw(L, 1);
    int err = 0;
    if (h->in_flight)
        return io_fail(L, EBUSY, NULL);
    if (h->f) {
        if (h->owned) {
            if (fclose(h->f) != 0)
                err = errno;
        } else {
            if (fflush(h->f) != 0)
                err = errno;
        }
        h->f = NULL;
    }
    free(h->scratch);
    h->scratch = NULL;
    h->cap = 0;
    if (err)
        return io_fail(L, err, NULL);
    return 0;
}

static int hdescription(tk_State *L)
{
    IOHandle *h = io_checkhandle_raw(L, 1);
    if (h->f)
#ifdef _WIN32
        tk_pushfstring(L, "FileHandle(%d)", _fileno(h->f));
#else
        tk_pushfstring(L, "FileHandle(%d)", fileno(h->f));
#endif
    else
        tk_pushstring(L, "FileHandle(closed)");
    return 1;
}

static const tkL_Reg filemanager[] = {
    {"fileExists", fexists},
    {"isDirectory", fisdir},
    {"contents", fcontents},
    {"contentsAsync", io_async_readfile},
    {"createFile", fcreate},
    {"createFileAsync", io_async_writefile},
    {"contentsOfDirectory", flist},
    {"contentsOfDirectoryAsync", io_async_listdir},
    {"createDirectory", fmkdir},
    {"createDirectoryAsync", io_async_mkdir},
    {"removeItem", fremove},
    {"removeItemAsync", io_async_remove},
    {"moveItem", fmove},
    {"moveItemAsync", io_async_move},
    {"copyItem", fcopy},
    {"copyItemAsync", io_async_copy},
    {"attributesOfItem", fattributes},
    {"attributesOfItemAsync", io_async_stat},
    {"currentDirectoryPath", fcwd},
    {"changeCurrentDirectoryPath", fsetcwd},
    {"temporaryDirectory", ftmp},
    {NULL, NULL},
};

static const tkL_Reg handle_methods[] = {
    {"read", hread},
    {"readAsync", io_async_read},
    {"readToEnd", hreadall},
    {"readToEndAsync", io_async_readall},
    {"readLine", hreadline},
    {"readLineAsync", io_async_readline},
    {"write", hwrite},
    {"writeAsync", io_async_write},
    {"offset", hoffset},
    {"seek", hseek},
    {"seekToEnd", hseekend},
    {"synchronize", hsync},
    {"synchronizeAsync", io_async_sync},
    {"close", hclose},
    {"closeAsync", io_async_close},
    {NULL, NULL},
};

static const tkL_Reg native[] = {
    {"seterror", seterror},
    {"open", hopen},
    {"openAsync", io_async_open},
    {NULL, NULL},
};

void io_ensure_handle_mt(tk_State *L)
{
    if (tkL_newmetatable(L, IO_HANDLE_MT)) {
        tk_createtable(L, 0, 16);
        tkL_register(L, NULL, handle_methods);
        tk_setfield(L, -2, "__index");
        tk_pushcfunction(L, hdescription, "__tostring");
        tk_setfield(L, -2, "__tostring");
        tk_pushstring(L, "FileHandle");
        tk_setfield(L, -2, "__type");
    }
    tk_pop(L, 1);
}

IOHandle *io_new_handle(tk_State *L, FILE *f, int owned)
{
    IOHandle *h;
    io_ensure_handle_mt(L);
    h = (IOHandle *)tk_newuserdatadtor(L, sizeof(IOHandle), handledtor);
    h->f = f;
    h->owned = owned;
    h->in_flight = 0;
    h->scratch = NULL;
    h->cap = 0;
    tkL_getmetatable(L, IO_HANDLE_MT);
    tk_setmetatable(L, -2);
    return h;
}

void tork_io_pushhandle(tk_State *L, FILE *f, int owned)
{
    (void)io_new_handle(L, f, owned);
}

int tork_io_checkfd(tk_State *L, int idx)
{
    IOHandle *h;
    if (tk_isnoneornil(L, idx))
        return -1;
    h = io_checkhandle(L, idx);
    fflush(h->f);
#ifdef _WIN32
    return _fileno(h->f);
#else
    return fileno(h->f);
#endif
}

static int load(tk_State *L)
{
    tk_createtable(L, 0, 24); /* the module */
    tk_createtable(L, 0, 16); /* the native functions */
    tkL_register(L, NULL, native);
    tk_createtable(L, 0, 24);
    tkL_register(L, NULL, filemanager);
    tk_setfield(L, -2, "filemanager");
    io_ensure_handle_mt(L);
    io_new_handle(L, stdin, 0);
    tk_setfield(L, -2, "stdin");
    io_new_handle(L, stdout, 0);
    tk_setfield(L, -2, "stdout");
    io_new_handle(L, stderr, 0);
    tk_setfield(L, -2, "stderr");
    tork_io_run(L);
    tk_pop(L, 1);
    return 1;
}

void tork_open_io(tk_State *L)
{
    tkL_registermodule(L, "IO", load);
}
