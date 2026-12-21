/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Bundles and require over registered modules (docs/toolchain/build.md,
** docs/toolchain/build.md). A bundle's files and library targets become named
** modules (docs/batteries/README.md); tkL_openrequire's require resolves require-by-string
** paths to those names and reads no files.
*/
#include <string.h>

#include "tork.h"
#include "tork_lib.h"
#include "tk_opcodes.h"
#include "tk_cipher.h"
#include "tk_state.h"

#define MAXNAME 1024

/* ---- Placeholders for cyclic importers (docs/language/modules.md). ---- */

TKI_COLD static int cyclicget(tk_State *L)
{
    const char *k = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : "unknown";
    tkL_error(L, "Cannot access the exported field '%s' because it has a cyclic dependency on its requiring module", k);
    return 0;
}

TKI_COLD static int cyclicset(tk_State *L)
{
    const char *k = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : "unknown";
    tkL_error(L, "Cannot set the exported field '%s' because it has a cyclic dependency on its requiring module", k);
    return 0;
}

/* The loader of one compiled file: upvalue 1 is its chunk, upvalue 2 its
   chunk name. A file that declares public names leaves a locked
   placeholder in the module cache while it runs, and the placeholder
   becomes its table, so an importer in a cycle holds the module's value. */
TKI_COLD static int fileloader(tk_State *L)
{
    size_t len;
    const char *chunk = tk_tolstring(L, tk_upvalueindex(1), &len);
    const char *name = tk_tostring(L, 1);
    int exports, base;
    if (tk_load(L, tk_tostring(L, tk_upvalueindex(2)), chunk, len, TK_GLOBALSINDEX) != TK_OK)
        tk_error(L);
    exports = tk_usesexport(L, -1);
    if (exports) {
        tk_createtable(L, 0, 0);
        tk_createtable(L, 0, 2);
        tk_pushcfunction(L, cyclicget, "CyclicDependencyIndexError");
        tk_setfield(L, -2, "__index");
        tk_pushcfunction(L, cyclicset, "CyclicDependencyNewIndexError");
        tk_setfield(L, -2, "__newindex");
        tk_setmetatable(L, -2);
        tkL_findtable(L, TK_REGISTRYINDEX, "_MODULES", 4);
        tk_pushvalue(L, -2);
        tk_setfield(L, -2, name);
        tk_pop(L, 1);
        tk_insert(L, -2); /* placeholder, function */
    }
    base = tk_gettop(L) - 1;
    tk_call(L, 0, TK_MULTRET);
    if (tk_gettop(L) - base != 1)
        tkL_error(L, "module must return a single value");
    if (exports && tk_type(L, -1) == TK_TTABLE) {
        int ph = tk_gettop(L) - 1, res = tk_gettop(L);
        tk_pushnil(L);
        tk_setmetatable(L, ph);
        tk_pushnil(L);
        while (tk_next(L, res)) {
            tk_pushvalue(L, -2);
            tk_insert(L, -2);
            tk_rawset(L, ph);
        }
        if (!tk_getmetatable(L, res))
            tk_pushnil(L);
        tk_setmetatable(L, ph);
        tk_freeze(L, ph);
        tkL_sealtypes(L, ph);
        tk_settop(L, ph);
    }
    return 1;
}

/* The loader of a library target: upvalue 1 lists its files' module names.
   Their public names merge into one frozen table (docs/toolchain/packages.md). */
TKI_COLD static int libraryloader(tk_State *L)
{
    int i, n, files = tk_upvalueindex(1), res, from;
    n = (int)tk_objlen(L, files);
    tk_createtable(L, 0, 0);
    res = tk_gettop(L);
    tk_createtable(L, 0, 0); /* name -> the file that made it public */
    from = tk_gettop(L);
    for (i = 1; i <= n; i++) {
        const char *file;
        tk_rawgeti(L, files, i);
        file = tk_tostring(L, -1);
        if (!tkL_findmodule(L, file))
            tkL_error(L, "no module for %s", file);
        if (tk_type(L, -1) != TK_TTABLE)
            tkL_error(L, "%s.tork returns a %s; a library file must return its public names", file,
                      tkL_typename(L, -1));
        tk_pushnil(L);
        while (tk_next(L, -2)) {
            tk_pushvalue(L, -2);
            if (tk_rawget(L, from) != TK_TNIL) {
                const char *k = tk_type(L, -3) == TK_TSTRING ? tk_tostring(L, -3) : "?";
                tkL_error(L, "'%s' is public in both %s.tork and %s.tork", k, tk_tostring(L, -1), file);
            }
            tk_pop(L, 1);
            tk_pushvalue(L, -2);
            tk_pushvalue(L, -5); /* the file's name */
            tk_rawset(L, from);
            tk_pushvalue(L, -2);
            tk_insert(L, -2);
            tk_rawset(L, res);
        }
        tk_pop(L, 2);
    }
    tk_settop(L, res);
    tk_freeze(L, res);
    tkL_sealtypes(L, res);
    return 1;
}

