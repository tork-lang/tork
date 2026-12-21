/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Faults in the completed-result host must never publish partial success. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../toolchain/cli/cli.h"
#include "../../libtork/src/compiler/tools/tkt_check.h"

static size_t failafter = SIZE_MAX;
static int injected;
static int failhost(void)
{
    if (failafter == SIZE_MAX) return 0;
    if (failafter) { failafter--; return 0; }
    failafter = SIZE_MAX;
    injected = 1;
    return 1;
}
static void *hostmalloc(size_t n) { return failhost() ? NULL : malloc(n); }
static void *hostrealloc(void *p, size_t n) { return failhost() ? NULL : realloc(p, n); }

static const char *changingpath, *replacement;
static int changeread, reads;
static char *hostreadfile(const char *path, size_t *len)
{
    if (changingpath && !strcmp(path, changingpath) && ++reads == changeread)
        assert(cli_writefile(path, replacement, strlen(replacement)));
    return cli_readfile(path, len);
}
static int dropcompletion;
static int hostcheck(tkt_Checker *k, const char *src, size_t len, const char *chunk)
{
    int n = tkt_check(k, src, len, chunk);
    if (n >= 0 && dropcompletion) {
        File *f;
        for (f = k->files; f; f = f->next) if (!f->dead && !strcmp(f->chunk, chunk)) {
            if (dropcompletion == 1) f->checked = 0;
            else f->dead = 1;
            break;
        }
        dropcompletion = 0;
    }
    return n;
}

#define malloc hostmalloc
#define realloc hostrealloc
#define cli_readfile hostreadfile
#define checkfile hostcheckfile
#define tkt_check hostcheck
#include "../../toolchain/check/run.c"
#undef malloc
#undef realloc
#undef cli_readfile
#undef checkfile
#undef tkt_check

static int cancelnow(void *ud) { (void)ud; return 1; }
static int invariantload(void *ud, const char *from, const char *path, char **src, size_t *len, char **chunk)
{
    Run *run = (Run *)ud;
    (void)from; (void)path; (void)src; (void)len; (void)chunk;
    kabort(run->checker, TKT_OP_INVARIANT);
    return 0;
}
static void expecterror(Run *run, Buf *out, const char *reason, const char *snapshot)
{
    Json *response = json_parse(out->p, out->n);
    const Json *data = json_get(response, "data"), *error = json_get(data, "error");
    assert(response && error && data->child == error && !error->next);
    assert(!strcmp(json_str(error, "reason"), reason));
    assert(!strcmp(run->snapshot, snapshot));
    json_free(response); buf_free(out);
}

