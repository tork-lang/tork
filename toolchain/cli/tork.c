/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The tork command (docs/toolchain/README.md).
**
** Programs get `loadString`, built on the compiler
** (docs/embedding/sandbox.md), a `require` (require.c, or the bundle require for
** packages), os.clock on a monotonic clock (docs/library/README.md), and every
** battery. A script's arguments are its varargs.
*/
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_compile.h"
#include "tork_lib.h"
#include "tork_foundation.h"
#include "tork_math.h"
#include "tork_concurrency.h"
#include "tork_logging.h"
#include "tork_inspect.h"
#include "tork_io.h"
#include "tork_system.h"
#include "tork_testing.h"
#include "cli.h"
#include "../aot/aot.h"
#include "../target/target.h"

/* ---- Buffers. ---- */

void buf_add(Buf *b, const void *s, size_t len)
{
    if (b->failed) return;
    if (len > (size_t)-1 - b->n || (b->limit && len > b->limit - b->n)) {
        b->failed = 1;
        return;
    }
    if (b->n + len > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        char *np;
        while (cap < b->n + len) {
            if (cap > (size_t)-1 / 2) { cap = b->n + len; break; }
            cap *= 2;
        }
        if (b->limit && cap > b->limit) cap = b->limit;
        np = (char *)realloc(b->p, cap);
        if (np == NULL) {
            if (b->limit) { b->failed = 1; return; }
            fprintf(stderr, "tork: not enough memory\n");
            exit(1);
        }
        b->p = np;
        b->cap = cap;
    }
    if (len) memcpy(b->p + b->n, s, len);
    b->n += len;
}

void buf_str(Buf *b, const char *s)
{
    size_t l = strlen(s);
    buf_u32(b, l);
    buf_add(b, s, l);
}

void buf_u32(Buf *b, size_t v)
{
    unsigned char x[4];
    x[0] = (unsigned char)v;
    x[1] = (unsigned char)(v >> 8);
    x[2] = (unsigned char)(v >> 16);
    x[3] = (unsigned char)(v >> 24);
    buf_add(b, x, 4);
}

void buf_free(Buf *b)
{
    free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
    b->failed = 0;
}

