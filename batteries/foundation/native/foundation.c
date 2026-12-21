/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Foundation battery, native part
** (docs/batteries/foundation.md): registration and
** loading, base64, hex and UUID formatting. JSON is json.c.
*/
#include <stdint.h>
#include <string.h>

#include "foundation.h"
#include "tork_foundation.h"

int tork_foundation_load(tk_State *L, const char *file);

#define NULLKEY "Foundation.null"
#define ERRORKEY "Foundation.makeJSONError"

/* ---- JSON support. ---- */

void tkf_pushnull(tk_State *L)
{
    tk_getfield(L, TK_REGISTRYINDEX, NULLKEY);
}

void tkf_jsonerror(tk_State *L)
{
    if (tk_getfield(L, TK_REGISTRYINDEX, ERRORKEY) != TK_TFUNCTION) {
        tk_pop(L, 1);
        tk_error(L);
    }
    tk_insert(L, -2);
    tk_call(L, 1, 1);
    tk_error(L);
}

static int setjsonerror(tk_State *L)
{
    tkL_checktype(L, 2, TK_TFUNCTION);
    tk_setfield(L, TK_REGISTRYINDEX, ERRORKEY);
    return 0;
}

/* ---- Base64 and hex. ---- */

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64encode(tk_State *L)
{
    size_t n, i, o = 0;
    const unsigned char *s = (const unsigned char *)tkL_checklstring(L, 2, &n);
    tkL_Strbuf b;
    char *out;
    if (n > (SIZE_MAX / 4) * 3 - 2)
        tkL_error(L, "base64 input too large");
    out = tkL_buffinitsize(L, &b, (n + 2) / 3 * 4);
    for (i = 0; i + 2 < n; i += 3) {
        unsigned v = (unsigned)s[i] << 16 | (unsigned)s[i + 1] << 8 | s[i + 2];
        out[o++] = b64[v >> 18];
        out[o++] = b64[(v >> 12) & 63];
        out[o++] = b64[(v >> 6) & 63];
        out[o++] = b64[v & 63];
    }
    if (i < n) {
        unsigned v = (unsigned)s[i] << 16 | (i + 1 < n ? (unsigned)s[i + 1] << 8 : 0);
        out[o++] = b64[v >> 18];
        out[o++] = b64[(v >> 12) & 63];
        out[o++] = i + 1 < n ? b64[(v >> 6) & 63] : '=';
        out[o++] = '=';
    }
    tkL_pushresultsize(&b, o);
    return 1;
}

static int b64value(int c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

/* The bytes, or nil when s is not padded base64. */
static int b64decode(tk_State *L)
{
    size_t n, i, o = 0, pad = 0;
    const char *s = tkL_checklstring(L, 2, &n);
    tkL_Strbuf b;
    char *out;
    if (n % 4 != 0)
        goto bad;
    if (n && s[n - 1] == '=')
        pad++;
    if (n > 1 && s[n - 2] == '=')
        pad++;
    out = tkL_buffinitsize(L, &b, n / 4 * 3);
    for (i = 0; i < n; i += 4) {
        int a = b64value(s[i]), c = b64value(s[i + 1]);
        int d = s[i + 2] == '=' && i + 4 == n && pad == 2 ? 0 : b64value(s[i + 2]);
        int e = s[i + 3] == '=' && i + 4 == n && pad >= 1 ? 0 : b64value(s[i + 3]);
        unsigned v;
        if (a < 0 || c < 0 || d < 0 || e < 0)
            goto bad;
        v = (unsigned)a << 18 | (unsigned)c << 12 | (unsigned)d << 6 | (unsigned)e;
        out[o++] = (char)(v >> 16);
        out[o++] = (char)(v >> 8);
        out[o++] = (char)v;
    }
    tkL_pushresultsize(&b, o - pad);
    return 1;
bad:
    tk_pushnil(L);
    return 1;
}

static int hexencode(tk_State *L)
{
    static const char digits[] = "0123456789abcdef";
    size_t n, i;
    const unsigned char *s = (const unsigned char *)tkL_checklstring(L, 2, &n);
    tkL_Strbuf b;
    char *out;
    if (n > SIZE_MAX / 2)
        tkL_error(L, "hex input too large");
    out = tkL_buffinitsize(L, &b, n * 2);
    for (i = 0; i < n; i++) {
        out[2 * i] = digits[s[i] >> 4];
        out[2 * i + 1] = digits[s[i] & 15];
    }
    tkL_pushresultsize(&b, n * 2);
    return 1;
}

static int hexdigit(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int hexdecode(tk_State *L)
{
    size_t n, i;
    const char *s = tkL_checklstring(L, 2, &n);
    tkL_Strbuf b;
    char *out;
    if (n % 2) {
        tk_pushnil(L);
        return 1;
    }
    out = tkL_buffinitsize(L, &b, n / 2);
    for (i = 0; i < n; i += 2) {
        int h = hexdigit(s[i]), l = hexdigit(s[i + 1]);
        if (h < 0 || l < 0) {
            tk_pushnil(L);
            return 1;
        }
        out[i / 2] = (char)(h << 4 | l);
    }
    tkL_pushresultsize(&b, n / 2);
    return 1;
}

/* uuid(): a version 4 UUID from the captured Math module. */
static int ruuid(tk_State *L)
{
    static const char digits[] = "0123456789ABCDEF";
    unsigned char b[16];
    char out[36];
    int i, o = 0;
    tk_settop(L, 0);
    tkL_argcheck(L, tk_type(L, tk_upvalueindex(1)) == TK_TTABLE, 1, "Math random is unavailable");
    for (i = 0; i < 16; i++) {
        tk_getfield(L, tk_upvalueindex(1), "random");
        tk_pushnumber(L, 0); tk_pushnumber(L, 255);
        tk_call(L, 2, 1);
        b[i] = (unsigned char)tk_tonumber(L, -1); tk_pop(L, 1);
    }
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40);
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80);
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out[o++] = '-';
        out[o++] = digits[b[i] >> 4];
        out[o++] = digits[b[i] & 15];
    }
    tk_pushlstring(L, out, sizeof out);
    return 1;
}

