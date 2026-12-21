/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Fuzz target for the compiler and the loader (docs/internals/compiler.md, docs/internals/bytecode-format.md):
** lexing, parsing, resolving, dumping and compiling any input at both
** optimization levels must never crash, hang or leak; loading the bytecode,
** and a copy with corrupted bytes, must fail cleanly or succeed. Loaded code
** is not run: bytecode is trusted (docs/embedding/sandbox.md), only its structure is
** checked. The language server's outline and folding ranges
** (docs/toolchain/lsp.md), which see every half-typed edit, must stay inside
** the input.
**
** With libFuzzer (-fsanitize=fuzzer -DTORK_LIBFUZZER) this file is only
** the target. Apple's clang has no libFuzzer, so by default it also has a
** small driver: it seeds from the case files and the samples of
** docs/docs/language/README.md, mutates bytes and splices tokens, and stops an input that
** runs longer than two seconds.
**
** Usage: fuzz_front <repository root> [runs]
*/
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tkc_ast.h"
#include "tork_compile.h"

typedef struct Heap {
    size_t live, blocks;
} Heap;

/* A program's heap is capped, so a fuzzed one fails with "not enough
   memory" rather than exhaust the machine's. */
#define HEAPCAP ((size_t)64 << 20)

static void *alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    Heap *h = (Heap *)ud;
    if (nsize > osize && h->live - osize + nsize > HEAPCAP)
        return NULL;
    if (nsize == 0) {
        if (ptr) {
            h->live -= osize;
            h->blocks--;
        }
        free(ptr);
        return NULL;
    }
    ptr = realloc(ptr, nsize);
    if (ptr && osize == 0)
        h->blocks++;
    if (ptr)
        h->live = h->live - osize + nsize;
    return ptr;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);


#include "tools/tkt_tools.h"

static size_t insize;

static void onsymbol(void *ud, const tkt_Symbol *s)
{
    (void)ud;
    if (!(s->start <= s->namestart && s->namestart <= s->nameend && s->nameend <= s->end && s->end <= insize &&
          s->sigend <= insize && s->namelen == s->nameend - s->namestart && s->kind >= 0 && s->kind <= TKT_SYMIMPORT)) {
        fprintf(stderr, "symbol out of range\n");
        abort();
    }
}

static void onfold(void *ud, uint32_t start, uint32_t end, int kind)
{
    (void)ud;
    if (!(start <= end && end <= insize && kind >= TKT_FOLDBLOCK && kind <= TKT_FOLDIMPORTS)) {
        fprintf(stderr, "folding range out of range\n");
        abort();
    }
}

/* Compiles at a level and loads the result, then a corrupted copy. */
static void compileload(const uint8_t *data, size_t size, int level, Heap *h)
{
    tkc_Options opt;
    size_t n, i;
    char *bc;
    tk_State *L;
    uint32_t mix = 2166136261u;
    memset(&opt, 0, sizeof opt);
    opt.optimize = level;
    opt.alloc = alloc;
    opt.ud = h;
    bc = tkc_compile((const char *)data, size, "=fuzz", &opt, &n);
    if (bc == NULL)
        abort();
    L = tk_newstate(alloc, h, NULL);
    if (L == NULL)
        abort();
    (void)tk_load(L, "=fuzz", bc, n, TK_GLOBALSINDEX);
    for (i = 0; i < size; i++)
        mix = (mix ^ data[i]) * 16777619u;
    if (n > 1 && bc[0] != 0) {
        for (i = 0; i < 1 + mix % 4; i++) {
            mix = mix * 1103515245u + 12345u;
            bc[1 + mix % (n - 1)] ^= (char)(1u << (mix >> 29));
        }
        (void)tk_load(L, "=fuzz", bc, n - (mix % 3 == 0 ? mix % n : 0), TK_GLOBALSINDEX);
    }
    tk_close(L);
    tkc_free(bc);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    Heap h = {0, 0};
    tkc_C C;
    tkc_Func *f;
    tkc_init(&C, alloc, &h, "fuzz");
    if (tkc_front(&C, (const char *)data, size, 1, &f) == TK_OK)
        tkc_dump(&C, f);
    tkc_release(&C);
    compileload(data, size, 1, &h);
    compileload(data, size, 2, &h);
    insize = size;
    (void)tkt_symbols((const char *)data, size, onsymbol, NULL);
    (void)tkt_folds((const char *)data, size, onfold, NULL);
    if (h.live != 0 || h.blocks != 0) {
        fprintf(stderr, "leak: %zu bytes in %zu blocks\n", h.live, h.blocks);
        abort();
    }
    return 0;
}


#ifndef TORK_LIBFUZZER

static uint64_t rng = 0x243F6A8885A308D3ull;

static uint32_t rnd(void)
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return (uint32_t)((rng * 0x2545F4914F6CDD1Dull) >> 32);
}

#define MAXSEEDS 256
#define MAXLEN 8192

static char *seeds[MAXSEEDS];
static size_t seedlen[MAXSEEDS];
static int nseeds;

static void addseed(const char *s, size_t n)
{
    if (nseeds == MAXSEEDS || n == 0)
        return;
    if (n > MAXLEN)
        n = MAXLEN;
    seeds[nseeds] = (char *)malloc(n);
    memcpy(seeds[nseeds], s, n);
    seedlen[nseeds++] = n;
}

static char *readfile(const char *path)
{
    FILE *f = fopen(path, "rb");
    char *s;
    long n;
    if (f == NULL)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    s = (char *)malloc((size_t)n + 1);
    n = (long)fread(s, 1, (size_t)n, f);
    s[n] = 0;
    fclose(f);
    return s;
}

