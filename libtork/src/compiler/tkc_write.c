/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The compiler's entry points and the bytecode file
** (docs/internals/bytecode-format.md, docs/embedding/c-api.md): header, string table, prototypes (children first), main index.
**
** A failed compile still returns a buffer: a 0 byte, then the message, so
** tk_load reports it and hosts have one error path.
*/
#include <stdio.h>
#include <stdlib.h>

#include "tork_compile.h"
#include "tkc_code.h"
#include "tk_opcodes.h"

#ifndef TORK_NO_COMPILER

/* The returned buffer keeps its allocator in front of it, so tkc_free needs
   nothing else. */
typedef struct OutHead {
    tk_Alloc alloc;
    void *ud;
    size_t size;
    size_t pad;
} OutHead;

static char *newout(tk_Alloc alloc, void *ud, size_t size)
{
    OutHead *h = (OutHead *)alloc(ud, NULL, 0, sizeof(OutHead) + size);
    if (h == NULL)
        return NULL;
    h->alloc = alloc;
    h->ud = ud;
    h->size = sizeof(OutHead) + size;
    h->pad = 0;
    return (char *)(h + 1);
}

void tkc_free(char *bytecode)
{
    OutHead *h;
    if (bytecode == NULL)
        return;
    h = (OutHead *)(void *)bytecode - 1;
    h->alloc(h->ud, h, h->size, 0);
}

/* The chunk name as messages show it (docs/internals/threads.md). */
static void displayname(char *out, size_t n, const char *name)
{
    if (*name == '=' || *name == '@')
        snprintf(out, n, "%s", name + 1);
    else
        snprintf(out, n, "[string \"%.40s\"]", name);
}

/* Everything before the prototypes: the header and the string table, whose
   names live in the arena. */
static void writehead(tkc_C *C, tkc_Gen *g, tkc_Buf *out)
{
    uint32_t i;
    uint8_t head[6];
    head[0] = (uint8_t)TORK_BC_MAGIC0;
    head[1] = (uint8_t)TORK_BC_MAGIC1;
    head[2] = (uint8_t)TORK_BC_MAGIC2;
    head[3] = (uint8_t)TORK_BC_MAGIC3;
    head[4] = TK_BCVERSION;
    head[5] = (uint8_t)((g->strip ? TK_BF_STRIPPED : 0) | (TORK_PROFILE_FP ? TK_BF_PROFILED : 0));
    tkc_bufput(C, out, head, sizeof head);
    if (TORK_PROFILE_FP) {
        uint8_t fp = (uint8_t)TORK_PROFILE_FP;
        tkc_bufput(C, out, &fp, 1);
    }
    tkc_bufvarint(C, out, g->nstrings);
    for (i = 0; i < g->nstrings; i++) {
        tkc_bufvarint(C, out, g->strings[i]->len);
        tkc_bufput(C, out, g->strings[i]->data, g->strings[i]->len);
    }
    tkc_bufvarint(C, out, g->nprotos);
}

static size_t putvarint(uint8_t *p, uint32_t v)
{
    size_t n = 0;
    do {
        p[n++] = (uint8_t)((v & 0x7F) | (v >= 0x80 ? 0x80 : 0));
        v >>= 7;
    } while (v);
    return n;
}

static void *libcalloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    (void)ud;
    (void)osize;
    if (nsize == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, nsize);
}