static const tkL_Reg native[] = {
    {"setjsonerror", setjsonerror},
    {"decode", tkf_decode},
    {"encode", tkf_encode},
    {"base64encode", b64encode},
    {"base64decode", b64decode},
    {"hexencode", hexencode},
    {"hexdecode", hexdecode},
    {NULL, NULL},
};

/* ---- Loading: each part the first time one of its names is read (docs/batteries/foundation.md). ---- */

static const struct {
    const char *name, *file;
} parts[] = {
    {"Set", "collections.tork"},
    {"Deque", "collections.tork"},
    {"OrderedDictionary", "collections.tork"},
    {"Data", "data.tork"},
    {"JSON", "json.tork"},
    {"JSONError", "json.tork"},
    {"Result", "result.tork"},
    {"Duration", "time.tork"},
    {"Date", "time.tork"},
    {"NumberFormatter", "time.tork"},
    {"DateFormatter", "time.tork"},
    {"ISO8601DateFormatter", "time.tork"},
    {"ByteCountFormatter", "time.tork"},
    {"UUID", "uuid.tork"},
    {"UUIDError", "uuid.tork"},
    {"Path", "path.tork"},
};

/* The module's __index(M, key): upvalue 1 is the native table, upvalue 2
   the parts already run. */
static int part(tk_State *L)
{
    const char *key = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : "";
    size_t i;
    for (i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        if (strcmp(parts[i].name, key) != 0)
            continue;
        if (tk_getfield(L, tk_upvalueindex(2), parts[i].file) == TK_TNIL) {
            tk_pushboolean(L, 1);
            tk_setfield(L, tk_upvalueindex(2), parts[i].file);
            tk_pushvalue(L, 1);
            tk_pushvalue(L, tk_upvalueindex(1));
            tork_foundation_load(L, parts[i].file);
            tk_pop(L, 2);
            tkL_sealtypes(L, 1); /* the part's exported types (docs/language/modules.md) */
        }
        tk_pushvalue(L, 2);
        tk_rawget(L, 1);
        return 1;
    }
    return 0;
}

static int load(tk_State *L)
{
    if (!tkL_findmodule(L, "Math")) tkL_error(L, "Foundation requires Math");
    tk_setfield(L, TK_REGISTRYINDEX, "Foundation.Math");
    tk_createtable(L, 0, 32); /* the module */
    tk_createtable(L, 0, 24); /* the native functions */
    tkL_register(L, NULL, native);
    tk_getfield(L, TK_REGISTRYINDEX, "Foundation.Math"); tk_setfield(L, -2, "Math");
    tk_createtable(L, 0, 0);
    tk_freeze(L, -1);
    tk_pushvalue(L, -1);
    tk_setfield(L, TK_REGISTRYINDEX, NULLKEY);
    tk_setfield(L, -2, "null");
    tk_getfield(L, TK_REGISTRYINDEX, "Foundation.Math");
    tk_pushcclosure(L, ruuid, "uuid", 1);
    tk_setfield(L, -2, "uuid");
    tork_foundation_load(L, "foundation.tork");
    tk_createtable(L, 0, 2); /* the module's metatable */
    tk_pushvalue(L, -2);
    tk_createtable(L, 0, 8);
    tk_pushcclosure(L, part, "Foundation", 2);
    tk_setfield(L, -2, "__index");
    /* The names __index loads, for tools (docs/batteries/foundation.md). */
    tk_createtable(L, (int)(sizeof parts / sizeof parts[0]), 0);
    {
        size_t i;
        for (i = 0; i < sizeof parts / sizeof parts[0]; i++) {
            tk_pushstring(L, parts[i].name);
            tk_rawseti(L, -2, (int64_t)i + 1);
        }
    }
    tk_setfield(L, -2, "__members");
    tk_setmetatable(L, -3);
    tk_pop(L, 1);
    return 1;
}

void tork_open_foundation(tk_State *L)
{
    tkL_registermodule(L, "Foundation", load);
}
