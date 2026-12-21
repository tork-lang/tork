/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** docs/internals/instructions.md: compiling and running Tork.
**
**   - tests/conformance/codegen.cases: programs with the listing of their
**     bytecode after a round trip through the writer, the loader and the
**     disassembler (docs/internals/bytecode-format.md); each case's expected output is
**     `--- bytecode` and a listing, or `--- error` and a message;
**   - the .tork scripts of tests/conformance: one per feature group, checking
**     itself with assert; it passes when it runs without an error;
**   - running out of memory at every allocation of compiling, loading and
**     running a script fails cleanly, without a leak;
**   - for every program above, at both levels, an independent reader of the
**     bytecode file finds every instruction word and constant in the
**     prototypes the loader built (docs/internals/bytecode-format.md).
**
** Usage: vm_test <repository root>
**        vm_test --dis <file.tork> [level]   print the listing of a file
**        vm_test --run <file.tork> [level]   run one conformance script as
**                                            the suite does (the Testing
**                                            battery's runner uses it)
*/
#include <ctype.h>
#include <dirent.h>

#include "util.h"
#include "tork_lib.h"
#include "tork_math.h"
#include "tork_concurrency.h"
#include "tk_debug.h"
#include "tk_func.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tk_table.h"

static int failures;
static int roundtrips;

/* The optimization level programs are compiled at (docs/internals/compiler.md). */
static int optlevel = 1;

static char *readfile(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *s;
    long n;
    if (f == NULL) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    s = (char *)malloc((size_t)n + 1);
    CHECK(fread(s, 1, (size_t)n, f) == (size_t)n);
    s[n] = 0;
    fclose(f);
    *len = (size_t)n;
    return s;
}



/* The chunk of a source, as the suite compiles it. */
static char *compilebc(const char *name, const char *src, size_t len, size_t *n)
{
    tkc_Options opt;
    memset(&opt, 0, sizeof opt);
    opt.optimize = optlevel;
    return tkc_compile(src, len, name, &opt, n);
}

static int compileload(tk_State *L, const char *name, const char *src, size_t len)
{
    size_t n;
    char *bc;
    int status;
    bc = compilebc(name, src, len, &n);
    if (bc == NULL) {
        tk_pushstring(L, "not enough memory");
        return TK_ERRMEM;
    }
    status = tk_load(L, name, bc, n, TK_GLOBALSINDEX);
    tkc_free(bc);
    return status;
}

/* Compiles and loads; on success pushes the listing, else the message.
   Returns the status. */
static int listing(tk_State *L, const char *src, size_t len)
{
    int status = compileload(L, "=case", src, len);
    if (status == TK_OK) {
        tki_LClosure *cl = (tki_LClosure *)tki_clv(L->top - 1);
        tki_pushdisasm(L, cl->p);
        tk_remove(L, -2);
    }
    return status;
}

/* ---- The round trip (docs/internals/bytecode-format.md): a reader of the file format written
   here, apart from the loader, compared with what the loader built. ---- */

typedef struct Rd {
    const uint8_t *p, *end;
    const uint8_t **str;
    uint32_t *strlen_;
} Rd;

static uint32_t rvarint(Rd *r)
{
    uint32_t v = 0;
    int shift = 0;
    uint8_t b;
    do {
        CHECK(r->p < r->end);
        b = *r->p++;
        v |= (uint32_t)(b & 0x7F) << shift;
        shift += 7;
    } while (b & 0x80);
    return v;
}

static uint64_t ru64(Rd *r)
{
    uint64_t v = 0;
    int i;
    CHECK(r->end - r->p >= 8);
    for (i = 0; i < 8; i++)
        v |= (uint64_t)r->p[i] << (8 * i);
    r->p += 8;
    return v;
}

static int samestr(Rd *r, uint32_t i, const tk_Value *v)
{
    return v->tag == TKI_TSTRING && tki_strv(v)->len == r->strlen_[i] &&
           memcmp(tki_strdata(tki_strv(v)), r->str[i], r->strlen_[i]) == 0;
}

/* One constant of the file against one loaded value. */
static void checkconst(tk_State *L, Rd *r, const tk_Value *v)
{
    uint8_t kind;
    uint64_t b;
    double d;
    CHECK(r->p < r->end);
    kind = *r->p++;
    switch (kind) {
    case TK_KNIL: CHECK(v->tag == TKI_TNIL); break;
    case TK_KFALSE: CHECK(v->tag == TKI_TBOOLEAN && !v->u.b); break;
    case TK_KTRUE: CHECK(v->tag == TKI_TBOOLEAN && v->u.b); break;
    case TK_KNUMBER:
        b = ru64(r);
        memcpy(&d, &b, 8);
        CHECK(v->tag == TKI_TNUMBER && memcmp(&d, &v->u.num, 8) == 0);
        break;
    case TK_KINTEGER: CHECK(v->tag == TKI_TINTEGER && v->u.i64 == (int64_t)ru64(r)); break;
    case TK_KSTRING: CHECK(samestr(r, rvarint(r), v)); break;
    case TK_KIMPORT: {
        /* The path's names, in the prototype's import record. */
        const tki_Import *im = (const tki_Import *)v->u.ptr;
        uint32_t n = rvarint(r), i;
        CHECK(v->tag == TKI_TLIGHTUD && im->n == n);
        for (i = 0; i < n; i++) {
            tk_Value s;
            tki_setstr(&s, im->name[i]);
            CHECK(samestr(r, rvarint(r), &s));
        }
        break;
    }
    case TK_KTEMPLATE: {
        /* Every field of the template, with its constant value. */
        uint32_t n = rvarint(r), i, fields = 0;
        tk_Value key, val;
        CHECK(v->tag == TKI_TTABLE);
        for (i = 0; i < n; i++) {
            uint32_t k = rvarint(r);
            const tk_Value *slot = tki_tgetstr(tki_tabv(v), tki_newlstr(L, (const char *)r->str[k], r->strlen_[k]));
            CHECK(slot != &tki_nilvalue);
            checkconst(L, r, slot);
        }
        tki_setnil(&key);
        while (tki_next(tki_tabv(v), &key, &val) > 0)
            fields++;
        CHECK(fields <= n);
        break;
    }
    case TK_KJUMPS: {
        /* Each key maps to its word offset. */
        uint32_t n = rvarint(r), i;
        const tki_JumpMap *m = (const tki_JumpMap *)v->u.ptr;
        CHECK(v->tag == TKI_TLIGHTUD && m->n == n);
        for (i = 0; i < n; i++) {
            const uint8_t *kp = r->p;
            uint32_t z;
            tk_Value kv;
            Rd sub = *r;
            uint8_t kk = *kp;
            sub.p = kp + 1;
            if (kk == TK_KSTRING) {
                uint32_t si = rvarint(&sub);
                tki_setstr(&kv, tki_newlstr(L, (const char *)r->str[si], r->strlen_[si]));
            } else {
                uint64_t bits;
                CHECK(kk == TK_KNUMBER);
                bits = ru64(&sub);
                memcpy(&kv.u.num, &bits, 8);
                kv.tag = TKI_TNUMBER;
            }
            r->p = sub.p;
            z = rvarint(r);
            {
                uint32_t j;
                uint32_t h = kv.tag == TKI_TSTRING ? tki_strv(&kv)->hash : 0;
                for (j = 0; j < n && tki_jumpcmp(&kv, h, &m->e[j]) != 0; j++)
                    ;
                CHECK(j < n && m->e[j].off == (int32_t)((z >> 1) ^ (0u - (z & 1))) && m->e[j].hash == h);
                CHECK(j == 0 || tki_jumpcmp(&m->e[j - 1].key, m->e[j - 1].hash, &m->e[j]) < 0);
            }
        }
        break;
    }
    default:
        CHECK(0);
    }
}

typedef struct FileProto {
    const uint8_t *code, *k, *upinfo, *locs, *calls;
    uint32_t nlocs, flags;
    uint32_t ncode, nk, nchild, maxregs, nparams, nupvals;
    uint32_t *child;
} FileProto;

/* The loaded p against the file's prototype i, and their children. */
static void sameproto(tk_State *L, Rd *r, FileProto *fp, uint32_t i, const tki_Proto *p)
{
    FileProto *f = &fp[i];
    uint32_t j;
    Rd kr = *r;
    CHECK(p->ncode == f->ncode && p->nk == f->nk && p->nchild == f->nchild);
    CHECK(p->maxregs == f->maxregs && p->nparams == f->nparams && p->nupvals == f->nupvals);
    for (j = 0; j < f->ncode; j++) {
        const uint8_t *w = f->code + 4 * j;
        CHECK(p->code[j] == ((uint32_t)w[0] | (uint32_t)w[1] << 8 | (uint32_t)w[2] << 16 | (uint32_t)w[3] << 24));
    }
    CHECK(f->nupvals == 0 || memcmp(p->upinfo, f->upinfo, 2 * (size_t)f->nupvals) == 0);
    /* Debug level 2: each local as written. */
    CHECK((p->dbg ? p->dbg->nlocvars : 0) == f->nlocs);
    kr.p = f->locs;
    for (j = 0; j < f->nlocs; j++) {
        uint32_t name = rvarint(&kr), reg = rvarint(&kr), start = rvarint(&kr), n = rvarint(&kr);
        CHECK(p->dbg->locvars[j].reg == reg && p->dbg->locvars[j].startpc == start && p->dbg->locvars[j].endpc == start + n);
        CHECK(p->dbg->locvars[j].name->len == r->strlen_[name - 1] &&
              memcmp(tki_strdata(p->dbg->locvars[j].name), r->str[name - 1], r->strlen_[name - 1]) == 0);
    }
    kr.p = f->k;
    for (j = 0; j < f->nk; j++)
        checkconst(L, &kr, &p->k[j]);
    /* Call labels: each call's word offset and labels, as written. */
    CHECK((p->calls != NULL) == ((f->flags & TK_PF_LABELS) != 0));
    if (p->calls) {
        uint32_t n, pc = 0, m, x;
        kr.p = f->calls;
        n = rvarint(&kr);
        CHECK(p->calls->n == n);
        for (j = 0; j < n; j++) {
            const uint8_t *lab = (const uint8_t *)p->calls + (p->calls->e[j].lab & 0x7FFFFFFFu);
            pc += rvarint(&kr);
            CHECK(p->calls->e[j].pc == pc && pc <= p->ncode && pc > 0);
            CHECK(TK_OP(p->code[pc - 1]) == TK_OP_CALL);
            m = rvarint(&kr);
            CHECK((p->calls->e[j].lab >> 31) == (m & 1));
            m >>= 1;
            CHECK(*lab++ == m);
            for (x = 0; x < m; x++) {
                uint32_t si = rvarint(&kr), len = si ? r->strlen_[si - 1] : 0;
                CHECK(*lab++ == len);
                CHECK(len == 0 || memcmp(lab, r->str[si - 1], len) == 0);
                lab += len;
            }
        }
    }
    for (j = 0; j < f->nchild; j++)
        sameproto(L, r, fp, f->child[j], p->child[j]);
}

/* Skips a constant of the file. */
static void skipconst(Rd *r)
{
    uint8_t kind = *r->p++;
    uint32_t n, i;
    switch (kind) {
    case TK_KNUMBER: case TK_KINTEGER: r->p += 8; break;
    case TK_KVECTOR: r->p += 12; break;
    case TK_KSTRING: (void)rvarint(r); break;
    case TK_KIMPORT:
        n = rvarint(r);
        for (i = 0; i < n; i++)
            (void)rvarint(r);
        break;
    case TK_KTEMPLATE:
        n = rvarint(r);
        for (i = 0; i < n; i++) {
            (void)rvarint(r);
            skipconst(r);
        }
        break;
    case TK_KJUMPS:
        n = rvarint(r);
        for (i = 0; i < n; i++) {
            skipconst(r);
            (void)rvarint(r);
        }
        break;
    default:
        break;
    }
}

/* Compiles src at a level, loads it, and checks the loaded prototypes
   against an independent reading of the bytecode. */
static void roundtrip(const char *src, size_t len, int level)
{
    tkc_Options opt;
    size_t n;
    char *bc;
    tk_State *L;
    Rd r;
    uint32_t nstr, nproto, i, j, main;
    FileProto *fp;
    memset(&opt, 0, sizeof opt);
    opt.optimize = level;
    opt.debuginfo = level; /* level 2 also writes the locals' names */
    bc = tkc_compile(src, len, "=rt", &opt, &n);
    CHECK(bc);
    if (bc[0] == 0) {
        tkc_free(bc);
        return; /* a compile error: nothing to compare */
    }
    L = tk_newstate(NULL, NULL, NULL);
    CHECK(tk_load(L, "=rt", bc, n, TK_GLOBALSINDEX) == TK_OK);
    r.p = (const uint8_t *)bc + 6;
    r.end = (const uint8_t *)bc + n;
    CHECK(memcmp(bc, "TORK", 4) == 0);
    nstr = rvarint(&r);
    r.str = (const uint8_t **)malloc((nstr + 1) * sizeof(*r.str));
    r.strlen_ = (uint32_t *)malloc((nstr + 1) * sizeof(uint32_t));
    for (i = 0; i < nstr; i++) {
        r.strlen_[i] = rvarint(&r);
        r.str[i] = r.p;
        r.p += r.strlen_[i];
    }
    nproto = rvarint(&r);
    fp = (FileProto *)calloc(nproto, sizeof *fp);
    for (i = 0; i < nproto; i++) {
        FileProto *f = &fp[i];
        f->maxregs = *r.p++;
        f->nparams = *r.p++;
        f->flags = *r.p++;
        f->nupvals = *r.p++;
        f->upinfo = r.p;
        r.p += 2 * (size_t)f->nupvals;
        f->ncode = rvarint(&r);
        f->code = r.p;
        r.p += 4 * (size_t)f->ncode;
        f->nk = rvarint(&r);
        f->k = r.p;
        for (j = 0; j < f->nk; j++)
            skipconst(&r);
        f->nchild = rvarint(&r);
        f->child = (uint32_t *)malloc((f->nchild + 1) * sizeof(uint32_t));
        for (j = 0; j < f->nchild; j++)
            f->child[j] = rvarint(&r);
        if (f->flags & TK_PF_LABELS) {
            uint32_t n, m;
            f->calls = r.p;
            for (n = rvarint(&r); n > 0; n--) {
                (void)rvarint(&r);
                for (m = rvarint(&r) >> 1; m > 0; m--)
                    (void)rvarint(&r);
            }
        }
        (void)rvarint(&r); /* name */
        (void)rvarint(&r); /* first line */
        r.p += rvarint(&r); /* line table */
        f->nlocs = 0;
        if (f->flags & TK_PF_DEBUG) {
            f->nlocs = rvarint(&r);
            f->locs = r.p;
            for (j = 0; j < 4 * f->nlocs; j++)
                (void)rvarint(&r);
            for (j = rvarint(&r); j > 0; j--)
                (void)rvarint(&r); /* upvalue names */
        }
    }
    main = rvarint(&r);
    CHECK(r.p == r.end);
    sameproto(L, &r, fp, main, ((tki_LClosure *)tki_clv(L->top - 1))->p);
    for (i = 0; i < nproto; i++)
        free(fp[i].child);
    free(fp);
    free(r.str);
    free(r.strlen_);
    tk_close(L);
    tkc_free(bc);
    roundtrips++;
}

/* Trailing spaces and the final newline do not count. */
static void trim(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == ' '))
        s[--n] = 0;
}

