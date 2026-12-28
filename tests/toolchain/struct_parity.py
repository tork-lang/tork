# SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung.
"""Random struct programs (docs/language/types.md): copies, paths, calls, branches and
loops over structs, run beside a model in Python. The VM and AOT at -O 1 and -O 2 must
print what the model holds.

Usage: struct_parity.py <tork> <output folder> [seed] [programs]"""
import copy, os, random, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
T, W = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
SEED = int(sys.argv[3]) if len(sys.argv) > 3 else 1
N = int(sys.argv[4]) if len(sys.argv) > 4 else 8
os.makedirs(W, exist_ok=True)
HEAD = """struct P { var x: Double = 0.0
    var y: Double = 1.0
    func sum() -> Double { return x + y }
    func me() { return self }
    mutating func bump(_ d: Double) { self.x += d }
    mutating func more(_ d: Double = 4.0) { x += d }
    mutating func moreA(_ d) { x += d }
    mutating func count(...) { x += select("#", ...) }
    mutating func reset() { self = P(x: y) } }
struct B { var p: P = P()
    var q: P = P(x: 2.0)
    var n: Double = 3.0
    func getp() -> P { return self.p }
    mutating func shift(_ d: Double) { self.p.x += d
        self.n += 1.0 } }
class H { var b = B()
    var a: Any = nil }
func idP(_ v: P) -> P { return v }
func idA(v) { return v }
func editP(_ v: P) -> Double { var v = v
    v.x += 100.0
    return v.x }
func editA(v) { var v = v
    v.x = 55.0
    return v }
func pick(_ a, _ b) { return a ?? b }
func idV(...) { var (v) = ...
    v.x += 1.0
    return ... }
func idY(_ v: P) -> P { let c = Coroutine.wrap({ var w = v
        Coroutine.yield(w)
        w.y += 0.0
        return w })
    c().x = 77.0
    return c() }
"""
def P(x=0., y=1.): return {"x": x, "y": y}
def B(): return {"p": P(), "q": P(2.), "n": 3.}
PLAIN = """struct P { var x: Double = 0.0
    var y: Double = 1.0 }
struct B { var p: P = P()
    var q: P = P(x: 2.0)
    var n: Double = 3.0 }
"""
def plain(src):
    """The same program with structs that have no methods: their types are declared differently."""
    src = PLAIN + src[src.index("class H"):]
    src = re.sub(r"(\S+)\.shift\(([^)]*)\)", r"\1.p.x += \2; \1.n += 1.0", src)
    src = re.sub(r"(\S+)\.more\(\)", r"\1.x += 4.0", src)
    src = re.sub(r"(\S+)\.count\(1, nil\)", r"\1.x += 2.0", src)
    src = re.sub(r"(\S+)\.reset\(\)", r"\1 = P(x: \1.y)", src)
    src = re.sub(r"(\S+)\.(?:bump|moreA?)\(([^)]*)\)", r"\1.x += \2", src)
    return src.replace(".me()", "").replace(".getp()", ".p")
