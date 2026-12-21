/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* The installed contract: schemas are also the request validator's input. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "contract.h"

typedef struct Definition { const char *name, *schema, *purpose; } Definition;
#define REF(name) "{\"$ref\":\"#/$defs/" name "\"}"
#define STR "{\"type\":\"string\",\"minLength\":1}"
#define STRINGS "{\"type\":\"array\",\"items\":{\"type\":\"string\"}}"
static const Definition definitions[] = {
    {"position", "{\"type\":\"object\",\"required\":[\"line\",\"character\"],\"properties\":{"
     "\"line\":{\"type\":\"integer\",\"minimum\":0},\"character\":{\"type\":\"integer\",\"minimum\":0}}}", NULL},
    {"range", "{\"type\":\"object\",\"description\":\"Zero-based UTF-16 coordinates; exclusive end. Coordinates must match the source and end must not precede start.\","
     "\"required\":[\"start\",\"end\"],\"properties\":{\"start\":" REF("position") ",\"end\":" REF("position") "}}", NULL},
    {"location", "{\"type\":\"object\",\"required\":[\"file\",\"range\"],\"properties\":{\"file\":" STR ",\"range\":" REF("range") "}}", NULL},
    {"related", "{\"type\":\"object\",\"required\":[\"message\",\"at\"],\"properties\":{\"message\":" STR ",\"at\":" REF("location") "}}", NULL},
    {"diagnostic", "{\"type\":\"object\",\"required\":[\"code\",\"severity\",\"message\",\"range\"],\"properties\":{"
     "\"code\":{\"type\":\"string\",\"pattern\":\"^[EW][0-9]{4}$\"},\"severity\":{\"enum\":[\"error\",\"warning\"]},"
     "\"message\":" STR ",\"range\":" REF("range") ",\"related\":{\"type\":\"array\",\"items\":" REF("related") "}}}", NULL},
    {"limitation", "{\"type\":\"object\",\"required\":[\"reason\",\"message\"],\"properties\":{"
     "\"reason\":{\"const\":\"unknown-effects\"},\"message\":" STR ",\"range\":" REF("range") "}}", NULL},
    {"file", "{\"type\":\"object\",\"description\":\"Unique workspace-relative path, including clean required source files. Any diagnostic fails this file.\","
     "\"required\":[\"file\",\"diagnostics\"],\"properties\":{\"file\":" STR ",\"diagnostics\":{\"type\":\"array\",\"items\":" REF("diagnostic") "},"
     "\"limitations\":{\"type\":\"array\",\"minItems\":1,\"items\":" REF("limitation") "}}}", NULL},
    {"error", "{\"type\":\"object\",\"required\":[\"reason\",\"message\"],\"properties\":{"
     "\"reason\":{\"enum\":[\"invalid-request\",\"invalid-location\",\"invalid-edits\",\"stale-snapshot\",\"unavailable-input\",\"missing-dependency\",\"analysis-budget\",\"cancelled\",\"truncated\",\"checker-failure\"]},\"message\":" STR "}}", NULL},
    {"check.request", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"type\",\"data\"],"
     "\"properties\":{\"type\":{\"const\":\"check.request\"},\"data\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"files\"],"
     "\"properties\":{\"files\":{\"type\":\"array\",\"minItems\":1,\"description\":\"Files or directories resolved from the invocation directory. The checker validates availability and required dependencies; paths are not source text.\",\"items\":" STR "}}}},"
     "\"examples\":[{\"type\":\"check.request\",\"data\":{\"files\":[\"src/main.tork\"]}}]}", "File-path request"},
    {"check.response", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"type\",\"data\"],\"properties\":{\"type\":{\"const\":\"check.response\"},"
     "\"data\":{\"oneOf\":[{\"type\":\"object\",\"required\":[\"snapshot\",\"files\"],\"not\":{\"required\":[\"error\"]},"
     "\"properties\":{\"snapshot\":{\"type\":\"string\",\"minLength\":1,\"description\":\"Opaque identity of the latest completed check in this process; not durable, transferable or a separate operation. Inputs are revalidated on each check.\"},"
     "\"files\":{\"type\":\"array\",\"items\":" REF("file") "}}},"
     "{\"type\":\"object\",\"required\":[\"error\"],\"not\":{\"anyOf\":[{\"required\":[\"files\"]},{\"required\":[\"snapshot\"]},{\"required\":[\"limitations\"]}]},\"properties\":{\"error\":" REF("error") "}}]}}}",
     "Completed snapshot and grouped files, or operation error"},
    {"requestPosition", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"line\",\"character\"],\"properties\":{"
     "\"line\":{\"type\":\"integer\",\"minimum\":0},\"character\":{\"type\":\"integer\",\"minimum\":0}}}", NULL},
    {"requestLocation", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"file\",\"range\"],\"properties\":{\"file\":"
     "{\"type\":\"string\",\"minLength\":1,\"description\":\"A file of the snapshot's checked sources, relative to the invocation directory.\"},"
     "\"range\":{\"type\":\"object\",\"additionalProperties\":false,\"description\":\"Zero-based UTF-16 coordinates; exclusive end. The checker rejects coordinates outside the source with invalid-location.\","
     "\"required\":[\"start\",\"end\"],\"properties\":{\"start\":" REF("requestPosition") ",\"end\":" REF("requestPosition") "}}}}", NULL},
    {"fact", "{\"type\":\"object\",\"required\":[\"message\"],\"properties\":{\"message\":" STR ",\"at\":" REF("location") "}}", NULL},
    {"explanationLimitation", "{\"type\":\"object\",\"required\":[\"reason\",\"message\"],\"properties\":{"
     "\"reason\":{\"const\":\"unknown-effects\"},\"message\":" STR ",\"at\":" REF("location") "}}", NULL},
    {"explain.request", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"type\",\"data\"],"
     "\"properties\":{\"type\":{\"const\":\"explain.request\"},\"data\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"snapshot\",\"at\"],"
     "\"properties\":{\"snapshot\":{\"type\":\"string\",\"minLength\":1,\"description\":\"The snapshot of the latest completed check in this session. Another token, or inputs changed since that check, is rejected with stale-snapshot.\"},"
     "\"at\":" REF("requestLocation") ",\"code\":{\"type\":\"string\",\"pattern\":\"^[EW][0-9]{4}$\",\"description\":\"Explain only diagnostics with this code at the location.\"}}}},"
     "\"examples\":[{\"type\":\"explain.request\",\"data\":{\"snapshot\":\"placeholder-from-check-response\",\"at\":{\"file\":\"src/main.tork\","
     "\"range\":{\"start\":{\"line\":0,\"character\":4},\"end\":{\"line\":0,\"character\":8}}},\"code\":\"E1001\"}}]}", "Snapshot, location and optional diagnostic code"},
    {"explain.response", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"type\",\"data\"],\"properties\":{\"type\":{\"const\":\"explain.response\"},"
     "\"data\":{\"oneOf\":[{\"type\":\"object\",\"required\":[\"snapshot\"],\"not\":{\"required\":[\"error\"]},\"properties\":{"
     "\"snapshot\":" STR ",\"inferred\":{\"type\":\"string\",\"description\":\"The subject's type as Tork spells it.\"},"
     "\"expected\":{\"type\":\"string\",\"description\":\"The contextual type a mismatch was checked against.\"},"
     "\"facts\":{\"type\":\"array\",\"description\":\"Causal checker evidence, not an execution trace.\",\"items\":" REF("fact") "},"
     "\"assumptions\":" STRINGS ",\"choices\":{\"type\":\"array\",\"description\":\"Explanatory alternatives, never edits or a decision about intended behavior.\",\"items\":{\"type\":\"string\"}},"
     "\"writes\":{\"type\":\"array\",\"description\":\"Known writes: parameter[i], self, capture(name) or module(name), then .field, [\\\"key\\\"] or [*]. Absent when effects are unknown.\",\"items\":{\"type\":\"string\"}},"
     "\"limitations\":{\"type\":\"array\",\"items\":" REF("explanationLimitation") "},"
     "\"fixes\":{\"type\":\"array\",\"description\":\"Alternative complete edits for this snapshot; never applied, and not authorization to change behavior.\",\"items\":" REF("fix") "}}},"
     "{\"type\":\"object\",\"required\":[\"error\"],\"not\":{\"anyOf\":[{\"required\":[\"snapshot\"]},{\"required\":[\"facts\"]},{\"required\":[\"inferred\"]},{\"required\":[\"writes\"]},{\"required\":[\"limitations\"]}]},"
     "\"properties\":{\"error\":" REF("error") "}}]}}}",
     "Explanation of a location, or operation error"},
    {"edit", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"file\",\"range\",\"text\"],\"description\":\"Replace range of a snapshot file with text. The checker rejects files outside the snapshot or workspace, ranges outside the source and overlapping edits with invalid-edits.\",\"properties\":{"
     "\"file\":{\"type\":\"string\",\"minLength\":1},\"range\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"start\",\"end\"],"
     "\"properties\":{\"start\":" REF("requestPosition") ",\"end\":" REF("requestPosition") "}},\"text\":{\"type\":\"string\"}}}", NULL},
    {"verify.request", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"type\",\"data\"],"
     "\"properties\":{\"type\":{\"const\":\"verify.request\"},\"data\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"snapshot\",\"edits\"],"
     "\"properties\":{\"snapshot\":{\"type\":\"string\",\"minLength\":1,\"description\":\"The snapshot of the latest completed check in this session; the base the edits apply to. Another token, or inputs changed since that check, is rejected with stale-snapshot.\"},"
     "\"edits\":{\"type\":\"array\",\"minItems\":1,\"description\":\"One atomic candidate: all edits are checked together or the request fails.\",\"items\":" REF("edit") "}}}},"
     "\"examples\":[{\"type\":\"verify.request\",\"data\":{\"snapshot\":\"placeholder-from-check-response\",\"edits\":[{\"file\":\"src/main.tork\","
     "\"range\":{\"start\":{\"line\":0,\"character\":4},\"end\":{\"line\":0,\"character\":8}},\"text\":\"name\"}]}}]}", "Base snapshot and atomic edits"},
    {"verify.response", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"type\",\"data\"],\"properties\":{\"type\":{\"const\":\"verify.response\"},"
     "\"data\":{\"oneOf\":[{\"type\":\"object\",\"required\":[\"snapshot\",\"files\"],\"not\":{\"required\":[\"error\"]},"
     "\"properties\":{\"snapshot\":{\"type\":\"string\",\"minLength\":1,\"description\":\"The base snapshot that was verified; the candidate is not retained.\"},"
     "\"files\":{\"type\":\"array\",\"description\":\"Candidate results. Empty diagnostics pass checking; this is not behavioral or performance equivalence.\",\"items\":" REF("file") "}}},"
     "{\"type\":\"object\",\"required\":[\"error\"],\"not\":{\"anyOf\":[{\"required\":[\"files\"]},{\"required\":[\"snapshot\"]}]},\"properties\":{\"error\":" REF("error") "}}]}}}",
     "Base snapshot and candidate file results, or operation error"},
    {"fix", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"type\",\"data\"],\"properties\":{\"type\":{\"const\":\"fix\"},"
     "\"data\":{\"type\":\"object\",\"required\":[\"title\",\"behavior\",\"edits\"],\"properties\":{\"title\":" STR ","
     "\"behavior\":{\"enum\":[\"preserves\",\"changes\",\"unknown\"]},\"decision\":" STR ",\"cost\":" STR ","
     "\"edits\":{\"type\":\"array\",\"minItems\":1,\"description\":\"Complete edits against the enclosing response's snapshot, usable unchanged in verify.request.\",\"items\":" REF("edit") "}}}}}",
     "Reusable proposed edit, nested in explain.response"},
    {"stringMap", "{\"type\":\"object\",\"additionalProperties\":{\"type\":\"string\"}}", NULL},
    {"help.response", "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"type\",\"data\"],\"properties\":{\"type\":{\"const\":\"help.response\"},"
     "\"data\":{\"type\":\"object\",\"required\":[\"usage\",\"options\",\"commands\",\"schemas\",\"session\",\"exitCodes\",\"examples\"],\"properties\":{"
     "\"usage\":" STRINGS ",\"options\":" REF("stringMap") ",\"commands\":" REF("stringMap") ",\"schemas\":" STRINGS ","
     "\"session\":{\"type\":\"object\",\"required\":[\"format\",\"operations\",\"rules\"],\"properties\":{\"format\":{\"const\":\"jsonl\"},\"operations\":{\"const\":[\"check\",\"explain\",\"verify\"]},\"rules\":" STRINGS "}},"
     "\"exitCodes\":{\"type\":\"object\",\"required\":[\"0\",\"1\",\"2\"],\"additionalProperties\":{\"type\":\"string\"}},"
     "\"examples\":{\"type\":\"array\",\"minItems\":1,\"items\":{\"oneOf\":[" REF("check.request") "," REF("explain.request") "," REF("verify.request") "]}}}}}}", "CLI-only structured discovery"}
};

