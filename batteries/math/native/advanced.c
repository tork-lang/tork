/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Math battery userdata types and geometry (docs/batteries/math.md). */
#include <math.h>
#include <string.h>

#include "math_internal.h"

#ifndef TORK_NO_LIB_MATH
int tork_math_load(tk_State *L, const char *file);

#define TAG_V4 (TORK_MATH_UTAG)
#define TAG_Q (TORK_MATH_UTAG + 1)
#define TAG_M (TORK_MATH_UTAG + 2)

typedef struct V4 {
    double v[4];
} V4;

/* Column-major: element (row r, column c), from 0, is m[c * 4 + r]. */
typedef struct M4 {
    double m[16];
} M4;

/* ---- Native vectors. ---- */

static void vec(tk_State *L, int arg, double *v)
{
    const float *f = tkL_checkvector(L, arg);
    v[0] = f[0];
    v[1] = f[1];
    v[2] = f[2];
}

static int pushvec(tk_State *L, const double *v)
{
    tk_pushvector(L, (float)v[0], (float)v[1], (float)v[2]);
    return 1;
}

static double dot3(const double *a, const double *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void cross3(double *r, const double *a, const double *b)
{
    double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    r[0] = x;
    r[1] = y;
    r[2] = z;
}

static void normalize3(double *v)
{
    double n = sqrt(dot3(v, v));
    if (n > 0) {
        v[0] /= n;
        v[1] /= n;
        v[2] /= n;
    }
}

/* ---- Shared by the userdata types. ---- */

static const char *const tname[] = {"Vector4", "Quaternion", "Matrix"};

static V4 *checkv4(tk_State *L, int arg, int tag)
{
    V4 *p = (V4 *)tk_touserdatatagged(L, arg, tag);
    if (p == NULL)
        tkL_typeerror(L, arg, tname[tag - TORK_MATH_UTAG]);
    return p;
}

static V4 *newv4(tk_State *L, int tag, double x, double y, double z, double w)
{
    V4 *p = (V4 *)tk_newuserdatatagged(L, sizeof(V4), tag);
    p->v[0] = x;
    p->v[1] = y;
    p->v[2] = z;
    p->v[3] = w;
    return p;
}

static M4 *checkm(tk_State *L, int arg)
{
    M4 *p = (M4 *)tk_touserdatatagged(L, arg, TAG_M);
    if (p == NULL)
        tkL_typeerror(L, arg, "Matrix");
    return p;
}

static M4 *newm(tk_State *L)
{
    return (M4 *)tk_newuserdatatagged(L, sizeof(M4), TAG_M);
}

/* Adds "a, b, ..." of n numbers. */
static void addnums(tk_State *L, tkL_Strbuf *b, const double *v, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        if (i > 0)
            tkL_addlstring(b, ", ", 2);
        tk_pushnumber(L, v[i]);
        tkL_addvalue(b);
    }
}

/* Pushes "Name(a, b, ...)" of n numbers. */
static int pushtuple(tk_State *L, const char *name, const double *v, int n)
{
    tkL_Strbuf b;
    tkL_buffinit(L, &b);
    tkL_addstring(&b, name);
    tkL_addchar(&b, '(');
    addnums(L, &b, v, n);
    tkL_addchar(&b, ')');
    tkL_pushresult(&b);
    return 1;
}

/* The method of name among r, called as the __namecall function. */
static int dispatch(tk_State *L, const tkL_Reg *r, const char *type)
{
    const char *name = tk_namecallatom(L, NULL);
    for (; name && r->name; r++)
        if (r->name[0] == name[0] && strcmp(r->name, name) == 0)
            return r->func(L);
    tkL_error(L, "%s is not a valid member of %s", name ? name : "?", type);
    return 0;
}

/* __index: methods read as values, then the error. */
static int memberindex(tk_State *L, const tkL_Reg *r, const char *type)
{
    const char *name = tkL_checklstring(L, 2, NULL);
    for (; r->name; r++) {
        if (strcmp(r->name, name) == 0) {
            tk_pushcfunction(L, r->func, r->name);
            return 1;
        }
    }
    tkL_error(L, "%s is not a valid member of %s", name, type);
    return 0;
}

static void fieldx(void *p, void *res) { tk_userdatadirectfield_setnumber(res, ((V4 *)p)->v[0]); }
static void fieldy(void *p, void *res) { tk_userdatadirectfield_setnumber(res, ((V4 *)p)->v[1]); }
static void fieldz(void *p, void *res) { tk_userdatadirectfield_setnumber(res, ((V4 *)p)->v[2]); }
static void fieldw(void *p, void *res) { tk_userdatadirectfield_setnumber(res, ((V4 *)p)->v[3]); }

