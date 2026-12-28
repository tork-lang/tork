/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** What the tork command's parts share (docs/toolchain/README.md): states set up as
** `tork run` sets them up, file reading, packages and bundles, and the
** platform calls, which live in posix.c.
*/
#ifndef TORK_CLI_H
#define TORK_CLI_H

#include <stddef.h>

#include "tork.h"
#include "tkt_tools.h"

#define CLI_MAXPATH 4096

/* ---- A growing byte buffer. ---- */

typedef struct Buf {
    char *p;
    size_t n, cap;
    size_t limit;               /* nonzero: bounded, recoverable preparation */
    int failed;
} Buf;

void buf_add(Buf *b, const void *s, size_t len);
void buf_str(Buf *b, const char *s);
void buf_u32(Buf *b, size_t v);
void buf_free(Buf *b);

/* ---- tork.c ---- */

/* A state as `tork run` gives programs: the standard library, the clock,
   loadString, every battery, and the program's arguments. With filerequire
   the require that reads files (docs/language/modules.md), else the bundle require
   (tkL_openrequire). */
tk_State *cli_newstate(int argc, char **argv, int filerequire);
/* Set before cli_newstate: states count the bytes they allocate, for the
   Testing battery's benchmarks (docs/toolchain/test.md). */
extern int cli_counting;
/* The tork executable, as main received it. */
extern const char *cli_self;
/* Runs the function on top with nargs arguments below it, then the task
   scheduler; prints an error. Returns 0 or 1. */
int cli_call(tk_State *L, int nargs);
/* Drives the task scheduler until no task can run, sleeping until the
   next timer. */
void cli_runtasks(tk_State *L);
/* Prints the error on top of the stack to stderr. */
void cli_printerror(tk_State *L);
/* Compiles and loads source as a function on top, as tk_loadstring, or
   for the debugger (cli_debugging) at level 0 with local names; then
   calls cli_onload, when set, with the function on top. */
extern int cli_debugging;
extern int cli_checkcontracts;
extern void (*cli_onload)(tk_State *L, const char *chunkname);
int cli_loadsource(tk_State *L, const char *chunkname, const char *src, size_t len);
/* Loads a .tork or .tkb file (a chunk or a bundle) as a function on top.
   Bytecode is trusted (docs/embedding/sandbox.md): a file holding it loads
   only when bytecode is set. */
int cli_loadfile(tk_State *L, const char *path, int bytecode);
int cli_endswith(const char *s, const char *suffix);

/* ---- require.c ---- */

void cli_openfilerequire(tk_State *L);
/* The file of require-by-string path seen from the folder dir: 1 with it in
   file, 0 when there is none, -1 for an unknown alias, -2 for a path
   without ./, ../ or @. */
int cli_resolve(const char *dir, const char *path, char *file, size_t cap);
/* Calls f for each alias of dir's .torkrc; returns 0 when there is none. */
int cli_rcaliases(const char *dir, void (*f)(void *ud, const char *name, const char *value), void *ud);

/* ---- Manifest sandboxing (docs/toolchain/packages.md). ---- */

typedef struct ManifestGuard {
    double deadline;
    unsigned ticks;
} ManifestGuard;

tk_State *cli_manifeststate(tk_CFunction packagefn, ManifestGuard *guard);
int cli_validname(const char *s, size_t len);
int cli_pathwithin(const char *dir, const char *real);
/* Formats a path into out; one that does not fit ends the command with a
   message, so that no cut path is ever read, written or removed. */
#if defined(__GNUC__)
__attribute__((format(printf, 3, 4)))
#endif
void cli_path(char *out, size_t cap, const char *fmt, ...);

/* ---- posix.c ---- */

/* The file's bytes, *len of them, and a NUL after them; NULL when it cannot be read. */
char *cli_readfile(const char *path, size_t *len);
int cli_writefile(const char *path, const char *data, size_t len);
int cli_writefile_atomic(const char *path, const char *data, size_t len);
void cli_restrictfile(const char *path);
int cli_isdir(const char *path);
int cli_isfile(const char *path);
int cli_exists(const char *path);
/* -1 for unavailable, 0 for other, 1 regular file, 2 directory (follows links). */
int cli_filekind(const char *path);
int cli_mkdirs(const char *path);
/* The sorted names of a folder's entries (not "." or ".."), or NULL;
   cli_freelist frees them. */
char **cli_listdir(const char *path, int *n);
void cli_freelist(char **names, int n);
double cli_monotonic(tk_State *L);
void cli_sleep(double seconds);
int cli_pid(void);
int cli_isatty(int fd);
/* Colored human diagnostics: stdout is a terminal and NO_COLOR is unset or
   empty (docs/toolchain/check.md#human-output). */
int cli_color(void);
const char *cli_home(void);
int cli_realpath(const char *path, char *out, size_t cap);
void cli_checksignals(int start);
int cli_cancelled(void *ud);
void cli_clearcancel(void);