int cli_endswith(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

/* ---- States. ---- */

/* loadString(source, chunkname): the function, or nil and the message. */
static int loadstring(tk_State *L)
{
    size_t len;
    const char *src = tkL_checklstring(L, 1, &len);
    const char *name = tkL_optstring(L, 2, "=(load)");
    if (tk_loadstring(L, name, src, len, TK_GLOBALSINDEX) == TK_OK)
        return 1;
    tk_pushnil(L);
    tk_insert(L, -2);
    return 2;
}

static int manifestnoop(tk_State *L)
{
    (void)L;
    return 0;
}

static void manifestinterrupt(tk_State *L, int gc)
{
    ManifestGuard *g = (ManifestGuard *)tk_getthreaddata(tk_mainthread(L));
    (void)gc;
    if (g == NULL)
        return;
    if ((++g->ticks & 1023u) == 0 && cli_monotonic(L) >= g->deadline) {
        tk_pushstring(L, "manifest timed out");
        tk_abort(L);
    }
    tk_requestinterrupt(L);
}

tk_State *cli_manifeststate(tk_CFunction packagefn, ManifestGuard *guard)
{
    tk_Config cfg;
    tk_State *L;
    uint64_t seed = (uint64_t)(uintptr_t)&cfg ^ ((uint64_t)(unsigned)cli_pid() << 32) ^
                    (uint64_t)(cli_monotonic(NULL) * 1e9);
    if (seed == 0)
        seed = 1;
    memset(&cfg, 0, sizeof cfg);
    cfg.heap_limit = 32u * 1024u * 1024u;
    cfg.hash_seed = seed;
    L = tk_newstate(NULL, NULL, &cfg);
    if (L == NULL)
        return NULL;
    tk_openlibs(L);
    tk_setpointerencodekey(L, seed ^ 0x9E3779B97F4A7C15ULL, seed ^ 0xBF58476D1CE4E5B9ULL,
                           seed ^ 0x94D049BB133111EBULL, seed ^ 0xD6E8FEB86659FD93ULL);
    tk_pushcfunction(L, manifestnoop, "print");
    tk_setglobal(L, "print");
    tk_settaskerror(L, manifestnoop);
    tk_setfinalizererror(L, manifestnoop);
    tk_pushcfunction(L, packagefn, "Package(name:products:dependencies:targets:types:)");
    tk_setglobal(L, "Package");
    tk_sandbox(L);
    if (guard != NULL) {
        guard->deadline = cli_monotonic(L) + 2.0;
        guard->ticks = 0;
        tk_setthreaddata(L, guard);
        tk_setinterrupt(L, manifestinterrupt);
        tk_requestinterrupt(L);
    }
    return L;
}

int cli_validname(const char *s, size_t len)
{
    size_t i;
    if (s == NULL || len == 0 || len >= 128)
        return 0;
    if ((len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.'))
        return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\0' || c == '/' || c == '\\' || c < 0x20 || c == 0x7f)
            return 0;
    }
    return 1;
}

void cli_path(char *out, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap) {
        fprintf(stderr, "tork: path too long: %s...\n", out);
        exit(1);
    }
}

int cli_pathwithin(const char *dir, const char *real)
{
    size_t dlen = strlen(dir);
    if (dlen == 0)
        return 0;
    while (dlen > 1 && dir[dlen - 1] == '/')
        dlen--;
    if (dlen == 1 && dir[0] == '/')
        return real[0] == '/';
    return strncmp(real, dir, dlen) == 0 && (real[dlen] == '/' || real[dlen] == '\0');
}

int cli_counting;
const char *cli_self = "tork";

/* Testing's allocation counter (docs/toolchain/test.md): every object and block
   libtork makes, heard through onallocate, which is set only while
   counting since it sends allocations down the slow path. */
static double allocated;

static void onallocate(tk_State *L, void *block, size_t osize, size_t nsize, uint8_t memcat, int type, int tag)
{
    (void)L, (void)block, (void)memcat, (void)type, (void)tag;
    if (nsize > osize)
        allocated += (double)(nsize - osize);
}

static void countstart(tk_State *L)
{
    allocated = 0;
    tk_callbacks(L)->onallocate = onallocate;
}

static double countstop(tk_State *L)
{
    tk_callbacks(L)->onallocate = NULL;
    return allocated;
}

static const tork_AllocCounter counter = {countstart, countstop};

tk_State *cli_newstate(int argc, char **argv, int filerequire)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    if (L == NULL) {
        fprintf(stderr, "tork: not enough memory\n");
        exit(1);
    }
    tk_openlibs(L);
    tk_callbacks(L)->clock = cli_monotonic;
    tk_pushcfunction(L, loadstring, "loadString");
    tk_setglobal(L, "loadString");
    if (filerequire)
        cli_openfilerequire(L);
    else
        tkL_openrequire(L);
    tork_open_math(L);
    tork_open_concurrency(L);
    tork_open_foundation(L);
    tork_open_logging(L);
    tork_open_inspect(L);
    tork_open_io(L);
    tork_open_system(L);
    tork_open_testing(L);
    tork_system_setarguments(L, argc, argv);
    if (cli_counting)
        tork_testing_setcounter(L, &counter);
    return L;
}

void cli_printerror(tk_State *L)
{
    const char *msg = tk_tostring(L, -1);
    fprintf(stderr, "%s\n", msg ? msg : "(error object is not a string)");
}

/* Drives the task scheduler until no task can run (docs/library/task.md),
   sleeping until the next timer. Time starts at 0 with the script, as the
   scheduler's does. */
void cli_runtasks(tk_State *L)
{
    double t0 = cli_monotonic(L), next;
    while (tk_taskstep(L, cli_monotonic(L) - t0, 0) > 0) {
        tork_io_poll(L, 0);
        next = tk_tasknext(L);
        if (next == 0) {
            continue;
        } else if (next > 0) {
            if (tork_io_pending(L) > 0) {
                int ms = (int)(next * 1000.0);
                if (ms < 1) ms = 1;
                tork_io_poll(L, ms);
            } else {
                cli_sleep(next);
            }
        } else {
            if (tork_io_pending(L) > 0)
                tork_io_poll(L, -1);
            else
                break;
        }
    }
}

int cli_call(tk_State *L, int nargs)
{
    int status = tk_pcall(L, nargs, 0, TK_NOHANDLER);
    if (status == TK_OK)
        cli_runtasks(L);
    if (status != TK_OK)
        cli_printerror(L);
    fflush(stdout);
    return status == TK_OK ? 0 : 1;
}

