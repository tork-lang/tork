#!/usr/bin/env python3
"""AOT conformance, automatic specialization, C-header host bindings, structs, zero-GC, cache, C11 headers & Wasm verification suite."""

import json
import os
import re
import shutil
import subprocess
import sys
import time

# These need vm_test's host hooks (verified separately below).
SKIP_DIRECT = {"async.tork", "deinit.tork", "sandbox.tork"}

VM_TEST_AOT_HOST_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tork.h"
#include "tork_lib.h"
#include "tork_math.h"
#include "tork_concurrency.h"
#include "tork_aot.h"

extern int tork_aot_mod_0_load(tk_State *L, int env_idx);

typedef struct Heap {
    size_t live;
    size_t blocks;
} Heap;

static void *track_alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
    Heap *h = (Heap *)ud;
    if (nsize == 0) {
        if (ptr) {
            h->live -= osize;
            h->blocks--;
            free(ptr);
        }
        return NULL;
    }
    if (!ptr) {
        void *p = malloc(nsize);
        if (p) {
            h->live += nsize;
            h->blocks++;
        }
        return p;
    }
    {
        void *p = realloc(ptr, nsize);
        if (p) {
            h->live += nsize;
            h->live -= osize;
        }
        return p;
    }
}

static int finalizererror(tk_State *L) {
    tk_pushvalue(L, 1);
    tk_setglobal(L, "finalizererror");
    return 0;
}

static int taskerror(tk_State *L) {
    tk_pushvalue(L, 1);
    tk_setfield(L, TK_REGISTRYINDEX, "taskerror");
    return 0;
}

static int runtasks(tk_State *L) {
    double now = 0, next;
    int left;
    tk_settaskerror(L, taskerror);
    while ((left = tk_taskstep(L, now, 0)) > 0 && (next = tk_tasknext(L)) >= 0)
        now += next;
    if (tk_getfield(L, TK_REGISTRYINDEX, "taskerror") != TK_TNIL)
        return TK_ERRRUN;
    if (left > 0) {
        tk_pushfstring(L, "%d tasks never finished", left);
        return TK_ERRRUN;
    }
    tk_pop(L, 1);
    return TK_OK;
}

int main(int argc, char **argv) {
    Heap h = {0, 0};
    tk_State *L = tk_newstate(track_alloc, &h, NULL);
    int sandbox = (argc > 1 && strcmp(argv[1], "--sandbox") == 0);
    int status;
    if (!L) {
        fprintf(stderr, "tk_newstate failed\n");
        return 1;
    }
    tk_openlibs(L);
    tork_open_math(L);
    tork_open_concurrency(L);
    tkL_openrequire(L);
    tk_setfinalizererror(L, finalizererror);

    if (sandbox) {
        tk_State *T;
        tk_sandbox(L);
        T = tk_newthread(L);
        tk_sandboxthread(T);
        tork_aot_mod_0_load(T, TK_GLOBALSINDEX);
        status = tk_resume(T, L, 0);
        if (status != TK_OK) {
            fprintf(stderr, "sandbox failed (%d): %s\n", status, tk_tostring(T, -1));
            tk_close(L);
            return 1;
        }
    } else {
        tork_aot_mod_0_load(L, TK_GLOBALSINDEX);
        status = tk_pcall(L, 0, 0, TK_NOHANDLER);
        if (status == TK_OK)
            status = runtasks(L);
        if (status != TK_OK) {
            fprintf(stderr, "host test failed (%d): %s\n", status, tk_tostring(L, -1));
            tk_close(L);
            return 1;
        }
    }

    tk_close(L);
    if (h.live != 0 || h.blocks != 0) {
        fprintf(stderr, "memory leak detected: live=%zu blocks=%zu\n", h.live, h.blocks);
        return 1;
    }
    return 0;
}
"""

MULTI_STATE_HOST_C = r"""
#define TORK_AOT_INLINE_VM 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tork.h"
#include "tork_lib.h"
#include "tork_aot.h"

extern int tork_aot_mod_0_load(tk_State *L, int env_idx);

static int host_abort(tk_State *L) {
    tk_abort(L);
    return 0;
}

static int run_once(int seed_val) {
    tk_Config cfg;
    tk_State *L;
    int st;
    memset(&cfg, 0, sizeof cfg);
    cfg.hash_seed = (uint64_t)seed_val;
    L = tk_newstate(NULL, NULL, &cfg);
    if (!L) return 1;
    tk_openlibs(L);
    tk_pushcfunction(L, host_abort, "hostAbort");
    tk_setglobal(L, "hostAbort");

    /* Load AOT module into this state and run it. */
    tork_aot_mod_0_load(L, TK_GLOBALSINDEX);
    tk_pushnumber(L, (double)seed_val);
    st = tk_pcall(L, 1, 1, TK_NOHANDLER);
    if (st != TK_OK) {
        fprintf(stderr, "state %d failed: %s\n", seed_val, tk_tostring(L, -1));
        tk_close(L);
        return 1;
    }
    if ((int)tk_tointeger(L, -1) != seed_val * 10 + 7) {
        fprintf(stderr, "state %d wrong result: %lld\n", seed_val, (long long)tk_tointeger(L, -1));
        tk_close(L);
        return 1;
    }
    tk_pop(L, 1);

    /* Verify tk_abort cannot be caught by AOT do/catch. */
    tk_getglobal(L, "testAbort");
    st = tk_pcall(L, 0, 0, TK_NOHANDLER);
    if (st != TK_ERRABORT) {
        fprintf(stderr, "state %d expected TK_ERRABORT, got %d\n", seed_val, st);
        tk_close(L);
        return 1;
    }

    /* Verify AOT <-> VM labeled call interop. */
    if (tk_dostring(L, "let r = aotLabeled(b: 20, a: 5); if r != 25 { error(\"bad interop \" .. String(r)) }") != TK_OK) {
        fprintf(stderr, "state %d VM->AOT labeled call failed: %s\n", seed_val, tk_tostring(L, -1));
        tk_close(L);
        return 1;
    }

    tk_close(L);
    return 0;
}

int main(void) {
    if (run_once(11) != 0) return 1;
    if (run_once(42) != 0) return 1;
    return 0;
}
"""

MULTI_STATE_SCRIPT = r"""
let seed = ...
var box = [v: seed * 10]

func aotLabeled(a: Double, b: Double) -> Double {
    return a + b
}

func testAbort() {
    do {
        hostAbort()
    } catch {
        error("abort must not be caught")
    }
}

_G.aotLabeled = aotLabeled
_G.testAbort = testAbort

// Stress GC while holding open upvalues across calls.
var acc = 0
func makeAdder(_ k: Double) -> () -> Double {
    return {
        acc += k
        return acc
    }
}
let add1 = makeAdder(1)
var i = 0
while i < 7 {
    _ = [i, i + 1, "tmp_" .. String(i)]
    _ = add1()
    i += 1
}
return Int(box.v + acc)
"""


GRADUAL_SCRIPT = r"""
@pure @bounded
func addD(_ a: Double, _ b: Double) -> Double {
    return a + b
}

@pure @bounded
func cmpD(_ a: Double, _ b: Double) -> Bool {
    return a < b
}

@pure @bounded
func wrapI(_ a: Int, _ b: Int) -> Int {
    return a + b
}

@pure @bounded
func negI(_ a: Int) -> Int {
    return -a
}

func divI(_ a: Int, _ b: Int) -> Int {
    return a / b
}

@pure @bounded
func stepV(_ p: Vector, _ v: Vector, _ dt: Double) -> Vector {
    return p + v * dt
}

@pure @bounded
func sumLoop(_ n: Double) -> Double {
    var acc = 0.0
    for i in 1...n {
        acc += i
    }
    return acc
}

// Fast-path scalar calls
print("addD", addD(1.5, 2.5))
print("cmpD", cmpD(1.0, 2.0), cmpD(2.0, 1.0))
let nan = 0.0 / 0.0
print("nan", cmpD(nan, 1.0), cmpD(1.0, nan), nan == nan, nan != nan)
print("negzero", -0.0 == 0.0)
print("wrapI", wrapI(Int.max, 1i) == Int.min, negI(Int.min) == Int.min)
print("divI", divI(42i, 6i))
let (okDiv0, errDiv0) = pcall(divI, 10i, 0i)
let (okDivMin, errDivMin) = pcall(divI, Int.min, -1i)
print("divErr", okDiv0, okDivMin, errDiv0 != nil, errDivMin != nil)
let v1 = stepV(Vector(1, 2, 3), Vector(4, 5, 6), 0.5)
print("vec", v1 == Vector(3, 4.5, 6), (-v1) == Vector(-3, -4.5, -6))
print("sumLoop", sumLoop(100))

// Adversarial gradual Any boundary: metamethod tables & wrong types
var mt = [:]
mt.__add = { (a, b) in return a.v + b.v + 100 }
mt.__lt  = { (a, b) in return a.v > b.v } // intentionally reversed
let boxA: Any = setMetatable([v: 3], mt)
let boxB: Any = setMetatable([v: 7], mt)
let dynAdd: Any = addD
let dynCmp: Any = cmpD
print("mmAdd", dynAdd(boxA, boxB))
print("mmCmp", dynCmp(boxA, boxB), dynCmp(boxB, boxA))

let (okBad, errBad) = pcall(dynAdd, "oops", 1)
print("badType", okBad, errBad != nil)
"""

HOST_EXTERN_TYPES = r"""
@pure
let addFast: (Double, Double) -> Double

let bumpState: (Int) -> Int

@pure
let strLen: (String) -> Int
"""

HOST_EXTERN_HEADER = r"""
#ifndef TEST_HOST_EXTERN_H
#define TEST_HOST_EXTERN_H

#include <stdint.h>
#include "tork.h"

/* Standard C snake_case convention: host_add_fast -> Host.addFast (passState auto-detected false). */
double host_add_fast(double a, double b);

/* Optional TORK_HOST macro for custom C symbol name (passState auto-detected true). */
TORK_HOST(Host, bumpState) int64_t custom_c_bump(tk_State *L, int64_t x);

/* Standard C snake_case string parameter with runtime tag guard: host_str_len -> Host.strLen. */
int64_t host_str_len(const char *s);

#endif
"""

HOST_EXTERN_MAIN = r"""
import Host

func compute(_ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        s = Host.addFast(s, i)
    }
    return s
}

let a = compute(10.0)
let b = Host.bumpState(41i)
let c = Host.strLen("tork_aot")
print(a, b, c)
"""

HOST_EXTERN_HOST_C = r"""
#include <stdio.h>
#include <string.h>
#include "tork.h"
#include "tork_lib.h"
#include "tork_aot.h"
#include "host_extern.h"

extern int tork_aot_mod_0_load(tk_State *L, int env_idx);

double host_add_fast(double a, double b) {
    return a + b;
}

int64_t custom_c_bump(tk_State *L, int64_t x) {
    (void)L;
    return x + 1;
}

int64_t host_str_len(const char *s) {
    return (int64_t)strlen(s);
}

static int open_host_stub(tk_State *L) {
    tk_newtable(L);
    return 1;
}

int main(void) {
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    int st;
    if (!L) return 1;
    tk_openlibs(L);
    tkL_openrequire(L);
    tkL_registermodule(L, "Host", open_host_stub);
    tork_aot_mod_0_load(L, TK_GLOBALSINDEX);
    st = tk_pcall(L, 0, 0, TK_NOHANDLER);
    if (st != TK_OK) {
        fprintf(stderr, "extern test failed: %s\n", tk_tostring(L, -1));
        tk_close(L);
        return 1;
    }
    tk_close(L);
    return 0;
}
"""


RUNTIME_PARITY = {
    "loop_checks": r"""
struct P {
    var x: Double = 0.0
    var y: Double = 0.0
}
func rows(_ xs: [Double], _ ys: [Double], _ row: Double, _ n: Double) {
    for i in 0..<n {
        ys[i + 1] = xs[row + i + 1] * 2.0
    }
}
func move(_ ps: [P], _ n: Double) {
    for i in 1...n {
        ps[i].x = ps[i].x + 1.0
        ps[i].y = ps[i].y + ps[i].x
    }
}
var xs: [Double] = []
var ys: [Double] = []
var ps: [P] = []
for i in 1...6 {
    xs.append(i * 1.0)
    ys.append(0.0)
    ps.append(P(x: i * 1.0, y: 0.0))
}
rows(xs, ys, 2.0, 4.0)
print(ys[1], ys[4], ys[5])
do { try rows(xs, ys, 4.0, 5.0) } catch { print("row", error) }
print(ys[1], ys[2], ys[3])
do { try rows(xs, ys, 9.0, 5.0) } catch { print("row", error) }
move(ps, 6.0)
print(ps[6].x, ps[6].y)
do { try move(ps, 8.0) } catch { print("struct", error) }
print(ps[1].x, ps[6].x, ps[6].y)
""",
    "optional": r"""
struct In { var k: Double = 3.0 }
struct P {
    var x: Double = 1.0
    var m: In = In()
    mutating func move(_ d: Double) { self.x += d }
}
func fastSum(_ xs: [Double], _ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        if let v = xs[i] { s += v } else { s += 0.25 }
    }
    return s
}
func until(_ xs: [Double]) -> Double {
    var i = 1.0
    while xs[i] != nil { i += 1 }
    return i
}
func later(_ xs: [Double], _ i: Double) -> String {
    let v = xs[i]
    let w = v
    let k = i * 2
    if w == nil { return "none \(k)" }
    return "got \(w)"
}
func deflt(_ xs: [Double], _ i: Double) -> Double { return (xs[i] ?? 9.0) + 1 }
func pick(_ ps: [P], _ i: Double) -> Double {
    if let p = ps[i] { return p.x + p.m.k }
    return -1.0
}
func chain(_ ps: [P], _ i: Double) -> Any { return ps[i]?.x }
func copyp(_ ps: [P], _ i: Double) -> Double {
    guard let q = ps[i] else { return -2.0 }
    var p = q
    p.x = 100.0
    p.move(1.0)
    return p.x + ps[i].x
}
func laterp(_ ps: [P], _ i: Double) -> Double {
    let p = ps[i]
    if p != nil { return p.x }
    return -3.0
}
func swap(_ ps: [P], _ i: Double) -> Double {
    var last = P(x: 50.0)
    for k in 1...i { if let q = ps[k] { last = q } }
    return last.x
}
func local() -> String {
    var a = []
    for i in 0...4 { a[i] = i * 2 }
    let v = a[7]
    if v == nil { return "nil \(a[0])" }
    return "v"
}
func local2() -> Double {
    var a = []
    for i in 1...4 { a[i] = i * 2 }
    var n = 0.0
    var i = 1
    while a[i] != nil { n += a[i]; i += 1 }
    return n
}
func ints(_ xs: [Int], _ i: Double) -> String { if let v = xs[i] { return "\(v)" }; return "no int" }
func neg(_ xs: [Double]) -> Double { return (xs[0] ?? 1.0) + (xs[-3] ?? 2.0) + (xs[1.5] ?? 4.0) + (xs[1e300] ?? 8.0) }
func both(_ xs: [Double], _ i: Double, _ j: Double) -> Bool { return xs[i] != nil && xs[j] != nil }
func neither(_ xs: [Double], _ i: Double) -> Bool { return !(xs[i] == nil) }
var xs: [Double] = []
for i in 1...5 { xs.append(i * 1.5) }
var ps: [P] = []
ps.append(P(x: 4.0))
ps.append(P(x: 5.0))
print(fastSum(xs, 8.0), until(xs), later(xs, 2.0), later(xs, 6.0), deflt(xs, 5.0), deflt(xs, 6.0))
print(pick(ps, 1.0), pick(ps, 3.0), chain(ps, 2.0), chain(ps, 3.0), copyp(ps, 1.0), copyp(ps, 9.0), ps[1].x)
print(laterp(ps, 2.0), laterp(ps, 3.0), swap(ps, 4.0), local(), local2())
var ns: [Int] = []
ns.append(7)
print(ints(ns, 1.0), ints(ns, 2.0), neg(xs), both(xs, 1.0, 5.0), both(xs, 1.0, 6.0), neither(xs, 5.0), neither(xs, 6.0))
""",
    "loopend": r"""