typedef struct Option {
    const char *name, *description;
    int modes, value, operation;
} Option;
static const Option options[] = {
    {"--json", "No value; absent by default. One JSON document for check, explain, verify or help; never combined with --stdio or --schema.", CHECK_RUN|CHECK_EXPLAIN|CHECK_VERIFY|CHECK_HELP, 0, 0},
    {"--explain", "Value: LOCATION as file:line:column, one-based, the column in UTF-16 code units (the last two numbers). Check that file and its dependencies, then explain the location; combine only with --json and --effects, no paths or --.", CHECK_EXPLAIN, 3, CHECK_EXPLAIN},
    {"--stdio", "No value. Sequential retained JSONL session; permits only --effects, no paths or --.", CHECK_STDIO, 0, CHECK_STDIO},
    {"--verify", "Value: PATCH, a unified diff of existing files (read only). Check the paths (or package scope) and the patch targets, then the candidate in memory; combine with paths, --json, --effects and --.", CHECK_VERIFY, 4, CHECK_VERIFY},
    {"--effects", "Value: gradual (default) or strict, as --effects strict or --effects=strict; check, explain, verify and session only. Strict reports calls with unknown effects (E1164) in funcs that promise no suspension or no thrown error; fixed for a session.", CHECK_RUN|CHECK_EXPLAIN|CHECK_VERIFY|CHECK_STDIO, 1, 0},
    {"--help", "No value. Full checker help; combine only with --json.", CHECK_HELP, 0, CHECK_HELP},
    {"--schema", "Optional exact NAME; raw offline Draft 2020-12 JSON Schema. No other options or paths.", CHECK_SCHEMA, 2, CHECK_SCHEMA},
    {"--", "No value. End options in check mode; following tokens are literal paths, including leading dashes.", CHECK_RUN|CHECK_VERIFY, 0, 0}
};
static const char *const usage[] = {
    "tork check [--json] [--effects=gradual|strict] [--] [paths...]",
    "tork check --explain LOCATION [--json] [--effects=gradual|strict]",
    "tork check --verify PATCH [--json] [--effects=gradual|strict] [--] [paths...]",
    "tork check --stdio [--effects=gradual|strict]",
    "tork check --help [--json]",
    "tork check --schema [NAME]"
};
static const char *const rules[] = {
    "Options may precede or follow paths until --. Option values are consumed as values. Repeated options, invalid combinations and unavailable operations fail with usage and exit 2 before source/configuration reads.",
    "The invocation directory is the workspace root. Paths resolve from it; canonical overlapping inputs are deduplicated and results sort by workspace-relative path (../ for external inputs).",
    "Paths select files or directories recursively (.tork files, skipping hidden entries and revisited canonical directories). Omitted CLI paths select Package.tork, Sources/, Tests/, Benchmarks/ without executing the manifest; outside a package supply paths. Explicit empty directories are valid. '-' is a literal path, never stdin source.",
    "The installed workflow checks files and required source dependencies, with configured lint selection and effective severities. It changes no files, executes no application code, runs no tests or build hooks, and makes no network requests. Existing sandboxed type functions retain their budgets.",
    "One UTF-8 JSON object per physical line, terminated by newline, without BOM. Requests run sequentially; one compact response line per request. Stdout contains protocol documents only; stderr carries operational logs/errors.",
    "check.request, explain.request and verify.request are accepted. Requests reject unknown and duplicate fields. Blank lines, invalid JSON/UTF-8, nonobjects, missing/unknown types and unterminated records terminate with stderr and exit 2. Known requests with invalid data return invalid-request and leave the session usable.",
    "Each check requires at least one nonempty path; stdin carries requests, not source buffers. Sources, relevant configuration, definitions and dependency contracts are revalidated between requests using retained generations and invalidation.",
    "Snapshots identify completed analysis and are opaque and process-local. Only the latest completed identity is retained; failures do not replace it. Tokens never survive process exit. Example tokens, if present, are placeholders and must not be reused in another process. There is no handshake, snapshot-taking request or cancellation operation.",
    "Every required checked disk source is listed, including clean files. Empty diagnostics pass that file; any enabled diagnostic fails it regardless of severity. Deliberate dynamic calls may have informational unknown-effects limitations; these do not fail a file or claim runtime safety.",
    "Results and data.error are mutually exclusive. Unavailable inputs, missing dependencies, cancellation, exhausted budgets, internal failures and output truncation return operation errors without partial file results. SIGINT uses host cancellation checkpoints.",
    "Ranges are zero-based UTF-16 with exclusive ends. File diagnostics and limitations inherit the enclosing file. Related evidence uses a full at: {file, range}. Messages omit registry contexts and lint rule names.",
    "One-shot --json emits one document and exits; --stdio retains analysis. Normal session EOF exits 0 independently of prior request outcomes. Failed writes/flushes are transport failures; require a complete response line, or a complete discovery document and successful exit.",
    "Request lines are bounded to 1 MiB and prepared output to 64 MiB. Analysis reuses the checker's accounted resource budgets. No unfinished operation produces a clean empty result.",
    "Discovery reads no project configuration or source, creates no session or snapshot, executes no Tork code and writes no files. Selectors are exact and case-sensitive. All references resolve offline; schema validation cannot prove file availability or snapshot freshness.",
    "Explain answers explain.request (snapshot, at: {file, range}, optional code) or tork check --explain file:line:column (one-based, UTF-16 column). It selects the smallest expression whose source extent holds the start, explains overlapping diagnostics (filtered by code) through the value they examined, and a function name or resolved callee's known writes. Fields appear only when they apply: inferred, expected, facts, assumptions, choices (E1001/E1002 prose alternatives, never edits), writes and unknown-effects limitations. Facts are checker evidence, not execution traces; absent evidence is omitted, never invented.",
    "Explain requires the latest completed check's snapshot and unchanged inputs (else stale-snapshot); a file outside that check or coordinates outside the source are invalid-location. Explain recomputes its evidence on demand, writes no files and leaves the session's analysis and snapshot unchanged. The one-shot form checks the file first and returns its snapshot.",
    "Verify answers verify.request (snapshot, edits of {file, range, text}) or tork check --verify PATCH [paths...] (a unified diff of existing files: exact context, no fuzz; creation, deletion, rename, mode and binary changes rejected). Edits must target the snapshot's checked sources inside the invocation directory and must not overlap; otherwise the whole request fails with invalid-edits. The candidate checks the edited files and analyzed importers in memory, returns the base snapshot and candidate files in the check result shape, and is discarded.",
    "Verification writes no files, runs no application code, tests or build hooks, and leaves the session's analysis and snapshot unchanged. Empty candidate diagnostics pass checking; they are not behavioral or performance equivalence. Applying edits is the client's separate action; explain fixes are alternatives that require a behavior decision.",
    "Contract compatibility is bound to the installed tool release; refresh cached discovery after upgrades. Clients tolerate unknown optional response fields while preserving result/error exclusivity. Checker JSONL, REPL JSON and LSP/DAP Content-Length framing are distinct protocols."
};
static const char *const exits[] = {
    "Empty check diagnostics, a returned explanation or successful discovery; normal JSONL EOF independently of request outcomes.",
    "A completed one-shot check has at least one enabled diagnostic, including warnings.",
    "Usage/operation/output failure; fatal JSONL framing or transport error. Request findings and typed errors do not end a usable session."
};

