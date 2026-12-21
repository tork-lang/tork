/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** docs/internals/compiler.md: the compiler front end.
**
**   - tests/conformance/{lexer,parser,resolver}.cases: tricky lexical cases
**     with their token streams, invalid programs with their diagnostics, and
**     resolution cases checked through the resolved-AST dump;
**   - every code sample of docs/docs/language/README.md must lex and parse;
**   - running out of memory at every allocation fails cleanly, without a
**     leak;
**   - a registered module's definition file: generic types with a pack, a
**     native type's ancestry and a keyword export.
**
** A case file holds cases of the form
**
**   === name
**   source lines
**   --- tokens | ast | error | ok
**   expected output (for error: line:col: message)
**
** Usage: front_test <repository root>
*/
#include "util.h"
#include "tkc_ast.h"
#include "tkc_lex.h"
#include "tools/tkt_check.h"

static int failures;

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

/* ---- Token dump: one output line per source line. ---- */

static void putesc(tkc_C *C, const tkc_Name *s)
{
    uint32_t i;
    char tmp[8];
    for (i = 0; i < s->len; i++) {
        unsigned char c = (unsigned char)s->data[i];
        if (c == '"' || c == '\\') {
            tkc_putc(C, '\\');
            tkc_putc(C, (char)c);
        } else if (c == '\n') {
            tkc_putc(C, '\\');
            tkc_putc(C, 'n');
        } else if (c < 32 || c >= 127) {
            snprintf(tmp, sizeof tmp, "\\x%02X", c);
            tkc_putc(C, tmp[0]);
            tkc_putc(C, tmp[1]);
            tkc_putc(C, tmp[2]);
            tkc_putc(C, tmp[3]);
        } else {
            tkc_putc(C, (char)c);
        }
    }
}

static void puts_(tkc_C *C, const char *s)
{
    while (*s)
        tkc_putc(C, *s++);
}

/* Output of `out` is appended to a separate buffer, since the lexer uses
   C->buf for string contents. */
typedef struct Out {
    char *s;
    size_t n, cap;
} Out;

static void oput(Out *o, const char *s, size_t n)
{
    if (o->n + n + 1 > o->cap) {
        o->cap = (o->n + n + 1) * 2;
        o->s = (char *)realloc(o->s, o->cap);
    }
    memcpy(o->s + o->n, s, n);
    o->n += n;
    o->s[o->n] = 0;
}

static void oputs(Out *o, const char *s)
{
    oput(o, s, strlen(s));
}

static void dumptoken(tkc_C *C, Out *o, const tkc_Token *t, int first)
{
    char tmp[64];
    if (!first)
        oputs(o, (t->flags & TKC_TF_NL) ? "\n" : " ");
    C->buflen = 0;
    switch (t->t) {
    case TKC_NAME:
        oputs(o, t->v.s->data);
        return;
    case TKC_NUMBER:
        snprintf(tmp, sizeof tmp, "#%.17g", t->v.n);
        oputs(o, tmp);
        return;
    case TKC_INTEGER:
        snprintf(tmp, sizeof tmp, "#%lldi", (long long)t->v.i);
        oputs(o, tmp);
        return;
    case TKC_DOLLAR:
        snprintf(tmp, sizeof tmp, "$%lld", (long long)t->v.i);
        oputs(o, tmp);
        return;
    case TKC_STRING: case TKC_ISTART: case TKC_IMID: case TKC_IEND:
        puts_(C, t->t == TKC_STRING || t->t == TKC_ISTART ? "\"" : ")");
        putesc(C, t->v.s);
        puts_(C, t->t == TKC_STRING || t->t == TKC_IEND ? "\"" : "(");
        oput(o, C->buf, C->buflen);
        return;
    default:
        oputs(o, tkc_tokname(t->t));
        return;
    }
}

static void lexall(tkc_C *C, const char *src, size_t len, Out *o)
{
    jmp_buf jb;
    tkc_Lex lx;
    volatile int first = 1;
    C->jmp = &jb;
    if (setjmp(jb) == 0) {
        tkc_setup(C);
        tkc_lexinit(&lx, C, src, len);
        while (lx.tok.t != TKC_EOF) {
            dumptoken(C, o, &lx.tok, first);
            first = 0;
            tkc_next(&lx);
        }
    } else {
        char tmp[300];
        snprintf(tmp, sizeof tmp, "%serror %u:%u: %s", first ? "" : "\n", (unsigned)C->errline,
                 (unsigned)C->errcol, C->errmsg);
        oputs(o, tmp);
    }
}

/* ---- Cases. ---- */

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == ' '))
        s[--n] = 0;
}

static void compare(const char *file, const char *name, const char *src, const char *expected,
                    const char *actual)
{
    char *a = (char *)malloc(strlen(actual) + 1), *e = (char *)malloc(strlen(expected) + 1);
    strcpy(a, actual);
    strcpy(e, expected);
    trim(a);
    trim(e);
    if (strcmp(a, e) != 0) {
        fprintf(stderr, "%s: case '%s' failed\n--- source\n%s\n--- expected\n%s\n--- actual\n%s\n\n",
                file, name, src, e, a);
        failures++;
    }
    free(a);
    free(e);
}

static void runcase(const char *file, const char *name, const char *src, const char *mode,
                    const char *expected)
{
    Heap h = {0, 0};
    tkc_C C;
    Out o = {NULL, 0, 0};
    tkc_Func *f;
    int status;
    char tmp[300];
    tkc_init(&C, test_alloc, &h, "case");
    if (strcmp(mode, "tokens") == 0) {
        lexall(&C, src, strlen(src), &o);
    } else {
        status = tkc_front(&C, src, strlen(src), 1, &f);
        if (status != TK_OK) {
            snprintf(tmp, sizeof tmp, "%u:%u: %s", (unsigned)C.errline, (unsigned)C.errcol, C.errmsg);
            oputs(&o, tmp);
        } else if (strcmp(mode, "ast") == 0) {
            tkc_dump(&C, f);
            oput(&o, C.buf, C.buflen);
        } else {
            oputs(&o, "ok");
        }
    }
    if (strcmp(mode, "error") == 0 && strncmp(o.s ? o.s : "", "ok", 2) == 0)
        oputs(&o, " (expected an error)");
    compare(file, name, src, expected, o.s ? o.s : "");
    tkc_release(&C);
    CHECK(h.live == 0 && h.blocks == 0);
    free(o.s);
}

static void runfile(const char *root, const char *rel)
{
    char path[1024], *text, *p;
    size_t len;
    int n = 0;
    snprintf(path, sizeof path, "%s/%s", root, rel);
    text = readfile(path, &len);
    p = strstr(text, "=== ");
    while (p) {
        char *name = p + 4, *src, *sep, *mode, *exp, *next;
        char *nl = strchr(name, '\n');
        CHECK(nl != NULL);
        *nl = 0;
        src = nl + 1;
        sep = strstr(src, "\n--- ");
        if (sep == NULL && strncmp(src, "--- ", 4) == 0)
            sep = src - 1;
        CHECK(sep != NULL);
        *sep = 0;
        mode = sep + 5;
        nl = strchr(mode, '\n');
        CHECK(nl != NULL);
        *nl = 0;
        exp = nl + 1;
        next = strstr(exp, "\n=== ");
        if (next) {
            *next = 0;
            next++;
        }
        runcase(rel, name, src, mode, exp);
        n++;
        p = next;
    }
    CHECK(n > 0);
    free(text);
}

/* ---- Every sample of docs/language/ lexes and parses (docs/internals/compiler.md). The
   `{ ... }` placeholders of the documents are written `{ }` here. ---- */

static const char *const pages[] = {"lexical", "variables", "functions", "control-flow", "types", "values",
                                    "errors", "concurrency", "modules", "type-annotations", "grammar", "README"};

static void samples(const char *root)
{
    char path[1024], *text, *p;
    size_t len, k;
    int n = 0;
    for (k = 0; k < sizeof pages / sizeof pages[0]; k++) {
        snprintf(path, sizeof path, "%s/docs/language/%s.md", root, pages[k]);
        text = readfile(path, &len);
        for (p = strstr(text, "```swift\n"); p; p = strstr(p, "```swift\n")) {
            char *src = p + 9, *end = strstr(src, "```"), *q;
            Heap h = {0, 0};
            tkc_C C;
            tkc_Func *f;
            CHECK(end != NULL);
            *end = 0;
            while ((q = strstr(src, "{ ... }")) != NULL)
                memcpy(q, "{     }", 7);
            {
                /* docs/internals/compiler.md: every sample tokenizes, checked on its own. */
                Out o = {NULL, 0, 0};
                tkc_init(&C, test_alloc, &h, path);
                lexall(&C, src, strlen(src), &o);
                if (C.status != TK_OK) {
                    fprintf(stderr, "%s sample %d does not tokenize: %s\n", path, n + 1, C.errmsg);
                    failures++;
                }
                tkc_release(&C);
                CHECK(h.live == 0 && h.blocks == 0);
                free(o.s);
            }
            tkc_init(&C, test_alloc, &h, path);
            if (tkc_front(&C, src, strlen(src), 0, &f) != TK_OK) {
                fprintf(stderr, "%s sample %d: %u:%u: %s\n%s\n", path, n + 1, (unsigned)C.errline,
                        (unsigned)C.errcol, C.errmsg, src);
                failures++;
            }
            tkc_release(&C);
            CHECK(h.live == 0 && h.blocks == 0);
            n++;
            p = end + 3;
        }
        free(text);
    }
    CHECK(n >= 25);
}

/* ---- Out of memory at every allocation. ---- */

typedef struct Limited {
    Heap h;
    long left;
} Limited;

static void *limited_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    Limited *l = (Limited *)ud;
    if (nsize > osize && l->left-- <= 0)
        return NULL;
    return test_alloc(&l->h, ptr, osize, nsize);
}

static void oom(void)
{
    static const char src[] =
        "import Module.selected\nlet value = selected\n"
        "typealias Handler<T> = (T) async throws -> T\n"
        "func forward(_ x: Double) throws -> Double { return x }\n"
        "class Vec2 { var x = 0.0\n var y = 0.0\n func len() -> Double { Math.sqrt(x * x + y * y) } }\n"
        "class A { var hp = 1.0\n init(hp: Double) { self.hp = hp } }\n"
        "func f(_ a: Double, ...) { let s = \"v: \\(a) \\(select(\"#\", ...))\"\n print(s) }\n"
        "let t = [x: 1, y: [1, 2, 3], z: { $0 * 2 }]\n"
        "for i in 0..<10 { switch i { case 1...3: f(i); default: break } }\n";
    long n;
    int done = 0;
    for (n = 0; !done; n++) {
        Limited l;
        tkc_C C;
        tkc_Func *f;
        int status;
        l.h.live = l.h.blocks = 0;
        l.left = n;
        tkc_init(&C, limited_alloc, &l, "oom");
        status = tkc_front(&C, src, sizeof src - 1, 1, &f);
        CHECK(status == TK_OK || status == TK_ERRMEM);
        done = status == TK_OK;
        tkc_release(&C);
        CHECK(l.h.live == 0 && l.h.blocks == 0);
    }
    CHECK(n > 3);
}

/* Deep nesting is an error, never a C stack overflow. */
static void nesting(void)
{
    static char src[8000];
    int depth, i;
    for (depth = 900; depth <= 2000; depth += 1100) {
        Heap h = {0, 0};
        tkc_C C;
        tkc_Func *f;
        int n = 0, status;
        memcpy(src, "let a = ", 8);
        n = 8;
        for (i = 0; i < depth; i++)
            src[n++] = '(';
        src[n++] = '1';
        for (i = 0; i < depth; i++)
            src[n++] = ')';
        src[n] = 0;
        tkc_init(&C, test_alloc, &h, "deep");
        status = tkc_front(&C, src, (size_t)n, 1, &f);
        CHECK(depth < 1000 ? status == TK_OK
                           : status == TK_ERRSYNTAX && strcmp(C.errmsg, "code is nested too deeply") == 0);
        tkc_release(&C);
        CHECK(h.live == 0 && h.blocks == 0);
    }
    /* So is a long chain of a left-associative operator, of calls or of
       fields: a loop in the parser, but a deep tree for code generation. At
       least the length compiles (990 terms of `and`, calls or fields; a
       field chain builds in one register). */
    for (depth = 990; depth <= 30000; depth += 29010) {
        static const char *const head[] = {"var x = 1\nx = x", "func f(_ a: Any) { return f }\nlet y = f",
                                           "let t: Any = [:]\nlet y = t"};
        static const char *const link[] = {" && x", "(1)", ".a"};
        int kind;
        for (kind = 0; kind < 3; kind++) {
            size_t hl = strlen(head[kind]), ll = strlen(link[kind]), size;
            char *chain = (char *)malloc(hl + ll * (size_t)depth), *bc;
            int n = (int)hl;
            memcpy(chain, head[kind], hl);
            for (i = 1; i < depth; i++) {
                memcpy(chain + n, link[kind], ll);
                n += (int)ll;
            }
            bc = tkc_compile(chain, (size_t)n, "=chain", NULL, &size);
            CHECK(bc && (depth < 1000 ? bc[0] != 0 : bc[0] == 0 && strstr(bc + 1, "code is nested too deeply") != NULL));
            tkc_free(bc);
            free(chain);
        }
    }
}

/* Selective imports must erase to the qualified program, including
   captures and plain-versus-method calls, at every optimization level. */
static void selective_imports(void)
{
    static const char *const sources[][2] = {
        {"import Module\nfunc f() { return Module.JSON.decode(Module.text()) }\nreturn f\n",
         "import Module.JSON; import Module.text\nfunc f() { return JSON.decode(text()) }\nreturn f\n"},
        {"import Module\nreturn Module.JSON\n",
         "import Module.JSON; import Module\nreturn Module.JSON\n"},
        {"import Module\nreturn Module.JSON\n",
         "import Module; import Module.JSON\nreturn JSON\n"},
        {"import Module\nfunc f(_ x: Module.Double) { return x }\nreturn f\n",
         "import Module.Double\nfunc f(_ x: Double) { return x }\nreturn f\n"},
        {"import Module.JSON; import Module.text\nfunc f() { return JSON.decode(text()) }\nreturn f\n",
         "import Module.{JSON, text}\nfunc f() { return JSON.decode(text()) }\nreturn f\n"},
        {"import Module\nimport Module.JSON\nimport Module.Double\n\nfunc f(_ x: Double) { return JSON(x) }\nreturn [f, Module]\n",
         "import Module; import Module.{\n    JSON,\n    Double,\n}\nfunc f(_ x: Double) { return JSON(x) }\nreturn [f, Module]\n"},
        {"let source = [value: 1]\nfunc f() { let value = 2; return value }\nreturn f\n",
         "let source = [value: 1]\nfunc f() { let value: typeof(source.value) = 2; return value }\nreturn f\n"},
        {"func f(_ x: Module.Double) { return x }\nreturn f\n",
         "func f(_ x: Double) { return x }\nreturn f\n"}
    };
    static const char *const selections[] = {"Module.Double", NULL};
    size_t i;
    int level;
    for (i = 0; i < sizeof sources / sizeof sources[0]; i++) {
        for (level = 0; level <= 2; level++) {
            tkc_Options opt;
            size_t na, nb;
            char *a, *b;
            memset(&opt, 0, sizeof opt);
            opt.optimize = level;
            if (i == sizeof sources / sizeof sources[0] - 1) {
                opt.repl = 1;
                opt.plainnames = selections;
            }
            a = tkc_compile(sources[i][0], strlen(sources[i][0]), "=imports", &opt, &na);
            b = tkc_compile(sources[i][1], strlen(sources[i][1]), "=imports", &opt, &nb);
            CHECK(a && b && na == nb && memcmp(a, b, na) == 0);
            tkc_free(a);
            tkc_free(b);
        }
    }
}

/* Tooling identities and transactional edits share one resolved front end. */
typedef struct AnalysisProbe {
    const char *dep;
    const char *definitions;
    const char *module;         /* the source of the registered module "Module", or NULL */
    const char *lastchunk;
    unsigned ids[128];
    uint32_t starts[128], ends[128];
    unsigned count, cancel;
} AnalysisProbe;

static void analysisreport(void *ud, const tkt_Diagnostic *d)
{
    AnalysisProbe *p = (AnalysisProbe *)ud;
    const tkt_DiagnosticRule *r = tkt_diagnosticrule(d->id);
    CHECK(r && r->state == TKT_ACTIVE);
    CHECK(d->end >= d->start);
    CHECK(p->count < 128);
    p->lastchunk = d->chunk;
    p->ids[p->count] = d->id;
    p->starts[p->count] = d->start;
    p->ends[p->count++] = d->end;
}

static int analysisload(void *ud, const char *from, const char *path, char **src, size_t *len, char **chunk)
{
    AnalysisProbe *p = (AnalysisProbe *)ud;
    const char *body = strcmp(path, "a") == 0 ? "import \"b\" as B\npublic let n = B.n\n" : p->dep;
    (void)from;
    *chunk = (char *)malloc(3);
    strcpy(*chunk, strcmp(path, "a") == 0 ? "@a" : "@b");
    if (src) {
        *len = strlen(body);
        *src = (char *)malloc(*len + 1);
        memcpy(*src, body, *len + 1);
    }
    return 1;
}

static int analysismodule(void *ud, const char *from, const char *name, tkt_ModuleSrc *out)
{
    AnalysisProbe *p = (AnalysisProbe *)ud;
    static const char *const names[] = {"Module"};
    (void)from;
    memset(out, 0, sizeof *out);
    if (p->module && strcmp(name, "Module") == 0) {
        out->files = &p->module;
        out->names = names;
        out->nfiles = 1;
        return 1;
    }
    if (*name) return 0;
    out->types = p->definitions;
    return out->types != NULL;
}

static int analysiscancel(void *ud)
{
    AnalysisProbe *p = (AnalysisProbe *)ud;
    return p->cancel && --p->cancel == 0;
}

static void analysiswrite(void *ud, const char *s, size_t n) { oput((Out *)ud, s, n); }

typedef struct SourceProbe { unsigned count, main, dep; } SourceProbe;
static void analysissource(void *ud, const char *chunk, const char *src, size_t len)
{
    SourceProbe *p = (SourceProbe *)ud;
    CHECK(strlen(src) == len);
    p->count++;
    p->main += strcmp(chunk, "@main") == 0;
    p->dep += strcmp(chunk, "@b") == 0;
}