static void runcases(const char *path)
{
    size_t len;
    char *text = readfile(path, &len), *p = text;
    int n = 0;
    while ((p = strstr(p, "=== ")) != NULL) {
        char *name = p + 4, *src, *sep, *kind, *expect, *end;
        tk_State *L;
        Heap h = {0, 0};
        int status;
        const char *got;
        char *nl = strchr(name, '\n');
        CHECK(nl);
        *nl = 0;
        src = nl + 1;
        sep = strstr(src, "\n--- ");
        CHECK(sep);
        *sep = 0;
        kind = sep + 5;
        nl = strchr(kind, '\n');
        CHECK(nl);
        *nl = 0;
        expect = nl + 1;
        end = strstr(expect, "\n=== ");
        p = end ? end + 1 : expect + strlen(expect);
        if (end)
            *end = 0;
        trim(expect);
        L = tk_newstate(test_alloc, &h, NULL);
        CHECK(L);
        optlevel = strstr(name, "level 2") ? 2 : 1;
        roundtrip(src, strlen(src), 1);
        roundtrip(src, strlen(src), 2);
        status = listing(L, src, strlen(src));
        optlevel = 1;
        got = tk_tostring(L, -1);
        if ((strcmp(kind, "bytecode") == 0) != (status == TK_OK) || strcmp(got, expect) != 0) {
            char *g = strdup(got);
            trim(g);
            if (strcmp(g, expect) != 0 || (strcmp(kind, "bytecode") == 0) != (status == TK_OK)) {
                fprintf(stderr, "%s: case '%s' failed\n--- expected (%s)\n%s\n--- got\n%s\n", path, name,
                        kind, expect, g);
                failures++;
            }
            free(g);
        }
        tk_close(L);
        CHECK(h.live == 0 && h.blocks == 0);
        n++;
    }
    printf("  %d codegen cases\n", n);
    free(text);
}