def gen(rng, k):
    """One function: straight code with branches and loops over P/B places, run on a model alongside."""
    out, env = [], {}
    typed = rng.random() < .5
    def num(): return float(rng.randint(-9, 9))
    def lit(v): return "%.1f" % v
    names = iter("v%d" % i for i in range(1000))
    # places: (source text, getter container, key, type)
    def places(kind):
        r = []
        for n, (t, m) in env.items():
            if t == "P" and kind == "P": r.append((n, env[n], 1))
            if t == "B":
                if kind == "B": r.append((n, env[n], 1))
                if kind == "P": r += [(n + ".p", m, "p"), (n + ".q", m, "q")]
            if t == "L" and kind == "P": r += [("%s[%d]" % (n, i + 1), m, i) for i in range(len(m))]
            if t == "D" and kind == "P": r += [(n + '["k"]', m, "k")]
            if t == "H":
                if kind == "B": r.append((n + ".b", m, "b"))
                if kind == "P": r += [(n + ".b.p", m["b"], "p"), (n + ".b.q", m["b"], "q")]
        return r
    def get(p): return p[1][p[2]]
    def expr():
        """a P-valued expression and its value"""
        ps = places("P"); c = rng.randint(0, 13)
        if not ps or c == 0:
            a, b = num(), num(); return "P(x: %s, y: %s)" % (lit(a), lit(b)), P(a, b)
        s = rng.choice(ps); v = copy.deepcopy(get(s)); t = s[0]
        if c <= 4: return t, v
        if c == 5: return "idP(%s)" % t, v
        if c == 6: return "idA(%s)" % t, v
        if c == 7: v["x"] = 55.; return "editA(%s)" % t, v
        if c == 8: return "pick(nil, %s)" % t, v
        if c == 9: return "%s.me()" % t, v
        if c == 10: return "(%s ? %s : P())" % (rng.choice(["true", "1.0 < 2.0"]), t), v
        if c >= 12: return "%s(%s)" % (("idV", "idY")[c - 12], t), v
        bs = places("B")
        if bs: b = rng.choice(bs); return b[0] + ".getp()", copy.deepcopy(get(b)["p"])
        return t, v
    def stmt(ind, depth):
        c = rng.randint(0, 18); pad = "    " * ind
        if c <= 2 and depth == 0:
            e, v = expr(); n = next(names); out.append("%svar %s%s = %s" % (pad, n, ": P" if typed else "", e)); env[n] = ["P", v]; return
        if c == 3 and depth == 0:
            n = next(names); bs = places("B")
            if bs: b = rng.choice(bs); out.append("%svar %s = %s" % (pad, n, b[0])); env[n] = ["B", copy.deepcopy(get(b))]
            else: out.append("%svar %s = B()" % (pad, n)); env[n] = ["B", B()]
            return
        if c == 4 and depth == 0:
            n = next(names); es = [expr() for _ in range(3)]
            out.append("%svar %s%s = [%s]" % (pad, n, ": [P]" if typed else "", ", ".join(e[0] for e in es))); env[n] = ("L", [e[1] for e in es]); return
        if c == 5 and depth == 0:
            n = next(names)
            if rng.random() < .5: e, v = expr(); out.append('%svar %s = ["k": %s]' % (pad, n, e)); env[n] = ("D", {"k": v})
            else: out.append("%svar %s = H()" % (pad, n)); env[n] = ("H", {"b": B()})
            return
        if c == 6 and depth < 2:
            # a branch the model knows the outcome of
            ps = places("P")
            if ps:
                p = rng.choice(ps); k0 = num(); v = get(p)["x"]
                out.append("%sif %s.x < %s {" % (pad, p[0], lit(k0)))
                save = copy.deepcopy(env)
                stmt(ind + 1, depth + 1); taken = copy.deepcopy(env)
                env.clear(); env.update(save); out.append(pad + "} else {"); stmt(ind + 1, depth + 1); out.append(pad + "}")
                if v < k0: env.clear(); env.update(taken)
            return
        if c == 7:
            ls = [(n, m) for n, (t, m) in env.items() if t == "L"]
            if ls:
                n, m = rng.choice(ls); d = num(); how = rng.randint(0, 2)
                if how == 0: out.append("%sfor i in 1...#%s { %s[i].x += %s }" % (pad, n, n, lit(d))); [e.__setitem__("x", e["x"] + d) for e in m]
                elif how == 1: out.append("%sfor e in %s { var e = e\n%s    e.x = 1.0 }" % (pad, n, pad))
                else:
                    e, v = expr(); out.append("%s%s.append(%s)" % (pad, n, e)); m.append(v)
            return
        if c == 8:
            bs = places("B")
            if bs: b = rng.choice(bs); d = num(); out.append("%s%s.shift(%s)" % (pad, b[0], lit(d))); get(b)["p"]["x"] += d; get(b)["n"] += 1.
            return
        if c == 16:
            out.append("%sfor i in 1...3 { acc += i }" % pad); env["acc"] = ("N", env["acc"][1] + 6.); return
        if c == 17:
            ls = [(n, m) for n, (t, m) in env.items() if t == "L" and len(m) > 1]
            if ls and depth == 0:
                n, m = rng.choice(ls); v = next(names); out.append("%slet %s = %s.removeLast()" % (pad, v, n)); x = m.pop()["x"]
                out.append("%sacc = (%s?.x ?? 0.0) + %s.count()" % (pad, v, n)); env["acc"] = ("N", x + len(m))
            return
        ps = places("P")
        if not ps: return
        p = rng.choice(ps); d = num()
        if c == 18: out.append("%sacc = %s?.x ?? 0.0" % (pad, p[0])); env["acc"] = ("N", get(p)["x"]); return
        if c <= 10: f = rng.choice("xy"); out.append("%s%s.%s += %s" % (pad, p[0], f, lit(d))); get(p)[f] += d
        elif c == 11:
            m = rng.choice(["bump", "more", "moreA", "count", "reset"]); arg = lit(d); v = get(p)
            if m == "more" and d < 0: arg, d = "", 4.
            if m == "count": arg, d = "1, nil", 2.
            if m == "reset": arg, d = "", 0.; v["x"], v["y"] = v["y"], 1.
            out.append("%s%s.%s(%s)" % (pad, p[0], m, arg)); v["x"] += d
        elif c == 12:
            t = get(p)["x"] + 100.; out.append("%sprint(editP(%s))" % (pad, p[0])); logs.append((len(out) - 1, t)); out[-1] = "%sacc = editP(%s)" % (pad, p[0]); env["acc"] = ("N", t)
        else: e, v = expr(); out.append("%s%s = %s" % (pad, p[0], e)); p[1][p[2]] = v
    logs = []; env["acc"] = ("N", 0.)
    for _ in range(rng.randint(8, 22)): stmt(1, 0)
    res = [env["acc"][1]]; show = ["acc"]
    for q in places("P"): show += [q[0] + ".x", q[0] + ".y"]; res += [get(q)["x"], get(q)["y"]]
    ps = places("P")
    for _ in range(3):
        if len(ps) > 1: a, b = rng.sample(ps, 2); show.append("%s == %s" % (a[0], b[0])); res.append(get(a) == get(b))
    fmt = lambda v: str(v).lower() if isinstance(v, bool) else ("%g" % v)
    body = "\n".join(out); lines = ["    print(%s)" % ", ".join(show[i:i + 12]) for i in range(0, len(show), 12)]
    want = "\n".join("\t".join(fmt(v) for v in res[i:i + 12]) for i in range(0, len(res), 12))
    return "func f%d() {\n    var acc = 0.0\n%s\n%s\n}\nprint(\"#%d\")\nf%d()\n" % (k, body, "\n".join(lines), k, k), "#%d\n%s\n" % (k, want)