static void analysis(void)
{
    static const char initial[] = "import \"b\" as B\nlet n: Double = B.n\n";
    static const char invalid[] = "let icon = \"\xf0\x9f\x98\x80\"; let bad: Double = \"x\"\n";
    static const char typed[] = "type func Same(_ t: Type) -> Type { return t }\nlet n: Same<Double> = 1\n";
    static const char spinning[] = "type func Spin(_ t: Type) -> Type { while true {}\nreturn t }\nlet n: Spin<Double> = 1\n";
    AnalysisProbe p;
    tkt_CheckHost host;
    K *k;
    size_t i, j, originalbytes;
    tkt_Limits limits;
    const tkt_DiagnosticRule *r, *s;
    Out output = {0};
    tkt_Diagnostic d;
    memset(&p, 0, sizeof p);
    memset(&host, 0, sizeof host);
    host.load = analysisload;
    host.module = analysismodule;
    host.diagnostic = analysisreport;
    host.ud = &p;
    host.record = 1;
    p.dep = "public let n = 1\n";
    p.definitions = "let supplied: Double\n";
    for (i = 0; (r = tkt_diagnosticentry(i)) != NULL; i++) {
        CHECK(tkt_diagnosticrule(r->id) == r);
        for (j = 0; j < i; j++) { s = tkt_diagnosticentry(j); CHECK(s->id != r->id && strcmp(s->code, r->code)); }
        if (r->rule >= 0) CHECK(tkt_rule(r->code) == r->rule && tkt_rule(r->context) == r->rule);
    }
    CHECK(tkt_rule("W1001") == TKT_UNUSEDRESULT && tkt_rule("W1025") == TKT_DUPLICATESWITCHCASE);
    CHECK(tkt_rule("E1165") == -1);
    CHECK(strcmp(tkt_diagnosticrule(E1002)->context, "TypeError") == 0);
    CHECK(strcmp(tkt_diagnosticrule(E1067)->context, "SyntaxError") == 0);
    CHECK(strcmp(tkt_diagnosticrule(W1008)->context, "UnusedImport") == 0);
    /* The selections of one module are looked up once per module, not once
       per selected name (docs/language/modules.md#selective-imports): many
       selections cost the checker what the qualified program costs. */
    {
        static char grouped[8192], qualified[8192], module[4096];
        size_t g = 0, q = 0, m, n, f;
        K *gk, *qk;
        tkt_Usage gu, qu;
        g += (size_t)snprintf(grouped + g, sizeof grouped - g, "import Other\nimport Module.{");
        q += (size_t)snprintf(qualified + q, sizeof qualified - q, "import Other\nimport Module\n");
        for (n = 0; n < 40; n++)
            g += (size_t)snprintf(grouped + g, sizeof grouped - g, "%sa%u", n ? ", " : " ", (unsigned)n);
        g += (size_t)snprintf(grouped + g, sizeof grouped - g, " }\n");
        /* Calls through an earlier import, at top level and captured. */
        g += (size_t)snprintf(grouped + g, sizeof grouped - g, "func f() { Other.g();");
        q += (size_t)snprintf(qualified + q, sizeof qualified - q, "func f() { Other.g();");
        for (n = 0; n < 40; n++) {
            g += (size_t)snprintf(grouped + g, sizeof grouped - g, " a%u([x: 0]);", (unsigned)n);
            q += (size_t)snprintf(qualified + q, sizeof qualified - q, " Module.a%u([x: 0]);", (unsigned)n);
        }
        g += (size_t)snprintf(grouped + g, sizeof grouped - g, " }\n");
        q += (size_t)snprintf(qualified + q, sizeof qualified - q, " }\n");
        for (f = 0; f < 160; f++) {
            g += (size_t)snprintf(grouped + g, sizeof grouped - g, "Other.g()\n");
            q += (size_t)snprintf(qualified + q, sizeof qualified - q, "Other.g()\n");
        }
        m = (size_t)snprintf(module, sizeof module, "let M = ...\n");
        for (n = 0; n < 40; n++)
            m += (size_t)snprintf(module + m, sizeof module - m, "func M.a%u(_ t: Any) { t.x = %u }\n", (unsigned)n, (unsigned)n);
        p.module = module;
        gk = tkt_checker(&host);
        qk = tkt_checker(&host);
        CHECK(gk && qk && tkt_check(gk, grouped, g, "@grouped") >= 0 && tkt_check(qk, qualified, q, "@qualified") >= 0);
        tkt_usage(gk, &gu);
        tkt_usage(qk, &qu);
        CHECK(gu.dependencies <= qu.dependencies + 2 * 40);
        tkt_checkerfree(gk);
        tkt_checkerfree(qk);
        p.module = NULL;
    }
    k = tkt_checker(&host);
    CHECK(k && tkt_check(k, initial, sizeof initial - 1, "@main") == 0);
    originalbytes = tkt_checkerbytes(k);
    /* Generic calls must substitute a recursive callback record without
       expanding its cycle or erasing an unrelated inferred result. */
    {
        static const char good[] =
            "typealias Node = { value: Double, next: Node?, visit: (Node) -> Double }\n"
            "func route<T>(_ node: Node, _ context: T) -> T { return context }\n"
            "func inspect(_ node: Node) -> String { return route(node, \"ready\") }\n";
        static const char bad[] =
            "typealias Node = { value: Double, next: Node?, visit: (Node) -> Double }\n"
            "func route<T>(_ node: Node, _ context: T) -> T { return context }\n"
            "func inspect(_ node: Node) -> Double { return route(node, \"ready\") }\n";
        K *query = tkt_checker(&host);
        p.count = 0;
        CHECK(query && tkt_check(query, good, sizeof good - 1, "@recursive-substitution") == 0);
        CHECK(tkt_operationerror(query) == TKT_OP_OK && p.count == 0);
        CHECK(tkt_recheck(query, bad, sizeof bad - 1, "@recursive-substitution") == 1);
        CHECK(p.count == 1 && p.ids[0] == E1002);
        p.count = 0;
        CHECK(tkt_recheck(query, good, sizeof good - 1, "@recursive-substitution") == 0 && p.count == 0);
        tkt_checkerfree(query);
    }
    /* Erased typeof expressions still use lexical values: shadowed locals,
       parameters, captures and callback types must not silently become Any.
       Editor recording is optional and repeated edits must retain the result. */
    {
        static const char good[] =
            "type func First(_ f: Type) -> Type { return f.parameters().head[1] }\n"
            "func check(_ parameter: String) {\n"
            " let value: Double = 2\n"
            " if true { let value: Bool = true; let shadow: typeof(value) = false }\n"
            " let outer: typeof(value) = 3\n"
            " typealias Local = typeof(value)\n"
            " let alias: Local = 3\n"
            " let text: typeof(parameter) = \"ok\"\n"
            " let record = [amount: 1]\n"
            " let field: typeof(record.amount) = 2\n"
            " typealias Payload = { amount: Double }\n"
            " let callback = { (_ message: Payload) in }\n"
            " let payload: First<typeof(callback)> = [amount: 2]\n"
            " let cast = (nil as Unknown) as First<typeof(callback)>\n"
            " let castAmount: Double = cast.amount\n"
            " typealias Node = { amount: Double, child: Node? }\n"
            " let recursive: Node = [amount: 1, child: [amount: 2, child: nil]]\n"
            " func nested() { let captured: typeof(value) = 4 }\n"
            "}\n"
            "let guardValue: Double = 1\n"
            "func scopes(_ optional: String?) {\n"
            " let value: Double = 1\n"
            " if let value = optional { let inside: typeof(value) = \"ok\" }\n"
            " else { let outside: typeof(value) = 2 }\n"
            " let after: typeof(value) = 2\n"
            " while let value = optional { let inside: typeof(value) = \"ok\"; break }\n"
            " let afterLoop: typeof(value) = 2\n"
            " guard let guardValue = optional else { let outside: typeof(guardValue) = 2; return }\n"
            " let afterGuard: typeof(guardValue) = \"ok\"\n"
            "}\n"
            "func echo(_ first: Double, _ second: typeof(first)) -> typeof(first) { first + second }\n"
            "let returned: Double = echo(1, 2)\n";
        static const char bad[] =
            "type func First(_ f: Type) -> Type { return f.parameters().head[1] }\n"
            "func check(_ parameter: String) {\n"
            " let value: Double = 2\n"
            " if true { let value: Bool = true; let shadow: typeof(value) = 0 }\n"
            " let outer: typeof(value) = \"bad\"\n"
            " typealias Local = typeof(value)\n"
            " let alias: Local = \"bad\"\n"
            " let text: typeof(parameter) = 1\n"
            " let record = [amount: 1]\n"
            " let field: typeof(record.amount) = \"bad\"\n"
            " typealias Payload = { amount: Double }\n"
            " let callback = { (_ message: Payload) in }\n"
            " let payload: First<typeof(callback)> = [amount: \"bad\"]\n"
            " let cast = (nil as Unknown) as First<typeof(callback)>\n"
            " let castAmount: String = cast.amount\n"
            " typealias Node = { amount: Double, child: Node? }\n"
            " let recursive: Node = [amount: 1, child: [amount: \"bad\", child: nil]]\n"
            " func nested() { let captured: typeof(value) = \"bad\" }\n"
            "}\n"
            "func echo(_ first: Double, _ second: typeof(first)) -> typeof(first) { first + second }\n"
            "let wrongReturn: String = echo(1, 2)\n"
            "let wrongArgument = echo(1, \"bad\")\n";
        int record;
        for (record = 0; record <= 1; record++) {
            K *query;
            host.record = record;
            p.count = 0;
            query = tkt_checker(&host);
            CHECK(query && tkt_check(query, good, sizeof good - 1, "@typeof") == 0);
            CHECK(p.count == 0);
            CHECK(tkt_recheck(query, bad, sizeof bad - 1, "@typeof") == 11);
            CHECK(p.count == 11);
            for (i = 0; i < p.count; i++) CHECK(p.ids[i] == E1002);
            p.count = 0;
            CHECK(tkt_recheck(query, good, sizeof good - 1, "@typeof") == 0 && p.count == 0);
            /* An unproductive alias cycle cannot overflow C recursion or publish
               a partial edit; this same checker remains usable afterwards. */
            {
                static const char cycle[] =
                    "typealias Left = Right & { amount: Double }\n"
                    "typealias Right = Left & { label: String }\n"
                    "let left: Left = [amount: 1, label: \"ok\"]\n";
                CHECK(tkt_recheck(query, cycle, sizeof cycle - 1, "@typeof") == -1);
                CHECK(tkt_operationerror(query) == TKT_OP_TYPES && p.count == 0);
                CHECK(tkt_recheck(query, good, sizeof good - 1, "@typeof") == 0 && p.count == 0);
            }
            tkt_checkerfree(query);
        }
        host.record = 1;
    }
    /* Type equality preserves complete signatures and read/write structure.
       Mutual subtyping used to merge these distinct callback contracts. Copies
       and reordered recursive aliases still compare by structure. */
    {
        static const char equality[] =
            "type func Equal(_ a: Type, _ b: Type) -> Type {\n"
            " assert(types.copy(a) == a)\n"
            " return types.singleton(a == b)\n"
            "}\n"
            "typealias First = {let amount: Double, let child: First?}\n"
            "typealias Second = {let child: Second?, let amount: Double}\n"
            "typealias Different = {let child: Different?, let amount: Any}\n"
            "let recursive: Equal<First, Second> = true\n"
            "let recursiveAny: Equal<First, Different> = false\n"
            "let any: Equal<Any, Double> = false\n"
            "let unknown: Equal<Unknown, Double> = false\n"
            "let nested: Equal<{let item: {let amount: Any}}, {let item: {let amount: Double}}> = false\n"
            "let readonly: Equal<{let value: Double}, {var value: Double}> = false\n"
            "let fields: Equal<{let x: Double, var y: String}, {var y: String, let x: Double}> = true\n"
            "let indexer: Equal<[String: Any], [String: Double]> = false\n"
            "let arity: Equal<(Double) -> (), (Double, Double?) -> ()> = false\n"
            "let results: Equal<() -> Double, () -> (Double, Double?)> = false\n"
            "let argumentTail: Equal<(Double...) -> (), (String...) -> ()> = false\n"
            "let resultTail: Equal<() -> (Double...), () -> (Double)> = false\n"
            "let effects: Equal<() -> (), () async -> ()> = false\n"
            "func unlabeled(_ value: Double) {}\n"
            "func labeled(value: Double) {}\n"
            "let labels: Equal<typeof(unlabeled), typeof(labeled)> = false\n"
            "func required(_ value: Double) {}\n"
            "func defaulted(_ value: Double = 0) {}\n"
            "let defaults: Equal<typeof(required), typeof(defaulted)> = false\n"
            "@discardableResult func discardable() -> Double { return 1 }\n"
            "func ordinary() -> Double { return 1 }\n"
            "let permission: Equal<typeof(discardable), typeof(ordinary)> = false\n"
            "let union: Equal<Double | String | Bool, Bool | Double | String> = true\n"
            "let intersection: Equal<{let x: Double} & {let y: String}, {let y: String} & {let x: Double}> = true\n"
            "typealias GenericA = <T>(T) -> T\n"
            "typealias GenericB = <T>(T) -> T\n"
            "let genericCopy: Equal<GenericA, GenericA> = true\n"
            "let genericIdentity: Equal<GenericA, GenericB> = false\n"
            "protocol SameName {let value: Double}\n"
            "import \"b\" as Other\n"
            "let nominal: Equal<SameName, Other.SameName> = false\n";
        static const char cycle[] =
            "type func Equal(_ a: Type, _ b: Type) -> Type { return types.singleton(a == b) }\n"
            "typealias Left = Right & {let amount: Double}\n"
            "typealias Right = Left & {let label: String}\n"
            "let result: Equal<Left, Right> = false\n";
        const char *saved = p.dep;
        K *query;
        p.dep = "public protocol SameName {let value: Double}\n";
        p.count = 0;
        query = tkt_checker(&host);
        CHECK(query && tkt_check(query, equality, sizeof equality - 1, "@equality") == 0 && p.count == 0);
        CHECK(tkt_recheck(query, cycle, sizeof cycle - 1, "@equality") == -1);
        CHECK(tkt_operationerror(query) == TKT_OP_TYPES && p.count == 0);
        CHECK(tkt_recheck(query, equality, sizeof equality - 1, "@equality") == 0 && p.count == 0);
        tkt_checkerfree(query);
        p.dep = saved;
    }
    /* Public instance enumeration follows lookup through protocol diamonds and
       cycles, retaining the winning override's complete type and access policy. */
    {
        static const char inherited[] =
            "type func Inspect(_ value: Type, _ expected: Type) -> Type {\n"
            " let fields = value.properties()\n"
            " var count = 0\n"
            " var wanted = 0\n"
            " for (_, _) in pairs(fields) { count += 1 }\n"
            " for (name, policy) in pairs(expected.properties()) {\n"
            "  wanted += 1\n"
            "  let found = fields[name]\n"
            "  assert(found != nil)\n"
            "  assert((found.read == nil) == (policy.read == nil))\n"
            "  assert((found.write == nil) == (policy.write == nil))\n"
            "  if found.read != nil { assert(found.read == value.readProperty(name)) }\n"
            "  if found.write != nil { assert(found.write == value.writeProperty(name)) }\n"
            " }\n"
            " assert(count == wanted)\n"
            " return types.nil\n"
            "}\n"
            "protocol Root {let root: Double; var state: Double; func visit(_ value: Double) -> Double}\n"
            "protocol Left: Root {let left: Bool}\n"
            "protocol Right: Root {let right: String}\n"
            "protocol Leaf: Left, Right {let leaf: Int}\n"
            "let diamond: Inspect<Leaf, {let root: Unknown, var state: Unknown, var visit: Unknown, let left: Unknown, let right: Unknown, let leaf: Unknown}> = nil\n"
            "protocol First: Second {let first: Double}\n"
            "protocol Second: First {let second: String}\n"
            "let cyclic: Inspect<First, {let first: Unknown, let second: Unknown}> = nil\n"
            "class Parent {var amount: Double = 1; func value() -> Double { return amount }}\n"
            "class Child: Parent {override func value() -> Double { return amount + 1 }}\n"
            "let childProperties: Inspect<Child, {var amount: Unknown, var value: Unknown}> = nil\n";
        static const char wrong[] =
            "type func Missing(_ value: Type) -> Type {\n"
            " assert(value.properties().absent != nil)\n"
            " return types.nil\n"
            "}\n"
            "protocol Parent {let amount: Double}\n"
            "protocol Child: Parent {}\n"
            "let wrong: Missing<Child> = nil\n";
        K *query;
        p.count = 0;
        query = tkt_checker(&host);
        CHECK(query && tkt_check(query, inherited, sizeof inherited - 1, "@properties") == 0 && p.count == 0);
        p.count = 0;
        CHECK(tkt_recheck(query, wrong, sizeof wrong - 1, "@properties") == 1 && p.count == 1 && p.ids[0] == E1049);
        p.count = 0;
        CHECK(tkt_recheck(query, inherited, sizeof inherited - 1, "@properties") == 0 && p.count == 0);
        tkt_checkerfree(query);
    }
    /* A module owns its interface across importer edits. Replacing the module
       repeatedly must preserve both importers' errors and reclaim retired types. */
    {
        static const char importer[] = "import \"b\" as B\nfunc use(_ b: B) -> Double { b.value() }\n";
        const char *saved = p.dep;
        K *session;
        size_t warmbytes;
        p.dep = "public func value() -> Double { 1 }\n";
        session = tkt_checker(&host);
        CHECK(session && tkt_check(session, importer, strlen(importer), "@first") == 0);
        CHECK(tkt_check(session, importer, strlen(importer), "@second") == 0);
        for (i = 0; i < 3; i++)
            CHECK(tkt_recheck(session, importer, strlen(importer), "@first") == 0);
        warmbytes = tkt_checkerbytes(session);
        for (i = 0; i < 40; i++) {
            p.dep = i % 2 ? "public func value() -> Double { 1 }\n" : "public func value() -> String { \"bad\" }\n";
            CHECK(tkt_recheck(session, p.dep, strlen(p.dep), "@b") == 0);
            p.count = 0;
            CHECK(tkt_diagnostics(session, "@first", analysisreport, &p) >= 0);
            CHECK(p.count == (i % 2 ? 0u : 1u));
            p.count = 0;
            CHECK(tkt_diagnostics(session, "@second", analysisreport, &p) >= 0);
            CHECK(p.count == (i % 2 ? 0u : 1u));
        }
        CHECK(tkt_checkerbytes(session) < warmbytes * 2);
        tkt_checkerfree(session);
        p.dep = saved;
        p.count = 0;
    }
    /* Erased effects survive declarations, generic callable substitution,
       imports, closure inference and both protocol spellings. Prefix effects
       must survive static/operator modifiers without leaking into a later sync
       member; their sync assignments report E1161/E1162. */
    {
        const char *saved = p.dep;
        static const char effects[] =
            "import \"b\" as B\n"
            "typealias Handler<T> = (T) async throws -> T\n"
            "let handler: Handler<Double> = B.forward\n"
            "let closure = { (x: Double) throws -> Double in return x }\n"
            "let erased: (Double) -> Double = closure\n"
            "protocol AsyncReader {\n"
            " async func leading(_ x: Double) -> Double\n"
            " func trailing(_ x: Double) async -> Double\n"
            " async static func first(_ x: Double) -> Double\n"
            " static async func second(_ x: Double) -> Double\n"
            " async static prefix func -(_ x: AsyncReader) -> AsyncReader\n"
            " func sync(_ x: Double) -> Double\n"
            "}\n"
            "let reader = (nil as Unknown) as AsyncReader\n"
            "let leading = reader.leading\nlet trailing = reader.trailing\n"
            "let synchronous = reader.sync\n"
            "let erasedAsync: (AsyncReader, Double) -> Double = leading\n";
        K *effectschecker;
        File *f;
        uint32_t ri;
        int imported = 0, generic = 0, closure = 0, protocol = 0, methods = 0;
        p.dep = "public func forward(_ x: Double) async throws -> Double { return x }\n";
        effectschecker = tkt_checker(&host);
        p.count = 0;
        CHECK(tkt_check(effectschecker, effects, sizeof effects - 1, "@effects") == 2);
        CHECK(p.count == 2 && p.ids[0] == E1162 && p.ids[1] == E1161);
        for (f = effectschecker->files; f; f = f->next) {
            if (!strcmp(f->chunk, "@b")) {
                const tkc_EList *body = (const tkc_EList *)f->S.main->body;
                const tkc_SFunc *decl = (const tkc_SFunc *)body->items[0];
                Fn *fn = (Fn *)pget(&effectschecker->fns, decl->f);
                CHECK((decl->f->flags & TKC_FF_THROWS) && fn && fn->throws && fn->async);
                imported = 1;
            }
            if (strcmp(f->chunk, "@effects")) continue;
            {
                const tkc_EList *body = (const tkc_EList *)f->S.main->body;
                uint32_t bi, mi;
                for (bi = 0; bi < body->n; bi++) {
                    const tkc_Node *node = body->items[bi];
                    const tkc_SType *decl;
                    if (node->kind != TKC_STYPE) continue;
                    decl = (const tkc_SType *)node;
                    if (strcmp(decl->name->data, "AsyncReader")) continue;
                    for (mi = 0; mi < decl->nmem; mi++) {
                        const tkc_Member *member = &decl->mems[mi];
                        CHECK(((member->f->flags & TKC_FF_ASYNC) != 0) == (strcmp(member->name->data, "sync") != 0));
                        CHECK(((member->f->flags & TKC_FF_STATIC) != 0) == ((member->flags & TKC_MF_STATIC) != 0));
                    }
                    protocol = 1;
                }
            }
            for (ri = 0; ri < f->nref; ri++) {
                Ref *ref = &f->refs[ri];
                Ty *t = ref->t;
                if (!t || t->k != K_FUNC) continue;
                if (ref->pos == (uint32_t)(strstr(effects, "handler:") - effects)) {
                    CHECK(t->u.fn->throws && t->u.fn->async);
                    CHECK(t->u.fn->par.v[0] == TY_NUMBER && t->u.fn->ret.v[0] == TY_NUMBER);
                    generic = 1;
                }
                if (ref->pos == (uint32_t)(strstr(effects, "closure =") - effects)) {
                    CHECK(t->u.fn->throws && !t->u.fn->async);
                    closure = 1;
                }
                if (ref->pos == (uint32_t)(strstr(effects, "leading =") - effects) ||
                    ref->pos == (uint32_t)(strstr(effects, "trailing =") - effects)) {
                    CHECK(t->u.fn->async && t->u.fn->method && t->u.fn->par.n == 2);
                    methods++;
                }
                if (ref->pos == (uint32_t)(strstr(effects, "synchronous =") - effects))
                    CHECK(!t->u.fn->async && t->u.fn->method);
            }
        }
        CHECK(imported && generic && closure && protocol && methods == 2);
        tkt_checkerfree(effectschecker);
        p.dep = saved;
        p.count = 0;
    }
    /* Calls invalidate overlapping stored fields, with source-write evidence;
       disjoint writes and unexecuted closures preserve the guarded field. */
    {
        static const char mutations[] =
            "class Link { var socket: String?; var timeout: Double = 0 }\n"
            "func use(_ s: String) {}\n"
            "func clear(_ b: Link) { b.socket = nil }\n"
            "func tune(_ b: Link) { b.timeout = 30 }\n"
            "func fail(_ b: Link) throws { b.socket = nil; throw \"failed\" }\n"
            "func bridge(_ b: Link) { clear(b) }\n"
            "func local() { let b = Link(); if b.socket != nil { clear(b); use(b.socket) } }\n"
            "func good(_ b: Link) { if b.socket != nil { tune(b); use(b.socket) } }\n"
            "func bad(_ b: Link) { if b.socket != nil { bridge(b); use(b.socket) } }\n"
            "func closure(_ b: Link) { if b.socket != nil { let f = { clear(b) }; use(b.socket) } }\n"
            "func branch(_ b: Link, _ flag: Bool) { if b.socket != nil { if flag { clear(b) } else { use(b.socket) }; use(b.socket) } }\n"
            "func exits(_ b: Link, _ flag: Bool) { if b.socket != nil { if flag { clear(b); return }; use(b.socket) } }\n"
            "func guarded(_ b: Link, _ flag: Bool) { if b.socket != nil { guard flag else { clear(b); return }; use(b.socket) } }\n"
            "func promoted(_ b: Link) { if b.socket == nil { return } else { tune(b) }; use(b.socket) }\n"
            "func dead(_ b: Link, _ flag: Bool) { if b.socket != nil { if flag { return; clear(b) }; use(b.socket) } }\n"
            "func caught(_ b: Link) { if b.socket != nil { do { try fail(b) } catch { use(b.socket) } } }\n"
            "func thrown(_ b: Link, _ flag: Bool) { if b.socket != nil { do { if flag { clear(b); throw \"failed\" } } catch { use(b.socket) } } }\n";
        K *mk = tkt_checker(&host);
        File *mf;
        unsigned errors = 0;
        CHECK(mk && tkt_check(mk, mutations, sizeof mutations - 1, "@mutations") == 5);
        for (mf = mk->files; mf && strcmp(mf->chunk, "@mutations"); mf = mf->next) {}
        CHECK(mf);
        for (i = 0; i < mf->nerr; i++) {
            Err *e = &mf->errs[i];
            if (e->severity != TKT_ERROR) continue;
            CHECK(e->code == E1001 && e->nrelated == 1);
            CHECK(e->related[0].start == (uint32_t)(strstr(mutations, "b.socket = nil") - mutations) ||
                  e->related[0].start == (uint32_t)(strstr(mutations, "b.socket = nil; throw") - mutations));
            errors++;
        }
        CHECK(errors == 5);
        {
            char edited[sizeof mutations];
            K *fresh = tkt_checker(&host);
            File *other;
            memcpy(edited, mutations, sizeof edited);
            memcpy(strstr(edited, "b.socket = nil"), "b.timeout = 0 ", 14);
            CHECK(tkt_recheck(mk, edited, sizeof edited - 1, "@mutations") == 1);
            CHECK(fresh && tkt_check(fresh, edited, sizeof edited - 1, "@mutations") == 1);
            for (mf = mk->files; mf && (mf->dead || strcmp(mf->chunk, "@mutations")); mf = mf->next) {}
            for (other = fresh->files; other && strcmp(other->chunk, "@mutations"); other = other->next) {}
            CHECK(mf && other && mf->nerr == other->nerr);
            for (i = 0; i < mf->nerr; i++) {
                CHECK(mf->errs[i].code == other->errs[i].code && mf->errs[i].pos == other->errs[i].pos);
                CHECK(mf->errs[i].nrelated == other->errs[i].nrelated);
                if (mf->errs[i].nrelated) {
                    CHECK(mf->errs[i].related[0].start == other->errs[i].related[0].start);
                    CHECK(mf->errs[i].related[0].generation == mf->generation);
                }
            }
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(mk);
    }
    /* Nested fields and literal subscripts share path facts. Parent replacement
       and wildcard writes invalidate descendants; sibling writes do not. */
    {
        static const char paths[] =
            "class Leaf { var socket: String?; var timeout: Double = 0 }\n"
            "class Branch { var child: Leaf }\n"
            "func use(_ value: String) {}\n"
            "func clear(_ b: Any) { b.child.socket = nil }\n"
            "func tune(_ b: Any) { b.child.timeout = 10 }\n"
            "func replace(_ b: Any) { b.child = Leaf() }\n"
            "func keyclear(_ m: Any) { m[\"socket\"] = nil }\n"
            "func otherkey(_ m: Any) { m[\"timeout\"] = nil }\n"
            "func dynamic(_ m: Any, _ key: String) { m[key] = nil }\n"
            "func unknown(_ b: Branch, _ action: (Branch) -> Void) { if b.child.socket != nil { action(b); use(b.child.socket) } }\n"
            "func nestedGood(_ b: Branch) { if b.child.socket != nil { tune(b); use(b.child.socket) } }\n"
            "func nestedBad(_ b: Branch) { if b.child.socket != nil { clear(b); use(/*nested*/b.child.socket) } }\n"
            "func parentBad(_ b: Branch) { if b.child.socket != nil { replace(b); use(/*parent*/b.child.socket) } }\n"
            "func directBad(_ b: Branch) { if b.child.socket != nil { do { b.child = Leaf() }; use(/*direct*/b.child.socket) } }\n"
            "func keysGood(_ m: [String: String]) { if m[\"socket\"] != nil { otherkey(m); use(m.socket) } }\n"
            "func keysBad(_ m: [String: String]) { if m.socket != nil { keyclear(m); use(/*literal*/m[\"socket\"]) } }\n"
            "func wildcard(_ m: [String: String], _ key: String) { if m.socket != nil { dynamic(m, key); use(/*wildcard*/m.socket) } }\n"
            "func directKey(_ m: [String: String], _ key: String) { if m.socket != nil { m[key] = nil; use(/*directkey*/m.socket) } }\n"
            "func nestedKeys(_ m: [String: [String: String]]) { if m[\"child\"] != nil && m[\"child\"][\"socket\"] != nil { use(m[\"child\"][\"socket\"]) } }\n"
            "func numbers(_ m: [Int: String]) { if m[1i] != nil { m[2i] = nil; use(m[1i]); m[1i] = nil; use(/*number*/m[1i]) } }\n";
        static const char *const markers[] = {"/*nested*/", "/*parent*/", "/*direct*/", "/*literal*/", "/*wildcard*/", "/*directkey*/", "/*number*/"};
        K *pk = tkt_checker(&host);
        File *pf;
        unsigned errors = 0;
        int result = tkt_check(pk, paths, sizeof paths - 1, "@paths");
        for (pf = pk->files; pf && strcmp(pf->chunk, "@paths"); pf = pf->next) {}
        if (!pf) fprintf(stderr, "path operation %d result %d\n", tkt_operationerror(pk), result);
        CHECK(pf);
        if (result != 7) for (i = 0; i < pf->nerr; i++) fprintf(stderr, "path error %u at %u: %s\n", pf->errs[i].code, pf->errs[i].pos, pf->errs[i].msg);
        CHECK(result == 7);
        for (i = 0; i < pf->nerr; i++) {
            Err *e = &pf->errs[i];
            if (e->severity != TKT_ERROR) continue;
            CHECK(e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(paths, markers[errors]) + strlen(markers[errors]) - paths));
            errors++;
        }
        CHECK(errors == 7);
        tkt_checkerfree(pk);
    }
    /* Whole-object identities survive forwarding, rebinding and parallel
       assignment. Joins retain only aliases shared by continuing paths. */
    {
        static const char aliases[] =
            "class Link { var socket: String? }\n"
            "func use(_ value: String) {}\n"
            "func clear(_ b: Link) { b.socket = nil }\n"
            "func identity(_ b: Link) -> Link { return b }\n"
            "func forward(_ b: Link) -> Link { return identity(b) }\n"
            "func rebound(_ b: Link, _ other: Link) { b = other; clear(b) }\n"
            "func shared(_ b: Link) { let a = b; if b.socket != nil { use(a.socket) } }\n"
            "func viaAlias(_ b: Link) { let a = b; if b.socket != nil { clear(a); use(/*forward*/b.socket) } }\n"
            "func reverse(_ b: Link) { let a = b; if a.socket != nil { clear(b); use(/*reverse*/a.socket) } }\n"
            "func returned(_ b: Link) { let a = forward(b); if b.socket != nil { clear(a); use(/*returned*/b.socket) } }\n"
            "func detached(_ b: Link, _ other: Link) { let a = b; if a.socket != nil { b = other; clear(b); use(a.socket) } }\n"
            "func oldAlias(_ b: Link, _ other: Link) { let a = b; if a.socket != nil { b = other; clear(a); use(/*old*/a.socket) } }\n"
            "func parameter(_ b: Link, _ other: Link) { if b.socket != nil { rebound(b, other); use(b.socket) } }\n"
            "func join(_ b: Link, _ flag: Bool) { var a: Link = b; if flag { a = b } else { a = b }; if b.socket != nil { clear(a); use(/*join*/b.socket) } }\n"
            "func ambiguous(_ b: Link, _ other: Link, _ flag: Bool) { var a: Link = b; if flag { a = other }; if b.socket != nil { clear(a); use(b.socket) } }\n"
            "func continues(_ b: Link, _ other: Link, _ flag: Bool) { var a: Link = b; if flag { a = other; return }; if b.socket != nil { clear(a); use(/*continues*/b.socket) } }\n"
            "func swapped(_ x: Link, _ y: Link) { var a: Link = x; var b: Link = y; if x.socket != nil { a, b = b, a; clear(b); use(/*swap*/x.socket) } }\n"
            "func swapGood(_ x: Link, _ y: Link) { var a: Link = x; var b: Link = y; if x.socket != nil { a, b = b, a; clear(a); use(x.socket) } }\n"
            "func promoted(_ b: Link, _ other: Link) { if b.socket == nil { return } else { b = other }; use(/*promoted*/b.socket) }\n";
        static const char *const markers[] = {"/*forward*/", "/*reverse*/", "/*returned*/", "/*old*/", "/*join*/", "/*continues*/", "/*swap*/", "/*promoted*/"};
        K *ak = tkt_checker(&host);
        File *af;
        unsigned errors = 0;
        int result = tkt_check(ak, aliases, sizeof aliases - 1, "@aliases");
        for (af = ak->files; af && strcmp(af->chunk, "@aliases"); af = af->next) {}
        CHECK(af);
        if (result != 8) for (i = 0; i < af->nerr; i++) fprintf(stderr, "alias error %u at %u: %s\n", af->errs[i].code, af->errs[i].pos, af->errs[i].msg);
        CHECK(result == 8);
        for (i = 0; i < af->nerr; i++) {
            Err *e = &af->errs[i];
            if (e->severity != TKT_ERROR) continue;
            CHECK(e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(aliases, markers[errors]) + strlen(markers[errors]) - aliases));
            errors++;
        }
        CHECK(errors == 8);
        {
            char edited[sizeof aliases + 16];
            const char *at = strstr(aliases, "return b");
            size_t offset = (size_t)(at - aliases);
            K *fresh, *unrecorded;
            File *other;
            memcpy(edited, aliases, offset);
            strcpy(edited + offset, "return Link()");
            strcat(edited, at + strlen("return b"));
            CHECK(tkt_recheck(ak, edited, strlen(edited), "@aliases") == 7);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, edited, strlen(edited), "@aliases") == 7);
            for (af = ak->files; af && (af->dead || strcmp(af->chunk, "@aliases")); af = af->next) {}
            for (other = fresh->files; other && strcmp(other->chunk, "@aliases"); other = other->next) {}
            CHECK(af && other && af->nerr == other->nerr);
            for (i = 0; i < af->nerr; i++) {
                CHECK(af->errs[i].code == other->errs[i].code && af->errs[i].pos == other->errs[i].pos);
                CHECK(af->errs[i].nrelated == other->errs[i].nrelated);
                if (af->errs[i].nrelated) CHECK(af->errs[i].related[0].start == other->errs[i].related[0].start);
            }
            tkt_checkerfree(fresh);
            host.record = 0;
            unrecorded = tkt_checker(&host);
            CHECK(unrecorded && tkt_check(unrecorded, aliases, sizeof aliases - 1, "@aliases") == 8);
            tkt_checkerfree(unrecorded);
            host.record = 1;
        }
        tkt_checkerfree(ak);
    }
    /* Final single-result argument calls preserve evaluated identities, and
       direct/saved forwarding paths also compose into caller summaries. */
    {
        static const char arguments[] =
            "class Link { var socket: String?; var timeout: Double = 0 }\n"
            "func use(_ value: String) {}\n"
            "func clear(_ b: Link) { b.socket = nil }\n"
            "func tune(_ b: Link) { b.timeout = 10 }\n"
            "func identity(_ b: Link) -> Link { return b }\n"
            "func saved(_ b: Link) { let a = identity(b); clear(a) }\n"
            "func capturedSaved(_ b: Link) { let a = identity(b); func change() { a.socket = nil }; change() }\n"
            "func nested(_ b: Link) { clear(identity(identity(b))) }\n"
            "func recursive(_ b: Link, _ flag: Bool) { if flag { clear(identity(b)) } else { recursive(b, true) } }\n"
            "func pair(_ b: Link) -> (Link, Link) { return b, b }\n"
            "func first(_ b: Link, _ x: Link, _ y: Link) { b.socket = nil }\n"
            "func take(_ b: Link, _ value: Double) { b.socket = nil }\n"
            "func direct(_ b: Link) { if b.socket != nil { clear(identity(b)); use(/*direct*/b.socket) } }\n"
            "func disjoint(_ b: Link) { if b.socket != nil { tune(identity(b)); use(b.socket) } }\n"
            "func throughSaved(_ b: Link) { if b.socket != nil { saved(b); use(/*saved*/b.socket) } }\n"
            "func throughNested(_ b: Link) { if b.socket != nil { nested(b); use(/*nested*/b.socket) } }\n"
            "func throughCycle(_ b: Link) { if b.socket != nil { recursive(b, false); use(/*cycle*/b.socket) } }\n"
            "func knownPrefix(_ b: Link, _ other: Link) { if b.socket != nil { first(b, pair(other)); use(/*prefix*/b.socket) } }\n"
            "func throughCapture(_ b: Link) { if b.socket != nil { capturedSaved(b); use(/*capture*/b.socket) } }\n"
            "func evaluated(_ b: Link, _ other: Link) { let old = b; func replace() -> Double { b = other; return 0 }; if old.socket != nil { take(b, replace()); use(/*evaluated*/old.socket) } }\n";
        static const char *const markers[] = {"/*direct*/", "/*saved*/", "/*nested*/", "/*cycle*/", "/*prefix*/", "/*capture*/", "/*evaluated*/"};
        K *ak = tkt_checker(&host);
        File *af;
        unsigned errors = 0;
        int result = tkt_check(ak, arguments, sizeof arguments - 1, "@arguments");
        for (af = ak->files; af && strcmp(af->chunk, "@arguments"); af = af->next) {}
        CHECK(af && af->nserr == 0);
        if (result != 7) for (i = 0; i < af->nerr; i++) fprintf(stderr, "argument error %u at %u: %s\n", af->errs[i].code, af->errs[i].pos, af->errs[i].msg);
        CHECK(result == 7);
        for (i = 0; i < af->nerr; i++) {
            Err *e = &af->errs[i];
            if (e->severity != TKT_ERROR) continue;
            CHECK(e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(arguments, markers[errors]) + strlen(markers[errors]) - arguments));
            errors++;
        }
        if (errors != 7) for (i = 0; i < af->nerr; i++) fprintf(stderr, "argument diagnostic %u severity %u at %u: %s\n", af->errs[i].code, af->errs[i].severity, af->errs[i].pos, af->errs[i].msg);
        CHECK(errors == 7);
        tkt_checkerfree(ak);
    }
    /* Captured stores address the entry object; binding writes replace only
       the captured cell, even when the summary stores writes out of order. */
    {
        static const char captures[] =
            "class Link { var socket: String?; var timeout: Double = 0 }\n"
            "func use(_ value: String) {}\n"
            "func captured(_ b: Link) { func change() { /*write_direct*/b.socket = nil }; if b.socket != nil { change(); use(/*direct*/b.socket) } }\n"
            "func relayed(_ b: Link) { func change() { /*write_relay*/b.socket = nil }; func relay() { change() }; if b.socket != nil { relay(); use(/*relay*/b.socket) } }\n"
            "func tuned(_ b: Link) { func change() { b.timeout = 10 }; if b.socket != nil { change(); use(b.socket) } }\n"
            "func detached(_ b: Link, _ other: Link) { let old = b; func change() { b = other }; if old.socket != nil { change(); use(old.socket) } }\n"
            "func rebound(_ b: Link, _ other: Link) { func change() { /*write_rebound*/b = other }; func relay() { change() }; if b.socket != nil { relay(); use(/*rebound*/b.socket) } }\n"
            "func before(_ b: Link, _ other: Link) { let old = b; func change() { /*write_before*/b.socket = nil; b = other }; if old.socket != nil { change(); use(/*before*/old.socket) } }\n"
            "func after(_ b: Link, _ other: Link) { let old = b; func change() { b = other; b.socket = nil }; if old.socket != nil { change(); use(old.socket) } }\n"
            "func alias(_ b: Link) { let a = b; func change() { /*write_alias*/a.socket = nil }; if b.socket != nil { change(); use(/*alias*/b.socket) } }\n"
            "func privateRebind(_ b: Link, _ other: Link) { func change() { b = other }; change() }\n"
            "func caller(_ b: Link, _ other: Link) { if b.socket != nil { privateRebind(b, other); use(b.socket) } }\n";
        static const char *const markers[] = {"/*direct*/", "/*relay*/", "/*rebound*/", "/*before*/", "/*alias*/"};
        static const char *const origins[] = {"/*write_direct*/", "/*write_relay*/", "/*write_rebound*/", "/*write_before*/", "/*write_alias*/"};
        K *ck = tkt_checker(&host);
        File *cf;
        unsigned errors = 0;
        int result = tkt_check(ck, captures, sizeof captures - 1, "@captures");
        for (cf = ck->files; cf && strcmp(cf->chunk, "@captures"); cf = cf->next) {}
        CHECK(cf && cf->nserr == 0);
        if (result != 5) for (i = 0; i < cf->nerr; i++) fprintf(stderr, "capture error %u at %u: %s\n", cf->errs[i].code, cf->errs[i].pos, cf->errs[i].msg);
        CHECK(result == 5);
        for (i = 0; i < cf->nerr; i++) {
            Err *e = &cf->errs[i];
            if (e->severity != TKT_ERROR) continue;
            CHECK(e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(captures, markers[errors]) + strlen(markers[errors]) - captures));
            CHECK(e->related[0].start == (uint32_t)(strstr(captures, origins[errors]) + strlen(origins[errors]) - captures));
            errors++;
        }
        CHECK(errors == 5);
        {
            char edited[sizeof captures];
            File *old = cf, *freshfile;
            Summary *oldsummary = cf->summaries;
            K *fresh;
            size_t allocation;
            memcpy(edited, captures, sizeof edited);
            memcpy(strstr(edited, "b.socket = nil"), "b.timeout = 0 ", 14);
            for (allocation = 0; allocation < 2048; allocation++) {
                tkt_failallocation(ck, allocation);
                result = tkt_recheck(ck, edited, sizeof edited - 1, "@captures");
                if (result >= 0) { CHECK(result == 4); break; }
                CHECK(tkt_operationerror(ck) == TKT_OP_ALLOCATION);
                CHECK(!old->dead && old->nerrors == 5 && old->summaries == oldsummary);
                CHECK(pget(&ck->summaries, oldsummary->decl) == oldsummary);
            }
            CHECK(allocation > 5 && allocation < 2048);
            tkt_failallocation(ck, SIZE_MAX);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, edited, sizeof edited - 1, "@captures") == 4);
            for (cf = ck->files; cf && (cf->dead || strcmp(cf->chunk, "@captures")); cf = cf->next) {}
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@captures"); freshfile = freshfile->next) {}
            CHECK(cf && freshfile && cf->nerr == freshfile->nerr);
            for (i = 0; i < cf->nerr; i++) {
                CHECK(cf->errs[i].code == freshfile->errs[i].code && cf->errs[i].pos == freshfile->errs[i].pos);
                CHECK(cf->errs[i].nrelated == freshfile->errs[i].nrelated);
                if (cf->errs[i].nrelated) CHECK(cf->errs[i].related[0].start == freshfile->errs[i].related[0].start);
            }
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(ck);
    }
    /* Known immediate callbacks apply writes to their invocation arguments or
       captures. Constructed and escaping closures are not invoked. */
    {
        static const char callbacks[] =
            "class Link { var socket: String?; var timeout: Double = 0 }\n"
            "func use(_ value: String) {}\n"
            "func clear(_ b: Link) { /*write_clear*/b.socket = nil }\n"
            "func tune(_ b: Link) { b.timeout = 10 }\n"
            "func invoke(_ b: Link, _ cb: (Link) -> Void) { cb(b) }\n"
            "func forward(_ b: Link, _ cb: (Link) -> Void) { invoke(b, cb) }\n"
            "func recursive(_ b: Link, _ cb: (Link) -> Void, _ flag: Bool) { if flag { invoke(b, cb) } else { recursive(b, cb, true) } }\n"
            "func zero(_ cb: () -> Void) { cb() }\n"
            "func keep(_ cb: () -> Void) -> Any { return cb }\n"
            "func callAndKeep(_ b: Link, _ cb: (Link) -> Void) -> Any { cb(b); return cb }\n"
            "func entry(_ b: Link) { invoke(b, clear) }\n"
            "func nestedKnown(_ b: Link) { invoke(b, { (x: Link) in invoke(x, clear) }) }\n"
            "func throwingEntry(_ b: Link) { zero({ b.socket = nil; throw \"bad\" }) }\n"
            "func direct(_ b: Link) { if b.socket != nil { invoke(b, clear); use(/*direct*/b.socket) } }\n"
            "func wrapped(_ b: Link) { if b.socket != nil { forward(b, clear); use(/*wrapped*/b.socket) } }\n"
            "func cyclic(_ b: Link) { if b.socket != nil { recursive(b, clear, false); use(/*cyclic*/b.socket) } }\n"
            "func good(_ b: Link) { if b.socket != nil { forward(b, tune); use(b.socket) } }\n"
            "func captured(_ b: Link) { if b.socket != nil { zero({ /*write_capture*/b.socket = nil }); use(/*capture*/b.socket) } }\n"
            "func constructed(_ b: Link) { if b.socket != nil { let cb = { b.socket = nil }; use(b.socket) } }\n"
            "func escaping(_ b: Link) { if b.socket != nil { keep({ b.socket = nil; throw \"not executed\" }); use(b.socket) } }\n"
            "func combined(_ b: Link) { if b.socket != nil { callAndKeep(b, clear); use(/*combined*/b.socket) } }\n"
            "func protected(_ b: Link) { if b.socket != nil { do { zero({ /*write_protected*/b.socket = nil; throw \"bad\" }) } catch { use(/*protected*/b.socket) } } }\n"
            "func rebound(_ b: Link, _ other: Link) { let old = b; if b.socket != nil { zero({ /*write_rebound*/b = other }); use(old.socket); use(/*rebound*/b.socket) } }\n"
            "func external(_ b: Link) { if b.socket != nil { entry(b); use(/*external*/b.socket) } }\n"
            "func externalNested(_ b: Link) { if b.socket != nil { nestedKnown(b); use(/*nested*/b.socket) } }\n";
        static const char *const markers[] = {"/*direct*/", "/*wrapped*/", "/*cyclic*/", "/*capture*/", "/*combined*/", "/*protected*/", "/*rebound*/", "/*external*/", "/*nested*/"};
        static const char *const origins[] = {"/*write_clear*/", "/*write_clear*/", "/*write_clear*/", "/*write_capture*/", "/*write_clear*/", "/*write_protected*/", "/*write_rebound*/", "/*write_clear*/", "/*write_clear*/"};
        K *ck = tkt_checker(&host);
        File *cf;
        unsigned errors = 0;
        int result = tkt_check(ck, callbacks, sizeof callbacks - 1, "@callbacks");
        for (cf = ck->files; cf && strcmp(cf->chunk, "@callbacks"); cf = cf->next) {}
        CHECK(cf && cf->nserr == 0);
        if (result != 9) for (i = 0; i < cf->nerr; i++) fprintf(stderr, "callback error %u at %u: %s\n", cf->errs[i].code, cf->errs[i].pos, cf->errs[i].msg);
        CHECK(result == 9);
        for (i = 0; i < cf->nerr; i++) {
            Err *e = &cf->errs[i];
            if (e->severity != TKT_ERROR) continue;
            CHECK(e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(callbacks, markers[errors]) + strlen(markers[errors]) - callbacks));
            CHECK(e->related[0].start == (uint32_t)(strstr(callbacks, origins[errors]) + strlen(origins[errors]) - callbacks));
            errors++;
        }
        CHECK(errors == 9);
        {
            Summary *summary;
            unsigned checked = 0;
            for (summary = cf->summaries; summary; summary = summary->next) {
                const char *name = summary->decl->name ? summary->decl->name->data : "";
                if (!strcmp(name, "escaping") || !strcmp(name, "constructed")) {
                    CHECK(!summary->writes && !(summary->effects & SUMMARY_THROWS));
                    checked++;
                } else if (!strcmp(name, "protected")) {
                    CHECK(summary->writes && !(summary->effects & SUMMARY_THROWS));
                    checked++;
                } else if (!strcmp(name, "throwingEntry")) {
                    CHECK(summary->writes && (summary->effects & SUMMARY_THROWS));
                    checked++;
                } else if (!strcmp(name, "recursive")) {
                    /* One position per invocation event: the direct call and
                       the recursive call's collapsed order. Recursion must not
                       keep growing the list. */
                    SummaryInvocation *invocation;
                    unsigned count = 0;
                    for (invocation = summary->invocations; invocation; invocation = invocation->next, count++) {
                        CHECK(invocation->nargument == 1);
                        CHECK(invocation->callback->parameter == 1 && invocation->arguments[0]->parameter == 0);
                        CHECK(invocation->usage & CALLBACK_IMMEDIATE);
                    }
                    CHECK(count >= 1 && count <= 2);
                    checked++;
                }
            }
            CHECK(checked == 5);
        }
        {
            char edited[sizeof callbacks];
            File *old = cf, *freshfile;
            Summary *oldsummary = cf->summaries;
            K *fresh;
            size_t allocation;
            memcpy(edited, callbacks, sizeof edited);
            memcpy(strstr(edited, "b.socket = nil"), "b.timeout = 0 ", 14);
            for (allocation = 0; allocation < 2048; allocation++) {
                tkt_failallocation(ck, allocation);
                result = tkt_recheck(ck, edited, sizeof edited - 1, "@callbacks");
                if (result >= 0) { CHECK(result == 3); break; }
                CHECK(tkt_operationerror(ck) == TKT_OP_ALLOCATION);
                CHECK(!old->dead && old->nerrors == 9 && old->summaries == oldsummary);
                CHECK(pget(&ck->summaries, oldsummary->decl) == oldsummary);
            }
            CHECK(allocation > 5 && allocation < 2048);
            tkt_failallocation(ck, SIZE_MAX);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, edited, sizeof edited - 1, "@callbacks") == 3);
            for (cf = ck->files; cf && (cf->dead || strcmp(cf->chunk, "@callbacks")); cf = cf->next) {}
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@callbacks"); freshfile = freshfile->next) {}
            CHECK(cf && freshfile && cf->nerr == freshfile->nerr);
            for (i = 0; i < cf->nerr; i++) {
                CHECK(cf->errs[i].code == freshfile->errs[i].code && cf->errs[i].pos == freshfile->errs[i].pos);
                CHECK(cf->errs[i].nrelated == freshfile->errs[i].nrelated);
                if (cf->errs[i].nrelated) CHECK(cf->errs[i].related[0].start == freshfile->errs[i].related[0].start);
            }
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(ck);
    }
    /* Receiver identity is evaluated before explicit arguments; source method
       writes compose through wrappers and retain their original location. */
    {
        static const char methods[] =
            "class Link { var socket: String?; var timeout: Double = 0\n"
            " func clear() { /*write_clear*/self.socket = nil }\n"
            " func tune() { self.timeout = 10 }\n"
            " func relay() { self.clear() }\n"
            " func recursive(_ flag: Bool) { if flag { self.clear() } else { self.recursive(true) } }\n"
            " func identity() -> Link { return self }\n"
            " func withArgument(_ ignored: Any) { /*write_arg*/self.socket = nil }\n"
            "}\n"
            "class Envelope { var child: Link }\n"
            "func use(_ value: String) {}\n"
            "func wrapper(_ b: Link) { b.relay() }\n"
            "func direct(_ b: Link) { if b.socket != nil { b.clear(); use(/*direct*/b.socket) } }\n"
            "func good(_ b: Link) { if b.socket != nil { b.tune(); use(b.socket) } }\n"
            "func relay(_ b: Link) { if b.socket != nil { b.relay(); use(/*relay*/b.socket) } }\n"
            "func alias(_ b: Link) { let a = b; if b.socket != nil { a.clear(); use(/*alias*/b.socket) } }\n"
            "func external(_ b: Link) { if b.socket != nil { wrapper(b); use(/*external*/b.socket) } }\n"
            "func nested(_ e: Envelope) { if e.child.socket != nil { e.child.clear(); use(/*nested*/e.child.socket) } }\n"
            "func cycle(_ b: Link) { if b.socket != nil { b.recursive(false); use(/*cycle*/b.socket) } }\n"
            "func returned(_ b: Link) { if b.socket != nil { let a = b.identity(); /*write_return*/a.socket = nil; use(/*returned*/b.socket) } }\n"
            "func evaluated(_ b: Link, _ other: Link) { let old = b; func replace() -> Any { b = other; return nil }; if old.socket != nil { b.withArgument(replace()); use(/*evaluated*/old.socket) } }\n";
        static const char *const markers[] = {"/*direct*/", "/*relay*/", "/*alias*/", "/*external*/", "/*nested*/", "/*cycle*/", "/*returned*/", "/*evaluated*/"};
        static const char *const origins[] = {"/*write_clear*/", "/*write_clear*/", "/*write_clear*/", "/*write_clear*/", "/*write_clear*/", "/*write_clear*/", "/*write_return*/", "/*write_arg*/"};
        K *mk = tkt_checker(&host);
        File *mf;
        unsigned errors = 0;
        int result = tkt_check(mk, methods, sizeof methods - 1, "@methods");
        for (mf = mk->files; mf && strcmp(mf->chunk, "@methods"); mf = mf->next) {}
        CHECK(mf && mf->nserr == 0);
        if (result != 8) for (i = 0; i < mf->nerr; i++) fprintf(stderr, "method error %u at %u: %s\n", mf->errs[i].code, mf->errs[i].pos, mf->errs[i].msg);
        CHECK(result == 8);
        for (i = 0; i < mf->nerr; i++) if (mf->errs[i].severity == TKT_ERROR) {
            Err *e = &mf->errs[i];
            CHECK(errors < 8 && e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(methods, markers[errors]) + strlen(markers[errors]) - methods));
            if (e->related[0].start != (uint32_t)(strstr(methods, origins[errors]) + strlen(origins[errors]) - methods)) fprintf(stderr, "method origin %u: got %u expected %lu\n", errors, e->related[0].start, (unsigned long)(strstr(methods, origins[errors]) + strlen(origins[errors]) - methods));
            CHECK(e->related[0].start == (uint32_t)(strstr(methods, origins[errors]) + strlen(origins[errors]) - methods));
            errors++;
        }
        CHECK(errors == 8);
        {
            char edited[sizeof methods];
            File *old = mf, *freshfile;
            Summary *oldsummary = mf->summaries;
            K *fresh;
            size_t allocation;
            memcpy(edited, methods, sizeof edited);
            memcpy(strstr(edited, "self.socket = nil"), "self.timeout = 0 ", 17);
            for (allocation = 0; allocation < 2048; allocation++) {
                tkt_failallocation(mk, allocation);
                result = tkt_recheck(mk, edited, sizeof edited - 1, "@methods");
                if (result >= 0) { CHECK(result == 2); break; }
                CHECK(tkt_operationerror(mk) == TKT_OP_ALLOCATION);
                CHECK(!old->dead && old->nerrors == 8 && old->summaries == oldsummary);
                CHECK(pget(&mk->summaries, oldsummary->decl) == oldsummary);
            }
            CHECK(allocation > 5 && allocation < 2048);
            tkt_failallocation(mk, SIZE_MAX);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, edited, sizeof edited - 1, "@methods") == 2);
            for (mf = mk->files; mf && (mf->dead || strcmp(mf->chunk, "@methods")); mf = mf->next) {}
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@methods"); freshfile = freshfile->next) {}
            CHECK(mf && freshfile && mf->nerr == freshfile->nerr);
            for (i = 0; i < mf->nerr; i++) {
                CHECK(mf->errs[i].code == freshfile->errs[i].code && mf->errs[i].pos == freshfile->errs[i].pos);
                CHECK(mf->errs[i].nrelated == freshfile->errs[i].nrelated);
                if (mf->errs[i].nrelated) CHECK(mf->errs[i].related[0].start == freshfile->errs[i].related[0].start);
            }
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(mk);
    }
    /* Constructed receiver types and callable objects preserve the same
       explicit-argument and implicit-self mappings as ordinary methods. */
    {
        static const char callable[] =
            "class Link { var socket: String?; var timeout: Double = 0; func clear() { /*write_method*/self.socket = nil } }\n"
            "class Clear { func callAsFunction(_ b: Link) { /*write_call*/b.socket = nil } }\n"
            "class Tune { func callAsFunction(_ b: Link) { b.timeout = 10 } }\n"
            "class MetaClear { static func __call(_ value: MetaClear, _ b: Link) { /*write_meta*/b.socket = nil } }\n"
            "class MetaChild: MetaClear {}\n"
            "class MetaTune { static func __call(_ value: MetaTune, _ b: Link) { b.timeout = 10 } }\n"
            "class Preferred { static func __call(_ value: Preferred, _ b: Link) { b.socket = nil }; func callAsFunction(_ b: Link) { b.timeout = 10 } }\n"
            "class Action { var socket: String?; func callAsFunction(_ ignored: Any = nil) { /*write_self*/self.socket = nil } }\n"
            "class Identity { var socket: String?; func callAsFunction() -> Identity { return self } }\n"
            "func use(_ value: String) {}\n"
            "func factory() -> Clear { return Clear() }\n"
            "func wrapper(_ b: Link) { let f = Clear(); f(b) }\n"
            "func local() { let b = Link(); let a = b; if b.socket != nil { a.clear(); use(/*local*/b.socket) } }\n"
            "func direct(_ f: Clear, _ b: Link) { if b.socket != nil { f(b); use(/*direct*/b.socket) } }\n"
            "func good(_ b: Link) { let f = Tune(); if b.socket != nil { f(b); use(b.socket) } }\n"
            "func external(_ b: Link) { if b.socket != nil { wrapper(b); use(/*external*/b.socket) } }\n"
            "func returned(_ b: Link) { let f = factory(); if b.socket != nil { f(b); use(/*returned*/b.socket) } }\n"
            "func expression(_ b: Link) { if b.socket != nil { factory()(b); use(/*expression*/b.socket) } }\n"
            "func receiver(_ f: Action) { if f.socket != nil { f(); use(/*receiver*/f.socket) } }\n"
            "func constructed() { let f = Action(); if f.socket != nil { f(); use(/*constructed*/f.socket) } }\n"
            "func identity(_ f: Identity) { if f.socket != nil { let a = f(); /*write_alias*/a.socket = nil; use(/*alias*/f.socket) } }\n"
            "func rebound(_ b: Link) { var f = Clear(); f = Tune(); if b.socket != nil { f(b); use(b.socket) } }\n"
            "func replaced(_ b: Link) { var f = Tune(); f = Clear(); if b.socket != nil { f(b); use(/*replaced*/b.socket) } }\n"
            "func evaluated(_ f: Action, _ other: Action) { let old = f; func replace() -> Any { f = other; return nil }; if old.socket != nil { f(replace()); use(/*evaluated*/old.socket) } }\n"
            "func meta(_ b: Link) { let f = MetaClear(); if b.socket != nil { f(b); use(/*meta*/b.socket) } }\n"
            "func inherited(_ b: Link) { let f = MetaChild(); if b.socket != nil { f(b); use(/*inherited*/b.socket) } }\n"
            "func metaGood(_ b: Link) { let f = MetaTune(); if b.socket != nil { f(b); use(b.socket) } }\n"
            "func preferred(_ b: Link) { let f = Preferred(); if b.socket != nil { f(b); use(b.socket) } }\n";
        static const char *const markers[] = {"/*local*/", "/*direct*/", "/*external*/", "/*returned*/", "/*expression*/", "/*receiver*/", "/*constructed*/", "/*alias*/", "/*replaced*/", "/*evaluated*/", "/*meta*/", "/*inherited*/"};
        static const char *const origins[] = {"/*write_method*/", "/*write_call*/", "/*write_call*/", "/*write_call*/", "/*write_call*/", "/*write_self*/", "/*write_self*/", "/*write_alias*/", "/*write_call*/", "/*write_self*/", "/*write_meta*/", "/*write_meta*/"};
        K *ck = tkt_checker(&host);
        File *cf;
        unsigned errors = 0;
        int result = tkt_check(ck, callable, sizeof callable - 1, "@callable");
        for (cf = ck->files; cf && strcmp(cf->chunk, "@callable"); cf = cf->next) {}
        CHECK(cf && cf->nserr == 0);
        if (result != 12) for (i = 0; i < cf->nerr; i++) fprintf(stderr, "callable error %u at %u: %s\n", cf->errs[i].code, cf->errs[i].pos, cf->errs[i].msg);
        CHECK(result == 12);
        for (i = 0; i < cf->nerr; i++) if (cf->errs[i].severity == TKT_ERROR) {
            Err *e = &cf->errs[i];
            CHECK(errors < 12 && e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(callable, markers[errors]) + strlen(markers[errors]) - callable));
            CHECK(e->related[0].start == (uint32_t)(strstr(callable, origins[errors]) + strlen(origins[errors]) - callable));
            errors++;
        }
        CHECK(errors == 12);
        {
            char edited[sizeof callable];
            File *old = cf, *freshfile;
            Summary *oldsummary = cf->summaries;
            K *fresh;
            size_t allocation;
            memcpy(edited, callable, sizeof edited);
            memcpy(strstr(edited, "b.socket = nil"), "b.timeout = 0 ", 14);
            for (allocation = 0; allocation < 2048; allocation++) {
                tkt_failallocation(ck, allocation);
                result = tkt_recheck(ck, edited, sizeof edited - 1, "@callable");
                if (result >= 0) { CHECK(result == 7); break; }
                CHECK(tkt_operationerror(ck) == TKT_OP_ALLOCATION);
                CHECK(!old->dead && old->nerrors == 12 && old->summaries == oldsummary);
                CHECK(pget(&ck->summaries, oldsummary->decl) == oldsummary);
            }
            CHECK(allocation > 5 && allocation < 2048);
            tkt_failallocation(ck, SIZE_MAX);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, edited, sizeof edited - 1, "@callable") == 7);
            for (cf = ck->files; cf && (cf->dead || strcmp(cf->chunk, "@callable")); cf = cf->next) {}
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@callable"); freshfile = freshfile->next) {}
            CHECK(cf && freshfile && cf->nerr == freshfile->nerr);
            for (i = 0; i < cf->nerr; i++) {
                CHECK(cf->errs[i].code == freshfile->errs[i].code && cf->errs[i].pos == freshfile->errs[i].pos);
                CHECK(cf->errs[i].nrelated == freshfile->errs[i].nrelated);
                if (cf->errs[i].nrelated) CHECK(cf->errs[i].related[0].start == freshfile->errs[i].related[0].start);
            }
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(ck);
    }
    /* Implicit arithmetic calls retain operand order, source writes and
       disjoint effects, including effects exported by a lexical wrapper. */
    {
        static const char operators[] =
            "class Link { var socket: String?; var timeout: Double = 0\n"
            " static func + (a: Link, b: Double) -> Double { /*write_left*/a.socket = nil; return b }\n"
            " static func + (a: Double, b: Link) -> Double { /*write_right*/b.socket = nil; return a }\n"
            " static func - (a: Link, b: Double) -> Double { a.timeout = b; return b }\n"
            " static func * (a: Link, b: Link) -> Double { /*write_second*/b.socket = nil; return 0 }\n"
            " static prefix func - (a: Link) -> Double { /*write_neg*/a.socket = nil; return 0 }\n"
            " static prefix func # (a: Link) -> Double { a.timeout = 1; return 0 }\n"
            " static func .. (a: Link, b: Link) -> String { /*write_concat*/b.socket = nil; return \"\" }\n"
            "}\n"
            "class Length { var socket: String?; static prefix func # (a: Length) -> Double { /*write_length*/a.socket = nil; return 0 } }\n"
            "class Box { var socket: String?; var timeout: Double = 0; static func + (a: Box, b: Double) -> Box { /*write_compound*/a.socket = nil; return a }; static func - (a: Box, b: Double) -> Box { a.timeout = b; return a } }\n"
            "class Join { static func .. (a: Join, b: Box) -> String { /*write_join*/b.socket = nil; return \"\" } }\n"
            "func use(_ value: String) {}\n"
            "func wrapper(_ b: Link) { let ignored = b + 1 }\n"
            "func left(_ b: Link) { if b.socket != nil { let ignored = b + 1; use(/*left*/b.socket) } }\n"
            "func right(_ b: Link) { if b.socket != nil { let ignored = 1 + b; use(/*right*/b.socket) } }\n"
            "func good(_ b: Link) { if b.socket != nil { let ignored = b - 1; use(b.socket) } }\n"
            "func external(_ b: Link) { if b.socket != nil { wrapper(b); use(/*external*/b.socket) } }\n"
            "func second(_ a: Link, _ b: Link) { if a.socket != nil && b.socket != nil { let ignored = a * b; use(a.socket); use(/*second*/b.socket) } }\n"
            "func evaluated(_ b: Link, _ other: Link) { let old = b; func replace() -> Double { b = other; return 1 }; if old.socket != nil { let ignored = b + replace(); use(/*evaluated*/old.socket) } }\n"
            "func unknown(_ b: Link, _ dynamic: Any) { if b.socket != nil { let ignored = dynamic + b; use(b.socket) } }\n"
            "func negate(_ b: Link) { if b.socket != nil { let ignored = -b; use(/*negate*/b.socket) } }\n"
            "func length(_ b: Length) { if b.socket != nil { let ignored = #b; use(/*length*/b.socket) } }\n"
            "func lengthGood(_ b: Link) { if b.socket != nil { let ignored = #b; use(b.socket) } }\n"
            "func concatenate(_ a: Link, _ b: Link) { if a.socket != nil && b.socket != nil { let ignored = a .. b; use(a.socket); use(/*concat*/b.socket) } }\n"
            "func negateWrapper(_ b: Link) { let ignored = -b }\n"
            "func externalNegate(_ b: Link) { if b.socket != nil { negateWrapper(b); use(/*external_neg*/b.socket) } }\n"
            "func compound(_ b: Box) { let old = b; if old.socket != nil { b += 1; use(/*compound*/old.socket) } }\n"
            "func compoundGood(_ b: Box) { let old = b; if old.socket != nil { b -= 1; use(old.socket); use(b.socket) } }\n"
            "func compoundWrapper(_ b: Box) { b += 1 }\n"
            "func compoundExternal(_ b: Box) { if b.socket != nil { compoundWrapper(b); use(/*compound_external*/b.socket) } }\n"
            "func compoundEvaluated(_ b: Box, _ other: Box) { let old = b; func replace() -> Double { b = other; return 1 }; if old.socket != nil { b += replace(); use(/*compound_evaluated*/old.socket) } }\n"
            "func compoundConcat(_ b: Box) { var value = Join(); if b.socket != nil { value ..= b; use(/*compound_concat*/b.socket) } }\n"
            "func compoundAlias(_ b: Box) { let old = b; if old.socket != nil { b -= 1; /*write_compound_alias*/b.socket = nil; use(/*compound_alias*/old.socket) } }\n";
        static const char *const markers[] = {"/*left*/", "/*right*/", "/*external*/", "/*second*/", "/*evaluated*/", "/*negate*/", "/*length*/", "/*concat*/", "/*external_neg*/", "/*compound*/", "/*compound_external*/", "/*compound_evaluated*/", "/*compound_concat*/", "/*compound_alias*/"};
        static const char *const origins[] = {"/*write_left*/", "/*write_right*/", "/*write_left*/", "/*write_second*/", "/*write_left*/", "/*write_neg*/", "/*write_length*/", "/*write_concat*/", "/*write_neg*/", "/*write_compound*/", "/*write_compound*/", "/*write_compound*/", "/*write_join*/", "/*write_compound_alias*/"};
        K *ok = tkt_checker(&host);
        File *of;
        unsigned errors = 0;
        int result;
        p.count = 0;
        result = tkt_check(ok, operators, sizeof operators - 1, "@operators");
        for (of = ok->files; of && strcmp(of->chunk, "@operators"); of = of->next) {}
        CHECK(of && of->nserr == 0);
        if (result != 14) for (i = 0; i < of->nerr; i++) fprintf(stderr, "operator error %u at %u: %s\n", of->errs[i].code, of->errs[i].pos, of->errs[i].msg);
        CHECK(result == 14);
        for (i = 0; i < of->nerr; i++) if (of->errs[i].severity == TKT_ERROR) {
            Err *e = &of->errs[i];
            CHECK(errors < 14 && e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(operators, markers[errors]) + strlen(markers[errors]) - operators));
            CHECK(e->related[0].start == (uint32_t)(strstr(operators, origins[errors]) + strlen(origins[errors]) - operators));
            errors++;
        }
        CHECK(errors == 14);
        {
            char edited[sizeof operators];
            File *old = of, *freshfile;
            Summary *oldsummary = of->summaries;
            K *fresh;
            size_t allocation;
            memcpy(edited, operators, sizeof edited);
            memcpy(strstr(edited, "a.socket = nil"), "a.timeout = 0 ", 14);
            for (allocation = 0; allocation < 2048; allocation++) {
                tkt_failallocation(ok, allocation);
                result = tkt_recheck(ok, edited, sizeof edited - 1, "@operators");
                if (result >= 0) { CHECK(result == 11); break; }
                CHECK(tkt_operationerror(ok) == TKT_OP_ALLOCATION);
                CHECK(!old->dead && old->nerrors == 14 && old->summaries == oldsummary);
                CHECK(pget(&ok->summaries, oldsummary->decl) == oldsummary);
            }
            CHECK(allocation > 5 && allocation < 2048);
            tkt_failallocation(ok, SIZE_MAX);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, edited, sizeof edited - 1, "@operators") == 11);
            for (of = ok->files; of && (of->dead || strcmp(of->chunk, "@operators")); of = of->next) {}
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@operators"); freshfile = freshfile->next) {}
            CHECK(of && freshfile && of->nerr == freshfile->nerr);
            for (i = 0; i < of->nerr; i++) {
                CHECK(of->errs[i].code == freshfile->errs[i].code && of->errs[i].pos == freshfile->errs[i].pos);
                CHECK(of->errs[i].nrelated == freshfile->errs[i].nrelated);
                if (of->errs[i].nrelated) CHECK(of->errs[i].related[0].start == freshfile->errs[i].related[0].start);
            }
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(ok);
    }
    /* Comparison dispatch requires a shared declaration and reverses operands
       for greater-than and the less-equal fallback, but not evaluation order. */
    {
        static const char comparisons[] =
            "class Order { var socket: String?; var timeout: Double = 0; static func < (a: Order, b: Order) -> Bool { /*write_lt*/a.socket = nil; return true } }\n"
            "class Exact { var socket: String?; var timeout: Double = 0; static func < (a: Exact, b: Exact) -> Bool { a.timeout = 1; return true }; static func <= (a: Exact, b: Exact) -> Bool { /*write_le*/a.socket = nil; return true } }\n"
            "class Equal { var socket: String?; static func == (a: Equal, b: Equal) -> Bool { /*write_eq*/a.socket = nil; return true } }\n"
            "class Other { var socket: String?; static func == (a: Other, b: Other) -> Bool { a.socket = nil; return true } }\n"
            "func use(_ value: String) {}\n"
            "func less(_ a: Order, _ b: Order) { if a.socket != nil && b.socket != nil { let ignored = a < b; use(b.socket); use(/*less*/a.socket) } }\n"
            "func greater(_ a: Order, _ b: Order) { if a.socket != nil && b.socket != nil { let ignored = a > b; use(a.socket); use(/*greater*/b.socket) } }\n"
            "func fallback(_ a: Order, _ b: Order) { if a.socket != nil && b.socket != nil { let ignored = a <= b; use(a.socket); use(/*fallback*/b.socket) } }\n"
            "func reversedFallback(_ a: Order, _ b: Order) { if a.socket != nil && b.socket != nil { let ignored = a >= b; use(b.socket); use(/*reversed_fallback*/a.socket) } }\n"
            "func exact(_ a: Exact, _ b: Exact) { if a.socket != nil && b.socket != nil { let ignored = a <= b; use(b.socket); use(/*exact*/a.socket) } }\n"
            "func exactReverse(_ a: Exact, _ b: Exact) { if a.socket != nil && b.socket != nil { let ignored = a >= b; use(a.socket); use(/*exact_reverse*/b.socket) } }\n"
            "func good(_ a: Exact, _ b: Exact) { if a.socket != nil { let ignored = a < b; use(a.socket) } }\n"
            "func equal(_ a: Equal, _ b: Equal) { if a.socket != nil { let ignored = a == b; use(/*equal*/a.socket) } }\n"
            "func unequal(_ a: Equal, _ b: Equal) { if a.socket != nil { let ignored = a != b; use(/*unequal*/a.socket) } }\n"
            "func identical(_ a: Equal) { let b = a; if a.socket != nil { let ignored = a == b; use(a.socket) } }\n"
            "func mismatch(_ a: Equal, _ b: Other) { if a.socket != nil && b.socket != nil { let ignored = a == b; use(a.socket); use(b.socket) } }\n"
            "func wrapper(_ a: Order, _ b: Order) { let ignored = a > b }\n"
            "func external(_ a: Order, _ b: Order) { if a.socket != nil && b.socket != nil { wrapper(a, b); use(a.socket); use(/*external*/b.socket) } }\n"
            "func orderMismatch(_ a: Order, _ b: Exact) { if a.socket != nil && b.socket != nil { let ignored = a < b; use(a.socket); use(b.socket) } }\n"
            "func evaluated(_ a: Order, _ b: Order, _ other: Order) { let old = a; func replace() -> Order { a = other; return b }; if old.socket != nil && b.socket != nil { let ignored = a > replace(); use(old.socket); use(/*evaluated*/b.socket) } }\n";
        static const char *const markers[] = {"/*less*/", "/*greater*/", "/*fallback*/", "/*reversed_fallback*/", "/*exact*/", "/*exact_reverse*/", "/*equal*/", "/*unequal*/", "/*external*/", "/*evaluated*/"};
        static const char *const origins[] = {"/*write_lt*/", "/*write_lt*/", "/*write_lt*/", "/*write_lt*/", "/*write_le*/", "/*write_le*/", "/*write_eq*/", "/*write_eq*/", "/*write_lt*/", "/*write_lt*/"};
        K *ck = tkt_checker(&host);
        File *cf;
        unsigned errors = 0;
        int result;
        p.count = 0;
        result = tkt_check(ck, comparisons, sizeof comparisons - 1, "@comparisons");
        for (cf = ck->files; cf && strcmp(cf->chunk, "@comparisons"); cf = cf->next) {}
        CHECK(cf && cf->nserr == 0);
        if (result != 10) for (i = 0; i < cf->nerr; i++) fprintf(stderr, "comparison error %u at %u: %s\n", cf->errs[i].code, cf->errs[i].pos, cf->errs[i].msg);
        CHECK(result == 10);
        for (i = 0; i < cf->nerr; i++) if (cf->errs[i].severity == TKT_ERROR) {
            Err *e = &cf->errs[i];
            CHECK(errors < 10 && e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(comparisons, markers[errors]) + strlen(markers[errors]) - comparisons));
            CHECK(e->related[0].start == (uint32_t)(strstr(comparisons, origins[errors]) + strlen(origins[errors]) - comparisons));
            errors++;
        }
        CHECK(errors == 10);
        {
            Summary *summary;
            for (summary = cf->summaries; summary; summary = summary->next)
                if (summary->decl->name && !strcmp(summary->decl->name->data, "identical")) break;
            CHECK(summary && !summary->writes);
        }
        {
            char edited[sizeof comparisons];
            File *old = cf, *freshfile;
            Summary *oldsummary = cf->summaries;
            K *fresh;
            size_t allocation;
            memcpy(edited, comparisons, sizeof edited);
            memcpy(strstr(edited, "a.socket = nil"), "a.timeout = 0 ", 14);
            for (allocation = 0; allocation < 2048; allocation++) {
                tkt_failallocation(ck, allocation);
                result = tkt_recheck(ck, edited, sizeof edited - 1, "@comparisons");
                if (result >= 0) { CHECK(result == 4); break; }
                CHECK(tkt_operationerror(ck) == TKT_OP_ALLOCATION);
                CHECK(!old->dead && old->nerrors == 10 && old->summaries == oldsummary);
                CHECK(pget(&ck->summaries, oldsummary->decl) == oldsummary);
            }
            CHECK(allocation > 5 && allocation < 2048);
            tkt_failallocation(ck, SIZE_MAX);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, edited, sizeof edited - 1, "@comparisons") == 4);
            for (cf = ck->files; cf && (cf->dead || strcmp(cf->chunk, "@comparisons")); cf = cf->next) {}
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@comparisons"); freshfile = freshfile->next) {}
            CHECK(cf && freshfile && cf->nerr == freshfile->nerr);
            for (i = 0; i < cf->nerr; i++) {
                CHECK(cf->errs[i].code == freshfile->errs[i].code && cf->errs[i].pos == freshfile->errs[i].pos);
                CHECK(cf->errs[i].nrelated == freshfile->errs[i].nrelated);
                if (cf->errs[i].nrelated) CHECK(cf->errs[i].related[0].start == freshfile->errs[i].related[0].start);
            }
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(ck);
    }
    /* Index and missing-member reads can invoke source getters; ordinary
       assignments and proven non-nil stored-member reads do not. */
    {
        static const char getters[] =
            "class Read { var socket: String?; var timeout: Double = 0; subscript(key) { get { /*write_read*/self.socket = nil; return 0 }; set { self.timeout = 1 } } }\n"
            "class ChildRead: Read {}\n"
            "class Key { var socket: String? }\n"
            "class KeyReader { subscript(key: Key) { get { /*write_key*/key.socket = nil; return 0 } } }\n"
            "class Extended { var socket: String? }\n"
            "extension Extended { subscript(key) { get { /*write_extension*/self.socket = nil; return 0 } } }\n"
            "class Tune { var socket: String?; var timeout: Double = 0; subscript(key) { get { self.timeout = 1; return 0 } } }\n"
            "func use(_ value: String) {}\n"
            "func direct(_ b: Read) { if b.socket != nil { let ignored = b[1]; use(/*direct*/b.socket) } }\n"
            "func field(_ b: Read) { if b.socket != nil { let ignored = b.unknown; use(/*field*/b.socket) } }\n"
            "func wrapper(_ b: Read) { let ignored = b[1] }\n"
            "func external(_ b: Read) { if b.socket != nil { wrapper(b); use(/*external*/b.socket) } }\n"
            "func inherited(_ b: ChildRead) { if b.socket != nil { let ignored = b[1]; use(/*inherited*/b.socket) } }\n"
            "func key(_ reader: KeyReader, _ b: Key) { if b.socket != nil { let ignored = reader[b]; use(/*key*/b.socket) } }\n"
            "func extended(_ b: Extended) { if b.socket != nil { let ignored = b[1]; use(/*extended*/b.socket) } }\n"
            "func dynamic(_ b: Read, _ key: Any) { if b.socket != nil { let ignored = b[key]; use(/*dynamic*/b.socket) } }\n"
            "func evaluated(_ b: Read, _ other: Read) { let old = b; func key() -> Double { b = other; return 1 }; if old.socket != nil { let ignored = b[key()]; use(/*evaluated*/old.socket) } }\n"
            "func good(_ b: Tune) { if b.socket != nil { let ignored = b[1]; use(b.socket) } }\n"
            "func stored(_ b: Read) { if b.socket != nil { let x = b.timeout; let y = b.socket; use(b.socket) } }\n"
            "func writeOnly(_ b: Read) { if b.socket != nil { b[1] = 0; use(b.socket) } }\n";
        static const char *const markers[] = {"/*direct*/", "/*field*/", "/*external*/", "/*inherited*/", "/*key*/", "/*extended*/", "/*dynamic*/", "/*evaluated*/"};
        static const char *const origins[] = {"/*write_read*/", "/*write_read*/", "/*write_read*/", "/*write_read*/", "/*write_key*/", "/*write_extension*/", "/*write_read*/", "/*write_read*/"};
        K *gk = tkt_checker(&host);
        File *gf;
        unsigned errors = 0;
        int result;
        p.count = 0;
        result = tkt_check(gk, getters, sizeof getters - 1, "@getters");
        for (gf = gk->files; gf && strcmp(gf->chunk, "@getters"); gf = gf->next) {}
        CHECK(gf && gf->nserr == 0);
        if (result != 8) for (i = 0; i < gf->nerr; i++) fprintf(stderr, "getter error %u at %u: %s\n", gf->errs[i].code, gf->errs[i].pos, gf->errs[i].msg);
        CHECK(result == 8);
        for (i = 0; i < gf->nerr; i++) if (gf->errs[i].severity == TKT_ERROR) {
            Err *e = &gf->errs[i];
            CHECK(errors < 8 && e->code == E1001 && e->nrelated == 1);
            CHECK(e->pos == (uint32_t)(strstr(getters, markers[errors]) + strlen(markers[errors]) - getters));
            CHECK(e->related[0].start == (uint32_t)(strstr(getters, origins[errors]) + strlen(origins[errors]) - getters));
            errors++;
        }
        CHECK(errors == 8);
        {
            char edited[sizeof getters];
            File *old = gf, *freshfile;
            Summary *oldsummary = gf->summaries;
            K *fresh;
            size_t allocation;
            memcpy(edited, getters, sizeof edited);
            memcpy(strstr(edited, "self.socket = nil"), "self.timeout = 0 ", 17);
            for (allocation = 0; allocation < 2048; allocation++) {
                tkt_failallocation(gk, allocation);
                result = tkt_recheck(gk, edited, sizeof edited - 1, "@getters");
                if (result >= 0) { CHECK(result == 2); break; }
                CHECK(tkt_operationerror(gk) == TKT_OP_ALLOCATION);
                CHECK(!old->dead && old->nerrors == 8 && old->summaries == oldsummary);
                CHECK(pget(&gk->summaries, oldsummary->decl) == oldsummary);
            }
            CHECK(allocation > 5 && allocation < 2048);
            tkt_failallocation(gk, SIZE_MAX);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, edited, sizeof edited - 1, "@getters") == 2);
            for (gf = gk->files; gf && (gf->dead || strcmp(gf->chunk, "@getters")); gf = gf->next) {}
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@getters"); freshfile = freshfile->next) {}
            CHECK(gf && freshfile && gf->nerr == freshfile->nerr);
            for (i = 0; i < gf->nerr; i++) {
                CHECK(gf->errs[i].code == freshfile->errs[i].code && gf->errs[i].pos == freshfile->errs[i].pos);
                CHECK(gf->errs[i].nrelated == freshfile->errs[i].nrelated);
                if (gf->errs[i].nrelated) CHECK(gf->errs[i].related[0].start == freshfile->errs[i].related[0].start);
            }
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(gk);
    }
    /* Standard scheduling contracts follow resolved definitions; similarly
       named lexical functions still execute their source bodies. */
    {
        static const char tasks[] =
            "class Link { var socket: String? }\n"
            "func use(_ value: String) {}\n"
            "func queued(_ cb: () -> Void) { Task(cb) }\n"
            "func deferred(_ cb: (Link) -> Void, _ b: Link) { Task(cb, b) }\n"
            "func delayed(_ cb: (Link) -> Void, _ b: Link) { Task.delay(1, cb, b) }\n"
            "func spawned(_ cb: (Link) -> Void, _ b: Link) { Task.spawn(cb, b) }\n"
            "func forwarded(_ cb: (Link) -> Void, _ b: Link) { deferred(cb, b) }\n"
            "func known(_ b: Link) { if b.socket != nil { Task { b.socket = nil; throw \"later\" }; use(b.socket) } }\n"
            "func shadowed(_ b: Link) { func Task(_ cb: () -> Void) { cb() }; if b.socket != nil { Task { /*write*/b.socket = nil }; use(/*read*/b.socket) } }\n"
            "async func wait(_ handle: Any) { try await handle }\n"
            "async func protectedWait(_ handle: Any) { do { try await handle } catch {} }\n"
            "async func sleeper() { await Task.sleep(0); await Task.yield() }\n"
            "async func child(_ b: Link) { async let handle = use(b.socket!); try await handle }\n";
        const char *saveddefs = p.definitions;
        K *tk;
        File *tf;
        Summary *summary;
        unsigned checked = 0;
        p.definitions = "let Task: ((Function, Any...) -> Any) & { delay: (Double, Function, Any...) -> Any, spawn: (Function, Any...) -> Any, await: (Any...) -> Any, sleep: (Double) async -> Double, yield: () async -> () }\n";
        tk = tkt_checker(&host);
        CHECK(tk && tkt_check(tk, tasks, sizeof tasks - 1, "@tasks") == 1);
        for (tf = tk->files; tf && strcmp(tf->chunk, "@tasks"); tf = tf->next) {}
        CHECK(tf && tf->nserr == 0);
        for (i = 0; i < tf->nerr; i++) if (tf->errs[i].severity == TKT_ERROR) {
            CHECK(tf->errs[i].code == E1001 && tf->errs[i].nrelated == 1);
            CHECK(tf->errs[i].pos == (uint32_t)(strstr(tasks, "/*read*/") + 8 - tasks));
            CHECK(tf->errs[i].related[0].start == (uint32_t)(strstr(tasks, "/*write*/") + 9 - tasks));
        }
        for (summary = tf->summaries; summary; summary = summary->next) {
            const char *name = summary->decl->name ? summary->decl->name->data : "";
            if (!strcmp(name, "queued") || !strcmp(name, "deferred") || !strcmp(name, "delayed") ||
                !strcmp(name, "spawned") || !strcmp(name, "forwarded")) {
                SummaryInvocation *invocation = summary->invocations;
                CHECK(invocation && !invocation->next && invocation->callback->parameter == 0);
                CHECK(invocation->usage & CALLBACK_DEFERRED);
                CHECK(((invocation->usage & CALLBACK_IMMEDIATE) != 0) == (!strcmp(name, "spawned")));
                CHECK(invocation->context & EFFECT_DEFERRED);
                CHECK(!summary->writes && !(summary->effects & (SUMMARY_THROWS | SUMMARY_SUSPENDS)));
                if (strcmp(name, "queued")) CHECK(invocation->nargument == 1 && invocation->arguments[0]->parameter == 1);
                checked++;
            } else if (!strcmp(name, "known")) {
                SummaryEdge *edge;
                for (edge = summary->edges; edge && !edge->taskusage; edge = edge->next) {}
                CHECK(edge && edge->dependencyonly && edge->taskusage == CALLBACK_DEFERRED);
                CHECK(edge->callee->writes && (edge->callee->effects & SUMMARY_THROWS));
                CHECK(!summary->writes && !(summary->effects & SUMMARY_THROWS));
                checked++;
            } else if (!strcmp(name, "wait") || !strcmp(name, "protectedWait") || !strcmp(name, "sleeper")) {
                CHECK(summary->effects & SUMMARY_SUSPENDS);
                CHECK(((summary->effects & SUMMARY_THROWS) != 0) == (!strcmp(name, "wait")));
                checked++;
            } else if (!strcmp(name, "child")) {
                SummaryEdge *edge;
                for (edge = summary->edges; edge && !edge->taskusage; edge = edge->next) {}
                CHECK(edge && edge->taskusage == CALLBACK_DEFERRED && edge->nargument == 1);
                CHECK(summary->effects & SUMMARY_SUSPENDS);
                checked++;
            }
        }
        CHECK(checked == 10);
        {
            char edited[sizeof tasks];
            File *old = tf;
            Summary *oldsummary = tf->summaries;
            size_t allocation;
            int result;
            memcpy(edited, tasks, sizeof edited);
            memcpy(strstr(edited, "later"), "other", 5);
            for (allocation = 0; allocation < 2048; allocation++) {
                tkt_failallocation(tk, allocation);
                result = tkt_recheck(tk, edited, sizeof edited - 1, "@tasks");
                if (result >= 0) { CHECK(result == 1); break; }
                CHECK(tkt_operationerror(tk) == TKT_OP_ALLOCATION);
                CHECK(!old->dead && old->nerrors == 1 && old->summaries == oldsummary);
                CHECK(pget(&tk->summaries, oldsummary->decl) == oldsummary);
            }
            CHECK(allocation > 5 && allocation < 2048);
            tkt_failallocation(tk, SIZE_MAX);
        }
        {
            char definitions[512];
            K *fresh;
            File *freshfile;
            CHECK(strlen(p.definitions) < sizeof definitions);
            strcpy(definitions, p.definitions);
            memcpy(definitions, "var", 3);
            p.definitions = definitions;
            tkt_revisions(tk, 0, 1);
            CHECK(tkt_recheck(tk, tasks, sizeof tasks - 1, "@tasks") == 1);
            for (tf = tk->files; tf && (tf->dead || strcmp(tf->chunk, "@tasks")); tf = tf->next) {}
            CHECK(tf);
            for (summary = tf->summaries; summary; summary = summary->next)
                if (summary->decl->name && !strcmp(summary->decl->name->data, "queued")) break;
            CHECK(summary && !summary->invocations && summary->callbacks);
            CHECK(summary->callbacks->usage == CALLBACK_UNRESOLVED);
            fresh = tkt_checker(&host);
            CHECK(fresh && tkt_check(fresh, tasks, sizeof tasks - 1, "@tasks") == 1);
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@tasks"); freshfile = freshfile->next) {}
            CHECK(freshfile && freshfile->nerr == tf->nerr);
            for (i = 0; i < tf->nerr; i++) {
                CHECK(tf->errs[i].code == freshfile->errs[i].code && tf->errs[i].pos == freshfile->errs[i].pos);
                CHECK(tf->errs[i].nrelated == freshfile->errs[i].nrelated);
                if (tf->errs[i].nrelated) CHECK(tf->errs[i].related[0].start == freshfile->errs[i].related[0].start);
            }
            for (summary = freshfile->summaries; summary; summary = summary->next)
                if (summary->decl->name && !strcmp(summary->decl->name->data, "queued")) break;
            CHECK(summary && !summary->invocations && summary->callbacks);
            CHECK(summary->callbacks->usage == CALLBACK_UNRESOLVED);
            tkt_checkerfree(fresh);
        }
        tkt_checkerfree(tk);
        p.definitions = saveddefs;
    }
    /* Summary collection preserves write origins and rebinding, and does not
       execute a nested closure merely because its body was checked. */
    {
        static const char body[] =
            "class Connection { var socket: String?\n func clear() { self.socket = nil }\n}\n"
            "func mutate(_ box: Any, _ cb: () -> Void, _ key: String) throws -> Any {\n"
            " box.timeout = 30\n box.child[\"socket\"] = nil\n box[key] = nil\n"
            " box[1] = nil\n box[1i] = nil\n"
            " box[9007199254740992i] = nil\n box[9007199254740993i] = nil\n"
            " let hidden = { box.hidden = nil }\n cb()\n"
            " if key == \"stop\" { box.before = nil; throw \"stop\" }\n"
            " box = nil\n return box\n}\n"
            "func leaf(_ obj: Any) { obj.socket = nil }\n"
            "func bridge(_ box: Any) { let alias = box; leaf(alias) }\n"
            "func cycleA(_ box: Any) { cycleB(box) }\n"
            "func cycleB(_ box: Any) { box.timeout = 30; cycleA(box) }\n"
            "func grow(_ box: Any) { box.socket = nil; grow(box.next) }\n"
            "func rebound(_ box: Any) { box = nil; leaf(box) }\n"
            "func invoke(_ cb: () -> Void) { cb() }\n"
            "func forward(_ cb: () -> Void) { invoke(cb) }\n"
            "func retain(_ cb: () -> Void) -> Any { return cb }\n"
            "func failing(_ box: Any) throws { box.socket = nil; throw \"fail\" }\n"
            "func protected(_ box: Any) { do { try failing(box) } catch {} }\n"
            "func typedCatch(_ box: Any) throws { do { try failing(box) } catch let e as String {} }\n"
            "func identity(_ value: Any) -> Any { return value }\n"
            "func forwarded(_ value: Any) -> Any { return identity(value) }\n"
            "func savedReturn(_ value: Any) -> Any { let saved = identity(value); return saved }\n"
            "func literalReturn(_ flag: Bool) -> Any { if flag { return \"ok\" } else { return \"ok\" } }\n"
            "func differentReturn(_ flag: Bool) -> Any { if flag { return \"ok\" } else { return \"no\" } }\n"
            "func freshReturn(_ flag: Bool) -> Any { if flag { return [] } else { return [item: 1] } }\n"
            "func maybeReturn(_ value: Any, _ flag: Bool) -> Any { if flag { return value } }\n"
            "func recursiveAlias(_ value: Any, _ flag: Bool) -> Any { if flag { return recursiveAlias(value, false) }; return value }\n"
            "func recursiveLiteral(_ flag: Bool) -> Any { if flag { return recursiveLiteral(false) }; return \"ok\" }\n"
            "func pathReturn(_ box: Any) -> Any { return box.child }\n"
            "func reboundReturn(_ value: Any) -> Any { var alias = value; alias = nil; return alias }\n"
            "func compoundReturn() -> Double { var value = 1; value += 2; return value }\n"
            "func capturedReturn(_ value: Any) -> Any { func get() -> Any { return value }; return get() }\n"
            "func wrappedLiteral() -> Any { return identity(7) }\n";
        K *sk = tkt_checker(&host);
        File *file;
        Summary *summary, *identityBefore = NULL;
        Effect *effect;
        EffectPath *one = NULL, *large = NULL;
        char edited[sizeof body];
        uint64_t generation;
        unsigned writes = 0, wildcard = 0, nested = 0, rebound = 0, calls = 0, throws = 0;
        unsigned receiver = 0, capture = 0;
        unsigned composed = 0;
        unsigned results = 0;
        size_t allocation;
        CHECK(tkt_check(sk, body, sizeof body - 1, "@summary") == 0);
        for (file = sk->files; file && strcmp(file->chunk, "@summary"); file = file->next) {}
        CHECK(file);
        for (summary = file->summaries; summary; summary = summary->next) {
            const char *name = summary->decl->name ? summary->decl->name->data : "";
            SummaryWrite *write;
            CHECK(summary->solved && !summary->graphindex);
            if (!strcmp(name, "identity")) identityBefore = summary;
            if (!strcmp(name, "identity") || !strcmp(name, "forwarded") || !strcmp(name, "savedReturn") ||
                !strcmp(name, "recursiveAlias") || !strcmp(name, "capturedReturn")) {
                CHECK(summary->result.kind == RESULT_ALIAS && !summary->result.unresolved);
                CHECK(summary->result.path->rootkind == ROOT_PARAM && summary->result.path->parameter == 0);
                CHECK(summary->result.file && summary->result.origin);
                results++;
            }
            if (!strcmp(name, "literalReturn") || !strcmp(name, "recursiveLiteral")) {
                CHECK(summary->result.kind == RESULT_LITERAL && summary->result.literal->kind == TKC_ESTRING);
                CHECK(!strcmp(((const tkc_EString *)summary->result.literal)->s->data, "ok"));
                results++;
            }
            if (!strcmp(name, "differentReturn") || !strcmp(name, "maybeReturn") || !strcmp(name, "compoundReturn")) {
                CHECK(summary->result.kind == RESULT_UNKNOWN);
                results++;
            }
            if (!strcmp(name, "freshReturn")) { CHECK(summary->result.kind == RESULT_FRESH); results++; }
            if (!strcmp(name, "pathReturn")) {
                CHECK(summary->result.kind == RESULT_ALIAS && summary->result.unresolved);
                CHECK(summary->result.path->depth == 1 && !strcmp(summary->result.path->key->s, "child"));
                results++;
            }
            if (!strcmp(name, "reboundReturn")) {
                CHECK(summary->result.kind == RESULT_LITERAL && summary->result.literal->kind == TKC_ENIL);
                results++;
            }
            if (!strcmp(name, "wrappedLiteral")) {
                CHECK(summary->result.kind == RESULT_LITERAL && summary->result.literal->kind == TKC_ENUMBER);
                CHECK(((const tkc_ENumber *)summary->result.literal)->n == 7);
                CHECK(!(summary->effects & SUMMARY_UNKNOWN_CALL));
                results++;
            }
            if (!strcmp(name, "bridge") || !strcmp(name, "cycleA") || !strcmp(name, "cycleB")) {
                /* The direct write and, in a cycle, its composed recursive
                   occurrence: the same origin at a bounded set of positions. */
                unsigned count = 0;
                for (write = summary->writes; write; write = write->next, count++) {
                    CHECK(write->path->rootkind == ROOT_PARAM);
                    CHECK(write->path->parameter == 0 && write->path->depth == 1);
                    CHECK(!strcmp(write->path->key->s, !strcmp(name, "bridge") ? "socket" : "timeout"));
                    CHECK(write->file == file && write->origin->kind == EFFECT_WRITE);
                    if (!strcmp(name, "bridge"))
                        CHECK(write->origin->pos == (uint32_t)(strstr(body, "obj.socket") - body));
                }
                CHECK(count >= 1 && count <= 2);
                composed++;
            }
            if (!strcmp(name, "grow")) {
                unsigned exact = 0, tail = 0;
                for (write = summary->writes; write; write = write->next) {
                    if (write->path->kind == KEY_TAIL) {
                        CHECK(write->path->depth == 2 && !strcmp(write->path->parent->key->s, "next"));
                        tail++;
                    } else { CHECK(!strcmp(write->path->key->s, "socket")); exact++; }
                }
                CHECK(exact == 1 && tail == 1);
                composed++;
            }
            if (!strcmp(name, "rebound")) {
                CHECK(!summary->writes && (summary->effects & SUMMARY_UNKNOWN_WRITE));
                composed++;
            }
            if (!strcmp(name, "forward") || !strcmp(name, "retain")) {
                SummaryCallback *cb = summary->callbacks;
                CHECK(cb && !cb->next && cb->path->rootkind == ROOT_PARAM && cb->path->parameter == 0);
                CHECK(cb->usage == (!strcmp(name, "forward") ? CALLBACK_IMMEDIATE : CALLBACK_ESCAPING));
                composed++;
            }
            if (!strcmp(name, "protected") || !strcmp(name, "typedCatch")) {
                CHECK(summary->writes && !strcmp(summary->writes->path->key->s, "socket"));
                CHECK(((summary->effects & SUMMARY_THROWS) != 0) == !strcmp(name, "typedCatch"));
                composed++;
            }
            for (effect = summary->first; effect; effect = effect->next) {
                if (effect->kind != EFFECT_WRITE || !effect->path || !effect->path->key) continue;
                if (summary->decl->name && !strcmp(summary->decl->name->data, "clear")) {
                    CHECK(effect->path->rootkind == ROOT_RECEIVER);
                    receiver++;
                }
                if (!strcmp(effect->path->key->s, "hidden")) {
                    CHECK(effect->path->rootkind == ROOT_CAPTURE);
                    capture++;
                }
            }
        }
        CHECK(receiver == 1 && capture == 1 && composed == 9 && results == 14);
        for (summary = file->summaries; summary; summary = summary->next)
            if (summary->decl->name && !strcmp(summary->decl->name->data, "mutate")) break;
        CHECK(summary && summary->collected && summary->declaredthrows && !summary->bodyunknown);
        CHECK(summary->generation == file->generation);
        generation = summary->generation;
        for (effect = summary->first; effect; effect = effect->next) {
            EffectPath *path = effect->path;
            if (effect->kind == EFFECT_WRITE) {
                writes++;
                CHECK(path && path->rootkind == ROOT_PARAM && path->parameter == 0);
                CHECK(!path->key || strcmp(path->key->s, "hidden"));
                if (path->kind == KEY_WILD) wildcard++;
                if (path->kind == KEY_INTEGER) {
                    if (path->keyvalue.integer == 1) {
                        if (one) CHECK(one == path);
                        one = path;
                    } else {
                        if (large) CHECK(large != path && large->keyvalue.integer != path->keyvalue.integer);
                        large = path;
                    }
                }
                if (path->depth == 2) {
                    CHECK(path->kind == KEY_STRING && !strcmp(path->key->s, "socket"));
                    CHECK(!strcmp(path->parent->key->s, "child"));
                    nested++;
                }
                if (path->key && !strcmp(path->key->s, "before"))
                    CHECK(effect->context & EFFECT_CONDITIONAL);
                CHECK(effect->end > effect->pos);
            }
            if (effect->kind == EFFECT_BIND && path && path->rootkind == ROOT_PARAM) rebound++;
            if (effect->kind == EFFECT_CALL) {
                CHECK(path && path->parameter == 1 && effect->callback == CALLBACK_IMMEDIATE);
                calls++;
            }
            if (effect->kind == EFFECT_THROW) throws++;
        }
        CHECK(writes == 8 && wildcard == 1 && nested == 1 && rebound == 1 && calls == 1 && throws == 1);
        CHECK(one && large);
        CHECK(tkt_check(sk, body, sizeof body - 1, "@summary") == 0);
        CHECK(pget(&sk->summaries, summary->decl) == summary);
        memcpy(edited, body, sizeof body);
        memcpy(strstr(edited, "box.before") + 4, "after_", 6);
        memcpy(strstr(strstr(edited, "func cycleB"), "box.timeout") + 4, "socket_", 7);
        memcpy(strstr(strstr(edited, "func identity"), "return value") + 7, "nil  ", 5);
        CHECK(identityBefore && identityBefore->result.kind == RESULT_ALIAS);
        for (allocation = 0; allocation < 1024; allocation++) {
            int result;
            tkt_failallocation(sk, allocation);
            result = tkt_recheck(sk, edited, sizeof edited - 1, "@summary");
            if (result >= 0) { CHECK(result == 0); break; }
            if (tkt_operationerror(sk) != TKT_OP_ALLOCATION)
                fprintf(stderr, "summary allocation %zu: operation error %d\n", allocation, tkt_operationerror(sk));
            CHECK(tkt_operationerror(sk) == TKT_OP_ALLOCATION);
            CHECK(pget(&sk->summaries, summary->decl) == summary && summary->collected);
            CHECK(pget(&sk->summaries, identityBefore->decl) == identityBefore && identityBefore->result.kind == RESULT_ALIAS);
        }
        CHECK(allocation > 5 && allocation < 1024);
        for (file = sk->files; file && (file->dead || strcmp(file->chunk, "@summary")); file = file->next) {}
        CHECK(file && file->generation != generation);
        for (summary = file->summaries; summary; summary = summary->next)
            if (summary->decl->name && !strcmp(summary->decl->name->data, "mutate")) break;
        CHECK(summary);
        nested = 0;
        for (effect = summary->first; effect; effect = effect->next) {
            if (effect->kind != EFFECT_WRITE || !effect->path || !effect->path->key) continue;
            CHECK(strcmp(effect->path->key->s, "before"));
            if (!strcmp(effect->path->key->s, "after_")) nested++;
        }
        CHECK(nested == 1);
        {
            K *fresh = tkt_checker(&host);
            File *freshfile;
            CHECK(tkt_check(fresh, edited, sizeof edited - 1, "@summary") == 0);
            for (freshfile = fresh->files; freshfile && strcmp(freshfile->chunk, "@summary"); freshfile = freshfile->next) {}
            CHECK(freshfile);
            for (summary = file->summaries; summary; summary = summary->next) {
                Summary *other;
                const char *name = summary->decl->name ? summary->decl->name->data : "";
                if (!strcmp(name, "identity") || !strcmp(name, "forwarded") || !strcmp(name, "savedReturn") ||
                    !strcmp(name, "wrappedLiteral")) {
                    for (other = freshfile->summaries; other; other = other->next)
                        if (other->decl->name && !strcmp(name, other->decl->name->data)) break;
                    CHECK(other && other->result.kind == RESULT_LITERAL && summary->result.kind == RESULT_LITERAL);
                    CHECK(other->result.literal->kind == TKC_ENIL && summary->result.literal->kind == TKC_ENIL);
                    CHECK(other->result.origin->pos == summary->result.origin->pos);
                    CHECK(other->result.unresolved == summary->result.unresolved);
                    CHECK(other->effects == summary->effects);
                }
                if (strcmp(name, "cycleA") && strcmp(name, "cycleB")) continue;
                for (other = freshfile->summaries; other; other = other->next)
                    if (other->decl->name && !strcmp(name, other->decl->name->data)) break;
                CHECK(other && other->solved && summary->solved && other->effects == summary->effects);
                {
                    /* Retained and fresh analyses agree write for write. */
                    SummaryWrite *mine = summary->writes, *theirs = other->writes;
                    CHECK(mine && theirs);
                    for (; mine && theirs; mine = mine->next, theirs = theirs->next) {
                        CHECK(!strcmp(mine->path->key->s, "socket_"));
                        CHECK(!strcmp(theirs->path->key->s, mine->path->key->s));
                        CHECK(theirs->origin->pos == mine->origin->pos && theirs->origin->end == mine->origin->end);
                        CHECK(theirs->context == mine->context && theirs->order == mine->order);
                        CHECK(theirs->guaranteed == mine->guaranteed);
                    }
                    CHECK(!mine && !theirs);
                }
            }
            tkt_checkerfree(fresh);
        }
        tkt_failallocation(sk, SIZE_MAX);
        CHECK(tkt_recheck(sk, body, sizeof body - 1, "@summary") == 0);
        tkt_checkerfree(sk);
    }
    CHECK(tkt_depends(k, "@main", "@b") == 1);
    {
        const char *roots[] = {"@main", "@main", "@not-checked"};
        SourceProbe sources = {0};
        CHECK(tkt_sources(k, roots, 3, analysissource, &sources) == 1);
        CHECK(sources.count == 2 && sources.main == 1 && sources.dep == 1);
        tkt_cancel(k, analysiscancel, &p);
        p.cancel = 1;
        sources.count = 0;
        CHECK(tkt_sources(k, roots, 3, analysissource, &sources) == -1);
        CHECK(tkt_operationerror(k) == TKT_OP_CANCELLED && sources.count == 0);
        tkt_cancel(k, NULL, NULL);
    }
    {
        const char *saved = p.dep;
        const char *importer = "import \"b\" as B\n";
        K *imported;
        p.dep = "public let n = \"\n";
        p.count = 0;
        imported = tkt_checker(&host);
        CHECK(imported && tkt_check(imported, importer, strlen(importer), "@importer") == 0);
        CHECK(p.count == 1 && p.ids[0] == E1054 && strcmp(p.lastchunk, "@b") == 0);
        p.count = 0;
        CHECK(tkt_check(imported, importer, strlen(importer), "@importer") == 0 && p.count == 0);
        CHECK(tkt_check(imported, p.dep, strlen(p.dep), "@b") > 0);
        CHECK(p.count == 1 && p.ids[0] == E1054 && strcmp(p.lastchunk, "@b") == 0);
        tkt_checkerfree(imported);
        p.dep = saved;
        p.count = 0;
        p.lastchunk = NULL;
    }
    p.dep = "public let n = \"x\"\n";
    CHECK(tkt_recheck(k, p.dep, strlen(p.dep), "@b") == 0);
    p.count = 0;
    CHECK(tkt_diagnostics(k, "@main", analysisreport, &p) && p.count == 1 && p.ids[0] == E1002);
    {
        K *fresh = tkt_checker(&host);
        p.count = 0;
        CHECK(fresh && tkt_check(fresh, initial, sizeof initial - 1, "@main") == 1);
        CHECK(p.count == 1 && p.ids[0] == E1002);
        tkt_checkerfree(fresh);
    }
    {
        const char *definitions = "let size: Double\n";
        CHECK(tkt_check(k, definitions, strlen(definitions), "@defs/types.tork") == 0);
        p.count = 0;
        CHECK(tkt_diagnostics(k, "@defs/types.tork", analysisreport, &p) && p.count == 0);
        CHECK(tkt_recheck(k, "let size: (\n", strlen("let size: (\n"), "@defs/types.tork") > 0);
        CHECK(tkt_recheck(k, definitions, strlen(definitions), "@defs/types.tork") == 0);
    }
    {
        const char *source = "func typed() -> Double { 1 }\nlet literal = 1\nlet fromCall = typed()\nvar dynamic\nlet (tupleCall, tupleLiteral) = (typed(), 2)\nif dynamic != nil { let guardedDynamic = dynamic }\n";
        File *f;
        int proven = 0, contract = 0, unresolved = 0, tuple = 0, dynamicread = 0;
        CHECK(tkt_check(k, source, strlen(source), "@facts") == 0);
        for (f = k->files; f && strcmp(f->chunk, "@facts"); f = f->next) ;
        CHECK(f != NULL);
        for (i = 0; i < f->nref; i++) {
            const Ref *fact = &f->refs[i];
            if (fact->pos == (uint32_t)(strstr(source, "guardedDynamic = dynamic") - source + strlen("guardedDynamic = ")))
                dynamicread |= fact->provenance == FACT_UNRESOLVED;
            if (fact->kind != RK_LOCAL || fact->pos != fact->defpos || fact->deffile != f) continue;
            if (fact->pos == (uint32_t)(strstr(source, "literal =") - source)) proven |= fact->provenance == FACT_PROVEN;
            if (fact->pos == (uint32_t)(strstr(source, "fromCall =") - source)) contract |= fact->provenance == FACT_CONTRACT;
            if (fact->pos == (uint32_t)(strstr(source, "dynamic\n") - source)) unresolved |= fact->provenance == FACT_UNRESOLVED;
            if (fact->pos == (uint32_t)(strstr(source, "tupleCall,") - source)) tuple |= fact->provenance == FACT_CONTRACT;
        }
        CHECK(proven && contract && unresolved && tuple && dynamicread);
    }
    {
        const char *saved = p.dep;
        const char *writer = "import \"b\" as B\nB.object.answer = 1\n";
        const char *edited = "import \"b\" as B\nB.object.answer = \"changed\"\n";
        const char *reader = "import \"b\" as B\nlet value: Double = B.object.answer\n";
        K *shared;
        File *dependency;
        Shape *object;
        Atom *answer;
        p.dep = "public let object = []\n";
        shared = tkt_checker(&host);
        CHECK(shared && tkt_check(shared, reader, strlen(reader), "@reader") == 0);
        for (dependency = shared->files; dependency && strcmp(dependency->chunk, "@b"); dependency = dependency->next) ;
        CHECK(dependency != NULL);
        object = tresolve(shared, sfield(tresolve(shared, dependency->module)->u.tab, ATOM(shared, "object"))->t)->u.tab;
        answer = ATOM(shared, "answer");
        CHECK(sfield(object, answer) == NULL);
        /* A failed new file must roll back writes into an already cached type. */
        for (i = 0; i < 2048; i++) {
            int result;
            p.count = 0;
            tkt_failallocation(shared, i);
            result = tkt_check(shared, writer, strlen(writer), "@writer");
            tkt_failallocation(shared, SIZE_MAX);
            if (result >= 0) break;
            CHECK(tkt_operationerror(shared) == TKT_OP_ALLOCATION && p.count == 0);
            CHECK(sfield(object, answer) == NULL);
        }
        CHECK(i < 2048);
        tkt_checkerfree(shared);
        shared = tkt_checker(&host);
        CHECK(shared && tkt_check(shared, writer, strlen(writer), "@writer") == 0);
        CHECK(tkt_check(shared, reader, strlen(reader), "@reader") == 0);
        CHECK(tkt_recheck(shared, edited, strlen(edited), "@writer") == 0);
        p.count = 0;
        CHECK(tkt_diagnostics(shared, "@reader", analysisreport, &p) && p.count == 1 && p.ids[0] == E1002);
        tkt_checkerfree(shared);
        p.dep = saved;
    }
    /* Allocation failures at each pending allocation retain old diagnostics
       and permit a later successful edit in this same session. */
    for (i = 0; i < 2048; i++) {
        int result;
        p.count = 0;
        tkt_failallocation(k, i);
        result = tkt_recheck(k, "public let n = 1\n", 17, "@b");
        if (result < 0) {
            CHECK(tkt_operationerror(k) == TKT_OP_ALLOCATION && p.count == 0);
            CHECK(tkt_diagnostics(k, "@main", analysisreport, &p) && p.count == 1 && p.ids[0] == E1002);
        }
        tkt_failallocation(k, SIZE_MAX);
        p.count = 0;
        CHECK(tkt_recheck(k, p.dep, strlen(p.dep), "@b") == 0);
        if (result >= 0) break;
    }
    CHECK(i < 2048);
    p.count = 0;
    tkt_cancel(k, analysiscancel, &p);
    p.cancel = 8;
    CHECK(tkt_recheck(k, invalid, sizeof invalid - 1, "@main") < 0 && tkt_operationerror(k) == TKT_OP_CANCELLED);
    CHECK(p.count == 0);
    tkt_cancel(k, NULL, NULL);
    /* Each independent resource budget rejects a pending analysis. */
    for (i = 0; i < 4; i++) {
        limits = k->limits;
        if (i == 0) limits.memory = tkt_checkerbytes(k);
        if (i == 1) limits.work = 0;
        if (i == 2) limits.types = 0;
        if (i == 3) limits.dependencies = 0;
        tkt_limits(k, &limits);
        p.count = 0;
        CHECK(tkt_recheck(k, initial, sizeof initial - 1, "@main") < 0 && p.count == 0);
        CHECK(tkt_operationerror(k) == (i == 0 ? TKT_OP_MEMORY : i == 1 ? TKT_OP_WORK : i == 2 ? TKT_OP_TYPES : TKT_OP_DEPENDENCIES));
        tkt_limits(k, NULL);
    }
    p.count = 0;
    CHECK(tkt_recheck(k, invalid, sizeof invalid - 1, "@main") == 1);
    CHECK(p.ids[0] == E1002 && p.ends[0] - p.starts[0] == 3);
    CHECK(memcmp(invalid + p.starts[0], "\"x\"", 3) == 0);
    {
        tkt_Lint lint;
        char err[300];
        memset(&lint, 0, sizeof lint);
        lint.on[TKT_UNUSEDLOCAL] = 1;
        lint.severity[TKT_UNUSEDLOCAL] = TKT_ERROR;
        lint.diagnostic = analysisreport;
        lint.ud = &p;
        p.count = 0;
        CHECK(tkt_lintchecked(k, "@main", &lint, err, sizeof err));
        CHECK(p.count == 2 && p.ids[0] == W1006 && p.ids[1] == W1006);
    }
    p.count = 0;
    CHECK(tkt_recheck(k, "let x = )\nlet ok = 1\n", strlen("let x = )\nlet ok = 1\n"), "@main") > 0);
    CHECK(p.count && p.ids[0] == E1067);
    p.count = 0;
    CHECK(tkt_recheck(k, "let x = 1\nx = 2\n", 16, "@main") > 0 && p.ids[0] == E1108);
    p.count = 0;
    CHECK(tkt_recheck(k, typed, sizeof typed - 1, "@main") == 0);
    limits = k->limits;
    limits.instructions = 20;
    tkt_limits(k, &limits);
    CHECK(tkt_recheck(k, spinning, sizeof spinning - 1, "@main") < 0);
    CHECK(tkt_operationerror(k) == TKT_OP_TYPEFUNC && p.count == 0);
    tkt_limits(k, NULL);
    CHECK(tkt_recheck(k, typed, sizeof typed - 1, "@main") == 0);
    /* Cycles terminate, repair propagates, and fresh/incremental agree. */
    p.dep = "import \"a\" as A\npublic let n = 1\n";
    CHECK(tkt_recheck(k, p.dep, strlen(p.dep), "@b") == 0);
    CHECK(tkt_depends(k, "@b", "@a") == 1 && tkt_depends(k, "@a", "@b") == 1);
    p.definitions = "let supplied: String\n";
    tkt_revisions(k, 1, 1);
    p.count = 0;
    CHECK(tkt_recheck(k, "let q: Double = supplied\n", strlen("let q: Double = supplied\n"), "@main") == 1);
    CHECK(p.count == 1 && p.ids[0] == E1002);
    tkt_revisions(k, 2, 2);
    CHECK(tkt_check(k, initial, sizeof initial - 1, "@main") == 0);
    {
    uint32_t livevars = 0;
    for (i = 0; i < 30; i++) {
        const char *narrowed = "public func choose<T>(_ value: T?) -> T? { if value != nil { return value }\nreturn nil }\n";
        CHECK(tkt_recheck(k, narrowed, strlen(narrowed), "@main") == 0);
        if (i == 0) livevars = k->vars.n;
        else CHECK(k->vars.n == livevars);
    }
    }
    CHECK(tkt_checkerbytes(k) < originalbytes * 12);
    {
        const char *inputs[] = {"  let value=1\n", "let value = 1\n"};
        tkt_Format format = {4, 0};
        char err[300];
        for (i = 0; i < 2; i++) {
            Out formatted = {0};
            CHECK(tkt_format(inputs[i], strlen(inputs[i]), &format, analysiswrite, &formatted, err, sizeof err));
            CHECK(formatted.s && strcmp(formatted.s, "let value = 1\n") == 0);
            free(formatted.s);
        }
    }
    {
        const char *dynamic = "plugin()\nplugin()\n";
        uint32_t start, end;
        p.count = 0;
        CHECK(tkt_check(k, dynamic, strlen(dynamic), "@dynamic") == 0 && p.count == 0);
        CHECK(tkt_unknowncall(k, "@dynamic", &start, &end) && start == 0 && end == 6);
        CHECK(tkt_recheck(k, "let clean = 1\n", 14, "@dynamic") == 0);
        CHECK(!tkt_unknowncall(k, "@dynamic", &start, &end));
    }
    memset(&d, 0, sizeof d);
    d.chunk = "@main"; d.message = "changed wording"; d.id = E1002; d.severity = TKT_ERROR;
    tkt_renderdiagnostic(&d, 1, 2, NULL, 0, analysiswrite, &output);
    CHECK(strstr(output.s, "error[E1002]: changed wording\n  --> main:1:2"));
    free(output.s);
    memset(&output, 0, sizeof output);
    d.id = W1008;
    d.severity = TKT_WARNING;
    d.message = "import 'Unused' is never used";
    tkt_renderdiagnostic(&d, 2, 1, NULL, 0, analysiswrite, &output);
    CHECK(strstr(output.s, "warn[W1008]: import 'Unused' is never used"));
    CHECK(strstr(output.s, "UnusedImport") == NULL);
    free(output.s);
    memset(&output, 0, sizeof output);
    d.severity = TKT_ERROR;
    tkt_renderdiagnostic(&d, 2, 1, NULL, 0, analysiswrite, &output);
    CHECK(strstr(output.s, "error[W1008]: import 'Unused' is never used"));
    free(output.s);
    tkt_checkerfree(k);
}