char *tkc_compile(const char *src, size_t len, const char *volatile chunkname, const tkc_Options *opt,
                  size_t *outsize)
{
    tk_Alloc volatile alloc = opt && opt->alloc ? opt->alloc : libcalloc;
    void *volatile ud = opt && opt->alloc ? opt->ud : NULL;
    tkc_C C;
    tkc_Gen g;
    tkc_Buf out = {NULL, 0, 0};
    tkc_Func *f;
    jmp_buf jb;
    char *r = NULL;
    volatile uint32_t main = 0;
    volatile int status;
    if (chunkname == NULL)
        chunkname = "?";
    tkc_init(&C, alloc, ud, chunkname);
    memset(&g, 0, sizeof g);
    g.optimize = opt ? opt->optimize : 1;
    g.debuglevel = opt ? opt->debuginfo : 1;
    g.strip = opt ? opt->strip : 0;
    C.check_contracts = opt ? opt->check_contracts : 0;
    if (g.strip)
        g.debuglevel = 0;
    g.coverage = opt ? opt->coverage : 0;
    if (opt && opt->repl) {
        g.repl = C.repl = 1;
        g.declared = opt->declared;
        g.declaredud = opt->declaredud;
    }
    C.plainnames = opt ? opt->plainnames : NULL;
    C.submodule = opt ? opt->submodule : NULL;
    C.submoduleud = opt ? opt->submoduleud : NULL;
    g.C = &C;
    if (opt) {
        C.mutableglobals = opt->mutableglobals;
        C.knownlibs = opt->knownlibs;
        C.vectortype = opt->vectortype;
        C.vectorlib = opt->vectorlib;
        g.builtins_off = opt->builtins_off;
        g.vectorlib = opt->vectorlib;
        g.vectorctor = opt->vectorctor;
        g.libconstant = opt->libconstant;
        g.libconstantud = opt->libconstantud;
        g.importpath = opt->importpath;
        g.importpathud = opt->importpathud;
    }
    /* For a debugger: constant lets keep their registers, so they can be
       read (docs/toolchain/debug.md). */
    C.keepconst = g.optimize == 0 && g.debuglevel >= 2;
    status = tkc_front(&C, src, len, 1, &f);
    if (status == TK_OK) {
        C.jmp = &jb;
        if (TKC_SETJMP(jb) == 0) {
            if (opt && opt->vectorprecision != 0)
                tkc_error(&C, 0, "vectorprecision %d is not supported: this build has float vectors",
                          opt->vectorprecision);
            main = tkc_codegen(&C, &g, f);
            writehead(&C, &g, &out);
        } else {
            status = C.status;
        }
        C.jmp = NULL;
    }
    if (status == TK_OK) {
        /* The AST goes before the result is made, so the compiler's peak
           does not hold both. */
        uint8_t tail[5];
        size_t nt = putvarint(tail, main);
        if (g.strings)
            C.alloc(C.ud, g.strings, g.strcap * sizeof(tkc_Name *), 0);
        g.strings = NULL;
        tkc_release(&C);
        r = newout(alloc, ud, out.n + g.protos.n + nt);
        if (r) {
            memcpy(r, out.p, out.n);
            memcpy(r + out.n, g.protos.p, g.protos.n);
            memcpy(r + out.n + g.protos.n, tail, nt);
            *outsize = out.n + g.protos.n + nt;
        }
    } else {
        char shown[64], msg[340];
        const char *where = shown;
        size_t nwhere;
        int n;
        /* A file's whole path: editors and tools open what it names. */
        if (chunkname[0] == '@')
            where = chunkname + 1;
        else
            displayname(shown, sizeof shown, chunkname);
        nwhere = strlen(where);
        if (status == TK_ERRMEM)
            n = snprintf(msg, sizeof msg, ": not enough memory");
        else
            n = snprintf(msg, sizeof msg, ":%u:%u: %s", (unsigned)C.errline, (unsigned)C.errcol, C.errmsg);
        if (n < 0)
            n = 0;
        if ((size_t)n >= sizeof msg)
            n = (int)sizeof msg - 1;
        /* Free compiler state before allocating the error buffer so OOM still reports. */
        tkc_genfree(&C, &g);
        if (out.p) {
            C.alloc(C.ud, out.p, out.cap, 0);
            out.p = NULL;
        }
        if (g.protos.p) {
            C.alloc(C.ud, g.protos.p, g.protos.cap, 0);
            g.protos.p = NULL;
        }
        if (g.strings) {
            C.alloc(C.ud, g.strings, g.strcap * sizeof(tkc_Name *), 0);
            g.strings = NULL;
        }
        tkc_release(&C);
        r = newout(alloc, ud, nwhere + (size_t)n + 1);
        if (r) {
            r[0] = 0;
            memcpy(r + 1, where, nwhere);
            memcpy(r + 1 + nwhere, msg, (size_t)n);
            *outsize = nwhere + (size_t)n + 1;
        }
        if (r == NULL)
            *outsize = 0;
        return r;
    }
    tkc_genfree(&C, &g);
    if (out.p)
        C.alloc(C.ud, out.p, out.cap, 0);
    if (g.protos.p)
        C.alloc(C.ud, g.protos.p, g.protos.cap, 0);
    if (g.strings)
        C.alloc(C.ud, g.strings, g.strcap * sizeof(tkc_Name *), 0);
    tkc_release(&C);
    if (r == NULL)
        *outsize = 0;
    return r;
}

int tk_loadstring(tk_State *L, const char *chunkname, const char *src, size_t len, int env)
{
    size_t n = 0;
    char *bc = tkc_compile(src, len, chunkname, NULL, &n);
    int status;
    if (bc == NULL) {
        tk_pushstring(L, "not enough memory");
        return TK_ERRMEM;
    }
    status = tk_load(L, chunkname, bc, n, env);
    tkc_free(bc);
    return status;
}

int tk_dostring(tk_State *L, const char *src)
{
    int status = tk_loadstring(L, src, src, strlen(src), TK_GLOBALSINDEX);
    if (status == TK_OK)
        status = tk_pcall(L, 0, 0, TK_NOHANDLER);
    return status;
}

#endif