int cli_debugging;
int cli_checkcontracts;
void (*cli_onload)(tk_State *L, const char *chunkname);

int cli_loadsource(tk_State *L, const char *chunkname, const char *src, size_t len)
{
    int status;
    if (!cli_debugging && !cli_checkcontracts) {
        status = tk_loadstring(L, chunkname, src, len, TK_GLOBALSINDEX);
    } else {
        /* Level 0 keeps a line per statement; level 2 keeps local names. */
        tkc_Options opt;
        size_t size;
        char *bc;
        memset(&opt, 0, sizeof opt);
        if (cli_debugging) {
            opt.debuginfo = 2;
        } else {
            opt.optimize = 1;
            opt.debuginfo = 1;
        }
        opt.check_contracts = cli_checkcontracts;
        bc = tkc_compile(src, len, chunkname, &opt, &size);
        if (bc == NULL) {
            tk_pushstring(L, "tork: not enough memory");
            return TK_ERRMEM;
        }
        if (size > 0 && bc[0] == 0) {
            tk_pushlstring(L, bc + 1, size - 1);
            tkc_free(bc);
            return TK_ERRSYNTAX;
        }
        status = tk_load(L, chunkname, bc, size, TK_GLOBALSINDEX);
        tkc_free(bc);
    }
    if (status == TK_OK && cli_onload)
        cli_onload(L, chunkname);
    return status;
}

int cli_loadfile(tk_State *L, const char *path, int bytecode)
{
    size_t len;
    char *src = cli_readfile(path, &len), *chunk;
    int status;
    if (src == NULL) {
        tk_pushfstring(L, "tork: cannot read %s", path);
        return TK_ERRRUN;
    }
    chunk = (char *)malloc(strlen(path) + 2);
    if (chunk == NULL) {
        free(src);
        tk_pushstring(L, "tork: not enough memory");
        return TK_ERRMEM;
    }
    chunk[0] = '@';
    strcpy(chunk + 1, path);
    if (!bytecode && len >= 4 && (memcmp(src, "TKBN", 4) == 0 || memcmp(src, "TORK", 4) == 0)) {
        tk_pushfstring(L, "tork: %s holds bytecode, which is trusted; run it with tork run --bytecode", path);
        status = TK_ERRRUN;
    } else if (len >= 4 && memcmp(src, "TKBN", 4) == 0)
        status = tkL_loadbundle(L, src, len);
    else if (len >= 4 && memcmp(src, "TORK", 4) == 0)
        status = tk_load(L, chunk, src, len, TK_GLOBALSINDEX);
    else
        status = cli_loadsource(L, chunk, src, len);
    free(src);
    free(chunk);
    return status;
}

/* ---- tork run ---- */

static int runfile(int argc, char **argv, int bytecode)
{
    tk_State *L = cli_newstate(argc, argv, 1);
    int i, status = cli_loadfile(L, argv[0], bytecode);
    if (status == TK_OK) {
        for (i = 1; i < argc; i++)
            tk_pushstring(L, argv[i]);
        status = cli_call(L, argc - 1);
    } else {
        cli_printerror(L);
        status = 1;
    }
    tk_close(L);
    return status;
}

/* The package's executable product: argv[0] names it, or is its first
   argument when it names no product. */
static int runpackage(int argc, char **argv)
{
    char product[256];
    Buf b = {0};
    tk_State *L;
    int i, status, named = argc > 0 && pkg_isproduct(argv[0]);
    char **args;
    if (!pkg_bundle(named ? argv[0] : NULL, NULL, &b, product, sizeof product))
        return 1;
    /* CommandLine.arguments: the product, then the program's arguments. */
    args = (char **)malloc((size_t)(argc + 2) * sizeof *args);
    if (args == NULL)
        return 1;
    args[0] = product;
    for (i = named; i < argc; i++)
        args[i - named + 1] = argv[i];
    L = cli_newstate(argc - named + 1, args, 0);
    status = tkL_loadbundle(L, b.p, b.n);
    buf_free(&b);
    if (status == TK_OK) {
        for (i = named; i < argc; i++)
            tk_pushstring(L, argv[i]);
        status = cli_call(L, argc - named);
    } else {
        cli_printerror(L);
        status = 1;
    }
    free(args);
    tk_close(L);
    return status;
}