/* ---- Vector4. ---- */

static void v4args(tk_State *L, int first, double *v)
{
    if (tk_type(L, first) == TK_TVECTOR) {
        vec(L, first, v);
        v[3] = tkL_checknumber(L, first + 1);
    } else {
        int i;
        for (i = 0; i < 4; i++)
            v[i] = tkL_checknumber(L, first + i);
    }
}

static int v4new(tk_State *L)
{
    double v[4];
    v4args(L, 2, v);
    newv4(L, TAG_V4, v[0], v[1], v[2], v[3]);
    return 1;
}

static double dot4(const double *a, const double *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

static int v4dot(tk_State *L)
{
    tk_pushnumber(L, dot4(checkv4(L, 1, TAG_V4)->v, checkv4(L, 2, TAG_V4)->v));
    return 1;
}

static int v4length(tk_State *L)
{
    const double *a = checkv4(L, 1, TAG_V4)->v;
    tk_pushnumber(L, sqrt(dot4(a, a)));
    return 1;
}

static int v4lengthsq(tk_State *L)
{
    const double *a = checkv4(L, 1, TAG_V4)->v;
    tk_pushnumber(L, dot4(a, a));
    return 1;
}

static int v4normalized(tk_State *L)
{
    const double *a = checkv4(L, 1, TAG_V4)->v;
    double n = sqrt(dot4(a, a));
    if (n == 0)
        n = 1;
    newv4(L, TAG_V4, a[0] / n, a[1] / n, a[2] / n, a[3] / n);
    return 1;
}

static int v4lerp(tk_State *L)
{
    const double *a = checkv4(L, 1, TAG_V4)->v, *b = checkv4(L, 2, TAG_V4)->v;
    double t = tkL_checknumber(L, 3);
    newv4(L, TAG_V4, a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t,
          a[3] + (b[3] - a[3]) * t);
    return 1;
}

static int v4xyz(tk_State *L)
{
    return pushvec(L, checkv4(L, 1, TAG_V4)->v);
}

static const tkL_Reg v4methods[] = {
    {"dot", v4dot},
    {"magnitude", v4length},
    {"magnitudeSquared", v4lengthsq},
    {"normalized", v4normalized},
    {"lerp", v4lerp},
    {"xyz", v4xyz},
    {NULL, NULL},
};

static int v4namecall(tk_State *L) { return dispatch(L, v4methods, "Vector4"); }
static int v4index(tk_State *L) { return memberindex(L, v4methods, "Vector4"); }

/* An operand of Vector4 arithmetic: a Vector4, or a number in each lane. */
static int v4operand(tk_State *L, int arg, double *v)
{
    if (tk_type(L, arg) == TK_TNUMBER) {
        v[0] = v[1] = v[2] = v[3] = tk_tonumber(L, arg);
        return 0;
    }
    memcpy(v, checkv4(L, arg, TAG_V4)->v, sizeof(double) * 4);
    return 1;
}

static int v4arith(tk_State *L, int op)
{
    double a[4], b[4], r[4];
    int i, va = v4operand(L, 1, a), vb = v4operand(L, 2, b);
    if (op <= 1 && !(va && vb))
        tkL_typeerror(L, va ? 2 : 1, "Vector4");
    if (op == 3 && !va)
        tkL_typeerror(L, 1, "Vector4");
    for (i = 0; i < 4; i++)
        r[i] = op == 0 ? a[i] + b[i] : op == 1 ? a[i] - b[i] : op == 2 ? a[i] * b[i] : a[i] / b[i];
    newv4(L, TAG_V4, r[0], r[1], r[2], r[3]);
    return 1;
}

static int v4add(tk_State *L) { return v4arith(L, 0); }
static int v4sub(tk_State *L) { return v4arith(L, 1); }
static int v4mul(tk_State *L) { return v4arith(L, 2); }
static int v4div(tk_State *L) { return v4arith(L, 3); }

static int v4unm(tk_State *L)
{
    const double *a = checkv4(L, 1, TAG_V4)->v;
    newv4(L, TAG_V4, -a[0], -a[1], -a[2], -a[3]);
    return 1;
}

static int v4eq(tk_State *L)
{
    V4 *a = (V4 *)tk_touserdatatagged(L, 1, tk_userdatatag(L, 1));
    V4 *b = (V4 *)tk_touserdatatagged(L, 2, tk_userdatatag(L, 1));
    tk_pushboolean(L, a && b && a->v[0] == b->v[0] && a->v[1] == b->v[1] && a->v[2] == b->v[2] && a->v[3] == b->v[3]);
    return 1;
}

static int v4tostring(tk_State *L)
{
    return pushtuple(L, "Vector4", checkv4(L, 1, TAG_V4)->v, 4);
}

/* ---- Quaternion: (x, y, z) the vector part, w the scalar. ---- */

static void qmul(double *r, const double *a, const double *b)
{
    double x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    double y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    double z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    double w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    r[0] = x;
    r[1] = y;
    r[2] = z;
    r[3] = w;
}

/* v rotated by the unit quaternion q: v + 2w(u × v) + 2u × (u × v). */
static void qrotate(double *r, const double *q, const double *v)
{
    double t[3], u[3];
    cross3(t, q, v);
    t[0] *= 2;
    t[1] *= 2;
    t[2] *= 2;
    cross3(u, q, t);
    r[0] = v[0] + q[3] * t[0] + u[0];
    r[1] = v[1] + q[3] * t[1] + u[1];
    r[2] = v[2] + q[3] * t[2] + u[2];
}

static void axisangle(double *q, double *axis, double angle)
{
    double s = sin(angle / 2);
    normalize3(axis);
    q[0] = axis[0] * s;
    q[1] = axis[1] * s;
    q[2] = axis[2] * s;
    q[3] = cos(angle / 2);
}

static int qnew(tk_State *L)
{
    double q[4];
    if (tk_type(L, 2) == TK_TVECTOR) {
        double axis[3];
        vec(L, 2, axis);
        axisangle(q, axis, tkL_checknumber(L, 3));
    } else {
        v4args(L, 2, q);
    }
    newv4(L, TAG_Q, q[0], q[1], q[2], q[3]);
    return 1;
}

static int qbetween(tk_State *L)
{
    double a[3], b[3], c[3], d;
    vec(L, 2, a);
    vec(L, 3, b);
    normalize3(a);
    normalize3(b);
    d = dot3(a, b);
    if (d < -1 + 1e-9) {
        /* Opposite: half a turn around any axis perpendicular to a. */
        double x[3] = {1, 0, 0}, y[3] = {0, 1, 0};
        cross3(c, fabs(a[0]) < 0.9 ? x : y, a);
        normalize3(c);
        newv4(L, TAG_Q, c[0], c[1], c[2], 0);
        return 1;
    }
    cross3(c, a, b);
    {
        double q[4] = {c[0], c[1], c[2], 1 + d}, n = sqrt(dot4(q, q));
        newv4(L, TAG_Q, q[0] / n, q[1] / n, q[2] / n, q[3] / n);
    }
    return 1;
}

static int qconjugate(tk_State *L)
{
    const double *q = checkv4(L, 1, TAG_Q)->v;
    newv4(L, TAG_Q, -q[0], -q[1], -q[2], q[3]);
    return 1;
}

static int qinverse(tk_State *L)
{
    const double *q = checkv4(L, 1, TAG_Q)->v;
    double n = dot4(q, q);
    if (n == 0)
        n = 1;
    newv4(L, TAG_Q, -q[0] / n, -q[1] / n, -q[2] / n, q[3] / n);
    return 1;
}

static int qnormalized(tk_State *L)
{
    const double *q = checkv4(L, 1, TAG_Q)->v;
    double n = sqrt(dot4(q, q));
    if (n == 0)
        n = 1;
    newv4(L, TAG_Q, q[0] / n, q[1] / n, q[2] / n, q[3] / n);
    return 1;
}

static int qlength(tk_State *L)
{
    const double *q = checkv4(L, 1, TAG_Q)->v;
    tk_pushnumber(L, sqrt(dot4(q, q)));
    return 1;
}

static int qdot(tk_State *L)
{
    tk_pushnumber(L, dot4(checkv4(L, 1, TAG_Q)->v, checkv4(L, 2, TAG_Q)->v));
    return 1;
}

static int qslerp(tk_State *L)
{
    const double *a = checkv4(L, 1, TAG_Q)->v;
    double b[4], t = tkL_checknumber(L, 3), d, wa, wb;
    int i;
    memcpy(b, checkv4(L, 2, TAG_Q)->v, sizeof b);
    d = dot4(a, b);
    if (d < 0) { /* the shorter arc */
        for (i = 0; i < 4; i++)
            b[i] = -b[i];
        d = -d;
    }
    if (d > 0.9995) {
        wa = 1 - t;
        wb = t;
    } else {
        double th = acos(d > 1.0 ? 1.0 : d), s = sin(th);
        if (s == 0) {
            wa = 1 - t;
            wb = t;
        } else {
            wa = sin((1 - t) * th) / s;
            wb = sin(t * th) / s;
        }
    }
    {
        double r[4], n;
        for (i = 0; i < 4; i++)
            r[i] = wa * a[i] + wb * b[i];
        n = sqrt(dot4(r, r));
        if (n == 0)
            n = 1;
        newv4(L, TAG_Q, r[0] / n, r[1] / n, r[2] / n, r[3] / n);
    }
    return 1;
}

static int qangle(tk_State *L)
{
    const double *q = checkv4(L, 1, TAG_Q)->v;
    double w = q[3] > 1 ? 1 : q[3] < -1 ? -1 : q[3];
    tk_pushnumber(L, 2 * acos(w));
    return 1;
}

static int qaxis(tk_State *L)
{
    const double *q = checkv4(L, 1, TAG_Q)->v;
    double a[3] = {q[0], q[1], q[2]};
    if (dot3(a, a) < 1e-24) {
        a[0] = 1;
        a[1] = a[2] = 0;
    }
    normalize3(a);
    return pushvec(L, a);
}

static const tkL_Reg qmethods[] = {
    {"conjugate", qconjugate},
    {"inverse", qinverse},
    {"normalized", qnormalized},
    {"magnitude", qlength},
    {"dot", qdot},
    {"slerp", qslerp},
    {"angle", qangle},
    {"axis", qaxis},
    {NULL, NULL},
};

static int qnamecall(tk_State *L) { return dispatch(L, qmethods, "Quaternion"); }
static int qindex(tk_State *L) { return memberindex(L, qmethods, "Quaternion"); }

static int qmulop(tk_State *L)
{
    const double *a = checkv4(L, 1, TAG_Q)->v;
    if (tk_type(L, 2) == TK_TVECTOR) {
        double v[3];
        vec(L, 2, v);
        qrotate(v, a, v);
        return pushvec(L, v);
    } else {
        V4 *r = newv4(L, TAG_Q, 0, 0, 0, 0);
        qmul(r->v, a, checkv4(L, 2, TAG_Q)->v);
        return 1;
    }
}

static int qtostring(tk_State *L)
{
    return pushtuple(L, "Quaternion", checkv4(L, 1, TAG_Q)->v, 4);
}

/* ---- Matrix. ---- */

#define E(m, r, c) ((m)[(c) * 4 + (r)])

static void identity(double *m)
{
    int i;
    for (i = 0; i < 16; i++)
        m[i] = i % 5 == 0;
}

static void mmul(double *r, const double *a, const double *b)
{
    double t[16];
    int i, j;
    for (j = 0; j < 4; j++) {
        const double *bc = b + j * 4;
        for (i = 0; i < 4; i++)
            t[j * 4 + i] = E(a, i, 0) * bc[0] + E(a, i, 1) * bc[1] + E(a, i, 2) * bc[2] + E(a, i, 3) * bc[3];
    }
    memcpy(r, t, sizeof t);
}

static void fromquat(double *m, const double *q)
{
    double x = q[0], y = q[1], z = q[2], w = q[3];
    identity(m);
    E(m, 0, 0) = 1 - 2 * (y * y + z * z);
    E(m, 0, 1) = 2 * (x * y - z * w);
    E(m, 0, 2) = 2 * (x * z + y * w);
    E(m, 1, 0) = 2 * (x * y + z * w);
    E(m, 1, 1) = 1 - 2 * (x * x + z * z);
    E(m, 1, 2) = 2 * (y * z - x * w);
    E(m, 2, 0) = 2 * (x * z - y * w);
    E(m, 2, 1) = 2 * (y * z + x * w);
    E(m, 2, 2) = 1 - 2 * (x * x + y * y);
}

static int mnew(tk_State *L)
{
    M4 *m;
    int i;
    if (tk_isnoneornil(L, 2)) {
        identity(newm(L)->m);
        return 1;
    }
    tkL_checktype(L, 2, TK_TTABLE);
    m = newm(L);
    for (i = 0; i < 16; i++) {
        tk_rawgeti(L, 2, i + 1);
        if (tk_type(L, -1) != TK_TNUMBER)
            tkL_argerror(L, 2, "expected a table of 16 numbers");
        m->m[i] = tk_tonumber(L, -1);
        tk_pop(L, 1);
    }
    return 1;
}

static int mtranslation(tk_State *L)
{
    double v[3];
    M4 *m;
    vec(L, 2, v);
    m = newm(L);
    identity(m->m);
    E(m->m, 0, 3) = v[0];
    E(m->m, 1, 3) = v[1];
    E(m->m, 2, 3) = v[2];
    return 1;
}

static int mscale(tk_State *L)
{
    double v[3];
    M4 *m;
    if (tk_type(L, 2) == TK_TNUMBER)
        v[0] = v[1] = v[2] = tk_tonumber(L, 2);
    else
        vec(L, 2, v);
    m = newm(L);
    identity(m->m);
    E(m->m, 0, 0) = v[0];
    E(m->m, 1, 1) = v[1];
    E(m->m, 2, 2) = v[2];
    return 1;
}

static int mrotation(tk_State *L)
{
    double q[4];
    if (tk_type(L, 2) == TK_TVECTOR) {
        double axis[3];
        vec(L, 2, axis);
        axisangle(q, axis, tkL_checknumber(L, 3));
    } else {
        memcpy(q, checkv4(L, 2, TAG_Q)->v, sizeof q);
    }
    fromquat(newm(L)->m, q);
    return 1;
}

static int mperspective(tk_State *L)
{
    double fovy = tkL_checknumber(L, 2), aspect = tkL_checknumber(L, 3);
    double n = tkL_checknumber(L, 4), f = tkL_checknumber(L, 5), t = 1 / tan(fovy / 2);
    double *m = newm(L)->m;
    memset(m, 0, sizeof(double) * 16);
    E(m, 0, 0) = t / aspect;
    E(m, 1, 1) = t;
    E(m, 2, 2) = (f + n) / (n - f);
    E(m, 2, 3) = 2 * f * n / (n - f);
    E(m, 3, 2) = -1;
    return 1;
}

static int morthographic(tk_State *L)
{
    double l = tkL_checknumber(L, 2), r = tkL_checknumber(L, 3), b = tkL_checknumber(L, 4);
    double t = tkL_checknumber(L, 5), n = tkL_checknumber(L, 6), f = tkL_checknumber(L, 7);
    double *m = newm(L)->m;
    identity(m);
    E(m, 0, 0) = 2 / (r - l);
    E(m, 1, 1) = 2 / (t - b);
    E(m, 2, 2) = -2 / (f - n);
    E(m, 0, 3) = -(r + l) / (r - l);
    E(m, 1, 3) = -(t + b) / (t - b);
    E(m, 2, 3) = -(f + n) / (f - n);
    return 1;
}

static int mlookat(tk_State *L)
{
    double eye[3], target[3], up[3], f[3], s[3], u[3], *m;
    int i;
    vec(L, 2, eye);
    vec(L, 3, target);
    vec(L, 4, up);
    for (i = 0; i < 3; i++)
        f[i] = target[i] - eye[i];
    normalize3(f);
    cross3(s, f, up);
    normalize3(s);
    cross3(u, s, f);
    m = newm(L)->m;
    identity(m);
    for (i = 0; i < 3; i++) {
        E(m, 0, i) = s[i];
        E(m, 1, i) = u[i];
        E(m, 2, i) = -f[i];
    }
    E(m, 0, 3) = -dot3(s, eye);
    E(m, 1, 3) = -dot3(u, eye);
    E(m, 2, 3) = dot3(f, eye);
    return 1;
}

static int melement(tk_State *L)
{
    const double *m = checkm(L, 1)->m;
    int r = tkL_checkint(L, 2), c = tkL_checkint(L, 3);
    if (r < 1 || r > 4)
        tkL_argerror(L, 2, "row out of range");
    if (c < 1 || c > 4)
        tkL_argerror(L, 3, "column out of range");
    tk_pushnumber(L, E(m, r - 1, c - 1));
    return 1;
}

static void apply(double *r, const double *m, const double *v, double w)
{
    int i;
    for (i = 0; i < 4; i++)
        r[i] = E(m, i, 0) * v[0] + E(m, i, 1) * v[1] + E(m, i, 2) * v[2] + E(m, i, 3) * w;
}

static int mtransform(tk_State *L)
{
    const double *m = checkm(L, 1)->m;
    double v[3], r[4];
    vec(L, 2, v);
    apply(r, m, v, 1);
    if (r[3] != 0 && r[3] != 1) {
        r[0] /= r[3];
        r[1] /= r[3];
        r[2] /= r[3];
    }
    return pushvec(L, r);
}

static int mtransformdir(tk_State *L)
{
    const double *m = checkm(L, 1)->m;
    double v[3], r[4];
    vec(L, 2, v);
    apply(r, m, v, 0);
    return pushvec(L, r);
}

static int mtransposed(tk_State *L)
{
    const double *a = checkm(L, 1)->m;
    double *m = newm(L)->m;
    int i, j;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            E(m, i, j) = E(a, j, i);
    return 1;
}

/* The inverse by cofactors, into r; returns the determinant. */
static double invert(double *r, const double *m)
{
    double a[16], det;
    int i;
    a[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] +
           m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    a[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] -
           m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    a[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] +
           m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    a[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] -
            m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    det = m[0] * a[0] + m[1] * a[4] + m[2] * a[8] + m[3] * a[12];
    if (r == NULL)
        return det;
    a[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] -
           m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    a[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] +
           m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    a[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] -
           m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    a[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] +
            m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    a[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] +
           m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    a[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] -
           m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    a[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] +
            m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    a[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] -
            m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    a[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] -
           m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    a[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] +
           m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    a[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] -
            m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    a[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] +
            m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    if (det != 0)
        for (i = 0; i < 16; i++)
            r[i] = a[i] / det;
    return det;
}

static int mdeterminant(tk_State *L)
{
    tk_pushnumber(L, invert(NULL, checkm(L, 1)->m));
    return 1;
}

static int minverse(tk_State *L)
{
    double r[16];
    double det = invert(r, checkm(L, 1)->m);
    if (det == 0 || !isfinite(det)) {
        tk_pushnil(L);
        return 1;
    }
    memcpy(newm(L)->m, r, sizeof r);
    return 1;
}

static int mtotable(tk_State *L)
{
    const double *m = checkm(L, 1)->m;
    int i;
    tk_createtable(L, 16, 0);
    for (i = 0; i < 16; i++) {
        tk_pushnumber(L, m[i]);
        tk_rawseti(L, -2, i + 1);
    }
    return 1;
}

static const tkL_Reg mmethods[] = {
    {"element", melement},
    {"transform", mtransform},
    {"transformDirection", mtransformdir},
    {"transposed", mtransposed},
    {"determinant", mdeterminant},
    {"inverse", minverse},
    {"toArray", mtotable},
    {NULL, NULL},
};

static int mnamecall(tk_State *L) { return dispatch(L, mmethods, "Matrix"); }
static int mindex(tk_State *L) { return memberindex(L, mmethods, "Matrix"); }

static int mmulop(tk_State *L)
{
    const double *a = checkm(L, 1)->m;
    if (tk_userdatatag(L, 2) == TAG_V4) {
        const double *v = checkv4(L, 2, TAG_V4)->v;
        double r[4];
        apply(r, a, v, v[3]);
        newv4(L, TAG_V4, r[0], r[1], r[2], r[3]);
        return 1;
    }
    {
        const double *b = checkm(L, 2)->m;
        mmul(newm(L)->m, a, b);
    }
    return 1;
}

static int meq(tk_State *L)
{
    M4 *a = (M4 *)tk_touserdatatagged(L, 1, TAG_M), *b = (M4 *)tk_touserdatatagged(L, 2, TAG_M);
    int i, eq = a && b;
    for (i = 0; eq && i < 16; i++)
        eq = a->m[i] == b->m[i];
    tk_pushboolean(L, eq);
    return 1;
}

static int mtostring(tk_State *L)
{
    const double *m = checkm(L, 1)->m;
    tkL_Strbuf b;
    int r;
    tkL_buffinit(L, &b);
    tkL_addstring(&b, "Matrix(");
    for (r = 0; r < 4; r++) {
        double row[4] = {E(m, r, 0), E(m, r, 1), E(m, r, 2), E(m, r, 3)};
        tkL_addstring(&b, r > 0 ? ", [" : "[");
        addnums(L, &b, row, 4);
        tkL_addchar(&b, ']');
    }
    tkL_addchar(&b, ')');
    tkL_pushresult(&b);
    return 1;
}

/* ---- Ray tests: the distance along the ray, or nil. ---- */

static int pusht(tk_State *L, double t)
{
    if (t >= 0)
        tk_pushnumber(L, t);
    else
        tk_pushnil(L);
    return 1;
}

static int rayplane(tk_State *L)
{
    double o[3], d[3], p[3], n[3], den;
    vec(L, 1, o);
    vec(L, 2, d);
    vec(L, 3, p);
    vec(L, 4, n);
    den = dot3(d, n);
    if (den == 0)
        return pusht(L, -1);
    p[0] -= o[0];
    p[1] -= o[1];
    p[2] -= o[2];
    return pusht(L, dot3(p, n) / den);
}

static int raysphere(tk_State *L)
{
    double o[3], d[3], c[3], r = tkL_checknumber(L, 4), a, b, k, disc, s, t;
    vec(L, 1, o);
    vec(L, 2, d);
    vec(L, 3, c);
    o[0] -= c[0];
    o[1] -= c[1];
    o[2] -= c[2];
    a = dot3(d, d);
    b = dot3(o, d);
    k = dot3(o, o) - r * r;
    disc = b * b - a * k;
    if (a == 0 || disc < 0)
        return pusht(L, -1);
    s = sqrt(disc);
    t = (-b - s) / a;
    if (t < 0)
        t = (-b + s) / a;
    return pusht(L, t);
}

static int raybox(tk_State *L)
{
    double o[3], d[3], lo[3], hi[3], tmin = 0, tmax = HUGE_VAL;
    int i;
    vec(L, 1, o);
    vec(L, 2, d);
    vec(L, 3, lo);
    vec(L, 4, hi);
    for (i = 0; i < 3; i++) {
        if (d[i] == 0) {
            if (o[i] < lo[i] || o[i] > hi[i])
                return pusht(L, -1);
        } else {
            double t1 = (lo[i] - o[i]) / d[i], t2 = (hi[i] - o[i]) / d[i];
            if (t1 > t2) {
                double x = t1;
                t1 = t2;
                t2 = x;
            }
            if (t1 > tmin)
                tmin = t1;
            if (t2 < tmax)
                tmax = t2;
            if (tmin > tmax)
                return pusht(L, -1);
        }
    }
    return pusht(L, tmin);
}

static int raytriangle(tk_State *L)
{
    double o[3], d[3], a[3], b[3], c[3], e1[3], e2[3], p[3], s[3], q[3], det, u, v;
    int i;
    vec(L, 1, o);
    vec(L, 2, d);
    vec(L, 3, a);
    vec(L, 4, b);
    vec(L, 5, c);
    for (i = 0; i < 3; i++) {
        e1[i] = b[i] - a[i];
        e2[i] = c[i] - a[i];
        s[i] = o[i] - a[i];
    }
    cross3(p, d, e2);
    det = dot3(e1, p);
    if (fabs(det) < 1e-12)
        return pusht(L, -1);
    u = dot3(s, p) / det;
    if (u < 0 || u > 1)
        return pusht(L, -1);
    cross3(q, s, e1);
    v = dot3(d, q) / det;
    if (v < 0 || u + v > 1)
        return pusht(L, -1);
    return pusht(L, dot3(e2, q) / det);
}

static int closestonsegment(tk_State *L)
{
    double p[3], a[3], b[3], ab[3], t, len;
    int i;
    vec(L, 1, p);
    vec(L, 2, a);
    vec(L, 3, b);
    for (i = 0; i < 3; i++) {
        ab[i] = b[i] - a[i];
        p[i] -= a[i];
    }
    len = dot3(ab, ab);
    t = len == 0 ? 0 : dot3(p, ab) / len;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    for (i = 0; i < 3; i++)
        a[i] += ab[i] * t;
    return pushvec(L, a);
}

static const tkL_Reg functions[] = {
    {"rayPlane", rayplane},
    {"raySphere", raysphere},
    {"rayBox", raybox},
    {"rayTriangle", raytriangle},
    {"closestPointOnSegment", closestonsegment},
    {NULL, NULL},
};

/* ---- Loading. ---- */

/* The type table on top: callable through __call(type, ...) = ctor. */
static void maketype(tk_State *L, const char *name, tk_CFunction ctor)
{
    tk_createtable(L, 0, 8);
    tk_createtable(L, 0, 2);
    tk_pushcfunction(L, ctor, name);
    tk_setfield(L, -2, "__call");
    tk_pushstring(L, name);
    tk_setfield(L, -2, "__type");
    tk_setmetatable(L, -2);
}

/* The metatable of tag's userdata. */
static void makemeta(tk_State *L, int tag, const tkL_Reg *ops)
{
    static const tk_UserdataDirectFieldGet getters[] = {fieldx, fieldy, fieldz, fieldw};
    static const char *const fields[] = {"x", "y", "z", "w"};
    static const char *const owners[] = {"Math.Vector4.meta", "Math.Quaternion.meta", "Math.Matrix.meta"};
    const char *owner = owners[tag - TORK_MATH_UTAG];
    int i, same;
    if (tag < 0 || tag >= TK_UTAG_LIMIT) tkL_error(L, "Math userdata tag out of range");
    tk_getuserdatametatable(L, tag);
    tk_getfield(L, TK_REGISTRYINDEX, owner);
    same = tk_istable(L, -1) && tk_rawequal(L, -1, -2);
    if (tk_getuserdatadtor(L, tag) || (!tk_isnil(L, -2) && !same))
        tkL_error(L, "Math userdata tag %d is occupied", tag);
    tk_pop(L, 2);
    if (!same) {
        tk_createtable(L, 0, 12);
        tkL_register(L, NULL, ops);
        tk_pushstring(L, tname[tag - TORK_MATH_UTAG]); tk_setfield(L, -2, "__type");
        tk_pushboolean(L, 0); tk_setfield(L, -2, "__metatable");
        tk_freeze(L, -1);
        /* Retain ownership before installing metadata. A failed import may retry. */
        tk_pushvalue(L, -1); tk_setfield(L, TK_REGISTRYINDEX, owner);
        tk_setuserdatametatable(L, tag);
    }
    if (tag != TAG_M)
        for (i = 0; i < 4; i++)
            tk_registeruserdatadirectfieldget(L, tag, fields[i], getters[i]);
}

static const tkL_Reg v4ops[] = {
    {"__namecall", v4namecall}, {"__index", v4index}, {"__add", v4add},
    {"__sub", v4sub}, {"__mul", v4mul}, {"__div", v4div},
    {"__unm", v4unm}, {"__eq", v4eq}, {"__tostring", v4tostring},
    {NULL, NULL},
};

static const tkL_Reg qops[] = {
    {"__namecall", qnamecall}, {"__index", qindex}, {"__mul", qmulop},
    {"__eq", v4eq}, {"__tostring", qtostring},
    {NULL, NULL},
};

static const tkL_Reg mops[] = {
    {"__namecall", mnamecall}, {"__index", mindex}, {"__mul", mmulop},
    {"__eq", meq}, {"__tostring", mtostring},
    {NULL, NULL},
};

void tkm_openadvanced(tk_State *L)
{
    makemeta(L, TAG_V4, v4ops);
    makemeta(L, TAG_Q, qops);
    makemeta(L, TAG_M, mops);
    tkL_register(L, NULL, functions);

    maketype(L, "Vector4", v4new);
    newv4(L, TAG_V4, 0, 0, 0, 0);
    tk_setfield(L, -2, "zero");
    newv4(L, TAG_V4, 1, 1, 1, 1);
    tk_setfield(L, -2, "one");
    tk_freeze(L, -1);
    tk_setfield(L, -2, "Vector4");

    maketype(L, "Quaternion", qnew);
    newv4(L, TAG_Q, 0, 0, 0, 1);
    tk_setfield(L, -2, "identity");
    tk_pushcfunction(L, qbetween, "between");
    tk_setfield(L, -2, "between");
    tk_freeze(L, -1);
    tk_setfield(L, -2, "Quaternion");

    maketype(L, "Matrix", mnew);
    identity(newm(L)->m);
    tk_setfield(L, -2, "identity");
    tk_pushcfunction(L, mtranslation, "translation");
    tk_setfield(L, -2, "translation");
    tk_pushcfunction(L, mscale, "scale");
    tk_setfield(L, -2, "scale");
    tk_pushcfunction(L, mrotation, "rotation");
    tk_setfield(L, -2, "rotation");
    tk_pushcfunction(L, mperspective, "perspective");
    tk_setfield(L, -2, "perspective");
    tk_pushcfunction(L, morthographic, "orthographic");
    tk_setfield(L, -2, "orthographic");
    tk_pushcfunction(L, mlookat, "lookAt");
    tk_setfield(L, -2, "lookAt");
    tk_freeze(L, -1);
    tk_setfield(L, -2, "Matrix");

    tk_pushvalue(L, -1); /* embedded parts receive the same canonical module */
    (void)tork_math_load(L, "math.tork");
    (void)tork_math_load(L, "easing.tork");
    tk_pop(L, 1);
    return;
}

#endif