/* A library product's entry: returns its library's module. */
TKI_COLD static int libraryentry(tk_State *L)
{
    if (!tkL_findmodule(L, tk_tostring(L, tk_upvalueindex(1))))
        tkL_error(L, "no module %s", tk_tostring(L, tk_upvalueindex(1)));
    return 1;
}

/* ---- Reading a bundle. ---- */

typedef struct Rd {
    const unsigned char *p, *end;
    int encrypted;
    tki_ChaCha cc;
} Rd;

TKI_COLD static int rdbyte(Rd *r, unsigned char *out)
{
    if (r->p >= r->end)
        return 0;
    if (r->encrypted) {
        unsigned char b = *r->p++;
        tki_chacha_xor(&r->cc, out, &b, 1);
    } else {
        *out = *r->p++;
    }
    return 1;
}

TKI_COLD static int rdu32(Rd *r, size_t *out)
{
    unsigned char b[4];
    if (r->end - r->p < 4)
        return 0;
    if (r->encrypted)
        tki_chacha_xor(&r->cc, b, r->p, 4);
    else
        memcpy(b, r->p, 4);
    r->p += 4;
    *out = (size_t)b[0] | (size_t)b[1] << 8 | (size_t)b[2] << 16 | (size_t)b[3] << 24;
    return 1;
}

/* Reads a raw (unencrypted at container layer) length-prefixed chunk payload. */
TKI_COLD static int rdchunk(Rd *r, const char **s, size_t *len)
{
    if (!rdu32(r, len) || (size_t)(r->end - r->p) < *len)
        return 0;
    *s = (const char *)r->p;
    r->p += *len;
    return 1;
}

/* Reads a bundle metadata string (decrypted into buf when container is encrypted). */
TKI_COLD static int rdmeta(Rd *r, char *buf, size_t cap, const char **s, size_t *len)
{
    if (!rdu32(r, len) || (size_t)(r->end - r->p) < *len)
        return 0;
    if (r->encrypted) {
        if (*len > cap)
            return 0;
        if (*len)
            tki_chacha_xor(&r->cc, (uint8_t *)buf, r->p, *len);
        *s = buf;
    } else {
        *s = (const char *)r->p;
    }
    r->p += *len;
    return 1;
}

/* Pushes a file's module name: its path without ".tork". */
TKI_COLD static int pushmodname(tk_State *L, const char *path, size_t len)
{
    if (len < 6 || memcmp(path + len - 5, ".tork", 5) != 0)
        return 0;
    tk_pushlstring(L, path, len - 5);
    return 1;
}