void check_text(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void check_quote(Buf *b, const char *s) { json_quote(b, s, strlen(s)); }

int check_publish(Buf *b)
{
    int ok = !b->failed;
    if (ok) ok = (!b->n || fwrite(b->p, 1, b->n, stdout) == b->n) && fflush(stdout) == 0 && !ferror(stdout);
    if (!ok) {
        fprintf(stderr, "tork check: output transport failed\n");
        /* Do not let process-exit flushing retry after SIGPIPE is restored. */
        fclose(stdout);
    }
    return ok;
}

int check_selector(const char *name)
{
    size_t i;
    for (i = 0; i < sizeof definitions / sizeof *definitions; i++)
        if (definitions[i].purpose && strcmp(name, definitions[i].name) == 0) return 1;
    return 0;
}

int check_contract(CheckContract *c)
{
    Buf b = {0};
    size_t i;
    b.limit = CHECK_BYTES;
    check_text(&b, "{");
    for (i = 0; i < sizeof definitions / sizeof *definitions; i++) {
        if (i) check_text(&b, ",");
        check_quote(&b, definitions[i].name);
        check_text(&b, ":");
        check_text(&b, definitions[i].schema);
    }
    check_text(&b, "}");
    c->defs = b.failed ? NULL : json_parse(b.p, b.n);
    buf_free(&b);
    return c->defs != NULL;
}

static int positive(const char *s, size_t n, unsigned *out)
{
    unsigned long v = 0;
    size_t i;
    if (!n || n > 9) return 0;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + (unsigned long)(s[i] - '0');
    }
    *out = (unsigned)v;
    return v != 0;
}