/* ---- A registered module's definition file: generic types with a pack,
   a native type's ancestry, a keyword export
   (docs/language/type-annotations.md, docs/toolchain/check.md). ---- */

static const char defsource[] =
    "protocol Signal<each Args> {\n"
    "    func emit(_ args: each Args)\n"
    "    func connect(_ handler: (each Args) -> ())\n"
    "}\n"
    "let Signal: <each A>() -> Signal<each A>\n"
    "protocol Shape { func area() -> Double }\n"
    "protocol Circle: Shape { func radius() -> Double }\n"
    "let circle: () -> Circle\n"
    "let defer: (Double) -> Double\n"; /* a keyword names an export */

typedef struct DefsProbe {
    int errors;
    unsigned lines[16];
    int longcycle;
} DefsProbe;

static int defsmodule(void *ud, const char *from, const char *name, tkt_ModuleSrc *out)
{
    (void)ud;
    (void)from;
    memset(out, 0, sizeof *out);
    if (*name == 0)
        out->types = "let print: (Any...) -> ()\n";
    else if (strcmp(name, "Defs") == 0)
        out->types = defsource;
    return out->types != NULL;
}

static void defsreport(void *ud, const tkt_Diagnostic *d)
{
    DefsProbe *p = (DefsProbe *)ud;
    if (d->severity != TKT_ERROR)
        return;
    if (p->errors < 16)
        p->lines[p->errors] = d->line;
    p->errors++;
}