func sum(_ xs: [Double], _ from: Double, _ n: Double, _ log: [Double]) -> Double {
    var s = 0.0
    for i in from...n {
        s += xs[i]
        log[1] = i
    }
    return s
}
func two(_ a: [Double], _ b: [Double], _ c: [Double], _ n: Double) -> Double {
    for i in 1...n { c[i] = a[i] + b[i] }
    return n
}
func row(_ a: [Double], _ r: Double, _ w: Double, _ log: [Double]) -> Double {
    var s = 0.0
    for j in 1...w { s += a[r * w + j]; log[1] = j }
    return s
}
func nine(_ a: [Double], _ b: [Double], _ c: [Double], _ d: [Double], _ e: [Double], _ f: [Double], _ g: [Double], _ h: [Double], _ k: [Double], _ n: Double) -> Double {
    var s = 0.0
    for i in 1...n { s += a[i] + b[i] + c[i] + d[i] + e[i] + f[i] + g[i] + h[i] + k[i] }
    return s
}
func mk(_ n: Double) -> [Double] {
    var xs: [Double] = []
    for i in 1...n { xs.append(i) }
    return xs
}
func say(_ ok: Any, _ e: Any) -> String { return ok ? "\(e)" : "error" }
let log = mk(1.0)
func t(_ f: Any, _ r: Any) { print(f, r, log[1]); log[1] = 0.0 }
let xs = mk(5.0)
t(pcall(sum, xs, 1.0, 5.0, log))
t(select(1, pcall(sum, xs, 1.0, 8.0, log)), 0)
t(select(1, pcall(sum, xs, 0.0, 3.0, log)), 0)
t(select(1, pcall(sum, xs, 9.0, 12.0, log)), 0)
t(select(1, pcall(sum, xs, 5.0, 6.0, log)), 0)
t(select(1, pcall(row, xs, 0.0, 5.0, log)), 0)
t(select(1, pcall(row, xs, 1.0, 3.0, log)), 0)
let c = mk(9.0)
t(select(1, pcall(two, xs, mk(3.0), c, 9.0)), c[4])
print(c[1], c[3], c[4], c[5])
let z = mk(9.0)
print(select(1, pcall(nine, z, z, z, z, z, z, z, z, z, 9.0)), select(1, pcall(nine, mk(9.0), mk(9.0), mk(9.0), mk(9.0), mk(9.0), mk(9.0), mk(9.0), mk(9.0), mk(2.0), 9.0)))
""",
    "nanminmax": r"""
import Math
func f(_ x: Double) -> Double { let r = Math.max(0.0, x); return r }
func g(_ x: Double) -> Double { let r = Math.min(0.0, x); return r }
func h(_ x: Double) -> Double { let r = Math.max(x, 1.0); return r }
func z(_ x: Double) -> Double { let r = Math.max(-0.0, x); return 1 / r }
let q = 0.0
print(f(q / q), g(q / q), h(q / q), f(3.0), g(-2.0), z(0.0))
""",
    # A result whose register held the Math table before was once dropped.
    "mathreuse": r"""
import Math
func place(_ i: Double, _ n: Double) -> Vector {
    let root = Math.sqrt(n)
    let side = Math.floor(root)
    let row = Math.floor(i / side)
    let v = Vector(i % side, Math.sin(row) * side, row)
    return v
}
func total(_ x: Double) -> Double { return Math.floor(Math.sqrt(x)) + Math.max(x, Math.abs(x)) }
for i in 1...4 { print(place(i * 37, 200.0), total(i * 10)) }
""",
    "formats": r"""
func f(_ n: Double) {
    for i in 1...n {
        let x = 123456789012.0 + i * 0.123457
        print("\(x)", String.format("%.6f", x), String.format("%.3f|%.0f", x * 7, 0.5 + i), String.format("%.2f", 1.005 * i), String.format("%.1f", 0.25 * i))
    }
}
f(12.0)
""",
    "strings": r"""