/* file:line:column: the last two numeric components, so paths may hold colons. */
static int location(CheckArgs *a, const char *value)
{
    const char *column = strrchr(value, ':'), *line = column;
    while (line && line > value && line[-1] != ':') line--;
    if (!column || !line || line == value || line - 1 == value) return 0;
    if (!positive(line, (size_t)(column - line), &a->line) || !positive(column + 1, strlen(column + 1), &a->column)) return 0;
    a->explainfile = (char *)malloc((size_t)(line - 1 - value) + 1);
    if (!a->explainfile) return 0;
    memcpy(a->explainfile, value, (size_t)(line - 1 - value));
    a->explainfile[line - 1 - value] = 0;
    return 1;
}

int check_args(CheckArgs *a, int argc, char **argv)
{
    unsigned seen = 0;
    int i, end = 0;
    memset(a, 0, sizeof *a);
    a->mode = CHECK_RUN;
    a->paths = (char **)malloc((size_t)(argc + 1) * sizeof *a->paths);
    if (!a->paths) goto bad;
    for (i = 0; i < argc; i++) {
        const char *arg = argv[i], *value = NULL;
        size_t j;
        if (end || arg[0] != '-' || strcmp(arg, "-") == 0) { a->paths[a->npaths++] = argv[i]; continue; }
        for (j = 0; j < sizeof options / sizeof *options; j++)
            if (strcmp(arg, options[j].name) == 0 ||
                (strcmp(options[j].name, "--effects") == 0 && strncmp(arg, "--effects=", 10) == 0)) break;
        if (j == sizeof options / sizeof *options || (seen & (1u << j))) goto bad;
        seen |= 1u << j;
        if (options[j].operation) {
            if (a->mode != CHECK_RUN) goto bad;
            a->mode = options[j].operation;
        }
        if (options[j].value) {
            if (strncmp(arg, "--effects=", 10) == 0) value = arg + 10;
            else if (i + 1 < argc) value = argv[++i];
            if (options[j].value == 1) {
                if (!value || (strcmp(value, "gradual") != 0 && strcmp(value, "strict") != 0)) goto bad;
                a->strict = strcmp(value, "strict") == 0;
            } else if (options[j].value == 3) {
                if (!value || !location(a, value)) goto bad;
            } else if (options[j].value == 4) {
                if (!value || !*value) goto bad;
                a->patch = value;
            } else {
                if (value && !check_selector(value)) goto bad;
                a->schema = value;
            }
        }
        if (strcmp(arg, "--json") == 0) a->json = 1;
        if (strcmp(arg, "--") == 0) end = 1;
    }
    for (i = 0; i < (int)(sizeof options / sizeof *options); i++)
        if ((seen & (1u << i)) && !(options[i].modes & a->mode)) goto bad;
    if (a->npaths && a->mode != CHECK_RUN && a->mode != CHECK_VERIFY) goto bad;
    return 1;
bad:
    fprintf(stderr, "tork check: invalid arguments; see tork check --help. Effects value: gradual or strict. "
            "Explain location: file:line:column, one-based. "
            "Verify patch: a unified diff path. "
            "Schema selectors: check.request, check.response, explain.request, explain.response, verify.request, verify.response, fix, help.response.\n");
    free(a->paths);
    free(a->explainfile);
    a->paths = NULL;
    a->explainfile = NULL;
    return 0;
}