/* The environment: Defs's members are globals of env.tork only. */
static const char *defsenvironment(void *ud, const char *chunk)
{
    (void)ud;
    return strcmp(chunk, "env.tork") == 0 ? "Defs" : NULL;
}

static int defsload(void *ud, const char *from, const char *path, char **src, size_t *len, char **chunk)
{
    /* Outside env.tork, circle is unknown: Any, so this is no error. */
    static const char shared[] = "public func size() -> String { circle().radius() }\n";
    (void)ud;
    (void)from;
    (void)path;
    *chunk = (char *)malloc(12);
    strcpy(*chunk, "shared.tork");
    if (src) {
        *len = sizeof shared - 1;
        *src = (char *)malloc(sizeof shared);
        memcpy(*src, shared, sizeof shared);
    }
    return 1;
}

/* Two files that import each other, by the identities the checker keys
   modules by: a cycle. */
static const char cyclea[] = "import \"./b\" as B\n"
                             "import Defs\n"
                             "public func ping() -> Double { 1 }\n"
                             "public func echo(_ b: B) -> Double { b.one() }\n"
                             "public func identity(_ c: Defs.Circle) -> Defs.Circle { c }\n";

/* Load the same annotated cycle from any entry, with an optional third file. */
static int cycleload(void *ud, const char *from, const char *path, char **src, size_t *len, char **chunk)
{
    const DefsProbe *p = (const DefsProbe *)ud;
    static const char b[] = "import \"./a\" as A\n"
                            "public func one() -> Double { 1 }\n"
                            "public func wrong(_ a: A) -> String { a.ping() }\n"
                            "public func badArgument(_ a: A) -> Double { a.echo(\"bad\") }\n";
    const char *text = strcmp(path, "./b") == 0 ? b : cyclea;
    const char *identity = strcmp(path, "./b") == 0 ? "b.tork" : "a.tork";
    if (p->longcycle && strcmp(path, "./b") == 0)
        text = "import \"./c\" as C\npublic func one() -> Double { 1 }\n"
               "public func use(_ c: C) -> Double { c.one() }\n";
    if (p->longcycle && strcmp(path, "./c") == 0) {
        text = "import \"./a\" as A\npublic func one() -> Double { 1 }\n"
               "public func wrong(_ a: A) -> Double { a.echo(\"bad\") }\n";
        identity = "c.tork";
    }
    (void)from;
    *chunk = (char *)malloc(7);
    strcpy(*chunk, identity);
    if (src) {
        *len = strlen(text);
        *src = (char *)malloc(*len + 1);
        memcpy(*src, text, *len + 1);
    }
    return 1;
}