static int cmd_run(int argc, char **argv)
{
    int bytecode = 0;
    /* --bytecode / --check-contracts, before the file. */
    for (; argc > 0; argc--, argv++) {
        if (strcmp(argv[0], "--bytecode") == 0)
            bytecode = 1;
        else if (strcmp(argv[0], "--check-contracts") == 0)
            cli_checkcontracts = 1;
        else
            break;
    }
    if (argc > 0 && (cli_endswith(argv[0], ".tork") || cli_endswith(argv[0], ".tkb")))
        return runfile(argc, argv, bytecode);
    if (!pkg_here()) {
        fprintf(stderr, "tork run: no file given and no Package.tork here\n");
        return 2;
    }
    return runpackage(argc, argv);
}

/* ---- tork disasm ---- */

static int disasmfile(const char *file, int level)
{
    tkc_Options opt;
    char *src, *bc, *chunk;
    size_t len, bclen;
    tk_State *L;
    int status;
    memset(&opt, 0, sizeof opt);
    opt.optimize = level;
    src = cli_readfile(file, &len);
    if (src == NULL) {
        fprintf(stderr, "tork: cannot read %s\n", file);
        return 1;
    }
    chunk = (char *)malloc(strlen(file) + 2);
    if (chunk == NULL)
        return 1;
    chunk[0] = '@';
    strcpy(chunk + 1, file);
    bc = tkc_compile(src, len, chunk, &opt, &bclen);
    free(src);
    L = tk_newstate(NULL, NULL, NULL);
    status = bc && L ? tk_load(L, chunk, bc, bclen, TK_GLOBALSINDEX) : TK_ERRMEM;
    tkc_free(bc);
    free(chunk);
    if (L == NULL)
        return 1;
    if (status == TK_OK) {
        tk_disasm(L, -1);
        fputs(tk_tostring(L, -1), stdout);
    } else {
        cli_printerror(L);
    }
    tk_close(L);
    return status == TK_OK ? 0 : 1;
}

static int cmd_disasm(int argc, char **argv)
{
    char **files = (char **)malloc((size_t)(argc + 1) * sizeof *files);
    const char *extern_hdr = NULL;
    int i, nfiles = 0, level = 1, tir = 0, no_spec = 0, status = 0;
    if (files == NULL)
        return 1;
    for (i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--tir") == 0)
            tir = 1;
        else if (strcmp(a, "--no-specialize") == 0)
            no_spec = 1;
        else if (strcmp(a, "--extern-header") == 0 && i + 1 < argc)
            extern_hdr = argv[++i];
        else if (strcmp(a, "-O") == 0 && i + 1 < argc)
            level = atoi(argv[++i]);
        else if (strncmp(a, "-O", 2) == 0 && a[2])
            level = atoi(a + 2);
        else if (a[0] == '-')
            break;
        else
            files[nfiles++] = argv[i];
    }
    if (i < argc || nfiles == 0 || level < 0 || level > 2) {
        fprintf(stderr, "usage: tork disasm [--tir [--no-specialize] [--extern-header <h>]] <file.tork>... [-O 0|1|2]\n");
        free(files);
        return 2;
    }
    for (i = 0; i < nfiles; i++)
        status |= tir ? aot_disasm_tir_file(files[i], level, no_spec, extern_hdr) : disasmfile(files[i], level);
    free(files);
    return status;
}