TKI_COLD int tkL_loadbundle(tk_State *L, const char *data, size_t size)
{
    Rd r;
    size_t count, i;
    int top = tk_gettop(L), entry = 0, entrykind = 0;
    char ebuf[MAXNAME], sbuf[MAXNAME], tbuf[MAXNAME];
    const char *es = NULL, *mainchunk = NULL;
    size_t esl = 0, mainsize = 0;
    unsigned char ver, bflags = 0;
    memset(&r, 0, sizeof r);
    r.p = (const unsigned char *)data;
    r.end = r.p + size;
    if (size < 5 ||
        r.p[0] != (unsigned char)TORK_BN_MAGIC0 || r.p[1] != (unsigned char)TORK_BN_MAGIC1 ||
        r.p[2] != (unsigned char)TORK_BN_MAGIC2 || r.p[3] != (unsigned char)TORK_BN_MAGIC3)
        goto bad;
    ver = r.p[4];
    r.p += 5;
    if (ver == 1) {
        if (TORK_PROFILE_FP != 0)
            goto bad;
    } else if (ver == 2) {
        if (r.p >= r.end)
            goto bad;
        bflags = *r.p++;
        if ((bflags & ~3u) != 0)
            goto bad;
        if (TORK_PROFILE_FP != 0) {
            if (!(bflags & 2u) || r.p >= r.end || *r.p++ != (unsigned char)TORK_PROFILE_FP)
                goto bad;
        } else if (bflags & 2u) {
            goto bad;
        }
        if (bflags & 1u) {
            uint8_t key[32];
            if ((size_t)(r.end - r.p) < 12 || !tki_resolve_bckey(L->g->bckey, L->g->hasbckey, key))
                goto bad;
            tki_chacha_init(&r.cc, key, r.p, 0);
            r.p += 12;
            r.encrypted = 1;
        }
    } else {
        goto bad;
    }
    if (!rdu32(&r, &count))
        goto bad;
    for (i = 0; i < count; i++) {
        const char *s, *t;
        size_t sl, tl, n, j;
        unsigned char kind;
        if (!rdbyte(&r, &kind))
            goto bad;
        if (kind == 'f' || kind == 'F') {
            if (!rdmeta(&r, sbuf, sizeof sbuf, &s, &sl) || !rdchunk(&r, &t, &tl))
                goto bad;
            tkL_findtable(L, TK_REGISTRYINDEX, "_LOADERS", 4);
            if (kind == 'f') {
                if (!pushmodname(L, s, sl))
                    goto bad;
            } else {
                if (sl == 0)
                    goto bad;
                tk_pushlstring(L, s, sl);
            }
            tk_pushlstring(L, t, tl);
            tk_pushstring(L, kind == 'f' ? "@" : "=");
            tk_pushlstring(L, s, sl);
            tk_concat(L, 2);
            tk_pushcclosure(L, fileloader, "fileloader", 2);
            tk_rawset(L, -3);
            tk_pop(L, 1);
            if ((entrykind == 'f' || entrykind == 'F') && esl == sl && memcmp(es, s, sl) == 0) {
                mainchunk = t;
                mainsize = tl;
            }
        } else if (kind == 'l' || kind == 'L') {
            if (!rdmeta(&r, sbuf, sizeof sbuf, &s, &sl) || !rdu32(&r, &n))
                goto bad;
            tkL_findtable(L, TK_REGISTRYINDEX, "_LOADERS", 4);
            tk_pushlstring(L, s, sl);
            tk_createtable(L, (int)(n < 1024 ? n : 1024), 0);
            for (j = 1; j <= n; j++) {
                if (!rdmeta(&r, tbuf, sizeof tbuf, &t, &tl))
                    goto bad;
                if (kind == 'l') {
                    if (!pushmodname(L, t, tl))
                        goto bad;
                } else {
                    if (tl == 0)
                        goto bad;
                    tk_pushlstring(L, t, tl);
                }
                tk_rawseti(L, -2, (int)j);
            }
            tk_pushcclosure(L, libraryloader, "libraryloader", 1);
            tk_rawset(L, -3);
            tk_pop(L, 1);
        } else if (kind == 'a') {
            char key[MAXNAME];
            if (!rdmeta(&r, sbuf, sizeof sbuf, &s, &sl) || !rdmeta(&r, tbuf, sizeof tbuf, &t, &tl) || sl >= sizeof key)
                goto bad;
            for (j = 0; j < sl; j++)
                key[j] = (char)(s[j] >= 'A' && s[j] <= 'Z' ? s[j] + 32 : s[j]);
            tkL_findtable(L, TK_REGISTRYINDEX, "_ALIASES", 4);
            tk_pushlstring(L, key, sl);
            tk_pushlstring(L, t, tl);
            tk_rawset(L, -3);
            tk_pop(L, 1);
        } else if (kind == 'e' && !entry) {
            unsigned char ek;
            if (!rdbyte(&r, &ek))
                goto bad;
            entrykind = ek;
            if (!rdmeta(&r, ebuf, sizeof ebuf, &es, &esl) || (entrykind != 'f' && entrykind != 'F' && entrykind != 'l'))
                goto bad;
            entry = 1;
        } else {
            goto bad;
        }
    }
    if (!entry || r.p != r.end)
        goto bad;
    if (entrykind == 'l') {
        tk_pushlstring(L, es, esl);
        tk_pushcclosure(L, libraryentry, "libraryentry", 1);
        return TK_OK;
    }
    /* The main chunk itself, so the host passes it arguments. */
    if (mainchunk == NULL)
        goto bad;
    tk_pushstring(L, entrykind == 'F' ? "=" : "@");
    tk_pushlstring(L, es, esl);
    tk_concat(L, 2);
    if (tk_load(L, tk_tostring(L, -1), mainchunk, mainsize, TK_GLOBALSINDEX) != TK_OK) {
        tk_remove(L, -2);
        return TK_ERRSYNTAX;
    }
    tk_remove(L, -2);
    return TK_OK;
bad:
    tk_settop(L, top);
    tk_pushstring(L, "malformed bundle");
    return TK_ERRSYNTAX;
}