/* ---- json.c ---- */

enum { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT };

typedef struct Json {
    int type;
    double num;                 /* JSON_NUMBER; JSON_BOOL as 0 or 1 */
    char *str;                  /* JSON_STRING */
    char *key;                  /* a member's key in an object */
    size_t len, keylen;         /* decoded lengths, including embedded NUL */
    struct Json *child, *next;  /* the items of an array or object */
} Json;

/* NULL when s is not one JSON value. */
Json *json_parse(const char *s, size_t len);
int json_utf8(const char *s, size_t len);
void json_free(Json *j);
const Json *json_get(const Json *obj, const char *key);
const char *json_str(const Json *obj, const char *key);
double json_num(const Json *obj, const char *key, double dflt);
void json_quote(Buf *b, const char *s, size_t len);
void json_write(Buf *b, const Json *j);

/* The .torkrc of dir, read once (NULL when it has none, or *bad set when
   it is not a JSON object). */
const Json *cli_rc(const char *dir, int *bad);
/* A .torkrc problem: printed to stderr ("dir/.torkrc: message") and kept as
   the last one, for the language server, until cli_noconfigerror. */
void cli_rcerror(const char *fmt, ...);
const char *cli_configerror(void);
void cli_noconfigerror(void);
/* Exact bytes parsed by cli_rc, borrowed until cli_clearconfig; NULL if absent. */
const char *cli_rcsource(const char *dir, size_t *len);
void cli_clearconfig(void);
/* The folders whose .torkrc apply to a file or folder, nearest first
   (docs/language/modules.md); returns how many. */
int cli_rcdirs(const char *path, char dirs[][CLI_MAXPATH], int max);
#define CLI_MAXRC 64

/* ---- package/package.c ---- */

/* Whether the current directory holds a Package.tork. */
int pkg_here(void);
/* Whether the package has a product with this name. */
int pkg_isproduct(const char *name);
/* Builds the bundle of a product into out (docs/toolchain/build.md): the named
   product, or the only executable product when name is NULL. With
   testfile, the bundle's entry is that file (a path from the package root)
   and every target's files are included. Prints the error and returns 0 on
   failure; *product receives the product's name. */
int pkg_bundle(const char *name, const char *testfile, Buf *out, char *product, size_t cap);
/* The files of every test target (for testfiles 1) or of Benchmarks/
   (testfiles 0), as paths from the package root. */
char **pkg_testfiles(int testfiles, int *n);
/* The names of the library targets (cli_freelist frees them). */
char **pkg_libraries(int *n);
/* The files a library target merges (docs/toolchain/packages.md): the .tork files
   directly in Sources/<target>/, in name order. */
char **pkg_libraryfiles(const char *target, int *n);

/* ---- The commands. ---- */

int cmd_build(int argc, char **argv);
int cmd_symbolicate(int argc, char **argv);
int cmd_new(int argc, char **argv);
int cmd_test(int argc, char **argv);
int cmd_bench(int argc, char **argv);
int cmd_repl(int argc, char **argv);
/* Appends the values from idx to the top as the REPL prints them
   (docs/toolchain/repl.md), separated by ", ". */
void cli_addvalues(tk_State *L, int idx, Buf *b);
int cmd_fmt(int argc, char **argv);
/* The format settings of the nearest .torkrc for path (docs/toolchain/fmt.md); 0 when malformed. */
struct tkt_Format;
int fmt_settings(const char *path, struct tkt_Format *opt);
int cmd_lint(int argc, char **argv);
/* Lints src as the file path with its .torkrc settings, calling each per
   warning (error set for a rule set to "error"). Returns 0 when a .torkrc
   is malformed. */
int lint_text(tkt_Checker *K, const char *path, const char *src, size_t len,
              tkt_Report each,
              void *ud);
/* tork lint --fix's text for src, the file path checked in K: its safe
   fixes, then formatted (docs/toolchain/lint.md#fixes). *out stays empty
   when none is taken. 0 when a .torkrc is malformed or memory runs out. */
int lint_fixall(tkt_Checker *K, const char *path, const char *src, size_t len, Buf *out);
int cmd_check(int argc, char **argv);
int cmd_lsp(int argc, char **argv);
int cmd_doc(int argc, char **argv);
int cmd_debug(int argc, char **argv);

/* tork test's run of one file (docs/toolchain/test.md), for the debugger: the
   state a test file runs in, and its tests run with filter (NULL for all);
   returns 0 when they all pass. */
tk_State *cli_teststate(const char *file);
int cli_testfile(tk_State *L, const char *file, const char *filter);

/* The .tork files that paths name (files, or folders searched), or with
   no paths, in a package, Package.tork and the files of Sources/, Tests/
   and Benchmarks/ (docs/toolchain/fmt.md). NULL with a message on an error. */
char **cli_sourcefiles(char **paths, int npaths, int *n);

#endif