/* This is the JSON Schema subset used by the request definitions above:
   local $ref, const, string (minLength, the diagnostic code pattern),
   integer (minimum), array (items, minItems) and closed objects. */
static int validates(const Json *defs, const Json *schema, const Json *v)
{
    const char *type, *ref;
    const Json *p, *q, *properties;
    if (!schema || !v) return 0;
    ref = json_str(schema, "$ref");
    if (ref) return strncmp(ref, "#/$defs/", 8) == 0 && validates(defs, json_get(defs, ref + 8), v);
    type = json_str(schema, "type");
    p = json_get(schema, "const");
    if (p && (v->type != JSON_STRING || p->type != JSON_STRING || v->len != p->len || memcmp(v->str, p->str, p->len))) return 0;
    if (!type) return 1;
    if (strcmp(type, "string") == 0) {
        const char *pattern = json_str(schema, "pattern");
        if (v->type != JSON_STRING || v->len < (size_t)json_num(schema, "minLength", 0)) return 0;
        if (pattern) {
            size_t i;
            if (strcmp(pattern, "^[EW][0-9]{4}$") != 0 || v->len != 5 || (v->str[0] != 'E' && v->str[0] != 'W')) return 0;
            for (i = 1; i < 5; i++) if (v->str[i] < '0' || v->str[i] > '9') return 0;
        }
        return 1;
    }
    if (strcmp(type, "integer") == 0)
        return v->type == JSON_NUMBER && isfinite(v->num) && v->num >= json_num(schema, "minimum", 0) &&
               v->num <= 4294967295.0 && v->num == (double)(long long)v->num;
    if (strcmp(type, "array") == 0) {
        size_t n = 0;
        if (v->type != JSON_ARRAY) return 0;
        for (p = v->child; p; p = p->next, n++)
            if (!validates(defs, json_get(schema, "items"), p)) return 0;
        return n >= (size_t)json_num(schema, "minItems", 0);
    }
    if (strcmp(type, "object") != 0 || v->type != JSON_OBJECT) return 0;
    properties = json_get(schema, "properties");
    for (p = v->child; p; p = p->next) {
        if (p->keylen != strlen(p->key)) return 0;
        for (q = v->child; q != p; q = q->next)
            if (p->keylen == q->keylen && memcmp(p->key, q->key, p->keylen) == 0) return 0;
        q = json_get(properties, p->key);
        if (!q || !validates(defs, q, p)) return 0;
    }
    p = json_get(schema, "required");
    for (p = p ? p->child : NULL; p; p = p->next)
        if (!json_get(v, p->str)) return 0;
    return 1;
}