static void definitions(void)
{
    static const char src[] =
        "import Defs\n"
        "let onTap: Defs.Signal = Defs.Signal()\n"
        "let onHit: Defs.Signal<String, Double> = Defs.Signal()\n"
        "let ready = Defs.Signal()\n"
        "onTap.emit()\n"
        "onHit.emit(\"enemy\", 3.0)\n"
        "onHit.connect { name, damage in print(name.uppercased(), damage + 1) }\n"
        "ready.emit()\n"
        "func area(_ s: Defs.Shape) -> Double { s.area() }\n"
        "print(area(Defs.circle()), Defs.defer(1))\n"
        "onTap.emit(5)\n"
        "onHit.emit(\"enemy\")\n"
        "onHit.emit(3.0, 3.0)\n"
        "ready.emit(1)\n"
        "onHit.connect { name, damage in print(damage.uppercased()) }\n";
    DefsProbe p;
    tkt_CheckHost host;
    K *k;
    memset(&p, 0, sizeof p);
    memset(&host, 0, sizeof host);
    host.module = defsmodule;
    host.diagnostic = defsreport;
    host.ud = &p;
    k = tkt_checker(&host);
    CHECK(k && tkt_check(k, src, sizeof src - 1, "defs.tork") == 5);
    CHECK(p.errors == 5 && p.lines[0] == 11 && p.lines[1] == 12 && p.lines[2] == 13 && p.lines[3] == 14 &&
          p.lines[4] == 15);
    tkt_checkerfree(k);

    /* Inside an import cycle, a module's interface comes from its public
       declarations' annotations (docs/language/modules.md). */
    {
        memset(&p, 0, sizeof p);
        host.load = cycleload;
        k = tkt_checker(&host);
        CHECK(k && tkt_check(k, cyclea, sizeof cyclea - 1, "a.tork") == 0);
        CHECK(tkt_diagnostics(k, "b.tork", defsreport, &p) >= 0 && p.errors == 2 && p.lines[0] == 3 && p.lines[1] == 4);
        tkt_checkerfree(k);
        /* Three modules require publishing every loading interface before
           the innermost body checks a parameter of the outermost one. */
        {
            const char *entries[] = {"./a", "./b", "./c"};
            unsigned entry;
            for (entry = 0; entry < 3; entry++) {
                char *text, *chunk;
                size_t len;
                memset(&p, 0, sizeof p);
                p.longcycle = 1;
                CHECK(cycleload(&p, "", entries[entry], &text, &len, &chunk));
                k = tkt_checker(&host);
                CHECK(k && tkt_check(k, text, len, chunk) == (entry == 2 ? 1 : 0));
                p.errors = 0;
                CHECK(tkt_diagnostics(k, "c.tork", defsreport, &p) >= 0 && p.errors == 1 && p.lines[0] == 3);
                tkt_checkerfree(k);
                free(text);
                free(chunk);
            }
        }
        host.load = NULL;
    }

    /* Local constructors specialize both parameters and results. Metatype
       forwarding keeps the type, while ordinary values cannot bind T.Type. */
    {
        static const char constructors[] =
            "class Event<each Args> {}\n"
            "let pair: Event<Double, String> = Event()\n"
            "let empty: Event = Event()\n"
            "let bare = Event()\n"
            "let zero: Event = bare\n"
            "class Box<T> { let value: T }\n"
            "let box: Box<Double> = Box(value: 1)\n"
            "class Wrapped<T> { let value: T; init(_ v: T) { self.value = v } }\n"
            "let wrapped: Wrapped<Double> = Wrapped(2)\n"
            "func get<T>(_ type: T.Type) -> T? { nil }\n"
            "func forward<T>(_ type: T.Type) -> T? { get(type) }\n"
            "class Point { let x: Double }\n"
            "let point: Point? = forward(Point)\n"
            "let badBox: Box<Double> = Box(value: \"bad\")\n"
            "let badWrapped: Wrapped<Double> = Wrapped(\"bad\")\n"
            "let number = get(123)\n"
            "let text = get(\"sprite\")\n"
            "let table = get([:])\n"
            "class Other {}\n"
            "func either<T, U>(_ t: T.Type, _ u: U.Type, _ selected: T.Type | U.Type) {}\n"
            "either(Point, Other, Other)\n"
            "either(Point, Other, 123)\n";
        memset(&p, 0, sizeof p);
        k = tkt_checker(&host);
        CHECK(k && tkt_check(k, constructors, sizeof constructors - 1, "constructors.tork") == 6);
        CHECK(p.errors == 6 && p.lines[0] == 14 && p.lines[1] == 15 && p.lines[2] == 16 &&
              p.lines[3] == 17 && p.lines[4] == 18 && p.lines[5] == 22);
        tkt_checkerfree(k);
    }

    /* An environment's names are globals of its file only. */
    {
        static const char env[] = "import \"./shared\" as Shared\n"
                                  "let r: Double = circle().radius() + Double(Shared.size())!\n"
                                  "let wrong: String = circle().radius()\n";
        memset(&p, 0, sizeof p);
        host.environment = defsenvironment;
        host.load = defsload;
        k = tkt_checker(&host);
        CHECK(k && tkt_check(k, env, sizeof env - 1, "env.tork") == 1 && p.errors == 1 && p.lines[0] == 3);
        CHECK(tkt_diagnostics(k, "shared.tork", defsreport, &p) >= 0 && p.errors == 1);
        tkt_checkerfree(k);
    }
}