def run(i):
    rng = random.Random(SEED * 1000 + i); fs = [gen(rng, k) for k in range(25)]
    f = "%s/z%d.tork" % (W, i); src = HEAD + "".join(s for s, _ in fs); open(f, "w").write(plain(src) if i % 2 else src); want = "".join(w for _, w in fs); bad = []
    def cmp(name, r):
        got = re.sub(r"-0(?=[\t\n])", "0", r.stdout)
        if got != want.replace("-0\t", "0\t").replace("-0\n", "0\n") or r.returncode:
            g, w = got.split("#"), want.replace("-0\t", "0\t").replace("-0\n", "0\n").split("#")
            d = next((j for j in range(len(w)) if j >= len(g) or g[j] != w[j]), None)
            bad.append("%s %s rc=%d case %s\n got %r\nwant %r\n%s" % (f, name, r.returncode, None if d is None else d - 1, g[d][:300] if d is not None and d < len(g) else "", w[d][:300] if d is not None else "", r.stderr[:200]))
    cmp("vm", subprocess.run([T, "run", f], capture_output=True, text=True, timeout=60))
    for o in "12":
        b = subprocess.run([T, "build", "--aot", "-O", o, "--no-cache", "-o", f + o, f], capture_output=True, text=True, timeout=300)
        if b.returncode: bad.append("%s build O%s rc=%d %s" % (f, o, b.returncode, (b.stdout + b.stderr)[-500:])); continue
        cmp("O" + o, subprocess.run([f + o], capture_output=True, text=True, timeout=60))
    return bad
with ThreadPoolExecutor(4) as ex: res = [b for r in ex.map(run, range(N)) for b in r]
print("struct parity: %d programs of 25 functions, %d failures" % (N, len(res)))
print("\n".join(res[:4]), end="")
sys.exit(bool(res))