/* A finalizer's error, for the script to check (deinit.tork). */
static int finalizererror(tk_State *L)
{
    tk_pushvalue(L, 1);
    tk_setglobal(L, "finalizererror");
    return 0;
}

/* A task failure nobody waited for fails the script. */
static int taskerror(tk_State *L)
{
    tk_pushvalue(L, 1);
    tk_setfield(L, TK_REGISTRYINDEX, "taskerror");
    return 0;
}

/* Drives the scheduler on simulated time, jumping to each timer, until no
   task can run (docs/library/task.md). */
static int runtasks(tk_State *L)
{
    double now = 0, next;
    int left;
    tk_settaskerror(L, taskerror);
    while ((left = tk_taskstep(L, now, 0)) > 0 && (next = tk_tasknext(L)) >= 0)
        now += next;
    if (tk_getfield(L, TK_REGISTRYINDEX, "taskerror") != TK_TNIL)
        return TK_ERRRUN;
    if (left > 0) {
        tk_pushfstring(L, "%d tasks never finished", left);
        return TK_ERRRUN;
    }
    tk_pop(L, 1);
    return TK_OK;
}

typedef struct Script {
    const char *src, *name;
    size_t len;
    int status;
} Script;

/* Everything that allocates runs protected, so running out of memory in
   any step is an ordinary error. */