int main(int argc, char **argv)
{
    Run run;
    Buf out = {0}, source = {0};
    char file[CLI_MAXPATH], rc[CLI_MAXPATH], snapshot[128];
    char *paths[] = {file};
    size_t i;
    int resource;
    static const char clean[] = "let value: Double = 1\nprint(value)\n";
    static const char edited[] = "let value: Double = 2\nprint(value)\n";
    assert(argc == 2);
    assert(cli_mkdirs(argv[1]));
    snprintf(file, sizeof file, "%s/main.tork", argv[1]);
    snprintf(rc, sizeof rc, "%s/.torkrc", argv[1]);
    assert(cli_writefile(rc, "{\"lint\":{\"*\":\"off\"}}", strlen("{\"lint\":{\"*\":\"off\"}}")));
    memset(&run, 0, sizeof run);
    assert(cli_realpath(".", run.root, sizeof run.root));
    strcpy(run.nonce, "test-process");
    out.limit = CHECK_BYTES;
    assert(cli_writefile(file, clean, sizeof clean - 1));
    assert(operation(&run, paths, 1, 1, &out, 0) == 0);
    buf_free(&out);
    strcpy(snapshot, run.snapshot);
    assert(cli_writefile(file, edited, sizeof edited - 1));
    tkt_failallocation(run.checker, 0);
    assert(operation(&run, paths, 1, 1, &out, 0) == 2);
    expecterror(&run, &out, "checker-failure", snapshot);

    for (resource = 1; resource <= 2; resource++) {
        assert(cli_writefile(file, clean, sizeof clean - 1));
        assert(operation(&run, paths, 1, 1, &out, 0) == 0); buf_free(&out);
        strcpy(snapshot, run.snapshot);
        dropcompletion = resource;
        assert(operation(&run, paths, 1, 1, &out, 0) == 2);
        expecterror(&run, &out, "checker-failure", snapshot);
    }

    /* Every independently metered resource travels through the same
       operation-error envelope, without a clean or partially listed file. */
    for (resource = 0; resource < 5; resource++) {
        tkt_Limits limits = {SIZE_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
        const char *next = resource == 4 ? "type func Same(_ t: Type) -> Type { return t }\nlet n: Same<Double> = 1\n" : edited;
        assert(cli_writefile(file, clean, sizeof clean - 1));
        assert(operation(&run, paths, 1, 1, &out, 0) == 0); buf_free(&out);
        strcpy(snapshot, run.snapshot);
        if (resource == 0) limits.memory = 0;
        if (resource == 1) limits.work = 0;
        if (resource == 2) limits.types = 0;
        if (resource == 3) limits.dependencies = 0;
        if (resource == 4) limits.instructions = 0;
        tkt_limits(run.checker, &limits);
        assert(cli_writefile(file, next, strlen(next)));
        assert(operation(&run, paths, 1, 1, &out, 0) == 2);
        expecterror(&run, &out, "analysis-budget", snapshot);
    }
    assert(cli_writefile(file, clean, sizeof clean - 1));
    assert(operation(&run, paths, 1, 1, &out, 0) == 0); buf_free(&out);
    strcpy(snapshot, run.snapshot);
    tkt_cancel(run.checker, cancelnow, NULL);
    assert(operation(&run, paths, 1, 1, &out, 0) == 2);
    expecterror(&run, &out, "cancelled", snapshot);

    assert(operation(&run, paths, 1, 1, &out, 0) == 0); buf_free(&out);
    strcpy(snapshot, run.snapshot);
    run.checker->host.load = invariantload;
    assert(cli_writefile(file, "import \"./required\" as Required\nprint(Required)\n", strlen("import \"./required\" as Required\nprint(Required)\n")));
    assert(operation(&run, paths, 1, 1, &out, 0) == 2);
    expecterror(&run, &out, "checker-failure", snapshot);

    for (i = 0; i < 30; i++) {
        char line[80];
        snprintf(line, sizeof line, "let bad%lu: Double = \"x\"\n", (unsigned long)i);
        check_text(&source, line);
    }
    assert(cli_writefile(file, source.p, source.n));
    out.limit = 512;
    assert(operation(&run, paths, 1, 1, &out, 0) == 2);
    expecterror(&run, &out, "truncated", snapshot);
    buf_free(&source); out.limit = CHECK_BYTES;

    /* Fail every host allocation in a complete request, then recover with
       the same process-local state. Core allocation sweeps are in front_test. */
    assert(cli_writefile(file, clean, sizeof clean - 1));
    for (i = 0; i < 256; i++) {
        int status;
        assert(operation(&run, paths, 1, 1, &out, 0) == 0); buf_free(&out);
        strcpy(snapshot, run.snapshot);
        injected = 0; failafter = i;
        status = operation(&run, paths, 1, 1, &out, 0);
        failafter = SIZE_MAX;
        if (!injected) { assert(status == 0); buf_free(&out); break; }
        assert(status == 2);
        expecterror(&run, &out, "checker-failure", snapshot);
    }
    assert(i < 256);
    {
        tkt_Limits limits = {SIZE_MAX, UINT64_MAX, UINT64_MAX, 1, UINT64_MAX};
        tkt_limits(run.checker, &limits);
        /* Independent completed-scope observations start fresh meters;
           previous requests cannot consume this request's dependency budget. */
        assert(operation(&run, paths, 1, 1, &out, 0) == 0); buf_free(&out);
        assert(operation(&run, paths, 1, 1, &out, 0) == 0); buf_free(&out);
        tkt_limits(run.checker, NULL);
    }
    {
        char canonical[CLI_MAXPATH];
        assert(cli_realpath(file, canonical, sizeof canonical));
        strcpy(snapshot, run.snapshot);
        changingpath = canonical; replacement = edited; changeread = 3; reads = 0;
        assert(operation(&run, paths, 1, 1, &out, 0) == 2 && reads == 3);
        changingpath = NULL;
        expecterror(&run, &out, "unavailable-input", snapshot);
        assert(operation(&run, paths, 1, 1, &out, 0) == 0); buf_free(&out);
        strcpy(snapshot, run.snapshot);
        assert(cli_realpath(rc, canonical, sizeof canonical));
        changingpath = canonical; replacement = "{\"lint\":{\"*\":\"off\",\"W1006\":\"error\"}}"; changeread = 1; reads = 0;
        assert(operation(&run, paths, 1, 1, &out, 0) == 2 && reads == 1);
        changingpath = NULL;
        expecterror(&run, &out, "unavailable-input", snapshot);
    }
    strcpy(snapshot, run.snapshot);
    evict(&run);
    assert(!strcmp(snapshot, run.snapshot));
    assert(cli_writefile(file, edited, sizeof edited - 1));
    assert(operation(&run, paths, 1, 1, &out, 0) == 0);
    assert(strcmp(snapshot, run.snapshot));
    buf_free(&out);
    {
        /* A failed candidate analysis is an operation error that keeps the
           retained analysis and snapshot; the next candidate still works. */
        static const char *const texts[] = {"3", "\"x\""};
        int k;
        strcpy(snapshot, run.snapshot);
        for (k = 0; k < 2; k++) {
            Edit *edit = (Edit *)calloc(1, sizeof *edit);
            const Input *in = run.snapsources.p;
            assert(edit && run.snapsources.n == 1);
            edit->in = in;
            edit->start = (size_t)(strchr(in->src, '2') - in->src);
            edit->end = edit->start + 1;
            edit->len = strlen(texts[k]);
            edit->text = (char *)malloc(edit->len + 1);
            assert(edit->text);
            memcpy(edit->text, texts[k], edit->len + 1);
            run.reason = NULL;
            if (k == 0) {
                tkt_failallocation(run.checker, 0);
                assert(verifyedits(&run, edit, 1, 1, &out) == 2);
                expecterror(&run, &out, "checker-failure", snapshot);
                tkt_failallocation(run.checker, SIZE_MAX);
            } else {
                assert(verifyedits(&run, edit, 1, 1, &out) == 1);
                assert(strstr(out.p, "\"E1002\"") && !strcmp(run.snapshot, snapshot));
                buf_free(&out);
            }
        }
        assert(operation(&run, paths, 1, 1, &out, 0) == 0);
        buf_free(&out);
    }
    evict(&run); pathsfree(&run.scope);
    printf("checker host faults ok: %lu allocation sites, all budgets, invariant failure, cancellation, truncation, changing inputs and eviction\n", (unsigned long)i);
    return 0;
}
