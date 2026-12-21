/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The vector library (docs/library/README.md): functions in single precision,
** the zero and one constants, and the vector metatable, whose __index gives
** an error for names other than x, y and z (which the interpreter reads
** directly).
*/
#include "tork_lib.h"
#include "tk_vm.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_VECTOR

/* Arguments are read from the frame directly: these run in hot loops. */
static void checkvec(tk_State *L, int arg, float *v)
{
    const tk_Value *p = L->stack + L->ci->base + arg - 1;
    if (arg > (int)(L->top - (L->stack + L->ci->base)) || p->tag != TKI_TVECTOR)
        tkL_typeerror(L, arg, "vector");
    v[0] = p->u.vec[0];
    v[1] = p->u.vec[1];
    v[2] = p->x.vz;
}

static int pushvec(tk_State *L, float x, float y, float z)
{
    tki_setvec(L->top, x, y, z);
    L->top++;
    return 1;
}

static int v_create(tk_State *L)
{
    int n = tk_gettop(L);
    double x = tkL_checknumber(L, 1), y = tkL_checknumber(L, 2);
    double z = n >= 3 ? tkL_checknumber(L, 3) : 0.0;
    return pushvec(L, (float)x, (float)y, (float)z);
}

static int v_magnitude(tk_State *L)
{
    float v[3];
    checkvec(L, 1, v);
    tk_pushnumber(L, sqrtf(tki_vdot(v, v)));
    return 1;
}

static int v_normalize(tk_State *L)
{
    float v[3], r[3];
    checkvec(L, 1, v);
    tki_vnormalize(r, v);
    return pushvec(L, r[0], r[1], r[2]);
}

static int v_cross(tk_State *L)
{
    float a[3], b[3], r[3];
    checkvec(L, 1, a);
    checkvec(L, 2, b);
    tki_vcross(r, a, b);
    return pushvec(L, r[0], r[1], r[2]);
}

static int v_dot(tk_State *L)
{
    float a[3], b[3];
    checkvec(L, 1, a);
    checkvec(L, 2, b);
    tk_pushnumber(L, tki_vdot(a, b));
    return 1;
}

static int v_angle(tk_State *L)
{
    float a[3], b[3], axis[3];
    int hasaxis = tk_type(L, 3) > TK_TNIL;
    checkvec(L, 1, a);
    checkvec(L, 2, b);
    if (hasaxis)
        checkvec(L, 3, axis);
    tk_pushnumber(L, tki_vangle(a, b, hasaxis ? axis : NULL));
    return 1;
}

static int v_floor(tk_State *L)
{
    float v[3];
    checkvec(L, 1, v);
    return pushvec(L, floorf(v[0]), floorf(v[1]), floorf(v[2]));
}

static int v_ceil(tk_State *L)
{
    float v[3];
    checkvec(L, 1, v);
    return pushvec(L, ceilf(v[0]), ceilf(v[1]), ceilf(v[2]));
}

static int v_abs(tk_State *L)
{
    float v[3];
    checkvec(L, 1, v);
    return pushvec(L, fabsf(v[0]), fabsf(v[1]), fabsf(v[2]));
}

static int v_sign(tk_State *L)
{
    float v[3];
    checkvec(L, 1, v);
    return pushvec(L, tki_vsignf(v[0]), tki_vsignf(v[1]), tki_vsignf(v[2]));
}

static int v_clamp(tk_State *L)
{
    float v[3], lo[3], hi[3];
    checkvec(L, 1, v);
    checkvec(L, 2, lo);
    checkvec(L, 3, hi);
    tkL_argcheck(L, lo[0] <= hi[0], 3, "max.x must be greater than or equal to min.x");
    tkL_argcheck(L, lo[1] <= hi[1], 3, "max.y must be greater than or equal to min.y");
    tkL_argcheck(L, lo[2] <= hi[2], 3, "max.z must be greater than or equal to min.z");
    return pushvec(L, tki_vclampf(v[0], lo[0], hi[0]), tki_vclampf(v[1], lo[1], hi[1]), tki_vclampf(v[2], lo[2], hi[2]));
}

static int minmax(tk_State *L, int max)
{
    int n = tk_gettop(L), i, c;
    float r[3], b[3];
    checkvec(L, 1, r);
    for (i = 2; i <= n; i++) {
        checkvec(L, i, b);
        for (c = 0; c < 3; c++)
            if (max ? b[c] > r[c] : b[c] < r[c])
                r[c] = b[c];
    }
    return pushvec(L, r[0], r[1], r[2]);
}

static int v_min(tk_State *L) { return minmax(L, 0); }
static int v_max(tk_State *L) { return minmax(L, 1); }

static int v_lerp(tk_State *L)
{
    float a[3], b[3], t;
    checkvec(L, 1, a);
    checkvec(L, 2, b);
    t = (float)tkL_checknumber(L, 3);
    return pushvec(L, tki_vlerpf(a[0], b[0], t), tki_vlerpf(a[1], b[1], t), tki_vlerpf(a[2], b[2], t));
}