static void doscript(tk_State *L, void *ud)
{
    Script *s = (Script *)ud;
    tk_openlibs(L);
    tork_open_math(L); tork_open_concurrency(L); tkL_openrequire(L);
    tk_setfinalizererror(L, finalizererror);
    if (strstr(s->name, "sandbox")) {
        /* docs/embedding/sandbox.md: frozen libraries and a thread environment over
           them, as a host running untrusted scripts sets up. */
        tk_State *T;
        tk_sandbox(L);
        T = tk_newthread(L);
        tk_sandboxthread(T);
        s->status = compileload(T, s->name, s->src, s->len);
        if (s->status == TK_OK)
            s->status = tk_resume(T, L, 0);
        if (s->status != TK_OK) {
            tk_pushstring(L, tk_tostring(T, -1));
            if (s->status == TK_YIELD)
                s->status = TK_ERRRUN;
        }
        return;
    }
    s->status = compileload(L, s->name, s->src, s->len);
    if (s->status == TK_OK)
        s->status = tk_pcall(L, 0, 0, TK_NOHANDLER);
    if (s->status == TK_OK)
        s->status = runtasks(L);
}

/* 1: a full collection at every safe point, so a missing root shows up as
   a use after free under the sanitizers. 2: back-to-back incremental
   cycles with the least work per safe point, so marking interleaves with
   every kind of store and a missing barrier frees a live object. */