/* ---- require over registered modules. ---- */

/* Removes "." and "x/.." components of a relative path in place; returns 0
   when the path leaves its root. */
TKI_COLD static int normalize(char *path)
{
    char out[MAXNAME];
    size_t o = 0;
    const char *p = path;
    while (*p) {
        const char *s;
        size_t l;
        while (*p == '/')
            p++;
        if (!*p)
            break;
        s = p;
        while (*p && *p != '/')
            p++;
        l = (size_t)(p - s);
        if (l == 1 && s[0] == '.')
            continue;
        if (l == 2 && s[0] == '.' && s[1] == '.') {
            if (o == 0)
                return 0;
            while (o > 0 && out[o - 1] != '/')
                o--;
            if (o > 0)
                o--;
            continue;
        }
        if (o + l + 2 > sizeof out)
            return 0;
        if (o)
            out[o++] = '/';
        memcpy(out + o, s, l);
        o += l;
    }
    out[o] = 0;
    memcpy(path, out, o + 1);
    return 1;
}

TKI_COLD static int requireerror(tk_State *L, const char *path, const char *msg)
{
    tkL_error(L, "error requiring module \"%s\": %s", path, msg);
    return 0;
}

TKI_COLD static int findpath(tk_State *L, const char *path)
{
    size_t l = strlen(path);
    char init[MAXNAME + 8];
    if (tkL_findmodule(L, path))
        return 1;
    if (l + 6 > sizeof init)
        return 0;
    memcpy(init, path, l);
    memcpy(init + l, l ? "/init" : "init", 6);
    return tkL_findmodule(L, init);
}

TKI_COLD static int registryrequire(tk_State *L)
{
    const char *path = tkL_checkstring(L, 1);
    char target[MAXNAME];
    tk_settop(L, 1);
    if (strncmp(path, "./", 2) == 0 || strncmp(path, "../", 3) == 0) {
        tk_Debug ar;
        int level = 1;
        const char *slash;
        size_t dl;
        while (tk_getinfo(L, level, "s", &ar) && strcmp(ar.what, "C") == 0)
            level++;
        if (!tk_getinfo(L, level, "s", &ar) || ar.source[0] != '@')
            return requireerror(L, path, "require is not supported in this context");
        slash = strrchr(ar.source, '/');
        dl = slash ? (size_t)(slash - ar.source - 1) : 0;
        if (dl + strlen(path) + 2 > sizeof target)
            return requireerror(L, path, "path too long");
        memcpy(target, ar.source + 1, dl);
        target[dl] = '/';
        strcpy(target + dl + 1, path);
    } else if (path[0] == '@') {
        const char *e = strchr(path, '/');
        size_t nl = e ? (size_t)(e - path - 1) : strlen(path + 1), i, vl;
        char key[MAXNAME];
        const char *v;
        if (nl >= sizeof key)
            return requireerror(L, path, "alias too long");
        for (i = 0; i < nl; i++)
            key[i] = (char)(path[1 + i] >= 'A' && path[1 + i] <= 'Z' ? path[1 + i] + 32 : path[1 + i]);
        key[nl] = 0;
        tkL_findtable(L, TK_REGISTRYINDEX, "_ALIASES", 4);
        if (tk_getfield(L, -1, key) != TK_TSTRING) {
            tk_pushfstring(L, "@%s is not a valid alias", key);
            return requireerror(L, path, tk_tostring(L, -1));
        }
        v = tk_tolstring(L, -1, &vl);
        if (vl + (e ? strlen(e) : 0) + 1 > sizeof target)
            return requireerror(L, path, "path too long");
        memcpy(target, v, vl);
        strcpy(target + vl, e ? e : "");
    } else {
        if (tkL_findmodule(L, path))
            return 1;
        return requireerror(L, path, "no module registered with this name");
    }
    if (!normalize(target) || !findpath(L, target))
        return requireerror(L, path, "no module present at resolved path");
    return 1;
}

TKI_COLD void tkL_openrequire(tk_State *L)
{
    tk_pushcfunction(L, registryrequire, "require");
    tk_setglobal(L, "require");
}