int check_request(const CheckContract *c, const Json *request)
{
    return validates(c->defs, json_get(c->defs, "check.request"), request);
}

int check_explainrequest(const CheckContract *c, const Json *request)
{
    return validates(c->defs, json_get(c->defs, "explain.request"), request);
}

int check_verifyrequest(const CheckContract *c, const Json *request)
{
    return validates(c->defs, json_get(c->defs, "verify.request"), request);
}

static void strings(Buf *b, const char *const *s, size_t n)
{
    size_t i;
    check_text(b, "[");
    for (i = 0; i < n; i++) { if (i) check_text(b, ","); check_quote(b, s[i]); }
    check_text(b, "]");
}

int check_discovery(CheckContract *c, const CheckArgs *a, Buf *b)
{
    size_t i;
    if (a->mode == CHECK_SCHEMA) {
        check_text(b, "{\"$schema\":\"https://json-schema.org/draft/2020-12/schema\",\"title\":");
        check_quote(b, a->schema ? a->schema : "Tork checker");
        check_text(b, ",\"$defs\":");
        json_write(b, c->defs);
        if (a->schema) { check_text(b, ",\"$ref\":\"#/$defs/"); check_text(b, a->schema); check_text(b, "\""); }
        else {
            int first = 1;
            check_text(b, ",\"oneOf\":[");
            for (i = 0; i < sizeof definitions / sizeof *definitions; i++) if (definitions[i].purpose) {
                if (!first) check_text(b, ",");
                first = 0;
                check_text(b, "{\"$ref\":\"#/$defs/"); check_text(b, definitions[i].name); check_text(b, "\"}");
            }
            check_text(b, "]");
        }
        check_text(b, "}\n");
    } else if (a->json) {
        check_text(b, "{\"type\":\"help.response\",\"data\":{\"usage\":");
        strings(b, usage, sizeof usage / sizeof *usage);
        check_text(b, ",\"options\":{");
        for (i = 0; i < sizeof options / sizeof *options; i++) {
            if (i) check_text(b, ",");
            check_quote(b, options[i].name); check_text(b, ":"); check_quote(b, options[i].description);
        }
        check_text(b, "},\"commands\":{\"help\":\"tork check --help --json\",\"schema\":\"tork check --schema\","
                   "\"session\":\"tork check --stdio\",\"check\":\"tork check --json src/main.tork\","
                   "\"explain\":\"tork check --json --explain src/main.tork:1:5\",\"verify\":\"tork check --json --verify build/fix.diff src/main.tork\"},\"schemas\":[");
        {
            int first = 1;
            for (i = 0; i < sizeof definitions / sizeof *definitions; i++) if (definitions[i].purpose) {
                if (!first) check_text(b, ",");
                first = 0; check_quote(b, definitions[i].name);
            }
        }
        check_text(b, "],\"session\":{\"format\":\"jsonl\",\"operations\":[\"check\",\"explain\",\"verify\"],\"rules\":");
        strings(b, rules, sizeof rules / sizeof *rules);
        check_text(b, "},\"exitCodes\":{");
        for (i = 0; i < 3; i++) {
            char key[2] = {(char)('0' + i), 0};
            if (i) check_text(b, ",");
            check_quote(b, key); check_text(b, ":"); check_quote(b, exits[i]);
        }
        check_text(b, "},\"examples\":[");
        json_write(b, json_get(json_get(c->defs, "check.request"), "examples")->child);
        check_text(b, ",");
        json_write(b, json_get(json_get(c->defs, "explain.request"), "examples")->child);
        check_text(b, ",");
        json_write(b, json_get(json_get(c->defs, "verify.request"), "examples")->child);
        check_text(b, "]}}\n");
    } else {
        for (i = 0; i < sizeof usage / sizeof *usage; i++) { check_text(b, usage[i]); check_text(b, "\n"); }
        check_text(b, "\n");
        for (i = 0; i < sizeof options / sizeof *options; i++) {
            check_text(b, options[i].name); check_text(b, ": "); check_text(b, options[i].description); check_text(b, "\n");
        }
        for (i = 0; i < sizeof rules / sizeof *rules; i++) { check_text(b, "\n"); check_text(b, rules[i]); check_text(b, "\n"); }
        for (i = 0; i < 3; i++) { char num[16]; snprintf(num, sizeof num, "\nExit %u: ", (unsigned)i); check_text(b, num); check_text(b, exits[i]); check_text(b, "\n"); }
        check_text(b, "\nSchemas (tork check --schema [NAME]):\n");
        for (i = 0; i < sizeof definitions / sizeof *definitions; i++) if (definitions[i].purpose) {
            check_text(b, definitions[i].name); check_text(b, ": "); check_text(b, definitions[i].purpose); check_text(b, "\n");
        }
        check_text(b, "\nExamples:\ntork check src/main.tork\ntork check --json src/main.tork\ntork check --explain src/main.tork:1:5\n"
                   "tork check --json --explain src/main.tork:1:5\ntork check --verify build/fix.diff src/main.tork\n"
                   "tork check --json --verify build/fix.diff src/main.tork\ntork check --help --json\ntork check --schema check.request\ntork check --stdio\n");
        json_write(b, json_get(json_get(c->defs, "check.request"), "examples")->child);
        check_text(b, "\n");
        json_write(b, json_get(json_get(c->defs, "explain.request"), "examples")->child);
        check_text(b, "\n");
        json_write(b, json_get(json_get(c->defs, "verify.request"), "examples")->child);
        check_text(b, "\n");
    }
    return !b->failed;
}