/* __index of vectors, reached for names the interpreter does not read
   itself. */
static int v_index(tk_State *L)
{
    float v[3];
    size_t len;
    const char *name;
    checkvec(L, 1, v);
    name = tkL_checklstring(L, 2, &len);
    if (len == 1) {
        unsigned c = (unsigned)((name[0] | ' ') - 'x');
        if (c < 3) {
            tk_pushnumber(L, v[c]);
            return 1;
        }
    }
    tkL_error(L, "attempt to index vector with '%s'", name);
    return 0;
}

/* Unique native-vector operations, preserving their former double
   intermediates. Core survivors above keep their existing float helpers. */
static void extra_vec(tk_State *L, int arg, double *v)
{
    const float *f = tkL_checkvector(L, arg);
    v[0] = f[0]; v[1] = f[1]; v[2] = f[2];
}
static double extra_dot3(const double *a, const double *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static int extra_pushvec(tk_State *L, const double *v)
{
    return pushvec(L, (float)v[0], (float)v[1], (float)v[2]);
}

static int vlengthsq(tk_State *L)
{
    double v[3];
    extra_vec(L, 1, v);
    tk_pushnumber(L, extra_dot3(v, v));
    return 1;
}

static double distsq(tk_State *L)
{
    double a[3], b[3];
    extra_vec(L, 1, a);
    extra_vec(L, 2, b);
    a[0] -= b[0]; a[1] -= b[1]; a[2] -= b[2];
    return extra_dot3(a, a);
}

static int vdistance(tk_State *L)
{
    tk_pushnumber(L, sqrt(distsq(L)));
    return 1;
}

static int vdistancesq(tk_State *L)
{
    tk_pushnumber(L, distsq(L));
    return 1;
}

static int vprojected(tk_State *L)
{
    double a[3], b[3], d, s;
    extra_vec(L, 1, a);
    extra_vec(L, 2, b);
    d = extra_dot3(b, b);
    s = d == 0 ? 0 : extra_dot3(a, b) / d;
    b[0] *= s;
    b[1] *= s;
    b[2] *= s;
    return extra_pushvec(L, b);
}

static int vreflected(tk_State *L)
{
    double a[3], n[3], d;
    extra_vec(L, 1, a);
    extra_vec(L, 2, n);
    d = 2 * extra_dot3(a, n);
    a[0] -= d * n[0];
    a[1] -= d * n[1];
    a[2] -= d * n[2];
    return extra_pushvec(L, a);
}

static int v_call(tk_State *L)
{
    tk_remove(L, 1);
    return v_create(L);
}
static const char vector_namespace_key = 0;

static const tkL_Reg veclib[] = {
    {"abs", v_abs},
    {"angle", v_angle},
    {"ceil", v_ceil},
    {"clamped", v_clamp},
    {"cross", v_cross},
    {"dot", v_dot},
    {"floor", v_floor},
    {"lerp", v_lerp},
    {"magnitude", v_magnitude},
    {"max", v_max},
    {"min", v_min},
    {"normalized", v_normalize},
    {"sign", v_sign},
    {"magnitudeSquared", vlengthsq}, {"distance", vdistance},
    {"distanceSquared", vdistancesq}, {"projected", vprojected},
    {"reflected", vreflected},
    {NULL, NULL}
};

int tk_openvector(tk_State *L)
{
    if (tk_rawgetp(L, TK_REGISTRYINDEX, (void *)&vector_namespace_key) == TK_TTABLE) {
        tk_pop(L, 1);
        return 0;
    }
    tk_pop(L, 1);
    tki_typevalue(L, "Vector", v_call);
    tkL_register(L, NULL, veclib);
    tk_pushvector(L, 0, 0, 0);
    tk_setfield(L, -2, "zero");
    tk_pushvector(L, 1, 1, 1);
    tk_setfield(L, -2, "one");
    tk_pushvector(L, 1, 0, 0); tk_setfield(L, -2, "xAxis");
    tk_pushvector(L, 0, 1, 0); tk_setfield(L, -2, "yAxis");
    tk_pushvector(L, 0, 0, 1); tk_setfield(L, -2, "zAxis");
    tki_registerbuiltins(L, "Vector");
    tk_pushvalue(L, -1);
    tk_rawsetp(L, TK_REGISTRYINDEX, (void *)&vector_namespace_key);
    tk_pop(L, 1);
    /* The metatable of every vector. */
    tk_createtable(L, 0, 1);
    tk_pushcfunction(L, v_index, "index");
    tk_setfield(L, -2, "__index");
    tk_freeze(L, -1);
    tk_pushvector(L, 0, 0, 0);
    tk_pushvalue(L, -2);
    tk_setmetatable(L, -2);
    tk_pop(L, 2);
    return 0;
}

#endif
