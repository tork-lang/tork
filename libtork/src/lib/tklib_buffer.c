/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Buffers (docs/library/README.md#buffer-methods): the Buffer type value and
** the methods of every buffer, with 0-based byte offsets, little-endian
** values, and BUILTIN versions of the typed reads and writes. A write takes
** the value before the offset: b.writeInt8(v, at: o).
*/
#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_vm.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_BUFFER

static char *checkbuf(tk_State *L, int arg, size_t *len)
{
    char *p = (char *)tk_tobuffer(L, arg, len);
    if (p == NULL)
        tkL_typeerror(L, arg, "buffer");
    return p;
}

static void bounds(tk_State *L, int offset, size_t len, size_t size)
{
    if (tki_bufout(offset, len, size))
        tkL_error(L, "buffer access out of bounds");
}

/* The bytes from offset to the end, or -1 when offset is outside. */
static int rest(size_t len, int offset)
{
    return offset < 0 || (size_t)offset > len ? -1 : (int)(len - (size_t)offset);
}

/* Buffer.count(n), Buffer(count: n). */
static int f_create(tk_State *L)
{
    int size = tkL_checkint(L, 1);
    tkL_argcheck(L, size >= 0, 1, "size");
    tk_newbuffer(L, (size_t)size);
    return 1;
}

/* Buffer(s): the type value's table comes first. */
static int f_fromstring(tk_State *L)
{
    size_t len;
    const char *s;
    tk_remove(L, 1);
    s = tkL_checklstring(L, 1, &len);
    memcpy(tk_newbuffer(L, len), s, len);
    return 1;
}

static int f_len(tk_State *L)
{
    size_t len;
    checkbuf(L, 1, &len);
    tk_pushnumber(L, (double)len);
    return 1;
}

/* Typed reads and writes; T is the C type, NAME its suffix. Integers are
   written from the value's unsigned 32-bit view. */
#define READ(NAME, T) \
    static int f_read##NAME(tk_State *L) \
    { \
        size_t len; \
        char *p = checkbuf(L, 1, &len); \
        int offset = tkL_checkint(L, 2); \
        T v; \
        bounds(L, offset, len, sizeof(T)); \
        memcpy(&v, p + offset, sizeof(T)); \
        tk_pushnumber(L, (double)v); \
        return 1; \
    }

#define WRITEINT(NAME, T) \
    static int f_write##NAME(tk_State *L) \
    { \
        size_t len; \
        char *p = checkbuf(L, 1, &len); \
        T v = (T)tki_tou32(tkL_checknumber(L, 2)); \
        int offset = tkL_checkint(L, 3); \
        bounds(L, offset, len, sizeof(T)); \
        memcpy(p + offset, &v, sizeof(T)); \
        return 0; \
    }

#define WRITEFP(NAME, T) \
    static int f_write##NAME(tk_State *L) \
    { \
        size_t len; \
        char *p = checkbuf(L, 1, &len); \
        T v = (T)tkL_checknumber(L, 2); \
        int offset = tkL_checkint(L, 3); \
        bounds(L, offset, len, sizeof(T)); \
        memcpy(p + offset, &v, sizeof(T)); \
        return 0; \
    }

READ(i8, int8_t)
READ(u8, uint8_t)
READ(i16, int16_t)
READ(u16, uint16_t)
READ(i32, int32_t)
READ(u32, uint32_t)
READ(f32, float)
READ(f64, double)
WRITEINT(i8, int8_t)
WRITEINT(u8, uint8_t)
WRITEINT(i16, int16_t)
WRITEINT(u16, uint16_t)
WRITEINT(i32, int32_t)
WRITEINT(u32, uint32_t)
WRITEFP(f32, float)
WRITEFP(f64, double)

/* 64-bit integers, as the integer type. */
static int f_readinteger(tk_State *L)
{
    size_t len;
    char *p = checkbuf(L, 1, &len);
    int offset = tkL_checkint(L, 2);
    int64_t v;
    bounds(L, offset, len, 8);
    memcpy(&v, p + offset, 8);
    tk_pushinteger(L, v);
    return 1;
}

static int f_writeinteger(tk_State *L)
{
    size_t len;
    char *p = checkbuf(L, 1, &len);
    int ok, offset;
    int64_t v = tk_tointegerx(L, 2, &ok);
    if (!ok)
        tkL_typeerror(L, 2, "integer");
    offset = tkL_checkint(L, 3);
    bounds(L, offset, len, 8);
    memcpy(p + offset, &v, 8);
    return 0;
}

static int f_readstring(tk_State *L)
{
    size_t len;
    char *p = checkbuf(L, 1, &len);
    int offset = tkL_checkint(L, 2), size = tkL_checkint(L, 3);
    tkL_argcheck(L, size >= 0, 3, "size");
    bounds(L, offset, len, (unsigned)size);
    tk_pushlstring(L, p + offset, (size_t)size);
    return 1;
}

static int f_writestring(tk_State *L)
{
    size_t len, size;
    char *p = checkbuf(L, 1, &len);
    const char *s = tkL_checklstring(L, 2, &size);
    int offset = tkL_checkint(L, 3), count;
    count = tkL_optint(L, 4, (int)size);
    tkL_argcheck(L, count >= 0, 4, "count");
    if ((size_t)count > size)
        tkL_error(L, "string length overflow");
    bounds(L, offset, len, (unsigned)count);
    memcpy(p + offset, s, (size_t)count);
    return 0;
}

static int f_copy(tk_State *L)
{
    size_t tlen, slen;
    char *t = checkbuf(L, 1, &tlen);
    char *s = checkbuf(L, 2, &slen);
    int toffset = tkL_checkint(L, 3);
    int soffset = tkL_optint(L, 4, 0);
    int size = tkL_optint(L, 5, rest(slen, soffset));
    if (size < 0)
        tkL_error(L, "buffer access out of bounds");
    bounds(L, soffset, slen, (unsigned)size);
    bounds(L, toffset, tlen, (unsigned)size);
    memmove(t + toffset, s + soffset, (size_t)size);
    return 0;
}

static int f_fill(tk_State *L)
{
    size_t len;
    char *p = checkbuf(L, 1, &len);
    uint32_t value = tki_tou32(tkL_checknumber(L, 2));
    int offset = tkL_checkint(L, 3);
    int size = tkL_optint(L, 4, rest(len, offset));
    if (size < 0)
        tkL_error(L, "buffer access out of bounds");
    bounds(L, offset, len, (unsigned)size);
    memset(p + offset, (int)(value & 0xFF), (size_t)size);
    return 0;
}

/* The bit range of readbits and writebits, checked; its bytes as a
   little-endian word. */
static void bitrange(tk_State *L, size_t len, int64_t bitoffset, int bitcount, unsigned *start, unsigned *end)
{
    if (bitoffset < 0)
        tkL_error(L, "buffer access out of bounds");
    if ((unsigned)bitcount > 32)
        tkL_error(L, "bit count is out of range of [0; 32]");
    if ((uint64_t)bitoffset + (unsigned)bitcount > (uint64_t)len * 8)
        tkL_error(L, "buffer access out of bounds");
    *start = (unsigned)(bitoffset / 8);
    *end = (unsigned)((bitoffset + bitcount + 7) / 8);
}

static uint64_t loadbytes(const char *p, unsigned start, unsigned end)
{
    uint64_t data = 0;
    unsigned i;
    for (i = end; i > start; i--)
        data = (data << 8) | (unsigned char)p[i - 1];
    return data;
}

static int f_readbits(tk_State *L)
{
    size_t len;
    char *p = checkbuf(L, 1, &len);
    int64_t bitoffset = tki_toi64(tkL_checknumber(L, 2));
    int bitcount = tkL_checkint(L, 3);
    unsigned start, end;
    uint64_t data;
    bitrange(L, len, bitoffset, bitcount, &start, &end);
    data = loadbytes(p, start, end);
    tk_pushnumber(L, (double)(uint32_t)((data >> (bitoffset & 7)) & (((uint64_t)1 << bitcount) - 1)));
    return 1;
}

static int f_writebits(tk_State *L)
{
    size_t len;
    char *p = checkbuf(L, 1, &len);
    uint32_t value = tki_tou32(tkL_checknumber(L, 2));
    int64_t bitoffset = tki_toi64(tkL_checknumber(L, 3));
    int bitcount = tkL_checkint(L, 4);
    unsigned start, end, i;
    uint64_t data, mask;
    bitrange(L, len, bitoffset, bitcount, &start, &end);
    data = loadbytes(p, start, end);
    mask = (((uint64_t)1 << bitcount) - 1) << (bitoffset & 7);
    data = (data & ~mask) | (((uint64_t)value << (bitoffset & 7)) & mask);
    for (i = start; i < end; i++) {
        p[i] = (char)(data & 0xFF);
        data >>= 8;
    }
    return 0;
}

static const tkL_Reg bufmethods[] = {
    {"copy", f_copy},
    {"count", f_len},
    {"fill", f_fill},
    {"readBits", f_readbits},
    {"readFloat32", f_readf32},
    {"readFloat64", f_readf64},
    {"readInt16", f_readi16},
    {"readInt32", f_readi32},
    {"readInt64", f_readinteger},
    {"readInt8", f_readi8},
    {"readString", f_readstring},
    {"readUInt16", f_readu16},
    {"readUInt32", f_readu32},
    {"readUInt8", f_readu8},
    {"writeBits", f_writebits},
    {"writeFloat32", f_writef32},
    {"writeFloat64", f_writef64},
    {"writeInt16", f_writei16},
    {"writeInt32", f_writei32},
    {"writeInt64", f_writeinteger},
    {"writeInt8", f_writei8},
    {"writeString", f_writestring},
    {"writeUInt16", f_writeu16},
    {"writeUInt32", f_writeu32},
    {"writeUInt8", f_writeu8},
    {NULL, NULL}
};

int tk_openbuffer(tk_State *L)
{
    tki_methodtable(L, TK_TBUFFER);
    tkL_register(L, NULL, bufmethods);
    tki_registerbuiltins(L, "@buffer");
    tk_pop(L, 1);
    tki_typevalue(L, "Buffer", f_fromstring);
    tk_pushcfunction(L, f_create, "count");
    tk_setfield(L, -2, "count");
    tk_pop(L, 1);
    return 0;
}

#endif
