/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The os library (docs/embedding/sandbox.md, docs/library/README.md): clock, date and time,
** and nothing with ambient authority. os.time reads a date table as UTC.
** Calendar fields: month 1 to 12,
** wday 1 to 7 with Sunday 1, yday 1 to 366.
*/
#include <string.h>
#include <time.h>

#include "tork_lib.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_OS

#define DATEOPTIONS "aAbBcdHIjmMpSUwWxXyYzZ%"

static int o_clock(tk_State *L)
{
    tk_pushnumber(L, tk_clock(L));
    return 1;
}

/* Seconds since 1970 of a UTC date, through its Julian day number; -1 for
   dates before 1970. Out-of-range months are folded into the year. In 64
   bits, so no int field overflows it. */
static double utcseconds(const struct tm *t)
{
    int64_t carry = (t->tm_mon % 12 < 2 ? 1 : 0) - t->tm_mon / 12;
    int64_t y = (int64_t)t->tm_year + 1900 + 4800 - carry;
    int64_t m = (int64_t)t->tm_mon + 1 + 12 * carry - 3;
    int64_t jd = t->tm_mday + (153 * m + 2) / 5 + 365 * y + y / 4 - y / 100 + y / 400 - 32045;
    const int64_t epoch = 2440588; /* the Julian day of 1970-01-01 */
    double s;
    if (jd < epoch)
        return -1;
    s = (double)jd * 86400.0 + t->tm_hour * 3600.0 + t->tm_min * 60.0 + t->tm_sec;
    if (s < (double)epoch * 86400.0)
        return -1;
    return s - (double)epoch * 86400.0;
}

static void setint(tk_State *L, const char *k, int v)
{
    tk_pushnumber(L, v);
    tk_setfield(L, -2, k);
}

/* A number truncated to time_t, saturated outside its range (NaN is 0). */
static time_t totime(double d)
{
    return sizeof(time_t) >= 8 ? (time_t)tki_toi64(d) : (time_t)tki_toint(d);
}

/* A field of the date table at the top, less delta: an int, or def; a
   negative def makes it required. Out of range saturates, as
   tkL_checkint does. */
static int getint(tk_State *L, const char *k, int def, int delta)
{
    int r = def;
    tk_pushstring(L, k);
    tk_rawget(L, -2);
    if (tk_isnumber(L, -1))
        r = tki_toint(tk_tonumber(L, -1) - delta);
    else if (def < 0)
        tkL_error(L, "field '%s' missing in date table", k);
    tk_pop(L, 1);
    return r;
}

TKI_COLD static int o_date(tk_State *L)
{
    const char *f = tkL_optstring(L, 1, "%c");
    time_t t = tk_type(L, 2) > TK_TNIL ? totime(tkL_checknumber(L, 2)) : time(NULL);
    struct tm tm = {0}, *p;
    if (*f == '!') {
#if defined(_POSIX_C_SOURCE) || defined(_DARWIN_C_SOURCE) || defined(_GNU_SOURCE) || defined(_BSD_SOURCE)
        p = gmtime_r(&t, &tm);
#elif defined(_WIN32)
        p = gmtime_s(&tm, &t) == 0 ? &tm : NULL;
#else
        p = gmtime(&t);
        if (p)
            tm = *p;
#endif
        f++;
    } else {
        if (t < 0) {
            p = NULL;
        } else {
#if defined(_POSIX_C_SOURCE) || defined(_DARWIN_C_SOURCE) || defined(_GNU_SOURCE) || defined(_BSD_SOURCE)
            p = localtime_r(&t, &tm);
#elif defined(_WIN32)
            p = localtime_s(&tm, &t) == 0 ? &tm : NULL;
#else
            p = localtime(&t);
            if (p)
                tm = *p;
#endif
        }
    }
    if (p == NULL) {
        tk_pushnil(L);
        return 1;
    }
    if (strcmp(f, "*t") == 0) {
        tk_createtable(L, 0, 9);
        setint(L, "sec", tm.tm_sec);
        setint(L, "min", tm.tm_min);
        setint(L, "hour", tm.tm_hour);
        setint(L, "day", tm.tm_mday);
        setint(L, "month", tm.tm_mon + 1);
        tk_pushnumber(L, (double)tm.tm_year + 1900);  /* gmtime's last years pass INT_MAX */
        tk_setfield(L, -2, "year");
        setint(L, "wday", tm.tm_wday + 1);
        setint(L, "yday", tm.tm_yday + 1);
        if (tm.tm_isdst >= 0) {
            tk_pushboolean(L, tm.tm_isdst);
            tk_setfield(L, -2, "isdst");
        }
        return 1;
    }
    {
        /* Each conversion is checked, then formatted alone; the pieces
           are joined on the stack. */
        int pieces = 0;
        const char *start = f;
        for (; *f; f++) {
            if (*f != '%' || f[1] == '\0')
                continue;
            if (strchr(DATEOPTIONS, f[1]) == NULL)
                tkL_argerror(L, 1, "invalid conversion specifier");
            {
                char spec[3], out[200];
                size_t n;
                tk_pushlstring(L, start, (size_t)(f - start));
                spec[0] = '%';
                spec[1] = *++f;
                spec[2] = '\0';
                n = strftime(out, sizeof out, spec, &tm);
                tk_pushlstring(L, out, n);
                pieces += 2;
                start = f + 1;
                if (pieces >= 16) {
                    tk_concat(L, pieces);
                    pieces = 1;
                }
            }
        }
        tk_pushlstring(L, start, (size_t)(f - start));
        tk_concat(L, pieces + 1);
    }
    return 1;
}

TKI_COLD static int o_time(tk_State *L)
{
    double t;
    if (tk_type(L, 1) <= TK_TNIL) {
        t = (double)time(NULL);
    } else {
        struct tm ts;
        tkL_checktype(L, 1, TK_TTABLE);
        tk_settop(L, 1);
        memset(&ts, 0, sizeof ts);
        ts.tm_sec = getint(L, "sec", 0, 0);
        ts.tm_min = getint(L, "min", 0, 0);
        ts.tm_hour = getint(L, "hour", 12, 0);
        ts.tm_mday = getint(L, "day", -1, 0);
        ts.tm_mon = getint(L, "month", -1, 1);
        ts.tm_year = getint(L, "year", -1, 1900);
        t = utcseconds(&ts);
    }
    if (t == -1)
        tk_pushnil(L);
    else
        tk_pushnumber(L, t);
    return 1;
}

static const tkL_Reg oslib[] = {
    {"clock", o_clock},
    {"date", o_date},
    {"time", o_time},
    {NULL, NULL}
};

int tk_openos(tk_State *L)
{
    tk_createtable(L, 0, 3);
    tkL_register(L, NULL, oslib);
    tk_setglobal(L, "OS");
    return 0;
}

#endif