static int gcstress;

static int runscript(const char *path, tk_Alloc alloc, void *ud, int report)
{
    size_t len;
    char *src = readfile(path, &len), name[512];
    tk_State *L = tk_newstate(alloc, ud, NULL);
    Script s;
    int status;
    if (L == NULL) {
        free(src);
        return TK_ERRMEM;
    }
    if (gcstress == 1) {
        L->g->gcstress = 1;
        L->g->gcthreshold = 0;
    } else if (gcstress == 2) {
        L->g->gcgoal = 0;
        L->g->gcstepsize = 0;
        L->g->gcstepmul = 100;
        L->g->gcthreshold = 0;
    }
    snprintf(name, sizeof name, "@%s", strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
    s.src = src;
    s.name = name;
    s.len = len;
    s.status = TK_OK;
    status = tki_protect(L, doscript, &s);
    if (status == TK_OK)
        status = s.status;
    if (status != TK_OK && report) {
        fprintf(stderr, "%s: %s\n", path, tk_tostring(L, -1) ? tk_tostring(L, -1) : "(error object)");
        failures++;
    }
    tk_close(L);
    free(src);
    return status;
}

static void runscripts(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int n = 0;
    CHECK(d);
    while ((e = readdir(d)) != NULL) {
        size_t l = strlen(e->d_name);
        char path[1024];
        Heap h = {0, 0};
        if (l < 6 || strcmp(e->d_name + l - 5, ".tork") != 0)
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (!gcstress && optlevel == 1) {
            size_t len;
            char *src = readfile(path, &len);
            roundtrip(src, len, 1);
            roundtrip(src, len, 2);
            free(src);
        }
        runscript(path, test_alloc, &h, 1);
        CHECK(h.live == 0 && h.blocks == 0);
        n++;
    }
    closedir(d);
    printf("  %d conformance scripts at level %d%s\n", n, optlevel, gcstress == 1 ? ", collecting at every safe point" : gcstress == 2 ? ", one collector step at every safe point" : "");
}



/* ---- Out of memory everywhere. ---- */

typedef struct Limited {
    Heap h;
    long left; /* allocations before the first failure */
} Limited;

static void *limited_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    Limited *l = (Limited *)ud;
    if (nsize > osize && l->left-- <= 0)
        return NULL;
    return test_alloc(&l->h, ptr, osize, nsize);
}