static int usage(FILE *out, int status)
{
    int ok = fputs(
            "usage: tork                      start the REPL\n"
            "       tork --help               command index and checker discovery\n"
            "       tork repl [--json]         the REPL; --json for editors\n"
            "       tork --version            print the installed tool version\n"
            "       tork run [--bytecode] [--check-contracts] [file] [args...]\n"
            "                                  run a file, or the package's executable\n"
            "       tork build [--bytecode | --aot [--backend c] [--cc cc|ftlc|path] [--target id] [--kind exe|lib|shared|xcframework|web|c-project] [--debug|--release] [--modding] [--emit-c dir] [--emit-header file.h] [--extern-header file.h] [--report=alloc] [--keep-c] [--shards=auto|N] [--no-cache] [--interrupts=on|off] [--no-specialize]] [--c-array] [-O level] [--strip] [file.tork] [-o out]\n"
            "                                  build bytecode, a C array, or an AOT native executable/library/package\n"
            "       tork targets [--json]      list supported AOT target profiles\n"
            "       tork doctor [--json] [--write]\n"
            "                                  probe installed cross-compilation toolchains\n"
            "       tork kit build <target> [--debug|--release|--modding] | list [--json] | clean\n"
            "                                  manage per-target runtime kits under $TORK_HOME/kits\n"
            "       tork cache clean           clear the AOT shard object cache (.build/aot-cache)\n"
            "       tork symbolicate <map> [trace-file]\n"
            "                                  decode stripped crash traces\n"
            "       tork test [paths...] [--filter text] [--check-contracts] [--json [--list]]\n"
            "                                  run or list tests\n"
            "       tork bench [paths...] [--filter text]\n"
            "                                  run benchmarks\n"
            "       tork disasm [--tir [--no-specialize]] <file.tork>... [-O level]\n"
            "                                  inspect bytecode or TIR\n"
            "       tork new <name>             create a package\n"
            "       tork fmt [paths...] [--check] format files or check formatting\n"
            "       tork lint [--fix] [paths...] run configured lint rules\n"
            "       tork check [--json] [paths...] static checking and configured lint\n"
            "       tork lsp                    start the language server\n"
            "       tork doc [file.tork] [-o dir] generate documentation\n"
            "       tork debug <file.tork> [args...] | --dap\n"
            "                                  debug a program or start the DAP server\n"
            "\nChecker discovery (also outside projects):\n"
            "       tork check --help            human checker help\n"
            "       tork check --help --json     structured help.response\n"
            "       tork check --explain FILE:LINE:COLUMN [--json]  explain a location\n"
            "       tork check --verify PATCH [--json] [paths...]  check a diff in memory\n"
            "       tork check --schema [NAME]   offline JSON Schema\n"
            "       tork check --stdio           retained check/explain/verify JSONL session\n"
            "Checker JSONL, REPL JSON and LSP/DAP Content-Length framing are distinct protocols.\n", out) >= 0;
    if (fflush(out) != 0 || ferror(out)) ok = 0;
    return ok ? status : 2;
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : NULL;
    cli_self = argv[0];
    if (cmd == NULL)
        return cmd_repl(0, NULL);
    if (strcmp(cmd, "--help") == 0) {
        int status;
        if (argc != 2) return usage(stderr, 2);
        cli_checksignals(1);
        status = usage(stdout, 0);
        if (status) { fprintf(stderr, "tork: help output transport failed\n"); fclose(stdout); }
        cli_checksignals(0);
        return status;
    }
    if (strcmp(cmd, "repl") == 0)
        return cmd_repl(argc - 2, argv + 2);
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "version") == 0) {
        printf("tork %s\n", TORK_VERSION);
        return 0;
    }
    if (strcmp(cmd, "run") == 0)
        return cmd_run(argc - 2, argv + 2);
    if (strcmp(cmd, "build") == 0)
        return cmd_build(argc - 2, argv + 2);
    if (strcmp(cmd, "targets") == 0)
        return cmd_targets(argc - 2, argv + 2);
    if (strcmp(cmd, "doctor") == 0)
        return cmd_doctor(argc - 2, argv + 2);
    if (strcmp(cmd, "kit") == 0)
        return cmd_kit(argc - 2, argv + 2);
    if (strcmp(cmd, "cache") == 0)
        return cmd_cache(argc - 2, argv + 2);
    if (strcmp(cmd, "symbolicate") == 0)
        return cmd_symbolicate(argc - 2, argv + 2);
    if (strcmp(cmd, "test") == 0)
        return cmd_test(argc - 2, argv + 2);
    if (strcmp(cmd, "bench") == 0)
        return cmd_bench(argc - 2, argv + 2);
    if (strcmp(cmd, "disasm") == 0)
        return cmd_disasm(argc - 2, argv + 2);
    if (strcmp(cmd, "new") == 0)
        return cmd_new(argc - 2, argv + 2);
    if (strcmp(cmd, "fmt") == 0)
        return cmd_fmt(argc - 2, argv + 2);
    if (strcmp(cmd, "lint") == 0)
        return cmd_lint(argc - 2, argv + 2);
    if (strcmp(cmd, "check") == 0)
        return cmd_check(argc - 2, argv + 2);
    if (strcmp(cmd, "lsp") == 0)
        return cmd_lsp(argc - 2, argv + 2);
    if (strcmp(cmd, "doc") == 0)
        return cmd_doc(argc - 2, argv + 2);
    if (strcmp(cmd, "debug") == 0)
        return cmd_debug(argc - 2, argv + 2);
    return usage(stderr, 2);
}
