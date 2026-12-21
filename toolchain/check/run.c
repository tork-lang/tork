/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Completed checks and sequential JSONL, using the retained tooling session. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "contract.h"
#include "patch.h"

int tkt_defmodule(const char *name, tkt_ModuleSrc *out);

typedef struct Paths { char **p; int n, cap; } Paths;
typedef struct Input {
    char *chunk, *src, *display;
    size_t len;
} Input;
typedef struct Inputs { Input *p; int n, cap; size_t bytes; } Inputs;
typedef struct Run {
    tkt_Checker *checker;
    char root[CLI_MAXPATH], nonce[96], snapshot[128];
    Paths scope, updated;
    Inputs configs, sources;
    Inputs snapsources, snapconfigs;  /* the latest completed snapshot's exact inputs */
    uint64_t configuration, serial;
    int unstable, strict;
    const char *reason;
    char message[CLI_MAXPATH + 160];
} Run;

static void failure(Run *r, const char *reason, const char *message, const char *path)
{
    if (r->reason) return;
    r->reason = reason;
    snprintf(r->message, sizeof r->message, "%.2000s%s%.2000s", message, path ? ": " : "", path ? path : "");
}
static int cancelled(Run *r)
{
    if (cli_cancelled(NULL)) failure(r, "cancelled", "Check cancelled; run the check again", NULL);
    return r->reason != NULL;
}
static char *copy(Run *r, const char *s, size_t n)
{
    char *p;
    if (n > CHECK_BYTES) { failure(r, "analysis-budget", "Input preparation exceeds its memory budget", NULL); return NULL; }
    p = (char *)malloc(n + 1);
    if (!p) { failure(r, "checker-failure", "Not enough memory to prepare the check", NULL); return NULL; }
    memcpy(p, s, n); p[n] = 0;
    return p;
}
static int haspath(const Paths *p, const char *s)
{
    int i;
    for (i = 0; i < p->n; i++) if (strcmp(p->p[i], s) == 0) return 1;
    return 0;
}
static void pathadd(Run *r, Paths *p, const char *s)
{
    char *c;
    if (r->reason || haspath(p, s)) return;
    if (p->n == p->cap) {
        int cap = p->cap ? p->cap * 2 : 32;
        char **next;
        if ((size_t)cap > CHECK_BYTES / CLI_MAXPATH) { failure(r, "analysis-budget", "Too many scope paths", NULL); return; }
        next = (char **)realloc(p->p, (size_t)cap * sizeof *next);
        if (!next) { failure(r, "checker-failure", "Not enough memory to collect paths", NULL); return; }
        p->p = next; p->cap = cap;
    }
    c = copy(r, s, strlen(s));
    if (c) p->p[p->n++] = c;
}
static void pathsfree(Paths *p) { cli_freelist(p->p, p->n); memset(p, 0, sizeof *p); }
static int bypath(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int byinput(const void *a, const void *b)
{
    const Input *x = (const Input *)a, *y = (const Input *)b;
    return strcmp(x->display ? x->display : x->chunk, y->display ? y->display : y->chunk);
}
static Input *inputfind(Inputs *in, const char *chunk)
{
    int i;
    for (i = 0; i < in->n; i++) if (strcmp(in->p[i].chunk, chunk) == 0) return &in->p[i];
    return NULL;
}
static void inputsfree(Inputs *in)
{
    int i;
    for (i = 0; i < in->n; i++) { free(in->p[i].chunk); free(in->p[i].src); free(in->p[i].display); }
    free(in->p); memset(in, 0, sizeof *in);
}
static void inputadd(Run *r, Inputs *in, const char *chunk, const char *src, size_t len)
{
    Input v = {0};
    if (r->reason || inputfind(in, chunk)) return;
    if (len > CHECK_BYTES - in->bytes) { failure(r, "analysis-budget", "Source preparation exceeds its memory budget", NULL); return; }
    if (in->n == in->cap) {
        int cap = in->cap ? in->cap * 2 : 32;
        Input *p;
        if ((size_t)cap > CHECK_BYTES / sizeof *p) { failure(r, "analysis-budget", "Too many required inputs", NULL); return; }
        p = (Input *)realloc(in->p, (size_t)cap * sizeof *p);
        if (!p) { failure(r, "checker-failure", "Not enough memory to collect sources", NULL); return; }
        in->p = p; in->cap = cap;
    }
    v.chunk = copy(r, chunk, strlen(chunk)); v.src = copy(r, src ? src : "", len); v.len = len;
    if (!v.chunk || !v.src) { free(v.chunk); free(v.src); return; }
    in->p[in->n++] = v; in->bytes += len;
}

/* Canonical absolute paths stay private; public paths are relative to cwd. */
void check_relative(const char *root, const char *path, char *out, size_t cap)
{
    const char *a = root, *b = path, *sa = a, *sb = b;
    size_t n = 0;
    while (*a && *b && *a == *b) { if (*a == '/') { sa = a + 1; sb = b + 1; } a++; b++; }
    if (*a == 0 && (*b == '/' || *b == 0)) { sb = b + (*b == '/'); sa = a; }
    if (*b == 0 && *a == '/') { sa = a + 1; sb = b; }
    for (a = sa; *a; a++) if (*a == '/') { if (n + 3 < cap) { memcpy(out + n, "../", 3); n += 3; } }
    if (*sa && n + 3 < cap) { memcpy(out + n, "../", 3); n += 3; }
    snprintf(out + n, cap - n, "%s", *sb ? sb : (n ? "" : "."));
}

static void relative(const Run *r, const char *path, char *out, size_t cap)
{
    check_relative(r->root, path, out, cap);
}

/* Resolve a workspace path. A relative path is joined to the canonical root
   first: realpath of a relative path recomputes the working directory on
   every call, which dominated large checks (R1). */
static int resolvepath(const Run *r, const char *path, char *out, size_t cap)
{
    char joined[CLI_MAXPATH];
    if (path[0] != '/' && r->root[0]) {
        int n = snprintf(joined, sizeof joined, "%s/%s", strcmp(r->root, "/") ? r->root : "", path);
        if (n < 0 || (size_t)n >= sizeof joined) return 0;
        path = joined;
    }
    return cli_realpath(path, out, cap);
}

static void selectpaths(Run *r, char **paths, int n, Paths *files)
{
    Paths pending = {0}, visited = {0};
    int i;
    if (!n) {
        static const char *const defaults[] = {"Package.tork", "Sources", "Tests", "Benchmarks"};
        for (i = 0; i < 4; i++) if (i == 0 || cli_isdir(defaults[i])) pathadd(r, &pending, defaults[i]);
    } else for (i = 0; i < n; i++) pathadd(r, &pending, paths[i]);
    for (i = 0; i < pending.n && !cancelled(r); i++) {
        char abs[CLI_MAXPATH];
        const char *path = pending.p[i];
        if (!resolvepath(r, path, abs, sizeof abs)) { failure(r, "unavailable-input", "Cannot resolve required input; supply a readable file or directory", path); break; }
        if (!json_utf8(abs, strlen(abs))) { failure(r, "unavailable-input", "Required paths must use UTF-8; supply a representable path", path); break; }
        if (cli_isdir(abs)) {
            char **names;
            int j, count;
            if (haspath(&visited, abs)) continue;
            pathadd(r, &visited, abs);
            names = cli_listdir(abs, &count);
            if (!names) { failure(r, "unavailable-input", "Cannot enumerate required directory", path); break; }
            for (j = 0; j < count && !cancelled(r); j++) {
                char child[CLI_MAXPATH];
                int length, kind;
                if (names[j][0] == '.') continue;
                length = snprintf(child, sizeof child, "%s/%s", abs, names[j]);
                if (length < 0 || (size_t)length >= sizeof child) { failure(r, "unavailable-input", "Required path is too long", abs); break; }
                kind = cli_filekind(child);
                if (kind < 0) { failure(r, "unavailable-input", "Cannot inspect required directory entry", child); break; }
                if (kind == 2 || cli_endswith(child, ".tork")) pathadd(r, &pending, child);
            }
            cli_freelist(names, count);
        } else if (cli_isfile(abs)) pathadd(r, files, abs);
        else failure(r, "unavailable-input", "Required input is not a regular file or directory", path);
    }
    if (files->n > 1) qsort(files->p, (size_t)files->n, sizeof *files->p, bypath);
    pathsfree(&visited); pathsfree(&pending);
}

/* Keep exact bytes as well as revisions, and check them before publication. */
/* Paths reaching here are canonical files (selectpaths and loadsource resolve
   them), so their ancestry is a string split; resolving each again with
   realpath dominated the run (docs/toolchain/check.md, R1). */
static int ancestry(const char *path, char dirs[][CLI_MAXPATH], int max)
{
    char abs[CLI_MAXPATH], *slash;
    int n = 0;
    if (path[0] != '/' || strlen(path) >= sizeof abs || !cli_isfile(path)) return cli_rcdirs(path, dirs, max);
    strcpy(abs, path);
    *strrchr(abs, '/') = 0;
    while (n < max) {
        snprintf(dirs[n++], CLI_MAXPATH, "%s", abs[0] ? abs : "/");
        slash = strrchr(abs, '/');
        if (slash == NULL || abs[0] == 0) break;
        *slash = 0;
    }
    return n;
}

static void configuration(Run *r, const char *path)
{
    char dirs[CLI_MAXRC][CLI_MAXPATH];
    int i, n = ancestry(path, dirs, CLI_MAXRC);
    if (!n || n == CLI_MAXRC) { failure(r, "unavailable-input", "Cannot enumerate configuration ancestry", path); return; }
    for (i = 0; i < n && !cancelled(r); i++) {
        char file[CLI_MAXPATH];
        size_t len = 0;
        const char *src;
        int bad = 0, length = snprintf(file, sizeof file, "%s/.torkrc", dirs[i]);
        if (length < 0 || (size_t)length >= sizeof file) { failure(r, "unavailable-input", "Configuration path is too long", dirs[i]); return; }
        if (inputfind(&r->configs, file)) continue;
        (void)cli_rc(dirs[i], &bad);
        if (bad) { failure(r, "unavailable-input", "Configuration must be a readable JSON object; repair it and check again", file); return; }
        src = cli_rcsource(dirs[i], &len);
        /* A missing file is recorded with len SIZE_MAX, distinct from empty. */
        inputadd(r, &r->configs, file, src, src ? len : 0);
        if (!src && !r->reason) r->configs.p[r->configs.n - 1].len = SIZE_MAX;
    }
}
static uint64_t configrevision(Run *r)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    int i;
    if (r->configs.n > 1) qsort(r->configs.p, (size_t)r->configs.n, sizeof *r->configs.p, byinput);
    for (i = 0; i < r->configs.n; i++) {
        const Input *in = &r->configs.p[i];
        const unsigned char *p;
        size_t j;
        if (in->len == SIZE_MAX) continue;
        for (p = (const unsigned char *)in->chunk; *p; p++) { hash ^= *p; hash *= UINT64_C(1099511628211); }
        for (j = 0; j < in->len; j++) { hash ^= (unsigned char)in->src[j]; hash *= UINT64_C(1099511628211); }
        hash ^= 255; hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static void retained(void *ud, const char *chunk, const char *src, size_t len)
{
    Run *r = (Run *)ud;
    inputadd(r, &r->sources, chunk, src, len);
}
static int loadsource(void *ud, const char *from, const char *path, char **src, size_t *len, char **chunk)
{
    Run *r = (Run *)ud;
    char dir[CLI_MAXPATH], file[CLI_MAXPATH], abs[CLI_MAXPATH];
    const char *f = from[0] == '@' ? from + 1 : from, *slash = strrchr(f, '/');
    int resolved;
    if (cancelled(r)) return 0;
    if (slash) snprintf(dir, sizeof dir, "%.*s", (int)(slash - f), f);
    else strcpy(dir, ".");
    if (from[0] != '@') {
        /* A host module's definition file has no path of its own
           (docs/toolchain/check.md#definition-files). */
        failure(r, "unavailable-input", "A definition file cannot import other files; declare the types in it", from);
        return 0;
    }
    resolved = cli_resolve(dir, path, file, sizeof file);
    if (resolved == -2) return TKT_LOAD_DYNAMIC;
    configuration(r, f);
    if (r->reason) return 0;
    if (resolved != 1 || !cli_realpath(file, abs, sizeof abs)) {
        failure(r, "missing-dependency", "Cannot resolve required source import; restore the dependency or correct its path", path);
        return 0;
    }
    if (!cli_isfile(abs)) { failure(r, "unavailable-input", "Required dependency is not a readable source file", abs); return 0; }
    if (!json_utf8(abs, strlen(abs))) { failure(r, "unavailable-input", "Required import paths must use UTF-8", path); return 0; }
    configuration(r, abs);
    if (r->reason) return 0;
    *chunk = (char *)malloc(strlen(abs) + 2);
    if (!*chunk) { failure(r, "checker-failure", "Not enough memory for an import path", NULL); return 0; }
    (*chunk)[0] = '@'; strcpy(*chunk + 1, abs);
    if (src) {
        *src = cli_readfile(abs, len);
        if (!*src) { free(*chunk); *chunk = NULL; failure(r, "unavailable-input", "Cannot read required dependency", abs); return 0; }
    }
    return 1;
}
static int module(void *ud, const char *from, const char *name, tkt_ModuleSrc *out)
{
    const char *error;
    int found = check_module(from, name, out, &error);
    if (error != NULL) failure((Run *)ud, "unavailable-input", "Package manifest cannot be read", error);
    return found;
}
static void enginefailure(Run *r)
{
    int error = tkt_operationerror(r->checker);
    const char *reason = error == TKT_OP_CANCELLED ? "cancelled" :
                         error == TKT_OP_INPUT ? "unavailable-input" :
                         error >= TKT_OP_MEMORY && error <= TKT_OP_TYPEFUNC ? "analysis-budget" : "checker-failure";
    failure(r, reason, error ? tkt_operationmessage(error) : "Checker could not complete required analysis", NULL);
}
static void evict(Run *r)
{
    tkt_checkerfree(r->checker); r->checker = NULL;
    /* Snapshot identity is retained independently of the evictable cache. */
}
static void engine(Run *r)
{
    tkt_CheckHost host;
    if (r->checker) return;
    memset(&host, 0, sizeof host);
    check_clearmodules();
    host.load = loadsource; host.module = module; host.environment = check_environment; host.ud = r;
    r->checker = tkt_checker(&host);
    if (!r->checker) { failure(r, "checker-failure", "Cannot allocate checker session", NULL); return; }
    tkt_cancel(r->checker, cli_cancelled, NULL);
    tkt_effects(r->checker, r->strict);
}
static void sources(Run *r, const Paths *chunks)
{
    inputsfree(&r->sources);
    if (r->checker && tkt_sources(r->checker, (const char *const *)chunks->p, chunks->n, retained, r) < 0) enginefailure(r);
}
static int samepaths(const Paths *a, const Paths *b)
{
    int i;
    if (a->n != b->n) return 0;
    for (i = 0; i < a->n; i++) if (strcmp(a->p[i], b->p[i])) return 0;
    return 1;
}
static void checkfile(Run *r, const char *chunk, const char *src, size_t len)
{
    if (!cancelled(r) && tkt_check(r->checker, src, len, chunk) < 0) enginefailure(r);
}
/* The first input whose disk bytes differ from the analyzed ones, or NULL. */
static const char *changedinput(Run *r, const Inputs *in, int configs)
{
    int i;
    for (i = 0; i < in->n && !cancelled(r); i++) {
        const Input *input = &in->p[i];
        const char *path = configs ? input->chunk : input->chunk + 1;
        size_t len = 0;
        char *src = cli_readfile(path, &len);
        int same = input->len == SIZE_MAX ? !src && !cli_exists(path) : src && len == input->len && memcmp(src, input->src, len) == 0;
        free(src);
        if (!same) return path;
    }
    return NULL;
}
static void revalidate(Run *r, const Inputs *in, int configs)
{
    const char *path = changedinput(r, in, configs);
    if (path) failure(r, "unavailable-input", "Required input changed or became unavailable during analysis; check again", path);
}

/* Update roots, then changed members of the actual current closure. Every
   replacement invalidates dependencies; no stale unrelated roots are checked. */
static void analyze(Run *r, const Paths *files, const Paths *chunks)
{
    int i, changed;
    uint64_t revision;
    if (!samepaths(files, &r->scope) || (r->checker && tkt_checkerbytes(r->checker) > ((size_t)256 << 20))) evict(r);
    sources(r, chunks);
    for (i = 0; i < files->n && !r->reason; i++) configuration(r, files->p[i]);
    for (i = 0; i < r->sources.n && !r->reason; i++) {
        if (!cli_isfile(r->sources.p[i].chunk + 1)) { evict(r); inputsfree(&r->sources); break; }
        configuration(r, r->sources.p[i].chunk + 1);
    }
    if (r->reason) return;
    revision = configrevision(r);
    engine(r);
    if (r->reason) return;
    tkt_revisions(r->checker, revision, 1); /* embedded definitions are immutable in this process */
    for (i = 0; i < files->n && !cancelled(r); i++) {
        size_t len;
        char *src = cli_readfile(files->p[i], &len);
        if (!src) failure(r, "unavailable-input", "Cannot read required source", files->p[i]);
        else { checkfile(r, chunks->p[i], src, len); free(src); }
    }
    do {
        changed = 0;
        if (r->reason) return;
        sources(r, chunks);
        for (i = 0; i < r->sources.n && !cancelled(r); i++) {
            Input *in = &r->sources.p[i];
            size_t len;
            char *src = cli_readfile(in->chunk + 1, &len);
            configuration(r, in->chunk + 1);
            if (!src) failure(r, "unavailable-input", "Cannot read required source dependency", in->chunk + 1);
            else if (!r->reason && (len != in->len || memcmp(src, in->src, len))) {
                if (haspath(&r->updated, in->chunk)) {
                    r->unstable = 1;
                    failure(r, "unavailable-input", "A source changed repeatedly during analysis; check again when edits finish", in->chunk + 1);
                } else {
                    pathadd(r, &r->updated, in->chunk);
                    if (!r->reason) checkfile(r, in->chunk, src, len);
                    changed = 1;
                }
            }
            free(src);
        }
    } while (changed && !r->reason);
    if (r->reason) return;
    for (i = 0; i < chunks->n; i++)
        if (!inputfind(&r->sources, chunks->p[i])) {
            failure(r, "checker-failure", "Required source has no completed analysis", chunks->p[i] + 1);
            return;
        }
    {
        Inputs previous = r->configs;
        memset(&r->configs, 0, sizeof r->configs);
        for (i = 0; i < r->sources.n && !r->reason; i++) configuration(r, r->sources.p[i].chunk + 1);
        inputsfree(&previous);
    }
    for (i = 0; i < r->sources.n; i++) {
        char display[CLI_MAXPATH * 3];
        relative(r, r->sources.p[i].chunk + 1, display, sizeof display);
        r->sources.p[i].display = copy(r, display, strlen(display));
    }
    if (r->sources.n > 1) qsort(r->sources.p, (size_t)r->sources.n, sizeof *r->sources.p, byinput);
    r->configuration = configrevision(r);
}

static void number(Buf *b, size_t n)
{
    char text[32]; snprintf(text, sizeof text, "%lu", (unsigned long)n); check_text(b, text);
}
static void position(Buf *b, const char *src, size_t len, size_t pos)
{
    size_t i, line = 0, col = 0;
    if (pos > len) pos = len;
    for (i = 0; i < pos; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\n') { line++; col = 0; }
        else if ((c & 0xC0) != 0x80) col += c >= 0xF0 ? 2 : 1;
    }
    check_text(b, "{\"line\":"); number(b, line); check_text(b, ",\"character\":"); number(b, col); check_text(b, "}");
}
static void range(Buf *b, const char *src, size_t len, size_t start, size_t end)
{
    check_text(b, "{\"start\":"); position(b, src, len, start);
    check_text(b, ",\"end\":"); position(b, src, len, end); check_text(b, "}");
}
typedef struct Render { Run *run; Buf *out; int json, count, errors, warnings; } Render;
static void writehuman(void *ud, const char *s, size_t n) { buf_add((Buf *)ud, s, n); }
static void diagnostic(void *ud, const tkt_Diagnostic *d)
{
    Render *render = (Render *)ud;
    Run *r = render->run;
    Buf *b = render->out;
    const tkt_DiagnosticRule *rule = tkt_diagnosticrule(d->id);
    uint32_t i;
    if (!rule || rule->state != TKT_ACTIVE) { failure(r, "checker-failure", "Checker emitted an unregistered diagnostic", NULL); return; }
    if (d->severity == TKT_ERROR) render->errors++; else render->warnings++;
    if (render->json) {
        if (render->count++) check_text(b, ",");
        check_text(b, "{\"code\":"); check_quote(b, rule->code);
        check_text(b, ",\"severity\":"); check_quote(b, d->severity == TKT_ERROR ? "error" : "warning");
        check_text(b, ",\"message\":"); check_quote(b, d->message);
        check_text(b, ",\"range\":"); range(b, d->src, d->len, d->start, d->end);
        if (d->nrelated) {
            int first = 1;
            check_text(b, ",\"related\":[");
            for (i = 0; i < d->nrelated; i++) {
                const tkt_Evidence *e = &d->related[i];
                const char *src;
                size_t len;
                char file[CLI_MAXPATH * 3];
                if (!tkt_evidencesource(r->checker, e, &src, &len)) continue;
                if (!first) check_text(b, ",");
                first = 0;
                check_text(b, "{\"message\":"); check_quote(b, tkt_relatedlabel(e->kind)); check_text(b, ",\"at\":{\"file\":");
                if (e->chunk[0] == '@') relative(r, e->chunk + 1, file, sizeof file);
                else snprintf(file, sizeof file, "%s", e->chunk);
                check_quote(b, file); check_text(b, ",\"range\":"); range(b, src, len, e->start, e->end); check_text(b, "}}");
            }
            check_text(b, "]");
        }
        check_text(b, "}");
    } else {
        char file[CLI_MAXPATH * 3];
        relative(r, d->chunk + (d->chunk[0] == '@'), file, sizeof file);
        tkt_renderdiagnostic(d, d->line, d->col, file, cli_color(), writehuman, b);
    }
}
static int results(Run *r, int json, Buf *b, const char *snapshot, const char *type)
{
    Render render;
    int i;
    memset(&render, 0, sizeof render); render.run = r; render.out = b; render.json = json;
    if (json) {
        check_text(b, "{\"type\":\""); check_text(b, type); check_text(b, "\",\"data\":{\"snapshot\":");
        check_quote(b, snapshot); check_text(b, ",\"files\":[");
    }
    for (i = 0; i < r->sources.n && !cancelled(r); i++) {
        Input *in = &r->sources.p[i];
        char file[CLI_MAXPATH * 3];
        uint32_t start, end;
        relative(r, in->chunk + 1, file, sizeof file);
        if (json) {
            if (i) check_text(b, ",");
            check_text(b, "{\"file\":"); check_quote(b, file); check_text(b, ",\"diagnostics\":[");
        }
        render.count = 0;
        if (!tkt_diagnostics(r->checker, in->chunk, diagnostic, &render)) {
            failure(r, "checker-failure", "Required source has no completed analysis", file); break;
        }
        if (!r->reason && !lint_text(r->checker, in->chunk + 1, in->src, in->len, diagnostic, &render)) {
            if (tkt_operationerror(r->checker)) enginefailure(r);
            else failure(r, "unavailable-input", "Cannot apply lint configuration; repair it and check again", file);
        }
        if (json) check_text(b, "]");
        if (tkt_unknowncall(r->checker, in->chunk, &start, &end)) {
            if (json) {
                check_text(b, ",\"limitations\":[{\"reason\":\"unknown-effects\",\"message\":\"Unresolved calls or dispatch have no checked effect contract.\",\"range\":");
                range(b, in->src, in->len, start, end); check_text(b, "}]");
            } else {
                check_text(b, "Analysis boundary: "); check_text(b, file); check_text(b, ": unresolved calls or dispatch have no checked effect contract.\n");
            }
        }
        if (json) check_text(b, "}");
        if (b->failed) { failure(r, "truncated", "Cannot prepare the complete output within its budget", NULL); break; }
    }
    if (json) check_text(b, "]}}\n");
    else {
        check_text(b, "Checked "); number(b, (size_t)r->sources.n);
        check_text(b, r->sources.n == 1 ? " file: " : " files: "); number(b, (size_t)render.errors);
        check_text(b, render.errors == 1 ? " error, " : " errors, "); number(b, (size_t)render.warnings);
        check_text(b, render.warnings == 1 ? " warning.\n" : " warnings.\n");
    }
    if (b->failed) failure(r, "truncated", "Cannot prepare the complete output within its budget", NULL);
    return render.errors || render.warnings ? 1 : 0;
}
static void typederror(Run *r, int json, Buf *b, const char *type)
{
    buf_free(b);
    if (json) {
        check_text(b, "{\"type\":\""); check_text(b, type); check_text(b, "\",\"data\":{\"error\":{\"reason\":"); check_quote(b, r->reason);
        check_text(b, ",\"message\":"); check_quote(b, r->message); check_text(b, "}}}\n");
    } else fprintf(stderr, "tork check: %s (%s)\n", r->message, r->reason);
}
static void errorresponse(Run *r, int json, Buf *b) { typederror(r, json, b, "check.response"); }

/* explaining: complete and retain the snapshot without rendering findings. */
static int operation(Run *r, char **paths, int npaths, int json, Buf *b, int explaining)
{
    Paths files = {0}, chunks = {0};
    char snapshot[128];
    int i, status = 2, reused = r->checker != NULL, analyzed = 0;
    r->reason = NULL; r->message[0] = 0;
    r->unstable = 0; pathsfree(&r->updated);
    cli_clearcancel(); cli_clearconfig(); inputsfree(&r->configs); inputsfree(&r->sources);
    selectpaths(r, paths, npaths, &files);
    for (i = 0; i < files.n && !r->reason; i++) {
        char chunk[CLI_MAXPATH + 1]; chunk[0] = '@'; strcpy(chunk + 1, files.p[i]); pathadd(r, &chunks, chunk);
    }
    if (!r->reason) { analyzed = 1; analyze(r, &files, &chunks); }
    /* A configuration/batch edit can invalidate an old importer before its
       new source is installed. Reconstruct once from current roots if that
       stale analysis could not load an input. Never retry budgets/cancellation
       or changes detected during final validation. */
    if (reused && analyzed && !r->unstable && r->reason && (!strcmp(r->reason, "missing-dependency") || !strcmp(r->reason, "unavailable-input"))) {
        evict(r); inputsfree(&r->sources); inputsfree(&r->configs); cli_clearconfig();
        pathsfree(&r->updated);
        r->reason = NULL;
        analyze(r, &files, &chunks);
    }
    snprintf(snapshot, sizeof snapshot, "%s-%llu", r->nonce, (unsigned long long)(r->serial + 1));
    if (!r->reason) status = explaining ? 0 : results(r, json, b, snapshot, "check.response");
    if (!r->reason) { revalidate(r, &r->sources, 0); revalidate(r, &r->configs, 1); }
    (void)cancelled(r);
    if (r->reason) {
        if (!explaining) errorresponse(r, json, b);
        status = 2;
        evict(r); /* discard any unpublished intermediate file generations */
    } else {
        pathsfree(&r->scope); r->scope = files; memset(&files, 0, sizeof files);
        strcpy(r->snapshot, snapshot); r->serial++;
        tkt_revisions(r->checker, r->configuration, 1);
        inputsfree(&r->snapsources); inputsfree(&r->snapconfigs);
        r->snapsources = r->sources; r->snapconfigs = r->configs;
        memset(&r->sources, 0, sizeof r->sources); memset(&r->configs, 0, sizeof r->configs);
    }
    pathsfree(&files); pathsfree(&chunks); pathsfree(&r->updated); inputsfree(&r->sources); inputsfree(&r->configs);
    cli_clearconfig();
    return status;
}

/* ---- Explain (docs/toolchain/check.md#explaining-a-location). ---- */

/* A zero-based UTF-16 position as a byte offset, or -1 outside the source
   (including inside a surrogate pair). The inverse of position(). */
static long offset16(const char *src, size_t len, unsigned long line, unsigned long character)
{
    size_t i = 0;
    unsigned long l = 0, col = 0;
    while (l < line) {
        if (i >= len) return -1;
        if (src[i++] == '\n') l++;
    }
    while (col < character) {
        unsigned char c;
        size_t width;
        unsigned units;
        if (i >= len || src[i] == '\n') return -1;
        c = (unsigned char)src[i];
        width = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        units = c >= 0xF0 ? 2 : 1;
        if (col + units > character || i + width > len) return -1;
        col += units;
        i += width;
    }
    return (long)i;
}

static const char *const nilchoices[] = {
    "Provide a default for nil, for example with ??.",
    "Make the receiving declaration or result optional.",
    "Unwrap it with if let or guard let and handle nil explicitly, for example by raising an error."
};
static const char *const typechoices[] = {
    "Change the value to the expected type.",
    "Change the declared type if this value is intended."
};

/* One-based human coordinates, UTF-16 columns. */
static void humanat(Buf *b, const char *file, const char *src, size_t len, size_t pos)
{
    size_t i, line = 1, col = 1;
    char text[64];
    if (pos > len) pos = len;
    for (i = 0; i < pos; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\n') { line++; col = 1; }
        else if ((c & 0xC0) != 0x80) col += c >= 0xF0 ? 2 : 1;
    }
    check_text(b, file);
    snprintf(text, sizeof text, ":%lu:%lu", (unsigned long)line, (unsigned long)col);
    check_text(b, text);
}

/* Message, then its location when the source belongs to the snapshot. */
static void item(Run *r, Buf *b, const tkt_ExplainItem *it)
{
    const Input *in = it->chunk ? inputfind(&r->snapsources, it->chunk) : NULL;
    char file[CLI_MAXPATH * 3];
    size_t n = strlen(it->message);
    if (in) relative(r, in->chunk + 1, file, sizeof file);
    if (in && n && it->message[n - 1] == '.') n--;
    buf_add(b, it->message, n);
    if (in) { check_text(b, " ("); humanat(b, file, in->src, in->len, it->start); check_text(b, ")."); }
    check_text(b, "\n");
}

static void jsonitem(Buf *b, const tkt_ExplainItem *it, int limitation, check_Where where, void *ud)
{
    const char *src;
    size_t len;
    char file[CLI_MAXPATH * 3];
    check_text(b, limitation ? "{\"reason\":\"unknown-effects\",\"message\":" : "{\"message\":");
    check_quote(b, it->message);
    if (it->chunk && where(ud, it->chunk, &src, &len, file, sizeof file)) {
        check_text(b, ",\"at\":{\"file\":"); check_quote(b, file);
        check_text(b, ",\"range\":"); range(b, src, len, it->start, it->end); check_text(b, "}");
    }
    check_text(b, "}");
}

static void strings(Buf *b, char *const *s, uint32_t n)
{
    uint32_t i;
    check_text(b, "[");
    for (i = 0; i < n; i++) { if (i) check_text(b, ","); check_quote(b, s[i]); }
    check_text(b, "]");
}

void check_explaindata(Buf *b, const char *snapshot, const char *chunk, const tkt_Explain *e, const tkt_Fix *fix,
                       check_Where where, void *ud)
{
    const char *const *choices = e->code == 1001 ? nilchoices : e->code == 1002 ? typechoices : NULL;
    uint32_t nchoices = e->code == 1001 ? 3 : e->code == 1002 ? 2 : 0, i;
    const char *src;
    size_t len;
    char file[CLI_MAXPATH * 3];
    check_text(b, "{\"snapshot\":"); check_quote(b, snapshot);
    if (e->inferred) { check_text(b, ",\"inferred\":"); check_quote(b, e->inferred); }
    if (e->expected) { check_text(b, ",\"expected\":"); check_quote(b, e->expected); }
    if (e->nfacts) {
        check_text(b, ",\"facts\":[");
        for (i = 0; i < e->nfacts; i++) { if (i) check_text(b, ","); jsonitem(b, &e->facts[i], 0, where, ud); }
        check_text(b, "]");
    }
    if (e->nassumptions) { check_text(b, ",\"assumptions\":"); strings(b, e->assumptions, e->nassumptions); }
    if (nchoices) {
        check_text(b, ",\"choices\":[");
        for (i = 0; i < nchoices; i++) { if (i) check_text(b, ","); check_quote(b, choices[i]); }
        check_text(b, "]");
    }
    if (fix && fix->text && where(ud, chunk, &src, &len, file, sizeof file)) {
        char title[CLI_MAXPATH], decision[CLI_MAXPATH];
        int n = (int)(fix->end - fix->start);
        snprintf(title, sizeof title, "Use %s when %.*s is nil", fix->dflt, n, src + fix->start);
        snprintf(decision, sizeof decision, "Use only when %s is the intended value when %.*s is nil.", fix->dflt, n, src + fix->start);
        check_text(b, ",\"fixes\":[{\"type\":\"fix\",\"data\":{\"title\":"); check_quote(b, title);
        check_text(b, ",\"behavior\":\"changes\",\"decision\":"); check_quote(b, decision);
        check_text(b, ",\"cost\":\"Adds a nil check where the value is used; execution timing has not been measured.\",\"edits\":");
        check_text(b, "[{\"file\":"); check_quote(b, file);
        check_text(b, ",\"range\":"); range(b, src, len, fix->start, fix->end);
        check_text(b, ",\"text\":"); check_quote(b, fix->text); check_text(b, "}]");
        check_text(b, "}}]");
    }
    if (e->nwrites) { check_text(b, ",\"writes\":"); strings(b, e->writes, e->nwrites); }
    if (e->nlimitations) {
        check_text(b, ",\"limitations\":[");
        for (i = 0; i < e->nlimitations; i++) { if (i) check_text(b, ","); jsonitem(b, &e->limitations[i], 1, where, ud); }
        check_text(b, "]");
    }
    check_text(b, "}");
}

/* The snapshot's source of chunk, and its path relative to the root. */
static int snapwhere(void *ud, const char *chunk, const char **src, size_t *len, char *file, size_t cap)
{
    Run *r = (Run *)ud;
    const Input *in = inputfind(&r->snapsources, chunk);
    if (in == NULL)
        return 0;
    *src = in->src;
    *len = in->len;
    relative(r, in->chunk + 1, file, cap);
    return 1;
}

static void render(Run *r, const tkt_Explain *e, const Input *in, int json, Buf *b, const tkt_Fix *fix)
{
    const char *const *choices = e->code == 1001 ? nilchoices : e->code == 1002 ? typechoices : NULL;
    uint32_t nchoices = e->code == 1001 ? 3 : e->code == 1002 ? 2 : 0, i;
    char file[CLI_MAXPATH * 3];
    relative(r, in->chunk + 1, file, sizeof file);
    if (json) {
        check_text(b, "{\"type\":\"explain.response\",\"data\":");
        check_explaindata(b, r->snapshot, in->chunk, e, fix, snapwhere, r);
        check_text(b, "}\n");
        return;
    }
    humanat(b, file, in->src, in->len, e->start);
    if (e->subject && e->inferred) {
        check_text(b, ": "); check_text(b, e->subject); check_text(b, " has type "); check_text(b, e->inferred);
        if (e->expected) { check_text(b, "; expected "); check_text(b, e->expected); }
        check_text(b, ".\n");
    } else if (e->subject) { check_text(b, ": "); check_text(b, e->subject); check_text(b, ".\n"); }
    else check_text(b, ":\n");
    if (e->code && e->finding) {
        const tkt_DiagnosticRule *rule = tkt_diagnosticrule(e->code);
        check_text(b, "Finding: "); check_text(b, rule && rule->severity == TKT_ERROR ? "error[" : "warn[");
        check_text(b, rule ? rule->code : "?"); check_text(b, "]: "); check_text(b, e->finding); check_text(b, "\n");
    }
    for (i = 0; i < e->nfacts; i++) { check_text(b, "Why: "); item(r, b, &e->facts[i]); }
    for (i = 0; i < e->nassumptions; i++) { check_text(b, "Assumes: "); check_text(b, e->assumptions[i]); check_text(b, "\n"); }
    if (e->nwrites) {
        check_text(b, "Writes: ");
        for (i = 0; i < e->nwrites; i++) { if (i) check_text(b, ", "); check_text(b, e->writes[i]); }
        check_text(b, ".\n");
    }
    for (i = 0; i < e->nlimitations; i++) { check_text(b, "Analysis boundary: "); item(r, b, &e->limitations[i]); }
    if (nchoices) {
        check_text(b, "Possible repairs:");
        for (i = 0; i < nchoices; i++) { check_text(b, " "); check_text(b, choices[i]); }
        check_text(b, "\n");
    }
    if (fix && fix->text) {
        int n = (int)(fix->end - fix->start);
        char line[CLI_MAXPATH * 2];
        snprintf(line, sizeof line, "Possible change: use %s when %.*s is nil.\n  Edit: ", fix->dflt, n, in->src + fix->start);
        check_text(b, line);
        humanat(b, file, in->src, in->len, fix->start);
        check_text(b, ": replace with "); check_text(b, fix->text);
        snprintf(line, sizeof line, "\nCondition: use this change only when %s is the intended value when %.*s is nil.\n", fix->dflt, n, in->src + fix->start);
        check_text(b, line);
        check_text(b, "Cost: adds a nil check where the value is used; execution timing has not been measured.\n");
    }
    check_text(b, "No files changed.\n");
}

/* Reconstruct an evicted analysis of the snapshot's scope; it must
   reproduce the snapshot's exact sources. */
static void rebuild(Run *r)
{
    Paths chunks = {0};
    int i;
    for (i = 0; i < r->scope.n && !r->reason; i++) {
        char chunk[CLI_MAXPATH + 1];
        chunk[0] = '@'; snprintf(chunk + 1, sizeof chunk - 1, "%s", r->scope.p[i]); pathadd(r, &chunks, chunk);
    }
    pathsfree(&r->updated); r->unstable = 0;
    cli_clearconfig(); inputsfree(&r->configs); inputsfree(&r->sources);
    if (!r->reason) analyze(r, &r->scope, &chunks);
    if (!r->reason && r->sources.n != r->snapsources.n) failure(r, "stale-snapshot", "The snapshot's sources changed; check again", NULL);
    for (i = 0; i < r->sources.n && !r->reason; i++) {
        const Input *now = &r->sources.p[i], *then = inputfind(&r->snapsources, now->chunk);
        if (!then || then->len != now->len || memcmp(then->src, now->src, now->len))
            failure(r, "stale-snapshot", "An input changed since this snapshot; check again", now->chunk + 1);
    }
    if (!r->reason) tkt_revisions(r->checker, r->configuration, 1);
    else evict(r);
    pathsfree(&chunks); pathsfree(&r->updated); inputsfree(&r->sources); inputsfree(&r->configs); cli_clearconfig();
}

/* The snapshot is the latest completed check and its inputs are unchanged;
   an evicted analysis is reconstructed. A NULL snapshot is a one-shot form
   that has just completed its check. Sets the failure otherwise. */
static int current(Run *r, const char *snapshot)
{
    const char *changed;
    r->reason = NULL; r->message[0] = 0;
    cli_clearcancel();
    if (!r->snapshot[0] || (snapshot && strcmp(snapshot, r->snapshot) != 0)) {
        failure(r, "stale-snapshot", "The snapshot is not this session's latest completed check; check again and use its snapshot", NULL);
        return 0;
    }
    if ((changed = changedinput(r, &r->snapsources, 0)) != NULL || (changed = changedinput(r, &r->snapconfigs, 1)) != NULL) {
        char shown[CLI_MAXPATH * 3];
        relative(r, changed, shown, sizeof shown);
        failure(r, "stale-snapshot", "The workspace changed since this snapshot; check again", shown);
        return 0;
    }
    if (cancelled(r)) return 0;
    if (!r->checker) rebuild(r);
    return r->reason == NULL;
}

/* ---- Verify (docs/toolchain/check.md#verifying-edits). ---- */

typedef struct Edit {
    const Input *in;            /* a snapshot source */
    size_t start, end;
    char *text;
    size_t len;
} Edit;

static void editsfree(Edit *e, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) free(e[i].text);
    free(e);
}

static int byedit(const void *a, const void *b)
{
    const Edit *x = (const Edit *)a, *y = (const Edit *)b;
    int c = strcmp(x->in->chunk, y->in->chunk);
    return c ? c : x->start < y->start ? -1 : x->start > y->start ? 1 : x->end < y->end ? -1 : x->end > y->end;
}

/* The snapshot source for a workspace path, or NULL with invalid-edits. */
static const Input *editfile(Run *r, const char *file)
{
    char abs[CLI_MAXPATH], chunk[CLI_MAXPATH + 1];
    size_t n = strlen(r->root);
    const Input *in;
    if (!resolvepath(r, file, abs, sizeof abs) || strncmp(abs, r->root, n) != 0 || (abs[n] != '/' && !(n == 1 && r->root[0] == '/'))) {
        failure(r, "invalid-edits", "Edits must name existing files inside the invocation directory", file);
        return NULL;
    }
    chunk[0] = '@'; snprintf(chunk + 1, sizeof chunk - 1, "%s", abs);
    in = inputfind(&r->snapsources, chunk);
    if (!in) failure(r, "invalid-edits", "Edits must target the snapshot's checked sources; check the file first", file);
    return in;
}

typedef struct Candidate {
    Run *run;
    Buf *out;
    int json, status;
    const char *snapshot;
    const Paths *roots;
} Candidate;

static void candidate(void *ud)
{
    Candidate *c = (Candidate *)ud;
    Run *r = c->run;
    int i;
    inputsfree(&r->sources);
    if (tkt_sources(r->checker, (const char *const *)c->roots->p, c->roots->n, retained, r) < 0) { enginefailure(r); return; }
    for (i = 0; i < r->sources.n && !r->reason; i++) {
        char display[CLI_MAXPATH * 3];
        relative(r, r->sources.p[i].chunk + 1, display, sizeof display);
        r->sources.p[i].display = copy(r, display, strlen(display));
    }
    if (r->sources.n > 1) qsort(r->sources.p, (size_t)r->sources.n, sizeof *r->sources.p, byinput);
    if (!c->json && !r->reason) check_text(c->out, "Checked proposed edits without changing files.\n");
    if (!r->reason) c->status = results(r, c->json, c->out, c->snapshot, "verify.response");
    if (!c->json && !r->reason) check_text(c->out, "Application behavior, runtime performance and tests were not evaluated.\n");
}

/* Check the snapshot with edits applied, in memory, and render the candidate.
   Takes the edits. Returns the exit status. */
static int verifyedits(Run *r, Edit *edits, size_t n, int json, Buf *b)
{
    Paths roots = {0};
    const char **chunks = NULL, **srcs = NULL;
    size_t *lens = NULL, i, m = 0, bytes = 0;
    Candidate c;
    int j, status = 2;
    memset(&c, 0, sizeof c);
    if (r->reason) goto done;
    if (n > 1) qsort(edits, n, sizeof *edits, byedit);
    for (i = 1; i < n; i++)
        if (edits[i].in == edits[i - 1].in && (edits[i].start < edits[i - 1].end || edits[i].start == edits[i - 1].start)) {
            failure(r, "invalid-edits", "Edits overlap or repeat a position in one file; send one consistent set", edits[i].in->display ? edits[i].in->display : edits[i].in->chunk + 1);
            goto done;
        }
    chunks = (const char **)calloc(n, sizeof *chunks);
    srcs = (const char **)calloc(n, sizeof *srcs);
    lens = (size_t *)calloc(n, sizeof *lens);
    if (!chunks || !srcs || !lens) { failure(r, "checker-failure", "Not enough memory to prepare the candidate", NULL); goto done; }
    for (i = 0; i < n && !r->reason;) {
        const Input *in = edits[i].in;
        size_t k, len = in->len, at = 0, o = 0;
        char *out;
        for (k = i; k < n && edits[k].in == in; k++) len = len - (edits[k].end - edits[k].start) + edits[k].len;
        if (len > CHECK_BYTES - bytes) { failure(r, "analysis-budget", "The candidate exceeds its memory budget", NULL); break; }
        out = (char *)malloc(len + 1);
        if (!out) { failure(r, "checker-failure", "Not enough memory to prepare the candidate", NULL); break; }
        for (k = i; k < n && edits[k].in == in; k++) {
            memcpy(out + o, in->src + at, edits[k].start - at); o += edits[k].start - at;
            memcpy(out + o, edits[k].text, edits[k].len); o += edits[k].len;
            at = edits[k].end;
        }
        memcpy(out + o, in->src + at, in->len - at); o += in->len - at;
        out[o] = 0;
        chunks[m] = in->chunk; srcs[m] = out; lens[m] = o; m++;
        bytes += o;
        i = k;
    }
    if (r->reason) goto done;
    for (j = 0; j < r->scope.n && !r->reason; j++) {
        char chunk[CLI_MAXPATH + 1];
        chunk[0] = '@'; snprintf(chunk + 1, sizeof chunk - 1, "%s", r->scope.p[j]); pathadd(r, &roots, chunk);
    }
    for (i = 0; i < m && !r->reason; i++) pathadd(r, &roots, chunks[i]);
    if (r->reason) goto done;
    c.run = r; c.out = b; c.json = json; c.snapshot = r->snapshot; c.roots = &roots;
    if (tkt_overlay(r->checker, chunks, srcs, lens, (int)m, candidate, &c) < 0 && !r->reason) enginefailure(r);
    inputsfree(&r->sources);
    if (!r->reason && b->failed) failure(r, "truncated", "Cannot prepare the complete output within its budget", NULL);
    if (!r->reason) status = c.status;
done:
    if (r->reason) typederror(r, json, b, "verify.response");
    for (i = 0; i < m; i++) free((void *)srcs[i]);
    free(chunks); free(srcs); free(lens); pathsfree(&roots);
    editsfree(edits, n);
    return status;
}

static void verifyrequest(Run *r, const CheckContract *contract, const Json *request, Buf *out)
{
    const Json *data = json_get(request, "data"), *p;
    Edit *edits;
    size_t n = 0, i = 0;
    r->reason = NULL;
    if (!check_verifyrequest(contract, request)) {
        failure(r, "invalid-request", "Expected exactly type and data, with data.snapshot and a nonempty data.edits of {file, range, text}; see tork check --schema verify.request", NULL);
        typederror(r, 1, out, "verify.response");
        return;
    }
    if (!current(r, json_str(data, "snapshot"))) { typederror(r, 1, out, "verify.response"); return; }
    for (p = json_get(data, "edits")->child; p; p = p->next) n++;
    edits = (Edit *)calloc(n, sizeof *edits);
    if (!edits) { failure(r, "checker-failure", "Cannot allocate edits", NULL); typederror(r, 1, out, "verify.response"); return; }
    for (p = json_get(data, "edits")->child; p && !r->reason; p = p->next, i++) {
        const Json *file = json_get(p, "file"), *text = json_get(p, "text"), *range = json_get(p, "range");
        long start, end;
        if (strlen(file->str) != file->len || strlen(text->str) != text->len) {
            failure(r, "invalid-edits", "Edit paths and text must not contain NUL", NULL);
            break;
        }
        if (!(edits[i].in = editfile(r, file->str))) break;
        start = offset16(edits[i].in->src, edits[i].in->len, (unsigned long)json_num(json_get(range, "start"), "line", 0),
                         (unsigned long)json_num(json_get(range, "start"), "character", 0));
        end = offset16(edits[i].in->src, edits[i].in->len, (unsigned long)json_num(json_get(range, "end"), "line", 0),
                       (unsigned long)json_num(json_get(range, "end"), "character", 0));
        if (start < 0 || end < start) { failure(r, "invalid-edits", "An edit range is outside its file's source; use zero-based UTF-16 coordinates", file->str); break; }
        edits[i].start = (size_t)start; edits[i].end = (size_t)end;
        edits[i].text = copy(r, text->str, text->len); edits[i].len = text->len;
    }
    (void)verifyedits(r, edits, n, 1, out);
}

/* The one-shot form: a fresh baseline of the paths (or package scope) and
   the patch targets, then the candidate. */
static int verifypatch(Run *r, const CheckArgs *args, int json, Buf *b)
{
    Patch patch;
    char err[CLI_MAXPATH + 200], **paths = NULL;
    char *text;
    size_t len = 0, i, j, n = 0, count = 0;
    Edit *edits = NULL;
    int npaths = 0, status = 2;
    memset(&patch, 0, sizeof patch);
    r->reason = NULL;
    text = cli_readfile(args->patch, &len);
    if (!text) { failure(r, "unavailable-input", "Cannot read the patch; supply a readable unified diff", args->patch); goto fail; }
    if (!patch_parse(text, len, &patch, err, sizeof err)) { failure(r, "invalid-edits", err, NULL); goto fail; }
    paths = (char **)calloc((size_t)args->npaths + patch.nfiles + 4, sizeof *paths);
    if (!paths) { failure(r, "checker-failure", "Cannot allocate verify paths", NULL); goto fail; }
    if (!args->npaths) {
        static const char *const defaults[] = {"Package.tork", "Sources", "Tests", "Benchmarks"};
        int k;
        for (k = 0; k < 4; k++) if (k == 0 || cli_isdir(defaults[k])) paths[npaths++] = (char *)defaults[k];
    }
    for (j = 0; j < (size_t)args->npaths; j++) paths[npaths++] = args->paths[j];
    for (j = 0; j < patch.nfiles; j++) {
        char abs[CLI_MAXPATH];
        size_t rn = strlen(r->root);
        if (!resolvepath(r, patch.files[j].path, abs, sizeof abs) || strncmp(abs, r->root, rn) != 0 || (abs[rn] != '/' && rn != 1)) {
            failure(r, "invalid-edits", "Patch targets must be existing files inside the invocation directory", patch.files[j].path);
            goto fail;
        }
        paths[npaths++] = patch.files[j].path;
    }
    if (operation(r, paths, npaths, json, b, 1) == 2) goto fail; /* fresh baseline; sets the failure */
    for (j = 0; j < patch.nfiles; j++) {
        const Input *in = editfile(r, patch.files[j].path);
        PatchEdit *pe = NULL;
        size_t pn = 0;
        Edit *grown;
        if (!in) goto fail;
        if (!patch_edits(&patch.files[j], in->src, in->len, &pe, &pn, err, sizeof err)) {
            for (i = 0; i < pn; i++) free(pe[i].text);
            free(pe);
            failure(r, "invalid-edits", err, NULL);
            goto fail;
        }
        grown = (Edit *)realloc(edits, (count + pn + 1) * sizeof *edits);
        if (!grown) {
            for (i = 0; i < pn; i++) free(pe[i].text);
            free(pe);
            failure(r, "checker-failure", "Cannot allocate edits", NULL);
            goto fail;
        }
        edits = grown;
        for (i = 0; i < pn; i++) {
            edits[count].in = in; edits[count].start = pe[i].start; edits[count].end = pe[i].end;
            edits[count].text = pe[i].text; edits[count].len = pe[i].len; count++;
        }
        free(pe);
        n += pn;
    }
    status = verifyedits(r, edits, count, json, b);
    edits = NULL;
    goto done;
fail:
    typederror(r, json, b, "verify.response");
done:
    if (edits) editsfree(edits, count);
    patch_free(&patch); free(text); free(paths);
    (void)n;
    return r->reason ? 2 : status;
}

/* at: zero-based UTF-16 start line, character, end line, character. A NULL
   snapshot is the one-shot form, which has just completed its check. */
static void explain(Run *r, const char *snapshot, const char *file, const unsigned long at[4], unsigned code, int json, Buf *b)
{
    char abs[CLI_MAXPATH], chunk[CLI_MAXPATH + 1];
    const Input *in;
    long start, end;
    tkt_Explain e;
    int result;
    if (!current(r, snapshot)) goto fail;
    in = NULL;
    if (resolvepath(r, file, abs, sizeof abs)) {
        chunk[0] = '@'; snprintf(chunk + 1, sizeof chunk - 1, "%s", abs);
        in = inputfind(&r->snapsources, chunk);
    }
    if (!in) { failure(r, "invalid-location", "The file is not among this snapshot's checked sources; check it first", file); goto fail; }
    start = offset16(in->src, in->len, at[0], at[1]);
    end = offset16(in->src, in->len, at[2], at[3]);
    if (start < 0 || end < 0 || end < start) {
        failure(r, "invalid-location", "The location is outside the file's source; use zero-based UTF-16 coordinates within it", file);
        goto fail;
    }
    result = tkt_explain(r->checker, in->chunk, (uint32_t)start, (uint32_t)end, code, &e);
    if (result < 0) { enginefailure(r); goto fail; }
    if (result == 0) { failure(r, "invalid-location", "The location has no completed analysis; check the file again", file); goto fail; }
    if (e.truncated) {
        tkt_explainfree(&e);
        failure(r, "truncated", "The explanation exceeds its detail bound; select a smaller expression", NULL);
        goto fail;
    }
    {
        tkt_Fix fix;
        (void)tkt_fix(r->checker, in->chunk, in->src, in->len, &e, &fix);
        render(r, &e, in, json, b, &fix);
        tkt_fixfree(&fix);
    }
    tkt_explainfree(&e);
    if (b->failed) { failure(r, "truncated", "Cannot prepare the complete output within its budget", NULL); goto fail; }
    return;
fail:
    typederror(r, json, b, "explain.response");
}

static void explainrequest(Run *r, const CheckContract *contract, const Json *request, Buf *out)
{
    const Json *data = json_get(request, "data"), *at, *range;
    const char *file, *code;
    unsigned long pos[4];
    unsigned id = UINT32_MAX;
    size_t i;
    r->reason = NULL;
    if (!check_explainrequest(contract, request)) {
        failure(r, "invalid-request", "Expected exactly type and data, with data.snapshot, data.at {file, range} and an optional data.code; see tork check --schema explain.request", NULL);
        typederror(r, 1, out, "explain.response");
        return;
    }
    at = json_get(data, "at");
    range = json_get(at, "range");
    file = json_str(at, "file");
    pos[0] = (unsigned long)json_num(json_get(range, "start"), "line", 0);
    pos[1] = (unsigned long)json_num(json_get(range, "start"), "character", 0);
    pos[2] = (unsigned long)json_num(json_get(range, "end"), "line", 0);
    pos[3] = (unsigned long)json_num(json_get(range, "end"), "character", 0);
    if (strlen(file) != json_get(at, "file")->len) {
        failure(r, "invalid-location", "A path contains NUL; supply a valid filesystem path", NULL);
        typederror(r, 1, out, "explain.response");
        return;
    }
    if ((code = json_str(data, "code")) != NULL)
        for (i = 0; tkt_diagnosticentry(i); i++)
            if (strcmp(tkt_diagnosticentry(i)->code, code) == 0) { id = tkt_diagnosticentry(i)->id; break; }
    explain(r, json_str(data, "snapshot"), file, pos, code ? id : 0, 1, out);
}

/* A physical newline is required, including the last record before EOF. */
static int session(Run *r, CheckContract *contract)
{
    for (;;) {
        Buf line = {0}, out = {0};
        Json *request;
        const Json *type, *files, *p;
        char **paths;
        int ch, n = 0, i = 0, ok;
        line.limit = CHECK_LINE; out.limit = CHECK_BYTES;
        while ((ch = fgetc(stdin)) != EOF && ch != '\n') {
            char c = (char)ch; buf_add(&line, &c, 1);
            if (line.failed) break;
        }
        if (ch == EOF && !line.n && !ferror(stdin)) { buf_free(&line); return 0; }
        if (ch != '\n' || line.failed || ferror(stdin)) {
            buf_free(&line); fprintf(stderr, "tork check: invalid or incomplete JSONL framing (1 MiB maximum); terminate records with newline\n"); return 2;
        }
        request = json_parse(line.p ? line.p : "", line.n); buf_free(&line);
        type = json_get(request, "type");
        if (!request || request->type != JSON_OBJECT || !type || type->type != JSON_STRING || strlen(type->str) != type->len ||
            (strcmp(type->str, "check.request") != 0 && strcmp(type->str, "explain.request") != 0 && strcmp(type->str, "verify.request") != 0)) {
            json_free(request); fprintf(stderr, "tork check: expected a JSON object with type check.request, explain.request or verify.request\n"); return 2;
        }
        if (strcmp(type->str, "explain.request") == 0) explainrequest(r, contract, request, &out);
        else if (strcmp(type->str, "verify.request") == 0) verifyrequest(r, contract, request, &out);
        else if (!check_request(contract, request)) {
            r->reason = NULL;
            failure(r, "invalid-request", "Expected exactly type and data, with data.files a nonempty array of nonempty paths; see tork check --schema check.request", NULL);
            errorresponse(r, 1, &out);
        } else {
            files = json_get(json_get(request, "data"), "files");
            for (p = files->child; p; p = p->next) n++;
            paths = (char **)malloc((size_t)n * sizeof *paths);
            if (!paths) {
                r->reason = NULL; failure(r, "checker-failure", "Cannot allocate request paths", NULL); errorresponse(r, 1, &out);
            } else {
                int valid = 1;
                for (p = files->child; p; p = p->next) { paths[i++] = p->str; if (strlen(p->str) != p->len) valid = 0; }
                if (valid) (void)operation(r, paths, n, 1, &out, 0);
                else {
                    r->reason = NULL; failure(r, "unavailable-input", "A path contains NUL; supply a valid filesystem path", NULL); errorresponse(r, 1, &out);
                }
                free(paths);
            }
        }
        json_free(request);
        ok = check_publish(&out); buf_free(&out);
        if (!ok) return 2;
    }
}

int cmd_check(int argc, char **argv)
{
    CheckArgs args;
    CheckContract contract = {0};
    Run run;
    Buf out = {0};
    int status = 2;
    memset(&run, 0, sizeof run);
    if (!check_args(&args, argc, argv)) return 2;
    /* Omitted paths outside a package are usage, before protocol startup. */
    if ((args.mode == CHECK_RUN || args.mode == CHECK_VERIFY) && !args.npaths && !pkg_here()) {
        fprintf(stderr, "tork check: no paths and no Package.tork here; supply files or directories (tork check --help)\n");
        free(args.paths); return 2;
    }
    cli_checksignals(1);
    out.limit = CHECK_BYTES;
    if (args.mode != CHECK_RUN && args.mode != CHECK_EXPLAIN && args.mode != CHECK_VERIFY && !check_contract(&contract)) { fprintf(stderr, "tork check: cannot prepare installed contract\n"); goto done; }
    if (args.mode == CHECK_HELP || args.mode == CHECK_SCHEMA) {
        if (!check_discovery(&contract, &args, &out)) fprintf(stderr, "tork check: cannot prepare complete discovery output\n");
        else if (check_publish(&out)) status = 0;
    } else if (!cli_realpath(".", run.root, sizeof run.root)) {
        failure(&run, "unavailable-input", "Cannot resolve invocation directory; run from an available directory", NULL);
        typederror(&run, args.json, &out, args.mode == CHECK_EXPLAIN ? "explain.response" :
                                          args.mode == CHECK_VERIFY ? "verify.response" : "check.response");
        if (args.mode == CHECK_RUN || args.mode == CHECK_EXPLAIN || args.mode == CHECK_VERIFY) (void)check_publish(&out);
    }
    else {
        /* The effects profile is part of every snapshot of this process. */
        run.strict = args.strict;
        snprintf(run.nonce, sizeof run.nonce, "%x-%llx%s", (unsigned)cli_pid(), (unsigned long long)(cli_monotonic(NULL) * 1e9),
                 args.strict ? "-strict" : "");
        if (args.mode == CHECK_STDIO) status = session(&run, &contract);
        else if (args.mode == CHECK_VERIFY) {
            status = verifypatch(&run, &args, args.json, &out);
            if (!check_publish(&out)) status = 2;
        } else if (args.mode == CHECK_EXPLAIN) {
            char *paths[1];
            paths[0] = args.explainfile;
            if (operation(&run, paths, 1, args.json, &out, 1) == 2) typederror(&run, args.json, &out, "explain.response");
            else {
                unsigned long at[4];
                at[0] = at[2] = args.line - 1; at[1] = at[3] = args.column - 1;
                explain(&run, NULL, args.explainfile, at, 0, args.json, &out);
            }
            status = run.reason ? 2 : 0;
            if (!check_publish(&out)) status = 2;
        } else {
            status = operation(&run, args.paths, args.npaths, args.json, &out, 0);
            if (!check_publish(&out)) status = 2;
        }
    }
    json_free(contract.defs);
done:
    evict(&run); pathsfree(&run.scope); pathsfree(&run.updated); inputsfree(&run.sources); inputsfree(&run.configs);
    inputsfree(&run.snapsources); inputsfree(&run.snapconfigs);
    buf_free(&out); cli_clearconfig(); free(args.paths); free(args.explainfile); cli_checksignals(0);
    return status;
}