func f(_ n: Double) -> String {
    var names = [:]
    for i in 1...100 { names[i] = "x" .. i }
    for i in 1...n { names[i % 100 + 1] = "frame number " .. i }
    names.sort()
    return names.joined(",")
}
func g(_ n: Double) -> String {
    var names = [:]
    for i in 1...10 { names[i] = "a" .. i }
    for i in 1...n { names[i % 10 + 1] = String.format("%d:%.2f", i, i * 0.5) }
    return names.joined("")
}
print(f(60000.0))
print(g(30000.0))
""",
}

REJECTED_WRITE = """\
func mk() -> [Double] { var xs: [Double] = []; xs.append(1.0); return xs }
func dyn(_ a: Any) { a[#a + 1] = "oops" }
let xs = mk()
print(pcall(dyn, xs))
print(#xs)
"""

FORBIDDEN_ALLOC = {
    "append_by_index": "@forbid(Alloc)\nfunc f(_ xs: [Double]) { xs[#xs + 1] = 1.0 }\nvar a: [Double] = []\nf(a)\n",
    "through_calls": "func grow(_ xs: [Double], _ v: Double) { xs[#xs + 1] = v }\n"
                     "func mid(_ xs: [Double], _ v: Double) { grow(xs, v) }\n"
                     "@forbid(Alloc)\nfunc f(_ xs: [Double]) { mid(xs, 1.0) }\nvar a: [Double] = []\nf(a)\n",
    "filled": "@forbid(Alloc)\nfunc f(_ n: Double) -> Double { let xs = Array(repeating: 0.0, count: n); return xs[1] }\nprint(f(3.0))\n",
}


TWO_MODULES = {
    "Package.tork": 'let package = Package(name: "Two", products: [.library(name: "Game", targets: ["Game"])], '
                    'targets: [.library(name: "Game")])\n',
    "Sources/Game/a/util.tork": "public func speed(_ x: Double) -> Double { return x * 2 }\n",
    "Sources/Game/b/util.tork": "public func pace(_ x: Double) -> Double { return x * 3 }\n",
    "Sources/Game/rules.tork": """\
struct Inner { var a: Double = 1.0 }
public struct Outer {
    var i: Inner = Inner()
    var b: Double = 2.0
}
public func fact(_ n: Double) -> Double { if n <= 1 { return 1.0 }; return n * fact(n - 1) }
public func make(_ a: Double) -> Outer { return Outer(i: Inner(a: a), b: a * 2) }
public func total(_ o: Outer) -> Double { return o.i.a + o.b }
""",
    "host.c": """\
#include <stdio.h>
#include "two.h"
int main(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    tork_Outer o = tork_rules_make(3.0);
    printf("%g %g %g %g\\n", tork_rules_fact(L, 5.0), tork_rules_total(&o),
           tork_Sources_Game_a_util_speed(1.0), tork_Sources_Game_b_util_pace(1.0));
    tk_close(L);
    return 0;
}
""",
}

C_INT_HOST = {
    "app/main.tork": "print(countAll(), twice(4.0), twice(-3.7), isBig(11.0))\n",
    "app/sub/count.h": "",
    "app/host.h": """\
#include <stdbool.h>
#include "tork.h"
#include "sub/count.h"
static inline int count_all(void) { return COUNT; }
static inline int twice(int x) { return x * 2; }
static inline bool is_big(double x) { return x > 10.0; }
int plain_fn(tk_State *L);
""",
}


def run(cmd, cwd=None, env=None, check=True, timeout=120):
    try:
        r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired as e:
        sys.stderr.write(f"TIMEOUT ({timeout}s): {' '.join(cmd)}\n")
        if e.stdout:
            sys.stderr.write(f"--- partial stdout ---\n{e.stdout}\n")
        if e.stderr:
            sys.stderr.write(f"--- partial stderr ---\n{e.stderr}\n")
        sys.exit(1)
    if check and r.returncode != 0:
        sys.stderr.write(f"FAILED ({r.returncode}): {' '.join(cmd)}\n")
        if r.stdout:
            sys.stderr.write(f"--- stdout ---\n{r.stdout}\n")
        if r.stderr:
            sys.stderr.write(f"--- stderr ---\n{r.stderr}\n")
        sys.exit(1)
    return r


def detect_san_flags(out_dir):
    probe_c = os.path.join(out_dir, "_san_probe.c")
    probe_bin = os.path.join(out_dir, "_san_probe")
    with open(probe_c, "w") as fh:
        fh.write("int main(void) { return 0; }\n")
    for flags in [
        ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-g"],
        ["-fsanitize=undefined", "-fno-sanitize-recover=all", "-g"],
    ]:
        c = subprocess.run(["cc"] + flags + [probe_c, "-o", probe_bin], capture_output=True)
        if c.returncode != 0:
            continue
        try:
            r = subprocess.run([probe_bin], capture_output=True, timeout=2)
            if r.returncode == 0:
                return flags
        except subprocess.TimeoutExpired:
            continue
    return ["-g"]


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: aot.py <tork-bin> <out-dir>\n")
        sys.exit(2)

    tork = os.path.abspath(sys.argv[1])
    out_dir = os.path.abspath(sys.argv[2])
    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    os.makedirs(out_dir, exist_ok=True)

    env = os.environ.copy()
    env["TORK_REPO_ROOT"] = repo
    env["TORK_AOT_CACHE_DIR"] = os.path.join(out_dir, "aot_cache")
    san_flags = detect_san_flags(out_dir)
    san_env = env.copy()
    san_env["TORK_AOT_CFLAGS"] = " ".join(san_flags)

    # 1. Smoke-test `tork disasm --tir`.
    conf_dir = os.path.join(repo, "tests", "conformance")
    r = run([tork, "disasm", "--tir", os.path.join(conf_dir, "control.tork")], env=env)
    assert "; TIR module" in r.stdout and "bb0:" in r.stdout, "unexpected --tir output"
    print("  [PASS] tork disasm --tir", flush=True)

    # 2. Direct conformance suites (unmodified .tork, sanitized, parity vs `tork run`).
    suites = sorted(
        f for f in os.listdir(conf_dir)
        if f.endswith(".tork") and f not in SKIP_DIRECT
    )
    passed = 0
    suite_dir = os.path.join(out_dir, "suites")
    os.makedirs(suite_dir, exist_ok=True)
    for name in suites:
        src = os.path.join(conf_dir, name)
        stem = name[:-5]
        bin_path = os.path.join(out_dir, f"conf_{stem}")
        use_env = env if name == "functions.tork" else san_env

        # Built where the script is, as its messages name the file.
        shutil.copy(src, suite_dir)
        vm = run([tork, "run", name], cwd=suite_dir, env=env)
        run([tork, "build", "--aot", "-O", "2", name, "-o", bin_path], cwd=suite_dir, env=use_env)
        aot = run([bin_path], cwd=suite_dir, env=use_env)
        if aot.stdout != vm.stdout or aot.stderr != vm.stderr:
            sys.stderr.write(
                f"PARITY MISMATCH in {name}:\nVM:  {vm.stdout!r}\nAOT: {aot.stdout!r}\n"
            )
            sys.exit(1)
        passed += 1
        print(f"  [PASS] conformance/{name}", flush=True)

    # 2b. Host-hook conformance suites (async simulated time, deinit finalizererror, sandbox) + zero-leak check.
    vm_host_c = os.path.join(out_dir, "vm_test_aot_host.c")
    with open(vm_host_c, "w") as fh:
        fh.write(VM_TEST_AOT_HOST_C)
    for name in ("async.tork", "deinit.tork", "sandbox.tork"):
        stem = name[:-5]
        src = os.path.join(conf_dir, name)
        hdir = os.path.join(out_dir, f"host_{stem}")
        os.makedirs(hdir, exist_ok=True)
        shutil.copy(src, hdir)
        run([tork, "build", "--aot", "-O", "2", "--emit-c", hdir, name], cwd=hdir, env=env)
        hbin = os.path.join(hdir, f"run_{stem}")
        run([
            "cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
            *san_flags,
            f"-I{hdir}",
            f"-I{repo}/libtork/include",
            f"-I{repo}/libtork/src/vm",
            f"-I{repo}/libtork/src/bytecode",
            f"-I{repo}/batteries/math/include",
            f"-I{repo}/batteries/concurrency/include",
            os.path.join(hdir, "mod_000.c"),
            vm_host_c,
            os.path.join(repo, "build/make/aot/libtork_aot.a"),
            os.path.join(repo, "build/make/batteries/libtork_math.a"),
            os.path.join(repo, "build/make/batteries/libtork_concurrency.a"),
            os.path.join(repo, "build/make/libtork/libtork.a"),
            "-lm", "-lpthread", "-o", hbin,
        ], cwd=repo, env=env)
        args = [hbin, "--sandbox"] if name == "sandbox.tork" else [hbin]
        run(args, cwd=repo, env=env)
        passed += 1
        print(f"  [PASS] conformance/{name} (vm_test host + leak check)", flush=True)

    # 3. Multi-file Package.tork AOT build (`tests/toolchain/package`) vs `tork run`.
    pkg_dir = os.path.join(repo, "tests", "toolchain", "package")
    pkg_out = os.path.join(out_dir, "pkg")
    os.makedirs(pkg_out, exist_ok=True)
    vm_pkg = run([tork, "run", "app", "x"], cwd=pkg_dir, env=env)
    run([tork, "build", "--aot", "-O", "2", "-o", pkg_out], cwd=pkg_dir, env=san_env)
    aot_pkg = run([os.path.join(pkg_out, "app"), "x"], cwd=pkg_dir, env=san_env)
    if aot_pkg.stdout != vm_pkg.stdout:
        sys.stderr.write(
            f"PACKAGE PARITY MISMATCH:\nVM:  {vm_pkg.stdout!r}\nAOT: {aot_pkg.stdout!r}\n"
        )
        sys.exit(1)
    print("  [PASS] package/app (multi-file Package.tork + library target)", flush=True)

    # 4. Multi-state isolation, tk_abort uncatchability, GC upvalues, and AOT<->VM interop.
    ms_dir = os.path.join(out_dir, "multistate")
    os.makedirs(ms_dir, exist_ok=True)
    ms_tork = os.path.join(ms_dir, "mod.tork")
    ms_host = os.path.join(ms_dir, "host.c")
    ms_bin = os.path.join(ms_dir, "host_test")
    with open(ms_tork, "w") as fh:
        fh.write(MULTI_STATE_SCRIPT)
    with open(ms_host, "w") as fh:
        fh.write(MULTI_STATE_HOST_C)
    run([tork, "build", "--aot", "--emit-c", ms_dir, ms_tork], cwd=repo, env=env)
    run([
        "cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O1",
        *san_flags,
        f"-I{ms_dir}",
        f"-I{repo}/libtork/include",
        f"-I{repo}/libtork/src/vm",
        f"-I{repo}/libtork/src/bytecode",
        os.path.join(ms_dir, "mod_000.c"),
        ms_host,
        os.path.join(repo, "build/make/aot/libtork_aot.a"),
        os.path.join(repo, "build/make/libtork/libtork.a"),
        "-lm", "-lpthread", "-o", ms_bin,
    ], cwd=repo, env=env)
    run([ms_bin], cwd=repo, env=env)
    print("  [PASS] multi-state isolation + tk_abort + AOT<->VM labeled interop", flush=True)

    # 5. Game examples (`embed-gear-swarm` & `embed-obby`) C99 emission + strict compile (+ emcc Wasm if present).
    for ex_name, ex_rel in [
        ("gear_swarm", "examples/embed-gear-swarm/swarm.tork"),
        ("obby", "examples/embed-obby/obby.tork"),
    ]:
        ex_dir = os.path.join(out_dir, f"ex_{ex_name}")
        run([tork, "build", "--aot", "--strip", "--emit-c", ex_dir, os.path.join(repo, ex_rel)], cwd=repo, env=env)
        for req in ("mod_000.c", "tork_aot_main.c", "tork_aot.h"):
            assert os.path.isfile(os.path.join(ex_dir, req)), f"missing {req}"
        # Strict native C99 object compilation
        run([
            "cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
            f"-I{ex_dir}",
            f"-I{repo}/libtork/include",
            f"-I{repo}/libtork/src/vm",
            f"-I{repo}/libtork/src/bytecode",
            "-c", os.path.join(ex_dir, "mod_000.c"),
            "-o", os.path.join(ex_dir, "mod_000.o"),
        ], cwd=repo, env=env)
        print(f"  [PASS] example/{ex_name} strict C99 AOT compile", flush=True)

        emcc = shutil.which("emcc")
        emcache = os.path.abspath(os.path.join(repo, "..", "tork.github.io", "build", "wasm", "emcache"))
        if emcc and os.path.isdir(emcache):
            wenv = env.copy()
            wenv["EM_CACHE"] = emcache
            run([
                emcc, "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
                f"-I{ex_dir}",
                f"-I{repo}/libtork/include",
                f"-I{repo}/libtork/src/vm",
                f"-I{repo}/libtork/src/bytecode",
                "-c", os.path.join(ex_dir, "mod_000.c"),
                "-o", os.path.join(ex_dir, "mod_000.wasm.o"),
            ], cwd=repo, env=wenv)
            print(f"  [PASS] example/{ex_name} WebAssembly (emcc) AOT compile", flush=True)

    # 6. Adversarial gradual-typing boundary, Int wrapping, NaN, Vector, @pure @bounded, --no-specialize, --interrupts=off.
    p2_dir = os.path.join(out_dir, "gradual")
    os.makedirs(p2_dir, exist_ok=True)
    p2_src = os.path.join(p2_dir, "gradual.tork")
    with open(p2_src, "w") as fh:
        fh.write(GRADUAL_SCRIPT)
    vm_p2 = run([tork, "run", p2_src], cwd=repo, env=env)

    # Specialized default (--interrupts=on): inspect C for pN_fast & no interrupt check inside @pure @bounded sumLoop.
    p2_cdir = os.path.join(p2_dir, "c_spec")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", p2_cdir, p2_src], cwd=repo, env=env)
    spec_c = open(os.path.join(p2_cdir, "mod_000.c")).read()
    assert re.search(r"\bp\d+_fast\(", spec_c), "expected Dual-ABI pN_fast function in specialized C99"
    assert "static inline " in spec_c, "expected static inline leaf in specialized C99"

    p2_bin = os.path.join(p2_dir, "gradual_spec")
    run([tork, "build", "--aot", "-O", "2", p2_src, "-o", p2_bin], cwd=repo, env=san_env)
    aot_p2 = run([p2_bin], cwd=repo, env=san_env)
    assert aot_p2.stdout == vm_p2.stdout, f"gradual parity mismatch:\nVM:  {vm_p2.stdout!r}\nAOT: {aot_p2.stdout!r}"

    # --no-specialize: must disable fast-ABI and still match VM output.
    p2_ns_cdir = os.path.join(p2_dir, "c_nospec")
    run([tork, "build", "--aot", "--no-specialize", "--emit-c", p2_ns_cdir, p2_src], cwd=repo, env=env)
    nospec_c = open(os.path.join(p2_ns_cdir, "mod_000.c")).read()
    assert not re.search(r"\bp\d+_fast\(", nospec_c), "unexpected pN_fast function under --no-specialize"
    p2_ns_bin = os.path.join(p2_dir, "gradual_nospec")
    run([tork, "build", "--aot", "--no-specialize", "-O", "2", p2_src, "-o", p2_ns_bin], cwd=repo, env=san_env)
    aot_ns = run([p2_ns_bin], cwd=repo, env=san_env)
    assert aot_ns.stdout == vm_p2.stdout, "--no-specialize parity mismatch"

    # --interrupts=off: must omit interruptreq checks and match VM output.
    p2_ioff_cdir = os.path.join(p2_dir, "c_ioff")
    run([tork, "build", "--aot", "--interrupts=off", "--emit-c", p2_ioff_cdir, p2_src], cwd=repo, env=env)
    ioff_c = open(os.path.join(p2_ioff_cdir, "mod_000.c")).read()
    assert "interruptreq" not in ioff_c, "unexpected interruptreq under --interrupts=off"
    p2_ioff_bin = os.path.join(p2_dir, "gradual_ioff")
    run([tork, "build", "--aot", "--interrupts=off", "-O", "2", p2_src, "-o", p2_ioff_bin], cwd=repo, env=san_env)
    aot_ioff = run([p2_ioff_bin], cwd=repo, env=san_env)
    assert aot_ioff.stdout == vm_p2.stdout, "--interrupts=off parity mismatch"

    # tork disasm --tir vs --no-specialize
    tir_spec = run([tork, "disasm", "--tir", p2_src], env=env).stdout
    tir_nospec = run([tork, "disasm", "--tir", "--no-specialize", p2_src], env=env).stdout
    assert "fast-abi" in tir_spec and "fast-abi" not in tir_nospec, "unexpected --tir specialization flags"
    print("  [PASS] gradual Any boundary + Int/Vector/NaN + --no-specialize + --interrupts=off", flush=True)

    # 7. Automatic C-header host bindings (--extern-header, zero @extern in Tork, TORK_HOST macro, auto passState, removed @extern E1158).
    ext_dir = os.path.join(out_dir, "host_extern")
    os.makedirs(os.path.join(ext_dir, "Host"), exist_ok=True)
    with open(os.path.join(ext_dir, "Package.tork"), "w") as fh:
        fh.write('let package = Package(name: "ExtTest", types: [Host: ["Host/types.tork"]])\n')
    with open(os.path.join(ext_dir, "Host", "types.tork"), "w") as fh:
        fh.write(HOST_EXTERN_TYPES)
    ext_hdr = os.path.join(ext_dir, "host_extern.h")
    with open(ext_hdr, "w") as fh:
        fh.write(HOST_EXTERN_HEADER)
    ext_main = os.path.join(ext_dir, "main.tork")
    with open(ext_main, "w") as fh:
        fh.write(HOST_EXTERN_MAIN)
    run([tork, "check", ext_main], cwd=ext_dir, env=env)

    ext_cdir = os.path.join(ext_dir, "c_out")
    run([tork, "build", "--aot", "--extern-header", "host_extern.h", "--emit-c", ext_cdir, ext_main], cwd=ext_dir, env=env)
    ext_c = open(os.path.join(ext_cdir, "mod_000.c")).read()
    assert "host_add_fast(" in ext_c, "expected direct host_add_fast() call in emitted C"
    assert "custom_c_bump(L," in ext_c, "expected direct custom_c_bump(L, ...) call in emitted C"
    assert "host_str_len(" in ext_c, "expected direct host_str_len(...) call in emitted C"
    assert "p0_fast(" in ext_c or "p1_fast(" in ext_c, "expected unannotated bounded compute() to lower to fast-ABI"

    ext_host_c = os.path.join(ext_dir, "host.c")
    ext_bin = os.path.join(ext_dir, "ext_test")
    with open(ext_host_c, "w") as fh:
        fh.write(HOST_EXTERN_HOST_C)
    run([
        "cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
        *san_flags,
        f"-I{ext_cdir}",
        f"-I{ext_dir}",
        f"-I{repo}/libtork/include",
        f"-I{repo}/libtork/src/vm",
        f"-I{repo}/libtork/src/bytecode",
        os.path.join(ext_cdir, "mod_000.c"),
        ext_host_c,
        os.path.join(repo, "build/make/aot/libtork_aot.a"),
        os.path.join(repo, "build/make/libtork/libtork.a"),
        "-lm", "-lpthread", "-o", ext_bin,
    ], cwd=repo, env=env)
    ext_out = run([ext_bin], cwd=repo, env=env)
    assert ext_out.stdout.strip() == "55\t42\t8", f"unexpected C-header extern output: {ext_out.stdout!r}"

    # Negative test: removed @extern attribute must fail tork check with E1158.
    bad_ext = os.path.join(ext_dir, "bad_extern.tork")
    with open(bad_ext, "w") as fh:
        fh.write('@extern("c_fn")\nfunc f() {}\n')
    bad_chk = run([tork, "check", bad_ext], cwd=ext_dir, env=env, check=False)
    assert bad_chk.returncode != 0 and "E1158" in (bad_chk.stdout + bad_chk.stderr), \
        f"expected E1158 for removed @extern attribute, got: {bad_chk.stdout + bad_chk.stderr}"

    # 7b. Standalone C-header bindings (zero types.tork): static inline header helper, TORK_HOST_GLOBAL,
    #     snake_case module auto-discovery, and `tork disasm --tir --extern-header`.
    st_dir = os.path.join(out_dir, "host_extern_standalone")
    os.makedirs(st_dir, exist_ok=True)
    with open(os.path.join(st_dir, "standalone_extern.h"), "w") as fh:
        fh.write(r"""
#ifndef STANDALONE_EXTERN_H
#define STANDALONE_EXTERN_H
#include <stdint.h>
#include "tork.h"

static inline double fast_mix(double a, double b) { return a * 2.0 + b; }
TORK_HOST_GLOBAL(addOne) int64_t custom_global_add(int64_t x);
double mathx_scale(tk_State *L, double x);

#endif
""")
    st_tork = os.path.join(st_dir, "script.tork")
    with open(st_tork, "w") as fh:
        fh.write(r"""
import Mathx

func runMix(_ n: Double) -> Double {
    var total = 0.0
    for i in 1...n {
        total = fastMix(total, i)
    }
    return total
}

print(runMix(3.0), addOne(9i), Mathx.scale(4.5))
""")
    tir_ext = run([tork, "disasm", "--tir", "--extern-header", "standalone_extern.h", st_tork], cwd=st_dir, env=env)
    assert "extern=fast_mix" in tir_ext.stdout and "extern=custom_global_add" in tir_ext.stdout \
        and "extern=mathx_scale" in tir_ext.stdout, \
        f"expected resolved extern= annotations in disasm --tir --extern-header:\n{tir_ext.stdout}"
    st_cdir = os.path.join(st_dir, "c_out")
    run([tork, "build", "--aot", "--extern-header", "standalone_extern.h", "--emit-c", st_cdir, st_tork], cwd=st_dir, env=env)
    st_c = open(os.path.join(st_cdir, "mod_000.c")).read()
    assert "fast_mix(" in st_c and "custom_global_add(" in st_c and "mathx_scale(L," in st_c, \
        "expected standalone C-header direct calls in emitted C"
    st_host = os.path.join(st_dir, "host.c")
    with open(st_host, "w") as fh:
        fh.write(r"""
#include <stdio.h>
#include "tork.h"
#include "tork_lib.h"
#include "tork_aot.h"
#include "standalone_extern.h"

extern int tork_aot_mod_0_load(tk_State *L, int env_idx);
int64_t custom_global_add(int64_t x) { return x + 1; }
double mathx_scale(tk_State *L, double x) { (void)L; return x * 10.0; }
static int open_mathx(tk_State *L) { tk_newtable(L); return 1; }

int main(void) {
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    int st;
    if (!L) return 1;
    tk_openlibs(L);
    tkL_openrequire(L);
    tkL_registermodule(L, "Mathx", open_mathx);
    tork_aot_mod_0_load(L, TK_GLOBALSINDEX);
    st = tk_pcall(L, 0, 0, TK_NOHANDLER);
    if (st != TK_OK) { fprintf(stderr, "err: %s\n", tk_tostring(L, -1)); tk_close(L); return 1; }
    tk_close(L);
    return 0;
}
""")
    st_bin = os.path.join(st_dir, "st_test")
    run([
        "cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
        *san_flags,
        f"-I{st_cdir}",
        f"-I{st_dir}",
        f"-I{repo}/libtork/include",
        f"-I{repo}/libtork/src/vm",
        f"-I{repo}/libtork/src/bytecode",
        os.path.join(st_cdir, "mod_000.c"),
        st_host,
        os.path.join(repo, "build/make/aot/libtork_aot.a"),
        os.path.join(repo, "build/make/libtork/libtork.a"),
        "-lm", "-lpthread", "-o", st_bin,
    ], cwd=repo, env=env)
    st_out = run([st_bin], cwd=repo, env=env)
    assert st_out.stdout.strip() == "11\t10\t45", f"unexpected standalone extern output: {st_out.stdout!r}"
    print("  [PASS] Auto C-header host bindings (snake_case + TORK_HOST + TORK_HOST_GLOBAL + static inline + disasm --tir + E1158)", flush=True)

    # 7c. A header next to the source file, C `int`, and the cache with a changed nested header.
    int_dir = os.path.join(out_dir, "host_extern_int")
    for path, src in C_INT_HOST.items():
        os.makedirs(os.path.dirname(os.path.join(int_dir, path)), exist_ok=True)
        with open(os.path.join(int_dir, path), "w") as fh:
            fh.write(src)
    int_env = {**env, "TORK_AOT_CACHE_DIR": os.path.join(int_dir, "cache")}
    for count in ("5", "7"):
        with open(os.path.join(int_dir, "app/sub/count.h"), "w") as fh:
            fh.write(f"#define COUNT {count}\n")
        run([tork, "build", "--aot", "--extern-header", "host.h", "app/main.tork", "-o", "main"], cwd=int_dir, env=int_env)
        got = run([os.path.join(int_dir, "main")], cwd=int_dir, env=env).stdout.strip()
        assert got == f"{count}\t8\t-6\ttrue", f"unexpected C int output: {got!r}"
    int_tir = run([tork, "disasm", "--tir", "--extern-header", "host.h", "app/main.tork"], cwd=int_dir, env=env).stdout
    assert "extern=count_all" in int_tir and "extern=plain_fn" not in int_tir, "a tk_CFunction must not be bound directly"
    run([tork, "build", "--aot", "--extern-header", "host.h", "--emit-c", "c", "app/main.tork"], cwd=int_dir, env=env)
    assert os.path.isfile(os.path.join(int_dir, "c/host.h")) and os.path.isfile(os.path.join(int_dir, "c/sub/count.h"))
    missing = run([tork, "build", "--aot", "--extern-header", "none.h", "app/main.tork"], cwd=int_dir, env=env, check=False)
    assert missing.returncode == 1 and "cannot read header none.h" in missing.stderr, missing.stderr
    with open(os.path.join(int_dir, "app/Package.tork"), "w") as fh:
        fh.write('let package = Package(name: "Declared", types: [Host: ["types.tork"]])\n')
    with open(os.path.join(int_dir, "app/types.tork"), "w") as fh:
        fh.write("let isOn: (Bool) -> Bool\nlet level: (Double) -> Double\n")
    with open(os.path.join(int_dir, "app/declared.h"), "w") as fh:
        fh.write("int host_is_on(int x);\nint host_level(int x);\n")
    with open(os.path.join(int_dir, "app/declared.tork"), "w") as fh:
        fh.write("import Host\nprint(Host.isOn(true), Host.level(2.0))\n")
    run([tork, "build", "--aot", "--extern-header", "declared.h", "--emit-c", "c2", "app/declared.tork"], cwd=int_dir, env=env)
    int_c = open(os.path.join(int_dir, "c2/mod_000.c")).read()
    assert "tki_setbool(base" in int_c and "host_is_on(" in int_c and "host_level(tka_cint(" in int_c, \
        "types.tork must decide what a C int is"

    # 8. Verify Gear Swarm automatic C-header lowering (zero @extern in Arena/types.tork) + package tork_inlines.h.
    gs_hdr_dir = os.path.join(out_dir, "ex_gear_swarm_hdr")
    run([tork, "build", "--aot", "--strip", "--extern-header", "swarm_extern.h",
         "--emit-c", gs_hdr_dir, os.path.join(repo, "examples/embed-gear-swarm/swarm.tork")], cwd=repo, env=env)
    gs_c = open(os.path.join(gs_hdr_dir, "mod_000.c")).read()
    assert "arena_heal(L," in gs_c and "arena_set_wave(L," in gs_c, \
        "expected Gear Swarm automatic C-header direct calls in emitted C99"
    pkg_emit = os.path.join(out_dir, "pkg_emit")
    run([tork, "build", "--aot", "--emit-c", pkg_emit], cwd=pkg_dir, env=env)
    assert os.path.isfile(os.path.join(pkg_emit, "app", "tork_inlines.h")), \
        "expected tork_inlines.h in package --emit-c output"
    print("  [PASS] Gear Swarm auto C-header lowering (zero @extern) + package tork_inlines.h", flush=True)

    # 9. struct value types, VM+AOT value-copy semantics, packed arrays, dynamic Any escape, and E1175 validation.
    p3_dir = os.path.join(out_dir, "structs")
    os.makedirs(p3_dir, exist_ok=True)
    p3_val_src = os.path.join(p3_dir, "value_struct.tork")
    with open(p3_val_src, "w") as fh:
        fh.write("""\
struct Vec2 {
    var x: Double = 0.0
    var y: Double = 0.0
}

struct Particle {
    var pos: Vec2 = Vec2(x: 0.0, y: 0.0)
    var vx: Double = 1.0
    var vy: Double = -0.5
    var dmg: Int = 10i
    var active: Bool = true
    var dir: Vector = Vector(0, 1, 0)

    func speedSq() -> Double {
        return self.vx * self.vx + self.vy * self.vy
    }
}

func mutateCopy(_ p: Particle) -> Double {
    var p = p
    p.vx = 999.0
    p.pos.x = 888.0
    return p.vx + p.pos.x
}

func stepAll(_ ps: [Particle], _ n: Double, _ dt: Double) {
    for i in 1...n {
        ps[i].vx = ps[i].vx + dt
        ps[i].vy = ps[i].vy - dt * 0.5
        if ps[i].active {
            ps[i].dmg = ps[i].dmg + 1i
        }
    }
}

func readDynamic(_ xs: Any) -> String {
    let t: Any = xs
    let n = #t
    let first = t[1]
    let oob = t[999] == nil
    return "\\(n):\\(first.dmg):\\(oob)"
}

var orig = Particle(pos: Vec2(x: 5.0, y: 6.0), vx: 2.0, vy: 3.0, dmg: 7i, active: true, dir: Vector(1, 0, 0))
var copy = orig
copy.vx = 77.0
copy.pos.x = 66.0
let mutRes = mutateCopy(orig)
print("copy-sem", orig.vx, orig.pos.x, copy.vx, copy.pos.x, mutRes)

var arr: [Particle] = []
for i in 1...4 {
    arr.append(Particle(pos: Vec2(x: i * 1.0, y: 2.0), vx: i * 0.5, vy: 1.0, dmg: 10i, active: i != 2, dir: Vector(1, 0, 0)))
}
stepAll(arr, #arr, 0.25)
var p1 = arr[1]
p1.vx = 123.0
let p1Again = arr[1]
let p2 = arr[2]
print(p1.vx, p1Again.vx, p1Again.vy, p1Again.dmg, p1Again.speedSq(), p1Again.pos.x, p2.dmg, p2.active)
print(readDynamic(arr))
let popped = arr.removeLast()
print(#arr, popped.dmg)
arr.removeAll()
print(#arr)
""")
    run([tork, "check", p3_val_src], cwd=repo, env=env)
    vm_p3v = run([tork, "run", p3_val_src], cwd=repo, env=env)
    assert "copy-sem\t2\t5\t77\t66\t1887" in vm_p3v.stdout, f"VM struct value-copy failed:\n{vm_p3v.stdout}"
    p3_val_cdir = os.path.join(p3_dir, "val_c")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", p3_val_cdir, p3_val_src], cwd=repo, env=env)
    val_c = open(os.path.join(p3_val_cdir, "mod_000.c")).read()
    assert "_Static_assert(sizeof(tork_s_" in val_c, "expected _Static_assert for struct"
    assert "tka_packed_new(" in val_c and ("tka_packed_idx(" in val_c or "tka_packed_at(" in val_c), "expected packed array lowering"
    assert re.search(r"static void p\d+_fast\(.*tka_PackedArr \* pa_r0, double d_r1, double d_r2\)", val_c), \
        "stepAll, which tests a field and not an element, must have a direct form"
    p3_val_bin = os.path.join(p3_dir, "value_struct_bin")
    run([tork, "build", "--aot", "-O", "2", p3_val_src, "-o", p3_val_bin], cwd=repo, env=san_env)
    aot_p3v = run([p3_val_bin], cwd=repo, env=san_env)
    assert aot_p3v.stdout == vm_p3v.stdout, f"struct parity mismatch:\nVM:  {vm_p3v.stdout!r}\nAOT: {aot_p3v.stdout!r}"

    # Struct identity: types with the same field names keep their own defaults, a custom
    # init and `self` changes reach the caller, and literals fill packed arrays. The last
    # case has more structs than the 64 that specialization keeps flat.
    p3_ident = """\
struct Pos {
    var x: Double = 0.0
    var y: Double = 0.0
}
struct Scale {
    var x: Double = 1.0
    var y: Double = 1.0
}
class Point {
    var x: Double = 3.0
    var y: Double = 4.0
}
struct Size {
    var x: Double = 0.0
    var y: Double = 0.0
    init(_ a: Double) {
        self.x = a
        self.y = a * 2
    }
    mutating func grow() {
        self.x += 1
    }
}
func typed() -> Double {
    let s = Scale(x: 3.0)
    return s.x * 10 + s.y
}
func dynamic() -> Any {
    let s: Any = Scale()
    return s.x
}
func fill() {
    let v = Scale()
    var xs: [Scale] = [Scale(x: 2.0), v]
    xs.append(Scale(y: 3.0))
    print(#xs, xs[1].x, xs[1].y, xs[2].x, xs[3].y)
}
func boxed() {
    var s = Size(4)
    var d: Any = s
    s.grow()
    d.grow()
    d.grow()
    let p = Point()
    let q = Pos()
    print(s.x, s.y, d.x, p.x, p.y, q.x)
}
print(typed(), dynamic())
fill()
boxed()
"""
    many = "".join(
        f"struct S{i} {{\n    var x: Double = {i}.0\n    var y: Double = 1.0\n}}\n" for i in range(70))
    for i in (0, 63, 64, 69):
        many += (f"func f{i}(_ v: S{i}, _ xs: [S{i}]) -> S{i} {{\n    var w = v\n    w.x += xs[1].x\n    return w\n}}\n"
                 f"print(f{i}(S{i}(), [S{i}(x: 2.0)]).x, S{i}().x)\n")
    for name, code in (("struct_identity", p3_ident), ("struct_many", many)):
        id_src = os.path.join(p3_dir, name + ".tork")
        id_bin = os.path.join(p3_dir, name + "_bin")
        with open(id_src, "w") as fh:
            fh.write(code)
        vm_id = run([tork, "run", id_src], cwd=repo, env=env)
        run([tork, "build", "--aot", "-O", "2", id_src, "-o", id_bin], cwd=repo, env=san_env)
        aot_id = run([id_bin], cwd=repo, env=san_env)
        assert aot_id.stdout == vm_id.stdout, f"{name} mismatch:\nVM:  {vm_id.stdout!r}\nAOT: {aot_id.stdout!r}"

    # Negative struct validation tests + removed @value check (E1158).
    for idx, (bad_code, want_err) in enumerate([
        ("class Base {}\nstruct Sub: Base { var x: Double = 0.0 }\n", "E1130"),
        ("struct BadStr { var s: String = \"hi\" }\n", "E1175"),
        ("struct BadDeinit { var x: Double = 0.0\n deinit {} }\n", "E1125"),
        ("struct Cycle { var next: Cycle }\n", "E1175"),
    ]):
        bf = os.path.join(p3_dir, f"bad_value_{idx}.tork")
        with open(bf, "w") as fh:
            fh.write(bad_code)
        chk = run([tork, "check", bf], cwd=repo, env=env, check=False)
        assert chk.returncode != 0 and (want_err in (chk.stdout + chk.stderr) or "E1175" in (chk.stdout + chk.stderr)), \
            f"expected {want_err} for bad struct #{idx}, got: {chk.stdout + chk.stderr}"
    old_attr_f = os.path.join(p3_dir, "bad_old_value_attr.tork")
    with open(old_attr_f, "w") as fh:
        fh.write("@value class Legacy { var x: Double = 0.0 }\n")
    chk_old = run([tork, "check", old_attr_f], cwd=repo, env=env, check=False)
    assert chk_old.returncode != 0 and "E1158" in (chk_old.stdout + chk_old.stderr), \
        f"expected E1158 for removed @value attribute, got: {chk_old.stdout + chk_old.stderr}"

    # Boxed/dynamic struct value-copy test (copies of boxed structs).
    p3_box_src = os.path.join(p3_dir, "boxed_struct_copy.tork")
    with open(p3_box_src, "w") as fh:
        fh.write("""\
struct Pair {
    var a: Double = 0.0
    var b: Double = 0.0
}
struct Box {
    var p: Pair = Pair(a: 1.0, b: 2.0)
    var tag: Int = 1i
}
func inspectDyn(_ x: Any) -> String {
    return "\\(x.p.a):\\(x.tag)"
}
var b1 = Box(p: Pair(a: 10.0, b: 20.0), tag: 5i)
var b2 = b1
b2.p.a = 99.0
b2.tag = 42i
print(inspectDyn(b1), inspectDyn(b2))
""")
    vm_box = run([tork, "run", p3_box_src], cwd=repo, env=env)
    p3_box_bin = os.path.join(p3_dir, "boxed_struct_copy_bin")
    run([tork, "build", "--aot", "-O", "2", p3_box_src, "-o", p3_box_bin], cwd=repo, env=san_env)
    aot_box = run([p3_box_bin], cwd=repo, env=san_env)
    assert vm_box.stdout.strip() == "10:5\t99:42", f"unexpected boxed struct VM output: {vm_box.stdout!r}"
    assert aot_box.stdout == vm_box.stdout, f"boxed struct AOT mismatch:\nVM:  {vm_box.stdout!r}\nAOT: {aot_box.stdout!r}"
    print("  [PASS] struct value semantics (VM+AOT+boxed), packed arrays, Any escape, E1175 & E1158 checks", flush=True)

    # 10. @forbid(Alloc) static E1179 + dynamic 10,000-frame zero-GC onallocate proof.
    bad_alloc = os.path.join(p3_dir, "bad_alloc.tork")
    with open(bad_alloc, "w") as fh:
        fh.write('@forbid(Alloc)\nfunc leak(_ x: Double) -> String { return "val=\\(x)" }\n')
    chk_alloc = run([tork, "check", bad_alloc], cwd=repo, env=env, check=False)
    assert chk_alloc.returncode != 0 and "E1179" in (chk_alloc.stdout + chk_alloc.stderr), \
        f"expected E1179 for allocating @forbid(Alloc), got: {chk_alloc.stdout + chk_alloc.stderr}"

    noalloc_src = os.path.join(p3_dir, "zero_gc.tork")
    with open(noalloc_src, "w") as fh:
        fh.write("""\
struct Bullet {
    var x: Double = 0.0
    var y: Double = 0.0
    var vx: Double = 1.5
    var vy: Double = -0.25
}

@bounded
@forbid(Alloc)
func stepBullets(_ bs: [Bullet], _ n: Double, _ dt: Double) {
    for i in 1...n {
        bs[i].x += bs[i].vx * dt
        bs[i].y += bs[i].vy * dt
    }
}

let world: [Bullet] = []
for i in 1...2000 {
    world.append(Bullet(x: i * 1.0, y: 0.0, vx: 1.5, vy: -0.25))
}

@bounded
@forbid(Alloc)
public func tickFrame(_ dt: Double) {
    stepBullets(world, 2000.0, dt)
}

public func checksum() -> Double {
    return world[1].x + world[2000].x + world[1].y
}
""")
    run([tork, "check", noalloc_src], cwd=repo, env=env)
    noalloc_cdir = os.path.join(p3_dir, "noalloc_c")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", noalloc_cdir, noalloc_src], cwd=repo, env=env)
    noalloc_host = os.path.join(p3_dir, "noalloc_host.c")
    with open(noalloc_host, "w") as fh:
        fh.write("""\
#include <stdio.h>
#include <stdlib.h>
#include "tork.h"
#include "tork_lib.h"
#include "tork_aot.h"

extern int tork_aot_mod_0_load(tk_State *L, int env_idx);

static size_t g_alloc_bytes = 0;
static int g_armed = 0;

static void on_alloc(tk_State *L, void *ptr, size_t osize, size_t nsize, uint8_t tag, int line, int kind)
{
    (void)L; (void)ptr; (void)tag; (void)line; (void)kind;
    if (g_armed && nsize > osize)
        g_alloc_bytes += (nsize - osize);
}

int main(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    int frame;
    double sum;
    if (!L) return 1;
    tk_openlibs(L);
    tka_openrequire(L);
    tk_callbacks(L)->onallocate = on_alloc;
    tork_aot_mod_0_load(L, TK_GLOBALSINDEX);
    if (tk_pcall(L, 0, 1, TK_NOHANDLER) != TK_OK) {
        fprintf(stderr, "init failed: %s\\n", tk_tostring(L, -1));
        tk_close(L);
        return 1;
    }
    /* Exports table is at stack index 1. Warm up 1 frame, then arm zero-GC guard. */
    tk_getfield(L, 1, "tickFrame");
    tk_pushnumber(L, 0.016);
    if (tk_pcall(L, 1, 0, TK_NOHANDLER) != TK_OK) {
        fprintf(stderr, "warmup failed: %s\\n", tk_tostring(L, -1));
        tk_close(L);
        return 1;
    }
    tk_gc(L, TK_GC_COLLECT, 0);
    g_alloc_bytes = 0;
    g_armed = 1;
    for (frame = 0; frame < 10000; frame++) {
        tk_getfield(L, 1, "tickFrame");
        tk_pushnumber(L, 0.016);
        if (tk_pcall(L, 1, 0, TK_NOHANDLER) != TK_OK) {
            fprintf(stderr, "frame %d failed: %s\\n", frame, tk_tostring(L, -1));
            tk_close(L);
            return 1;
        }
    }
    g_armed = 0;
    tk_getfield(L, 1, "checksum");
    if (tk_pcall(L, 0, 1, TK_NOHANDLER) != TK_OK) {
        tk_close(L);
        return 1;
    }
    sum = tk_tonumber(L, -1);
    printf("alloc=%zu sum=%.3f\\n", g_alloc_bytes, sum);
    tk_close(L);
    return g_alloc_bytes == 0 ? 0 : 2;
}
""")
    noalloc_bin = os.path.join(p3_dir, "noalloc_host")
    run([
        "cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
        *san_flags,
        f"-I{noalloc_cdir}",
        f"-I{repo}/libtork/include",
        f"-I{repo}/libtork/src/vm",
        f"-I{repo}/libtork/src/bytecode",
        os.path.join(noalloc_cdir, "mod_000.c"),
        noalloc_host,
        os.path.join(repo, "build/make/aot/libtork_aot.a"),
        os.path.join(repo, "build/make/libtork/libtork.a"),
        "-lm", "-lpthread", "-o", noalloc_bin,
    ], cwd=repo, env=env)
    na_res = run([noalloc_bin], cwd=repo, env=env)
    assert "alloc=0 " in na_res.stdout, f"expected 0 bytes allocated over 10,000 frames, got: {na_res.stdout!r}"
    print(f"  [PASS] @forbid(Alloc) E1179 + 10,000-frame zero-GC proof ({na_res.stdout.strip()})", flush=True)

    # 11. SHA-256 content-addressed shard cache, incremental rebuild, flag invalidation & cache clean.
    c_pkg = os.path.join(p3_dir, "cache_pkg")
    c_cache = os.path.join(p3_dir, "aot_cache_test")
    if os.path.isdir(c_pkg):
        shutil.rmtree(c_pkg)
    if os.path.isdir(c_cache):
        shutil.rmtree(c_cache)
    os.makedirs(os.path.join(c_pkg, "Sources", "Core"), exist_ok=True)
    os.makedirs(os.path.join(c_pkg, "Sources", "App"), exist_ok=True)
    with open(os.path.join(c_pkg, "Package.tork"), "w") as fh:
        fh.write("""\
let package = Package(
    name: "CachePkg",
    products: [.executable(name: "app", targets: ["App"])],
    targets: [
        .library(name: "Core"),
        .executable(name: "App", dependencies: ["Core"]),
    ]
)
""")
    n_mods = 20
    for mi in range(n_mods):
        with open(os.path.join(c_pkg, "Sources", "Core", f"m{mi:02d}.tork"), "w") as fh:
            fh.write(f"@pure\npublic func f{mi:02d}(_ x: Double) -> Double {{ return x + {mi}.0 }}\n")
    app_lines = ["import Core", "var acc = 0.0"]
    for mi in range(n_mods):
        app_lines.append(f"acc += Core.f{mi:02d}(1.0)")
    app_lines.append("print(acc)")
    with open(os.path.join(c_pkg, "Sources", "App", "main.tork"), "w") as fh:
        fh.write("\n".join(app_lines) + "\n")

    cache_env = dict(env)
    cache_env["TORK_AOT_CACHE_DIR"] = c_cache
    c_out = os.path.join(c_pkg, "out")
    run([tork, "build", "--aot", "-O", "2", "-o", c_out], cwd=c_pkg, env=cache_env)
    r1 = run([os.path.join(c_out, "app")], cwd=c_pkg, env=cache_env)
    assert r1.stdout.strip() == "210", f"unexpected cache pkg output: {r1.stdout!r}"
    shards_dir = os.path.join(c_cache, "shards")
    objs_1 = {fn: os.path.getmtime(os.path.join(shards_dir, fn)) for fn in os.listdir(shards_dir) if fn.endswith(".o")}
    assert len(objs_1) == n_mods + 2, f"expected {n_mods + 2} cached shard objects, got {len(objs_1)}"

    # Second build: 100% cache hit (no new .o files, no mtime changes).
    run([tork, "build", "--aot", "-O", "2", "-o", c_out], cwd=c_pkg, env=cache_env)
    objs_2 = {fn: os.path.getmtime(os.path.join(shards_dir, fn)) for fn in os.listdir(shards_dir) if fn.endswith(".o")}
    assert objs_2 == objs_1, "expected 100% cache hit on identical rebuild"

    # Edit 1 module -> only 1 new shard .o compiled!
    with open(os.path.join(c_pkg, "Sources", "Core", "m07.tork"), "w") as fh:
        fh.write("@pure\npublic func f07(_ x: Double) -> Double { return x + 107.0 }\n")
    t_inc0 = time.monotonic()
    run([tork, "build", "--aot", "-O", "2", "-o", c_out], cwd=c_pkg, env=cache_env)
    t_inc = time.monotonic() - t_inc0
    objs_3 = {fn: os.path.getmtime(os.path.join(shards_dir, fn)) for fn in os.listdir(shards_dir) if fn.endswith(".o")}
    new_objs = set(objs_3.keys()) - set(objs_1.keys())
    assert len(new_objs) == 1, f"expected exactly 1 recompiled shard after 1-file edit, got {len(new_objs)}"
    r3 = run([os.path.join(c_out, "app")], cwd=c_pkg, env=cache_env)
    assert r3.stdout.strip() == "310", f"unexpected incremental output: {r3.stdout!r}"

    # Flag change invalidates cache keys.
    flag_env = dict(cache_env)
    flag_env["TORK_AOT_CFLAGS"] = "-DTORK_CACHE_SALT=1"
    run([tork, "build", "--aot", "-O", "2", "-o", c_out], cwd=c_pkg, env=flag_env)
    objs_4 = {fn for fn in os.listdir(shards_dir) if fn.endswith(".o")}
    assert len(objs_4) >= len(objs_3) + n_mods, "expected new cache keys after CFLAGS change"

    # tork cache clean removes cache directory.
    run([tork, "cache", "clean"], cwd=c_pkg, env=cache_env)
    assert not os.path.exists(c_cache), "expected tork cache clean to remove cache dir"
    print(f"  [PASS] SHA-256 shard cache (20 mods, 1-file rebuild {t_inc*1000:.0f} ms) + cache clean", flush=True)

    # 12. --kind lib + --emit-header strict C11 _Static_assert host consumer.
    hdr_dir = os.path.join(p3_dir, "header_lib")
    os.makedirs(hdr_dir, exist_ok=True)
    hdr_src = os.path.join(hdr_dir, "game_api.tork")
    with open(hdr_src, "w") as fh:
        fh.write("""\
public struct Vec2 {
    var x: Double = 0.0
    var y: Double = 0.0
}

public struct Bullet {
    var pos: Vec2 = Vec2(x: 0.0, y: 0.0)
    var vx: Double = 1.0
    var vy: Double = -0.5
    var dmg: Int = 10i
    var active: Bool = true
    var dir: Vector = Vector(0, 1, 0)
}

@pure
public func makeBullet(_ x: Double, _ y: Double, _ vx: Double, _ vy: Double, _ dmg: Int) -> Bullet {
    return Bullet(pos: Vec2(x: x, y: y), vx: vx, vy: vy, dmg: dmg, active: true, dir: Vector(1, 0, 0))
}

@pure
public func bulletScore(_ b: Bullet, _ dt: Double) -> Double {
    return (b.pos.x + b.vx * dt) + (b.pos.y + b.vy * dt) + b.dir.x * 10.0
}
""")
    hdr_h = os.path.join(hdr_dir, "game_api.h")
    hdr_a = os.path.join(hdr_dir, "libgame_api.a")
    run([tork, "build", "--aot", "-O", "2", "--kind", "lib", "--emit-header", hdr_h, hdr_src, "-o", hdr_a],
        cwd=repo, env=san_env)
    hdr_txt = open(hdr_h).read()
    assert "typedef struct tork_Vec2" in hdr_txt and "typedef struct tork_Bullet" in hdr_txt, \
        "expected public @value structs in generated header"
    assert "_Static_assert(sizeof(tork_Bullet)" in hdr_txt and "_Static_assert(offsetof(tork_Bullet," in hdr_txt, \
        "expected C11 _Static_assert checks in generated header"
    assert "tork_game_api_makeBullet(" in hdr_txt and "tork_game_api_bulletScore(" in hdr_txt, \
        "expected typed C entrypoints in generated header"

    c11_host = os.path.join(hdr_dir, "c11_consumer.c")
    c11_bin = os.path.join(hdr_dir, "c11_consumer")
    with open(c11_host, "w") as fh:
        fh.write("""\
#include <stdio.h>
#include "game_api.h"

int main(void)
{
    tork_Bullet b = tork_game_api_makeBullet(1.0, 2.0, 4.0, -2.0, 25);
    double score = tork_game_api_bulletScore(&b, 0.5);
    printf("%.2f %lld %d %.1f\\n", score, (long long)b.dmg, b.active, (double)b.dir.x);
    return 0;
}
""")
    run([
        "cc", "-std=c11", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
        *san_flags,
        f"-I{hdr_dir}",
        f"-I{repo}/libtork/include",
        c11_host,
        hdr_a,
        os.path.join(repo, "build/make/aot/libtork_aot.a"),
        os.path.join(repo, "build/make/libtork/libtork.a"),
        "-lm", "-lpthread", "-o", c11_bin,
    ], cwd=repo, env=env)
    c11_out = run([c11_bin], cwd=repo, env=env)
    assert c11_out.stdout.strip() == "14.00 25 1 1.0", f"unexpected C11 host output: {c11_out.stdout!r}"

    # 12b. A package library: a recursive function, a private struct inside a
    #      public one, and two files of the same name.
    two_dir = os.path.join(p3_dir, "two_modules")
    for path, src in TWO_MODULES.items():
        os.makedirs(os.path.dirname(os.path.join(two_dir, path)), exist_ok=True)
        with open(os.path.join(two_dir, path), "w") as fh:
            fh.write(src)
    run([tork, "build", "--aot", "--kind", "lib", "--emit-header", "two.h", "-o", "out"], cwd=two_dir, env=san_env)
    run(["cc", "-std=c11", "-Wall", "-Wextra", "-pedantic", "-Werror", *san_flags, "-I.", f"-I{repo}/libtork/include",
         "host.c", "out/libGame.a", os.path.join(repo, "build/make/aot/libtork_aot.a"),
         os.path.join(repo, "build/make/libtork/libtork.a"), "-lm", "-lpthread", "-o", "host"], cwd=two_dir, env=env)
    two_out = run([os.path.join(two_dir, "host")], cwd=two_dir, env=env).stdout.strip()
    assert two_out == "120 9 2 3", f"unexpected package library output: {two_out!r}"

    print(f"  [PASS] --kind lib + --emit-header C11 _Static_assert host ({c11_out.stdout.strip()})", flush=True)

    # 13. AOT --report=alloc remarks (loop heap allocs, struct-eligible hint, struct escape line, large struct loop copies) + CLI W1032.
    rep_dir = os.path.join(out_dir, "report_alloc")
    os.makedirs(rep_dir, exist_ok=True)
    rep_src = os.path.join(rep_dir, "alloc_cases.tork")
    with open(rep_src, "w") as fh:
        fh.write("""\
struct Small {
    var x: Double = 0.0
    var y: Double = 0.0
}

struct BigMat {
    var m0: Double = 0.0
    var m1: Double = 0.0
    var m2: Double = 0.0
    var m3: Double = 0.0
    var m4: Double = 0.0
    var m5: Double = 0.0
    var m6: Double = 0.0
    var m7: Double = 0.0
    var m8: Double = 0.0
}

struct Esc {
    var v: Double = 1.0
}

class Enemy {
    var hp: Double = 10.0
    var speed: Double = 2.0
}

func useBig(_ m: BigMat) -> Double {
    return m.m0 + m.m8
}

func takeAny(_ x: Any) -> Double {
    return x.v
}

func cleanLoop(_ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        let p = Small(x: i, y: i * 2.0)
        s = s + p.x + p.y
    }
    return s
}

func noisyLoop(_ n: Double) -> Double {
    var total = 0.0
    var bm = BigMat()
    for i in 1...n {
        let e = Enemy()
        let arr = [1.0, i]
        let txt = "a" .. "b"
        var copy = bm
        copy.m0 = i
        total = total + e.hp + arr[1] + #txt + useBig(copy)
    }
    return total
}

func escapeBox() -> Double {
    let e = Esc(v: 9.0)
    return takeAny(e)
}

print(cleanLoop(3.0), noisyLoop(2.0), escapeBox())
""")
    rep_cdir = os.path.join(rep_dir, "c_out")
    rep_r = run([tork, "build", "--aot", "--report=alloc", "--emit-c", rep_cdir, rep_src], cwd=repo, env=env)
    rep_err = rep_r.stderr
    assert "heap allocation of class 'Enemy' inside loop in 'noisyLoop'" in rep_err, rep_err
    assert "all fields are scalar; consider 'struct'" in rep_err, rep_err
    assert "heap table/array allocation inside loop in 'noisyLoop'" in rep_err, rep_err
    assert "string allocation inside loop in 'noisyLoop'" in rep_err, rep_err
    assert "large struct 'BigMat' (72 B) copied by value inside loop in 'noisyLoop'" in rep_err, rep_err
    assert "large struct 'BigMat' (72 B) passed by value inside loop in 'noisyLoop'" in rep_err, rep_err
    assert "struct 'Esc' boxed on heap in 'escapeBox'" in rep_err, rep_err
    assert "cleanLoop" not in rep_err, rep_err
    assert "alloc summary:" in rep_err, rep_err

    # Clean zero-alloc file reports 0/0/0 in summary.
    clean_src = os.path.join(rep_dir, "clean_only.tork")
    with open(clean_src, "w") as fh:
        fh.write("""\
struct Pt {
    var x: Double = 0.0
    var y: Double = 0.0
}
func sumPts(_ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        let p = Pt(x: i, y: i)
        s = s + p.x + p.y
    }
    return s
}
print(sumPts(4.0))
""")
    clean_r = run([tork, "build", "--aot", "--report=alloc", "--emit-c", os.path.join(rep_dir, "c_clean"), clean_src],
                  cwd=repo, env=env)
    assert "alloc summary: 0 loop heap allocation(s), 0 boxed struct(s), 0 large struct copy(s) in loops" in clean_r.stderr, \
        clean_r.stderr

    # CLI tork lint: AllocInLoop is off by default, warns when enabled in .torkrc.
    if os.path.exists(os.path.join(rep_dir, ".torkrc")):
        os.remove(os.path.join(rep_dir, ".torkrc"))  # from an earlier run
    lint_off = run([tork, "lint", rep_src], cwd=rep_dir, env=env, check=False)
    assert "W1032" not in lint_off.stdout, lint_off.stdout
    with open(os.path.join(rep_dir, ".torkrc"), "w") as fh:
        fh.write('{"lint": {"AllocInLoop": "warning"}}\n')
    lint_on = run([tork, "lint", rep_src], cwd=rep_dir, env=env, check=False)
    assert "W1032" in lint_on.stdout and "constructing class 'Enemy'" in lint_on.stdout and "consider 'struct'" in lint_on.stdout, \
        lint_on.stdout
    print("  [PASS] --report=alloc (loop allocs, struct-eligible hint, escape line, >64B copies) + W1032 AllocInLoop", flush=True)

    # 13b. Scalar packed arrays, loop hoisting/BCE, call-site param propagation,
    #      integer modulo narrowing, and bounded integer recursive fast path.
    opt_dir = os.path.join(out_dir, "scalar_loop_opt")
    os.makedirs(opt_dir, exist_ok=True)
    opt_src = os.path.join(opt_dir, "scalar_opt.tork")
    with open(opt_src, "w") as fh:
        fh.write("""\
func sumPacked(_ x: Any, _ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        s = s + x[i]
    }
    return s
}

func sumAny(_ x: Any, _ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        s = s + x[i]
    }
    return s
}

func sumBreak(_ x: [Double], _ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        if i > #x { break }
        s = s + x[i]
    }
    return s
}

func fib(_ n: Double) -> Double {
    if n < 2 { return n }
    return fib(n - 1) + fib(n - 2)
}

func testPacked(_ n: Double) -> Double {
    let a = Array(repeating: 1.5, count: n)
    var s1 = sumPacked(a, n)
    var s0 = sumPacked(a, 0)
    return s1 + s0
}

func testLocal1() -> Double {
    var loc1 = [:]
    for i in 1...5 { loc1[#loc1 + 1] = i * 2 }
    var ls = 0.0
    for v in loc1 { ls = ls + v }
    for (k, v) in loc1 { ls = ls + k + v % 3 }
    return ls
}

func testLocal0() -> Double {
    var loc0 = [:]
    for i in 0...4 { loc0[i] = i + 10 }
    return loc0[0] + loc0[4]
}

var s1 = testPacked(6)
// Dynamic fallback on non-packed table must still work via boxed fallback:
var dyn = [10, 20, 30]
var sdyn = sumAny(dyn, 3)
// Break-before-OOB loop must NOT fail preheader BCE:
let b: [Double] = []
b.append(2.0)
b.append(3.0)
var sb = sumBreak(b, 10)
var ls = testLocal1()
var zsum = testLocal0()

func testMod() -> Double {
    var ms = 0.0
    for i in 1...10 { ms = ms + i % 7 }
    return ms
}

// Modulo narrowing + negative & fractional modulo parity:
var ms = testMod()
var mneg = (-1) % 7
var mfrac = 1.5 % 7

// Recursion + fractional/negative arguments:
var f10 = fib(10)
var ffrac = fib(3.5)
var fneg = fib(-2)

// Recursive results beyond 2^53 and 2^63 stay Doubles:
func pow2(_ n: Double) -> Double {
    if n < 1 { return 1 }
    let a = pow2(n - 1)
    return a + a
}
func pow3(_ n: Double) -> Double {
    if n < 1 { return 1 }
    let a = pow3(n - 1)
    return a + a + a
}
print(pow2(52), pow2(63), pow2(75), pow3(40), pow3(75))

print(s1, sdyn, sb, ls, zsum, ms, mneg, mfrac, f10, ffrac, fneg)
""")
    vm_opt = run([tork, "run", opt_src], cwd=repo, env=env)
    opt_cdir = os.path.join(opt_dir, "c_out")
    opt_bin = os.path.join(opt_dir, "scalar_opt_bin")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", opt_cdir, opt_src], cwd=repo, env=env)
    with open(os.path.join(opt_cdir, "mod_000.c")) as fh:
        opt_c = fh.read()
    assert "tka_packed_new_filled_d" in opt_c, "expected packed Array(repeating:count:) lowering"
    assert "_il_" in opt_c and "% 7LL" in opt_c, "expected int64 loop counter & modulo narrowing"
    run([tork, "build", "--aot", "-O", "2", opt_src, "-o", opt_bin], cwd=repo, env=san_env)
    aot_opt = run([opt_bin], cwd=repo, env=san_env)
    assert aot_opt.stdout == vm_opt.stdout, f"scalar/loop opt mismatch:\nVM:  {vm_opt.stdout!r}\nAOT: {aot_opt.stdout!r}"

    # Verify OOB error still fires cleanly on preheader-BCE loop.
    oob_src = os.path.join(opt_dir, "bce_oob.tork")
    with open(oob_src, "w") as fh:
        fh.write("""\
let a = Array(repeating: 1.0, count: 3)
var s = 0.0
for i in 1...5 { s = s + a[i] }
print(s)
""")
    oob_bin = os.path.join(opt_dir, "bce_oob_bin")
    run([tork, "build", "--aot", "-O", "2", oob_src, "-o", oob_bin], cwd=repo, env=san_env)
    oob_r = run([oob_bin], cwd=repo, env=san_env, check=False)
    assert oob_r.returncode != 0 and "out of bounds" in (oob_r.stdout + oob_r.stderr), \
        f"expected out-of-bounds error on BCE OOB loop, got rc={oob_r.returncode}: {oob_r.stdout + oob_r.stderr}"
    # Recursion on whole numbers is tried with integers: the same answers past
    # 2^53, for fractions and for a zero with a sign.
    rec_dir = os.path.join(out_dir, "int_recursion")
    os.makedirs(rec_dir, exist_ok=True)
    rec_src = os.path.join(rec_dir, "rec.tork")
    with open(rec_src, "w") as fh:
        fh.write("""\
func fib(_ n: Double) -> Double {
    if n < 2 { return n }
    return fib(n - 1) + fib(n - 2)
}
func twice0(_ n: Double) -> Double {
    if n == 0 { return 1.0 }
    return twice0(n - 1) * 2
}
func twice(_ n: Double) -> Double {
    if n == 0 { return 1.0 }
    return twice(n - 1) + twice0(n - 1)
}
func fact(_ n: Double) -> Double {
    if n <= 1 { return 1.0 }
    return n * fact(n - 1)
}
func ack(_ m: Double, _ n: Double) -> Double {
    if m == 0 { return n + 1 }
    if n == 0 { return ack(m - 1, 1.0) }
    return ack(m - 1, ack(m, n - 1))
}
func tak(_ x: Double, _ y: Double, _ z: Double) -> Double {
    if y >= x { return z }
    return tak(tak(x - 1, y, z), tak(y - 1, z, x), tak(z - 1, x, y))
}
func zero(_ n: Double, _ k: Double) -> Double {
    if n == 0 { return k * 0 }
    return zero(n - 1, k)
}
func same(_ n: Double, _ k: Double) -> Double {
    if n == 0 { return k }
    return same(n - 1, k)
}
func diff(_ n: Double) -> Double {
    if n == 0 { return 9007199254740991.0 }
    return diff(n - 1) + 1 - diff(0.0) + n
}
func down(_ n: Double) -> Double {
    if n == 0 { return 0.0 }
    return down(n - 1) + 1.0
}
func run() {
    print(fib(0.0), 1 / fib(-0.0), fib(2.5), fib(20.0), fib(30.25))
    print(twice0(10.0), twice0(52.0), twice0(53.0), twice0(54.0), twice0(64.0), twice0(100.0))
    print(twice(10.0) - 1, twice(52.0) + 1, twice(53.0), twice(54.0) - 1, twice(64.0))
    print(fact(5.0), fact(18.0), fact(19.0), fact(25.0), fact(170.0), fact(171.0))
    print(ack(2.0, 9.0), tak(18.0, 12.0, 6.0))
    print(1 / zero(3.0, -5.0), 1 / zero(3.0, 5.0), 1 / same(2.0, -0.0), same(3.0, 9007199254740992.0), same(3.0, 9007199254740994.0))
    print(diff(0.0), diff(1.0), diff(2.0), diff(3.0), diff(4.0), down(9000.0), same(2.0, 1.0 / 0.0))
}
run()
""")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", rec_dir, rec_src], cwd=repo, env=env)
    assert "p0_int(" in open(os.path.join(rec_dir, "mod_000.c")).read()
    run([tork, "build", "--aot", "-O", "2", rec_src, "-o", os.path.join(rec_dir, "rec")], cwd=repo, env=san_env)
    rec_vm, rec_aot = (run(c, cwd=repo, env=san_env).stdout for c in ([tork, "run", rec_src], [os.path.join(rec_dir, "rec")]))
    assert rec_vm == rec_aot, (rec_vm, rec_aot)

    # A packed array is contiguous: a store far past its end, or at a key no
    # array has, is an error; one a little further fills the gap with zeros.
    far_src = os.path.join(out_dir, "far_index.tork")
    with open(far_src, "w") as fh:
        fh.write("""\
struct P { var x: Double = 1.0 }
func far(_ k: Double) -> Double {
    var xs: [P] = []
    xs.append(P())
    xs[k] = P(x: 7.0)
    return #xs
}
func num() -> Double {
    var xs: [Double] = []
    xs.append(1.0)
    xs[4294967297] = 1.0
    return xs[1]
}
for k in [1.0, 2.0, 1000.0, 4294967297.0, 1e300, 0.0, 2.5] { print(select(2, pcall(far, k))) }
print(pcall(num))
""")
    far_bin = os.path.join(out_dir, "far_index")
    run([tork, "build", "--aot", "-O", "2", "far_index.tork", "-o", far_bin], cwd=out_dir, env=san_env)
    far_out = run([far_bin], cwd=repo, env=san_env).stdout.splitlines()
    assert far_out[:3] == ["1", "2", "1000"], far_out
    # Messages have the position the VM gives, in functions without a frame too.
    assert all(re.match(r"far_index\.tork:\d+: ", x.split("\t")[-1]) for x in far_out[3:]), far_out
    assert "far_index.tork:5: " in far_out[3] and "far_index.tork:11: " in far_out[-1], far_out
    for line, want in zip(far_out[3:], ["4294967297 out of bounds", "not a whole number in range", "index 0 out of bounds",
                                        "index 2.5 is not a whole number", "4294967297 out of bounds"]):
        assert want in line, (want, far_out)
    print("  [PASS] scalar packed arrays, BCE (empty/break/OOB), param propagation, int modulo & recursion", flush=True)

    # 13b. Tier 3 optimizations: flat closed classes, synthesized record arrays + upvalues,
    #      and GC-safe recursive tk_Value fast-ABI (plus sound fallbacks).
    t3_dir = os.path.join(out_dir, "tier3_opt")
    os.makedirs(t3_dir, exist_ok=True)

    # (a) Closed flat class hierarchy + super.init + alias mutation + escape/identity/monkey-patch fallbacks.
    t3_cls_src = os.path.join(t3_dir, "flat_classes.tork")
    with open(t3_cls_src, "w") as fh:
        fh.write("""\
class Vec {
    var x = 0.0
    var y = 0.0
    func add(_ o: Vec) -> Vec { Vec(x: x + o.x, y: y + o.y) }
    func dot(_ o: Vec) -> Double { x * o.x + y * o.y }
}

class Shape {
    var pos: Vec
    var hits = 0.0
    init(x: Double, y: Double) { pos = Vec(x: x, y: y) }
    func hit(_ n: Double) { hits += n }
    func area() -> Double { 0 }
}

class Circle: Shape {
    var r: Double
    init(x: Double, y: Double, r: Double) {
        super.init(x: x, y: y)
        self.r = r
    }
    override func area() -> Double { 3 * r * r }
}

let origin = Vec(x: 1, y: 2)
var total = 0.0
for i in 1...1000 {
    let c = Circle(x: i % 7, y: i % 5, r: i % 3)
    c.hit(2)
    c.hit(i % 4)
    let p = c.pos.add(origin)
    total += c.area() + c.hits + p.dot(origin)
}

// Local reference alias mutation must mutate original instance in place.
let a = Vec(x: 3, y: 4)
let b = a
b.x = 10
let alias_ok = a.x + a.y

// Escaping class (identity compare + loop-carried reference) must soundly fall back to boxed tables.
class Box {
    var v = 0.0
    init(_ v: Double) { self.v = v }
}
var prev = Box(0)
var box_sum = 0.0
for i in 1...5 {
    let cur = Box(i)
    box_sum += prev.v
    if cur == cur { box_sum += 1 }
    prev = cur
}
box_sum += prev.v

print(total, alias_ok, box_sum)
""")
    vm_cls = run([tork, "run", t3_cls_src], cwd=repo, env=env)
    t3_cls_cdir = os.path.join(t3_dir, "cls_c")
    t3_cls_bin = os.path.join(t3_dir, "flat_classes_bin")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", t3_cls_cdir, t3_cls_src], cwd=repo, env=env)
    with open(os.path.join(t3_cls_cdir, "mod_000.c")) as fh:
        cls_c = fh.read()
    assert "static inline void p5_fast(" in cls_c or "static inline double p6_fast(" in cls_c, \
        "expected flat closed class methods to specialize as static inline pN_fast"
    run([tork, "build", "--aot", "-O", "2", t3_cls_src, "-o", t3_cls_bin], cwd=repo, env=san_env)
    aot_cls = run([t3_cls_bin], cwd=repo, env=san_env)
    assert aot_cls.stdout == vm_cls.stdout, f"flat class mismatch:\nVM:  {vm_cls.stdout!r}\nAOT: {aot_cls.stdout!r}"

    # (b) Synthesized homogeneous record array + fast packed-array upvalues + heterogeneous fallback.
    t3_rec_src = os.path.join(t3_dir, "synth_records.tork")
    with open(t3_rec_src, "w") as fh:
        fh.write("""\
import Math
let scale = 2 * Math.pi
var pts = [
    [x: 1.0, y: 2.0, m: scale],
    [x: 3.0, y: 4.0, m: 0.5 * scale],
    [x: 5.0, y: 6.0, m: 0.25 * scale],
]
func step(_ n: Double, _ dt: Double) {
    for i in 1...n {
        let p = pts[i]
        p.x = p.x + dt * p.m
        p.y = p.y - dt * p.m
    }
}
func checksum(_ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        let p = pts[i]
        s += p.x + p.y + p.m
    }
    return s
}
let n = #pts
for _ in 1...100 { step(n, 0.01) }

// Heterogeneous record array must soundly stay boxed tables.
var mixed = [
    [a: 1, b: "one"],
    [a: 2, b: "two"],
]
print(String(format: "%.6f", checksum(n)), mixed[1].a, mixed[2].b)
""")
    vm_rec = run([tork, "run", t3_rec_src], cwd=repo, env=env)
    t3_rec_cdir = os.path.join(t3_dir, "rec_c")
    t3_rec_bin = os.path.join(t3_dir, "synth_records_bin")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", t3_rec_cdir, t3_rec_src], cwd=repo, env=env)
    with open(os.path.join(t3_rec_cdir, "mod_000.c")) as fh:
        rec_c = fh.read()
    assert "tka_PackedArr *uv_pa_0" in rec_c and "_pd_" in rec_c, \
        "expected synthesized record-array packed upvalue and hoisted loop pointer"
    run([tork, "build", "--aot", "-O", "2", t3_rec_src, "-o", t3_rec_bin], cwd=repo, env=san_env)
    aot_rec = run([t3_rec_bin], cwd=repo, env=san_env)
    assert aot_rec.stdout == vm_rec.stdout, f"synth record mismatch:\nVM:  {vm_rec.stdout!r}\nAOT: {aot_rec.stdout!r}"

    # (c) GC-safe recursive Table/Any fast-ABI + __index metamethod fallback.
    t3_bt_src = os.path.join(t3_dir, "rec_tkval.tork")
    with open(t3_bt_src, "w") as fh:
        fh.write("""\
func makeTree(_ depth: Double) {
    if depth == 0 {
        return [:]
    }
    let d = depth - 1
    return [makeTree(d), makeTree(d)]
}
func countTree(_ tree: Any) -> Double {
    if tree[1] {
        return 1 + countTree(tree[1]) + countTree(tree[2])
    }
    return 1
}
var acc = 0.0
for d in 1...10 {
    acc += countTree(makeTree(d))
}
// Custom __index metamethod table must still work via tka_val_tgetn_slow!
let leaf = [:]
let mt = [__index: { (_t, k) in
    if k == 1 || k == 2 { return leaf }
    return nil
}]
let proxy = [:]
setMetatable(proxy, mt)
acc += countTree(proxy)
print(acc)
""")
    vm_bt = run([tork, "run", t3_bt_src], cwd=repo, env=env)
    t3_bt_cdir = os.path.join(t3_dir, "bt_c")
    t3_bt_bin = os.path.join(t3_dir, "rec_tkval_bin")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", t3_bt_cdir, t3_bt_src], cwd=repo, env=env)
    with open(os.path.join(t3_bt_cdir, "mod_000.c")) as fh:
        bt_c = fh.read()
    assert "static tk_Value p0_fast(" in bt_c and "static double p1_fast(" in bt_c and "tka_val_tgetn" in bt_c, \
        "expected recursive tk_Value fast-ABI for makeTree and countTree"
    run([tork, "build", "--aot", "-O", "2", t3_bt_src, "-o", t3_bt_bin], cwd=repo, env=san_env)
    aot_bt = run([t3_bt_bin], cwd=repo, env=san_env)
    assert aot_bt.stdout == vm_bt.stdout, f"rec tk_Value mismatch:\nVM:  {vm_bt.stdout!r}\nAOT: {aot_bt.stdout!r}"
    print("  [PASS] Tier 3: flat classes + aliasing/escape, synth record arrays + upvalues, GC-safe tk_Value fast-ABI", flush=True)

    # 13c. Tier 4: boxed loops/accumulators/modk, packed sort + synth record sort(by:),
    #      packed string arrays + String(format:) + StrBuf, and NumMap/StrMap + GC safety.
    t4_dir = os.path.join(out_dir, "tier4_tests")
    os.makedirs(t4_dir, exist_ok=True)

    # (a) Boxed loops, guarded int64 accumulators (exact + fallback), exact power-of-2 mod,
    #     direct append, and scan_local_packed_arrays soundness (records without sort, fractional keys).
    t4_loop_src = os.path.join(t4_dir, "loops_array.tork")
    with open(t4_loop_src, "w") as fh:
        fh.write("""\
// Exact 53-bit guarded int64 accumulator loop (plus fractional & >2^52 fallback)
func runAcc(_ start: Double, _ n: Double) -> Double {
    var acc = start
    for i in 1...n {
        acc = acc + (i % 7) * 3 - 1
    }
    return acc
}
let acc = runAcc(0.0, 10000.0)
let frac = runAcc(0.25, 100.0)
let big = runAcc(4503599627370490.0, 20.0)

// Exact power-of-2 modulo including negative operands (floored remainder semantics)
var msum = 0
for i in 1...100 {
    msum = msum + (i % 64) + ((i - 50) % 16) + ((-i) % 8)
}

// Direct sequential append `arr[#arr + 1] = v`
func testAppend() -> Double {
    var arr = [:]
    for i in 1...500 {
        arr[#arr + 1] = i * 2
    }
    var asum = 0.0
    for i in 1...#arr {
        asum = asum + arr[i]
    }
    return asum + #arr
}
let ap = testAppend()

// Soundness: table-of-records without .sort() must NOT be misclassified as [Double]
var recs = [:]
for i in 1...5 {
    recs[i] = [key: i * 10, id: i]
}
// Soundness: fractional keys must NOT be misclassified as [Double]
var frac_map = [:]
for i in 1...5 {
    frac_map[i * 7.5] = i
}
print(acc, frac, big, msum, ap, recs[3].key, recs[5].id, frac_map[22.5])
""")
    vm_t4a = run([tork, "run", t4_loop_src], cwd=repo, env=env)
    t4_loop_cdir = os.path.join(t4_dir, "loop_c")
    t4_loop_bin = os.path.join(t4_dir, "loops_array_bin")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", t4_loop_cdir, t4_loop_src], cwd=repo, env=env)
    with open(os.path.join(t4_loop_cdir, "mod_000.c")) as fh:
        t4a_c = fh.read()
    assert "tka_packed_append_d" in t4a_c and "_ia_" in t4a_c, \
        "expected direct packed append and guarded int64 accumulator in Tier 4 loops_array"
    run([tork, "build", "--aot", "-O", "2", t4_loop_src, "-o", t4_loop_bin], cwd=repo, env=san_env)
    aot_t4a = run([t4_loop_bin], cwd=repo, env=san_env)
    assert aot_t4a.stdout == vm_t4a.stdout, f"Tier 4a mismatch:\nVM:  {vm_t4a.stdout!r}\nAOT: {aot_t4a.stdout!r}"

    # (b) Packed numeric .sort(), synthesized record TSET + direct C .sort(by:),
    #     NaN / invalid comparator error parity, and side-effecting comparator fallback.
    t4_sort_src = os.path.join(t4_dir, "sort_synth.tork")
    with open(t4_sort_src, "w") as fh:
        fh.write("""\
func testNumSort() {
    var nums = [:]
    var x = 42
    for i in 1...200 {
        x = (x * 1103515245 + 12345) % 2147483648
        nums[i] = x
    }
    nums.sort()
    var ok_num = true
    for i in 2...#nums {
        if nums[i] < nums[i - 1] { ok_num = false }
    }
    return ok_num, nums[1], nums[200]
}

// NaN in packed numeric sort must throw the same error as VM
let nan_ok = pcall {
    var bad_nums = [:]
    for i in 1...3 { bad_nums[i] = i }
    bad_nums[2] = 0.0 / 0.0
    bad_nums.sort()
}

// Synthesized record array via TSET + pure comparator sort(by:)
func testRecSort() {
    var recs = [:]
    var s = 7
    for i in 1...150 {
        s = (s * 1103515245 + 12345) % 2147483648
        recs[i] = [key: s % 1000, id: i]
    }
    recs.sort(by: { (a, b) in a.key < b.key || (a.key == b.key && a.id < b.id) })
    var ok_rec = true
    for i in 2...#recs {
        let p = recs[i - 1]
        let c = recs[i]
        if p.key > c.key || (p.key == c.key && p.id > c.id) { ok_rec = false }
    }
    return ok_rec, recs[1].key, recs[150].key
}

// Invalid non-strict comparator (`<=`) on packed record sort must error on both VM and AOT
let inv_ok = pcall {
    var bad_recs = [:]
    for i in 1...40 {
        bad_recs[i] = [key: 1, id: i]
    }
    bad_recs.sort(by: { (a, b) in a.key <= b.key })
}

// Side-effecting comparator must fall back soundly and execute every comparison
func testSideSort() {
    var calls = 0
    var side_recs = [:]
    for i in 1...20 {
        side_recs[i] = [key: 21 - i, id: i]
    }
    side_recs.sort(by: { (a, b) in calls = calls + 1; return a.key < b.key })
    return side_recs[1].key, side_recs[20].key, calls > 0
}

let (ok_num, n1, n200) = testNumSort()
let (ok_rec, r1, r150) = testRecSort()
let (s1, s20, sc) = testSideSort()
print(ok_num, n1, n200, nan_ok, ok_rec, r1, r150, inv_ok, s1, s20, sc)
""")
    vm_t4b = run([tork, "run", t4_sort_src], cwd=repo, env=env)
    t4_sort_cdir = os.path.join(t4_dir, "sort_c")
    t4_sort_bin = os.path.join(t4_dir, "sort_synth_bin")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", t4_sort_cdir, t4_sort_src], cwd=repo, env=env)
    with open(os.path.join(t4_sort_cdir, "mod_000.c")) as fh:
        t4b_c = fh.read()
    assert "tka_packed_sort_d" in t4b_c and "tka_sort_s" in t4b_c, \
        "expected packed numeric sort and specialized record sort in Tier 4 sort_synth"
    run([tork, "build", "--aot", "-O", "2", t4_sort_src, "-o", t4_sort_bin], cwd=repo, env=san_env)
    aot_t4b = run([t4_sort_bin], cwd=repo, env=san_env)
    assert aot_t4b.stdout == vm_t4b.stdout, f"Tier 4b mismatch:\nVM:  {vm_t4b.stdout!r}\nAOT: {aot_t4b.stdout!r}"

    # (c) Packed string arrays (.sort(), .joined(), embedded NULs), compile-time literal
    #     String(format:) edge cases (-0.0, .xx5 ties, Inf/NaN, %%, fallback), and StrBuf >4KB + __concat.
    t4_str_src = os.path.join(t4_dir, "strings_fmt_sb.tork")
    with open(t4_str_src, "w") as fh:
        fh.write("""\
func testStrArr() {
    var parts = [:]
    for i in 1...120 {
        parts[i] = String(format: "item-%d:%.2f%%", 121 - i, (i - 60.5) * 0.5)
    }
    parts.sort()
    let j = parts.joined(",")

    var nuls = [:]
    let raw = ["abc\\0z", "abc\\0a", "abc", "abcdefgh\\0b", "abcdefgh\\0a"]
    for i in 1...5 {
        nuls[i] = "" .. raw[i]
    }
    nuls.sort()
    return #j, parts[1], parts[120], #nuls[1], #nuls[2], nuls[3] == "abc\\0z", nuls[4] == "abcdefgh\\0a"
}

func testFmtAndBuf() {
    let f_neg0 = String(format: "%.2f", -0.0)
    let f_tie1 = String(format: "%.2f", 1.005)
    let f_tie2 = String(format: "%.2f", 2.675)
    let f_tie3 = String(format: "%.0f", 2.5)
    let f_tie4 = String(format: "%.0f", 3.5)
    let f_inf = String(format: "%.2f", 1.0 / 0.0)
    let f_ninf = String(format: "%.2f", -1.0 / 0.0)
    let f_nan = String(format: "%.2f", 0.0 / 0.0)
    let f_bad = pcall { return String(format: "%d", "nope") }

    // Loop StrBuf exceeding 4KB inline buffer
    var sb = ""
    for i in 1...400 {
        sb = sb .. String(bytes: 65 + (i % 26)) .. "0123456789ab"
    }

    // __concat metamethod fallback in loop must remain sound
    let box = setMetatable([v: "x"], [__concat: { (a, b) in return a.v .. ":" .. b }])
    var cval: Any = box
    for i in 1...3 {
        cval = cval .. i
    }

    // String.bytes out-of-range fallback must still error cleanly
    let bad_byte = pcall {
        var z = ""
        for i in 1...3 {
            z = z .. String(bytes: 300)
        }
        return z
    }
    return f_neg0, f_tie1, f_tie2, f_tie3, f_tie4, f_inf, f_ninf, f_nan, f_bad, #sb, cval, bad_byte
}

let (jlen, p1, p120, nl1, nl2, n3, n4) = testStrArr()
let (f0, ft1, ft2, ft3, ft4, finf, fninf, fnan, fbad, sblen, cval, bbyte) = testFmtAndBuf()
print(jlen, p1, p120, nl1, nl2, n3, n4, f0, ft1, ft2, ft3, ft4, finf, fninf, fnan, fbad, sblen, cval, bbyte)
""")
    vm_t4c = run([tork, "run", t4_str_src], cwd=repo, env=env)
    t4_str_cdir = os.path.join(t4_dir, "str_c")
    t4_str_bin = os.path.join(t4_dir, "strings_fmt_sb_bin")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", t4_str_cdir, t4_str_src], cwd=repo, env=env)
    with open(os.path.join(t4_str_cdir, "mod_000.c")) as fh:
        t4c_c = fh.read()
    assert "tka_strarr_sort" in t4c_c and "tka_strarr_joined" in t4c_c and "tka_strbuf_init" in t4c_c, \
        "expected packed string array sort/joined and loop StrBuf in Tier 4 strings_fmt_sb"
    run([tork, "build", "--aot", "-O", "2", t4_str_src, "-o", t4_str_bin], cwd=repo, env=san_env)
    aot_t4c = run([t4_str_bin], cwd=repo, env=san_env)
    assert aot_t4c.stdout == vm_t4c.stdout, f"Tier 4c mismatch:\nVM:  {vm_t4c.stdout!r}\nAOT: {aot_t4c.stdout!r}"

    # (d) Specialized non-escaping NumMap & StrMap: string/fractional keys, nil misses,
    #     -0.0/+0.0 identity, NaN & nil key errors, deletion during GFOR, and GC stress.
    t4_map_src = os.path.join(t4_dir, "maps_gc.tork")
    with open(t4_map_src, "w") as fh:
        fh.write("""\
func testMaps() {
    let n = 4000
    let keys: [String?] = Array(repeating: nil, count: n)
    for i in 1...n {
        keys[i] = "k_" .. i
    }
    var sm = [:]
    for i in 1...n {
        sm[keys[i]] = i
    }
    // Force multiple GC cycles while keys exist only in sm (after clearing keys table)
    for i in 1...n {
        keys[i] = nil
    }
    for i in 1...8000 {
        let _ = "gc_churn_string_payload_" .. i .. "_extra"
    }

    var ssum = 0
    var del_cnt = 0
    for (k, v) in sm {
        ssum = ssum + v
        if v % 4 == 0 {
            sm[k] = nil
            del_cnt = del_cnt + 1
        }
    }
    for i in 1...4000 {
        let _ = "gc_churn_after_del_" .. i
    }
    var rem_cnt = 0
    var rem_sum = 0
    for (k, v) in sm {
        rem_cnt = rem_cnt + 1
        rem_sum = rem_sum + v
    }
    let sm_miss = (sm["does_not_exist"] == nil)

    // NumMap: fractional keys, -0.0 == +0.0, nil miss, deletion during GFOR
    var nm = [:]
    for i in 1...1000 {
        nm[i * 7.5] = i
    }
    nm[-0.0] = 99
    let zero_val = nm[0.0]
    let nm_miss = (nm[123456.25] == nil)
    var nsum = 0
    for (k, v) in nm {
        if v % 5 == 0 {
            nm[k] = nil
        } else {
            nsum = nsum + v
        }
    }
    return ssum, del_cnt, rem_cnt, rem_sum, sm_miss, zero_val, nm_miss, nsum
}

let sm_nil_err = pcall {
    var m = [:]
    let k: [String?] = Array(repeating: nil, count: 2)
    k[1] = "ok"
    m[k[1]] = 1
    m[k[2]] = 2
}
let nm_nan_err = pcall {
    var h = [:]
    h[1.5] = 1
    h[0.0 / 0.0] = 2
}
let (ssum, del_cnt, rem_cnt, rem_sum, sm_miss, zero_val, nm_miss, nsum) = testMaps()
print(ssum, del_cnt, rem_cnt, rem_sum, sm_miss, sm_nil_err, zero_val, nm_miss, nm_nan_err, nsum)
""")
    vm_t4d = run([tork, "run", t4_map_src], cwd=repo, env=env)
    t4_map_cdir = os.path.join(t4_dir, "map_c")
    t4_map_bin = os.path.join(t4_dir, "maps_gc_bin")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", t4_map_cdir, t4_map_src], cwd=repo, env=env)
    with open(os.path.join(t4_map_cdir, "mod_000.c")) as fh:
        t4d_c = fh.read()
    assert "tka_strmap_new" in t4d_c and "tka_nummap_new" in t4d_c, \
        "expected specialized StrMap and NumMap in Tier 4 maps_gc"
    run([tork, "build", "--aot", "-O", "2", t4_map_src, "-o", t4_map_bin], cwd=repo, env=san_env)
    aot_t4d = run([t4_map_bin], cwd=repo, env=san_env)
    assert aot_t4d.stdout == vm_t4d.stdout, f"Tier 4d mismatch:\nVM:  {vm_t4d.stdout!r}\nAOT: {aot_t4d.stdout!r}"
    print("  [PASS] Tier 4: loops/acc/modk, packed/synth sort, StrArr/format/StrBuf, NumMap/StrMap + GC stress", flush=True)

    # 13d. Optional FTLC whole-program C backend (--cc=ftlc) verification.
    ftlc_bin = os.environ.get("FTLC") or shutil.which("ftlc")
    if not ftlc_bin:
        cand_ftlc = os.path.join(os.path.dirname(repo), "tork-benchmarks", "ftlc", "toolchain", "bin", "ftlc")
        if os.path.isfile(cand_ftlc) and os.access(cand_ftlc, os.X_OK):
            ftlc_bin = cand_ftlc
    if ftlc_bin:
        ftlc_dir = os.path.join(out_dir, "ftlc_tests")
        os.makedirs(ftlc_dir, exist_ok=True)
        ftlc_suites = ["control.tork", "expressions.tork", "structs.tork", "tables.tork", "string.tork", "errors.tork"]
        for fname in ftlc_suites:
            fsrc = os.path.join(conf_dir, fname)
            if fname in LINE_PREFIX_SUITES:
                raw = open(fsrc).read()
                patched = re.sub(re.escape(fname) + r":\d+: ", "", raw)
                fsrc = os.path.join(ftlc_dir, f"patched_{fname}")
                with open(fsrc, "w") as fh:
                    fh.write(patched)
            fexe = os.path.join(ftlc_dir, fname[:-5])
            run([tork, "build", "--aot", f"--cc={ftlc_bin}", "-O", "2", fsrc, "-o", fexe], cwd=repo, env=env)
            run([fexe], cwd=repo, env=env)
        # Also verify Tier 4 optimized containers under FTLC (exact VM stdout parity).
        for tag, tsrc, vm_out in [
            ("t4_sort", t4_sort_src, vm_t4b.stdout),
            ("t4_str", t4_str_src, vm_t4c.stdout),
            ("t4_map", t4_map_src, vm_t4d.stdout),
        ]:
            fexe = os.path.join(ftlc_dir, tag)
            run([tork, "build", "--aot", f"--cc={ftlc_bin}", "-O", "2", tsrc, "-o", fexe], cwd=repo, env=env)
            got = run([fexe], cwd=repo, env=env)
            assert got.stdout == vm_out, f"FTLC {tag} mismatch:\nVM:   {vm_out!r}\nFTLC: {got.stdout!r}"
        print(f"  [PASS] FTLC backend (--cc=ftlc): {len(ftlc_suites)} conformance + Tier 4 suites", flush=True)

    # 13e. Explicit backend selection (--backend=c, --backend=tork2c) + doctor JSON backends.
    be_dir = os.path.join(out_dir, "backend_sel")
    os.makedirs(be_dir, exist_ok=True)
    for bflag in ("--backend=c", "--backend=tork2c"):
        bexe = os.path.join(be_dir, bflag.split("=")[1])
        run([tork, "build", "--aot", bflag, "-O", "2", os.path.join(conf_dir, "structs.tork"), "-o", bexe],
            cwd=repo, env=env)
        run([bexe], cwd=repo, env=env)
    doc_j = json.loads(run([tork, "doctor", "--json"], cwd=repo, env=env).stdout)
    assert any(b.get("name") == "c" and b.get("alias") == "tork2c" for b in doc_j["data"].get("backends", [])), \
        f"expected c/tork2c backend in tork doctor --json, got {doc_j}"
    print("  [PASS] AOT backend selection (--backend=c, --backend=tork2c) + doctor --json", flush=True)

    # 13b. Runtime results that must match the VM, and @forbid(Alloc) through calls.
    rt_dir = os.path.join(out_dir, "runtime_parity")
    os.makedirs(rt_dir, exist_ok=True)
    for name, src in RUNTIME_PARITY.items():
        path = os.path.join(rt_dir, name + ".tork")
        with open(path, "w") as fh:
            fh.write(src)
        vm = run([tork, "run", path], cwd=repo, env=env)
        for level in ("1", "2"):
            exe = os.path.join(rt_dir, name + level)
            run([tork, "build", "--aot", "-O", level, path, "-o", exe], cwd=repo, env=env)
            got = run([exe], cwd=repo, env=env)
            assert got.stdout == vm.stdout, f"{name} -O {level}:\nVM:  {vm.stdout!r}\nAOT: {got.stdout!r}"

    # A write does not bring back the checks an earlier read at the same index made.
    checks_c = os.path.join(rt_dir, "loop_checks_c")
    run([tork, "build", "--aot", "--emit-c", checks_c, os.path.join(rt_dir, "loop_checks.tork")], cwd=repo, env=env)
    with open(os.path.join(checks_c, "mod_000.c")) as fh:
        emitted = fh.read()
    assert "_pd_0[(size_t)(_il_" in emitted and "_pd_0[tka_packed_idx" not in emitted, "a covered access is checked again"

    # A packed array rejects a value of another type and keeps its length.
    path = os.path.join(rt_dir, "rejected.tork")
    with open(path, "w") as fh:
        fh.write(REJECTED_WRITE)
    run([tork, "build", "--aot", path, "-o", os.path.join(rt_dir, "rejected")], cwd=repo, env=env)
    got = run([os.path.join(rt_dir, "rejected")], cwd=repo, env=env)
    assert got.stdout.split("\n")[1] == "1" and got.stdout.startswith("false"), got.stdout

    for name, src in FORBIDDEN_ALLOC.items():
        path = os.path.join(rt_dir, name + ".tork")
        with open(path, "w") as fh:
            fh.write(src)
        for extra in ([], ["--no-specialize"]):
            bad = run([tork, "build", "--aot", *extra, path, "-o", os.path.join(rt_dir, name)], cwd=repo, env=env, check=False)
            assert bad.returncode != 0 and "@forbid(Alloc) violated in 'f'" in bad.stderr, \
                f"{name} {extra}: rc={bad.returncode} stderr={bad.stderr!r}"
    print("  [PASS] runtime parity (NaN, number formats, string arrays, loop ends) + transitive @forbid(Alloc)", flush=True)

    # 14. Incompatible flag rejection check.
    bad_be_noaot = run(
        [tork, "build", "--backend=c", os.path.join(conf_dir, "control.tork")],
        cwd=repo,
        env=env,
        check=False,
    )
    assert bad_be_noaot.returncode == 2, f"expected exit 2 for --backend without --aot, got {bad_be_noaot.returncode}"
    bad_be = run(
        [tork, "build", "--aot", "--backend=bogus", os.path.join(conf_dir, "control.tork")],
        cwd=repo,
        env=env,
        check=False,
    )
    assert bad_be.returncode == 2 and "available: c" in bad_be.stderr, \
        f"expected exit 2 listing available backends, got rc={bad_be.returncode} stderr={bad_be.stderr!r}"
    bad = run(
        [tork, "build", "--aot", "--c-array", os.path.join(conf_dir, "control.tork")],
        cwd=repo,
        env=env,
        check=False,
    )
    assert bad.returncode == 2, f"expected exit 2 for --aot --c-array, got {bad.returncode}"
    bad_lib = run(
        [tork, "build", "--kind", "lib", os.path.join(conf_dir, "control.tork")],
        cwd=repo,
        env=env,
        check=False,
    )
    assert bad_lib.returncode == 2, f"expected exit 2 for --kind lib without --aot, got {bad_lib.returncode}"
    bad_cc = run(
        [tork, "build", "--cc=ftlc", os.path.join(conf_dir, "control.tork")],
        cwd=repo,
        env=env,
        check=False,
    )
    assert bad_cc.returncode == 2, f"expected exit 2 for --cc without --aot, got {bad_cc.returncode}"
    bad_ftlc_lib = run(
        [tork, "build", "--aot", "--cc=ftlc", "--kind", "lib", os.path.join(conf_dir, "control.tork")],
        cwd=repo,
        env=env,
        check=False,
    )
    assert bad_ftlc_lib.returncode == 2, f"expected exit 2 for --cc=ftlc --kind lib, got {bad_ftlc_lib.returncode}"
    bad_rep = run(
        [tork, "build", "--aot", "--report=bogus", os.path.join(conf_dir, "control.tork")],
        cwd=repo,
        env=env,
        check=False,
    )
    assert bad_rep.returncode == 2, f"expected exit 2 for --report=bogus, got {bad_rep.returncode}"
    print("  [PASS] incompatible flag rejection", flush=True)

    print(f"AOT suite passed: {passed}/{len(suites) + 3} conformance suites + specialization, structs, zero-GC, cache & C11 headers", flush=True)


if __name__ == "__main__":
    main()