/* A script touching calls, closures, tables, errors and strings fails
   cleanly at each allocation in turn. */
static void outofmemory(const char *root)
{
    char path[1024];
    long k;
    snprintf(path, sizeof path, "%s/tests/conformance/functions.tork", root);
    for (k = 0;; k++) {
        Limited l;
        int status;
        memset(&l, 0, sizeof l);
        l.left = k;
        status = runscript(path, limited_alloc, &l, 0);
        CHECK(l.h.live == 0 && l.h.blocks == 0);
        if (status == TK_OK)
            break;
        CHECK(status == TK_ERRMEM || status == TK_ERRRUN || status == TK_ERRSYNTAX);
    }
    printf("  out of memory at each of %ld allocations\n", k);
}

int main(int argc, char **argv)
{
    char path[1024];
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "--dis") == 0) {
        if (argc == 4)
            optlevel = atoi(argv[3]);
        size_t len;
        char *src = readfile(argv[2], &len);
        tk_State *L = tk_newstate(NULL, NULL, NULL);
        listing(L, src, len);
        printf("%s\n", tk_tostring(L, -1));
        tk_close(L);
        free(src);
        return 0;
    }
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "--run") == 0) {
        if (argc == 4)
            optlevel = atoi(argv[3]);
        Heap h = {0, 0};
        runscript(argv[2], test_alloc, &h, 1);
        return failures ? 1 : 0;
    }
    CHECK(argc == 2);
    snprintf(path, sizeof path, "%s/tests/conformance/codegen.cases", argv[1]);
    runcases(path);
    snprintf(path, sizeof path, "%s/tests/conformance", argv[1]);
    runscripts(path);
    gcstress = 1;
    runscripts(path);
    gcstress = 2;
    runscripts(path);
    gcstress = 0;
    optlevel = 2;
    runscripts(path);
    optlevel = 1;
    printf("  %d round trips: every instruction and constant as written\n", roundtrips);
    outofmemory(argv[1]);
    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    return 0;
}