static void hardening(void)
{
    /* sassign with > 16 targets, recursive intersection overlap, private init/subscript,
       UTF-16 surrogate rejection, and raw-string delimiter cap (> 256 '#'). */
    tkt_CheckHost host;
    tkt_Checker *k;
    static const char bigassign[] =
        "var a1 = 1; var a2 = 1; var a3 = 1; var a4 = 1; var a5 = 1; var a6 = 1; var a7 = 1; var a8 = 1\n"
        "var a9 = 1; var a10 = 1; var a11 = 1; var a12 = 1; var a13 = 1; var a14 = 1; var a15 = 1; var a16 = 1; var a17 = 1\n"
        "a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17 = 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17\n";
    static const char privmembers[] =
        "class Box {\n"
        "    private var items = [1, 2]\n"
        "    private init() {}\n"
        "    private subscript(_ i: Double) -> Double { get { items[i] ?? 0 } }\n"
        "    static func make() -> Double { let b = Box(); return b[1] }\n"
        "}\n";
    static const char surrogate[] = "let s = \"\\u{D800}\"\n";
    char bigraw[320];
    size_t outsize = 0;
    char *bc;
    memset(&host, 0, sizeof host);
    k = tkt_checker(&host);
    CHECK(k && tkt_check(k, bigassign, sizeof bigassign - 1, "@bigassign") == 0);
    CHECK(tkt_check(k, privmembers, sizeof privmembers - 1, "@privmembers") == 0);
    tkt_checkerfree(k);
    bc = tkc_compile(surrogate, sizeof surrogate - 1, "@surrogate", NULL, &outsize);
    CHECK(bc != NULL && outsize > 0 && bc[0] == 0); /* error buffer, not bytecode */
    tkc_free(bc);
    memset(bigraw, '#', 270);
    bigraw[270] = '"';
    bigraw[271] = 'x';
    bigraw[272] = '"';
    bigraw[273] = '\0';
    bc = tkc_compile(bigraw, 273, "@bigraw", NULL, &outsize);
    CHECK(bc != NULL && outsize > 0 && bc[0] == 0); /* error buffer, rejected cleanly */
    tkc_free(bc);

    /* Safety attributes, host effects, and contracts erase to identical bytecode by default
       (zero bytes added), and lower to runtime checks when opt.check_contracts = 1. */
    {
        static const char plain[] =
            "\n\n\n\n\n"
            "func clamp(_ v: Double, _ lo: Double, _ hi: Double) -> Double {\n"
            "    if v < lo { return lo }\n"
            "    if v > hi { return hi }\n"
            "    return v\n"
            "}\n"
            "return clamp(5, 10, 0)\n";
        static const char annotated[] =
            "effect WorldWrite\n"
            "@pure\n"
            "@bounded\n"
            "@requires(lo <= hi)\n"
            "@ensures(result >= lo && result <= hi)\n"
            "func clamp(_ v: Double, _ lo: Double, _ hi: Double) -> Double {\n"
            "    if v < lo { return lo }\n"
            "    if v > hi { return hi }\n"
            "    return v\n"
            "}\n"
            "return clamp(5, 10, 0)\n";
        tkc_Options opt;
        char *bc_plain, *bc_ann, *bc_chk;
        size_t sz_plain = 0, sz_ann = 0, sz_chk = 0;
        memset(&opt, 0, sizeof opt);
        opt.optimize = 1;
        opt.debuginfo = 1;
        bc_plain = tkc_compile(plain, sizeof plain - 1, "@c", &opt, &sz_plain);
        bc_ann = tkc_compile(annotated, sizeof annotated - 1, "@c", &opt, &sz_ann);
        CHECK(bc_plain && bc_ann && sz_plain > 4 && sz_plain == sz_ann && memcmp(bc_plain, bc_ann, sz_plain) == 0);
        opt.check_contracts = 1;
        bc_chk = tkc_compile(annotated, sizeof annotated - 1, "@c", &opt, &sz_chk);
        CHECK(bc_chk && sz_chk > sz_ann && bc_chk[0] != 0);
        tkc_free(bc_plain);
        tkc_free(bc_ann);
        tkc_free(bc_chk);
    }
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : ".";
    selective_imports();
    analysis();
    definitions();
    runfile(root, "tests/conformance/lexer.cases");
    runfile(root, "tests/conformance/parser.cases");
    runfile(root, "tests/conformance/resolver.cases");
    samples(root);
    oom();
    nesting();
    hardening();
    if (failures) {
        fprintf(stderr, "%d front-end case(s) failed\n", failures);
        return 1;
    }
    return 0;
}