/* Seeds: the sources of every case, and every swift sample. */
static void loadseeds(const char *root)
{
    static const char *const files[] = {
        "tests/conformance/lexer.cases", "tests/conformance/parser.cases",
        "tests/conformance/resolver.cases", "tests/conformance/codegen.cases",
        "docs/language/lexical.md", "docs/language/variables.md", "docs/language/functions.md",
        "docs/language/control-flow.md", "docs/language/types.md", "docs/language/values.md",
        "docs/language/errors.md", "docs/language/concurrency.md", "docs/language/modules.md",
        "docs/language/type-annotations.md", "docs/language/grammar.md"
    };
    unsigned i;
    char path[1024];
    for (i = 0; i < sizeof files / sizeof files[0]; i++) {
        char *text, *p;
        snprintf(path, sizeof path, "%s/%s", root, files[i]);
        text = readfile(path);
        if (text == NULL) {
            fprintf(stderr, "cannot open %s\n", path);
            exit(1);
        }
        if (i < 4) {
            for (p = strstr(text, "=== "); p; p = strstr(p, "\n=== ")) {
                char *src = strchr(p + 1, '\n'), *end;
                if (src == NULL)
                    break;
                src++;
                end = strstr(src, "\n--- ");
                if (end == NULL)
                    break;
                addseed(src, (size_t)(end - src));
                p = end;
            }
        } else {
            for (p = strstr(text, "```swift\n"); p; p = strstr(p, "```swift\n")) {
                char *src = p + 9, *end = strstr(src, "```");
                if (end == NULL)
                    break;
                addseed(src, (size_t)(end - src));
                p = end + 3;
            }
        }
        free(text);
    }
}

static const char *const dict[] = {
    "(", ")", "[", "]", "{", "}", "\"", "\"\"\"\n", "#\"", "\"#", "\\(", "\\u{",
    "\\x", "\\z", "/*", "*/", "//", "\n", ";", ",", ".", "?.", "...", "..<",
    "..", "?", "??", ":", "->", "$0", "!", "=", "+=", "?\?=", " in ", "let ",
    "var ", "func ", "if ", "else ", "guard ", "for ", "while ", "repeat ",
    "switch ", "case ", "default:", "do ", "catch ", "return ",
    "class ", "enum ", "extension ", "protocol ", "init", "deinit", "self",
    "super", "static ", "await ", "async ", "try? ", "is ", "as ", "0x", "1e",
    "42i", "_", "where ", "subscript", "get", "set", "import ", "public ",
    "typealias ", "type func ", "#!", "-", "^", "~/"
};


static size_t mutate(char *buf, size_t n)
{
    int k, rounds = 1 + (int)(rnd() % 8);
    for (k = 0; k < rounds; k++) {
        size_t at = n ? rnd() % (n + 1) : 0;
        switch (rnd() % 6) {
        case 0: /* flip a byte */
            if (n)
                buf[at % n] = (char)rnd();
            break;
        case 1: /* delete a run */
            if (n) {
                size_t len = 1 + rnd() % 8;
                at %= n;
                if (len > n - at)
                    len = n - at;
                memmove(buf + at, buf + at + len, n - at - len);
                n -= len;
            }
            break;
        case 2: case 3: { /* insert a token */
            const char *t = dict[rnd() % (sizeof dict / sizeof dict[0])];
            size_t len = strlen(t);
            if (n + len < MAXLEN) {
                memmove(buf + at + len, buf + at, n - at);
                memcpy(buf + at, t, len);
                n += len;
            }
            break;
        }
        case 4: { /* splice in part of another seed */
            int s = (int)(rnd() % (uint32_t)nseeds);
            size_t from = rnd() % seedlen[s], len = 1 + rnd() % 64;
            if (len > seedlen[s] - from)
                len = seedlen[s] - from;
            if (n + len < MAXLEN) {
                memmove(buf + at + len, buf + at, n - at);
                memcpy(buf + at, seeds[s] + from, len);
                n += len;
            }
            break;
        }
        default: /* duplicate a run: deep nesting and long inputs */
            if (n) {
                size_t len = 1 + rnd() % 16, times = 1 + rnd() % 64, t;
                at %= n;
                if (len > n - at)
                    len = n - at;
                for (t = 0; t < times && n + len < MAXLEN; t++) {
                    memmove(buf + at + len, buf + at, n - at);
                    n += len;
                }
            }
            break;
        }
    }
    return n;
}

static char current[MAXLEN];
static size_t currentlen;

static void dumpinput(void)
{
    fprintf(stderr, "input:\n");
    fwrite(current, 1, currentlen, stderr);
    fputc('\n', stderr);
}

static void hang(int sig)
{
    (void)sig;
    fprintf(stderr, "input ran longer than 2 seconds\n");
    dumpinput();
    abort();
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : ".";
    long runs = argc > 2 ? atol(argv[2]) : 100000, i;
    loadseeds(root);
    if (nseeds == 0) {
        fprintf(stderr, "no seeds\n");
        return 1;
    }
    signal(SIGALRM, hang);
    for (i = 0; i < runs; i++) {
        int s = (int)(rnd() % (uint32_t)nseeds);
        memcpy(current, seeds[s], seedlen[s]);
        currentlen = mutate(current, seedlen[s]);
        alarm(2);
        LLVMFuzzerTestOneInput((const uint8_t *)current, currentlen);
        alarm(0);
    }
    printf("fuzz_front: %ld inputs, %d seeds, compiled and loaded, no failures\n", runs, nseeds);
    return 0;
}

#endif
