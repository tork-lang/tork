#!/usr/bin/env python3
"""Multi-target AOT verification suite: targets, doctor, kits, locked release,
web-wasm32 execution, iOS XCFramework, macOS universal lipo, portable-c99
zero-POSIX export, hybrid AOT+VM hot-reload under UBSan, and showcase demos."""

import json
import os
import resource
import re
import shutil
import subprocess
import sys
import tempfile
import time


HYBRID_LIBRARY = """\
let package = Package(name: "H", products: [.library(name: "Rules", targets: ["Rules"])],
    targets: [.library(name: "Rules", mode: .hybrid)])
"""

HYBRID_PROGRAM = {
    "Package.tork": """\
let package = Package(name: "H", products: [.executable(name: "prog", targets: ["App"])],
    targets: [.library(name: "Rules", mode: .hybrid), .executable(name: "App", dependencies: ["Rules"], mode: .hybrid)])
""",
    "Sources/Rules/rules.tork": "public func step(_ x: Double) -> Double { return x + 1 }\n",
    "Sources/App/main.tork": """\
import Rules
let (a, b) = ...
print(a, b, Rules.step(1.0))
Task.spawn({
    Task.sleep(0.6)
    print("woke")
})
""",
    "host.c": """\
#include <stdio.h>
#include "tork_lib.h"
#include "rules.h"
static int hits;
static void count(tk_State *L, void *block, size_t osize, size_t nsize, uint8_t memcat, int type, int tag)
{
    (void)L; (void)block; (void)osize; (void)nsize; (void)memcat; (void)type; (void)tag;
    hits++;
}
static int seen(tk_State *L)
{
    hits = 0;
    tk_newtable(L);
    return hits > 0;
}
int main(void)
{
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    tkh_FrameProfiler first, second;
    int twice, other;
    tk_openlibs(L);
    tkh_open_product(L, tork_product_desc());
    tk_getglobal(L, "require");
    tk_pushstring(L, "Rules");
    if (tk_pcall(L, 1, 1, TK_NOHANDLER) != TK_OK) { printf("%s\\n", tk_tostring(L, -1)); return 1; }
    tk_getfield(L, -1, "step");
    tk_pushnumber(L, 41);
    tk_pcall(L, 1, 1, TK_NOHANDLER);
    printf("%g\\n", tk_tonumber(L, -1));
    /* The host's callback runs whatever profilers come and go. */
    tk_callbacks(L)->onallocate = count;
    tkh_frame_profiler_attach(L, &first, 0, NULL, NULL);
    tkh_frame_profiler_attach(L, &first, 0, NULL, NULL);
    twice = seen(L);
    tkh_frame_profiler_attach(L, &second, 0, NULL, NULL);
    other = seen(L);
    tkh_frame_profiler_detach(L, &second);
    printf("%d %d %d\\n", twice, other, seen(L) && tk_callbacks(L)->onallocate == count);
    tk_close(L);
    return 0;
}
""",
}

# One function per kind of collection that AOT keeps outside a VM table.
HEAP_LIMIT = """\
struct P {
    var x: Double = 0
    var y: Double = 0
}

public func doubles(_ n: Double) -> Double {
    var a: [Double] = []
    for i in 1...n { a.append(i) }
    return a.count
}

public func structs(_ n: Double) -> Double {
    var a: [P] = []
    for i in 1...n { a.append(P(x: i, y: i)) }
    return a.count
}

public func strings(_ n: Double) -> Double {
    var a = [:]
    for i in 1...n { a[i] = String(format: "item-%d", i) }
    a.sort()
    return #a.joined(",")
}

public func numbers(_ n: Double) -> Double {
    var m = [:]
    for i in 1...n { m[i * 7.5] = i }
    var s = 0
    for (k, v) in m { s = s + v }
    return s
}

public func names(_ n: Double) -> Double {
    var m = [:]
    for i in 1...n { m["k" .. i] = i }
    var s = 0
    for (k, v) in m { s = s + v }
    return s
}

public func text(_ n: Double) -> Double {
    var s = ""
    for _ in 1...n / 1000 {
        for i in 1...1000 { s = s .. String(bytes: 65 + (i % 26)) .. "0123456789ab" }
    }
    return #s
}
"""

HEAP_LIMIT_HOST = r"""
#include <stdio.h>
#include <string.h>
#include "tork_lib.h"
#include "tork_aot.h"
int tork_aot_mod_0_load(tk_State *L, int env_idx);
static int call(tk_State *L, const char *name, double n)
{
    tk_getfield(L, 1, name);
    tk_pushnumber(L, n);
    return tk_pcall(L, 1, 1, TK_NOHANDLER);
}
/* A small collection fits; a large one stops at heap_limit, and gives its memory back. */
int main(void)
{
    static const char *const names[] = {"doubles", "structs", "strings", "numbers", "names", "text"};
    size_t i;
    for (i = 0; i < sizeof names / sizeof *names; i++) {
        tk_Config cfg;
        tk_State *L;
        size_t before;
        int large;
        memset(&cfg, 0, sizeof cfg);
        cfg.heap_limit = 4u << 20;
        L = tk_newstate(NULL, NULL, &cfg);
        tk_openlibs(L);
        if (tork_aot_mod_0_load(L, TK_GLOBALSINDEX) != TK_OK || tk_pcall(L, 0, 1, TK_NOHANDLER) != TK_OK)
            return 1;
        printf("%s %d", names[i], call(L, names[i], 1000) == TK_OK);
        tk_settop(L, 1);
        tk_gc(L, TK_GC_COLLECT, 0);
        before = tk_totalbytes(L, -1);
        large = call(L, names[i], 3000000);
        printf(" %d %s", large == TK_ERRMEM, tk_tostring(L, -1));
        tk_settop(L, 1);
        tk_gc(L, TK_GC_COLLECT, 0);
        printf(" %d", tk_totalbytes(L, -1) <= before + 65536);
        printf(" %d\n", call(L, names[i], 1000) == TK_OK);
        tk_close(L);
    }
    return 0;
}
"""


def run(cmd, cwd=None, env=None, check=True):
    r = subprocess.run(cmd, cwd=cwd, env=env, text=True, capture_output=True)
    if check and r.returncode != 0:
        raise AssertionError(
            f"command failed ({r.returncode}): {' '.join(cmd)}\n"
            f"stdout:\n{r.stdout}\nstderr:\n{r.stderr}"
        )
    return r


def main():
    if len(sys.argv) < 3:
        print(f"usage: {sys.argv[0]} <tork-bin> <work-dir>", file=sys.stderr)
        return 2

    tork = os.path.abspath(sys.argv[1])
    work = os.path.abspath(sys.argv[2])
    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work, exist_ok=True)

    env = os.environ.copy()
    env["TORK_HOME"] = os.path.join(work, "tork-home")
    env["TORK_REPO_ROOT"] = repo
    env["TORK_AOT_CACHE_DIR"] = os.path.join(work, "aot-cache")
    env.setdefault("EM_CACHE", os.path.join(repo, "build", "em-cache"))

    results = {}

    # 1. tork targets --json & tork doctor --json --write
    r = run([tork, "targets", "--json"], env=env)
    tdata = json.loads(r.stdout)
    assert tdata["type"] == "targets.response"
    tids = {t["id"] for t in tdata["data"]["targets"]}
    for must in ("macos-arm64", "macos-x64", "macos", "ios-arm64", "iossim-arm64",
                 "ios", "android-arm64", "linux-x64", "windows-x64", "web-wasm32", "portable-c99"):
        assert must in tids, f"missing target {must}"
    assert [t["kinds"] for t in tdata["data"]["targets"] if t["os"] == "windows"] == [[], []]
    flag_src = os.path.join(work, "flag.tork")
    with open(flag_src, "w") as f:
        f.write("print(1)\n")
    for args, message in ((["--aot", "--target", "windows-x64"], "'windows-x64' is not supported yet"),
                          (["--release"], "--release requires --aot"),
                          (["--interrupts=off"], "--interrupts requires --aot")):
        r = subprocess.run([tork, "build", *args, flag_src], capture_output=True, text=True, env=env)
        assert r.returncode == 2 and message in r.stderr, (args, r.returncode, r.stderr)
    print(f"[ok] tork targets --json ({len(tids)} canonical profiles)")

    r = run([tork, "doctor", "--json", "--write"], env=env)
    ddata = json.loads(r.stdout)
    assert ddata["type"] == "doctor.response"
    avail = {t["id"]: t["available"] for t in ddata["data"]["targets"]}
    assert avail["portable-c99"] is True
    assert os.path.isfile(os.path.join(env["TORK_HOME"], "toolchains.json"))
    print(f"[ok] tork doctor --json --write (available: {sum(1 for v in avail.values() if v)}/{len(avail)})")

    # 2. Target kits: macos-arm64 release (TORK_NO_COMPILER) vs debug + warm cache hit
    host_id = tdata["data"]["host"]
    t0 = time.perf_counter()
    r = run([tork, "kit", "build", host_id, "--release"], env=env)
    cold_kit_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    r2 = run([tork, "kit", "build", host_id, "--release"], env=env)
    warm_kit_ms = (time.perf_counter() - t0) * 1000.0
    assert "kit hit:" in r2.stdout, r2.stdout
    results["kit_cold_ms"] = cold_kit_ms
    results["kit_warm_ms"] = warm_kit_ms

    # Inspect kit libtork.a for zero compiler symbols & < 160 KiB VM text
    rlist = run([tork, "kit", "list", "--json"], env=env)
    klist = json.loads(rlist.stdout)
    assert len(klist["data"]["kits"]) >= 1
    rel_entry = [k["entry"] for k in klist["data"]["kits"] if k["target"] == host_id and k["entry"].startswith("release-")][0]
    rel_libtork = os.path.join(env["TORK_HOME"], "kits", "0.3.0", host_id, rel_entry, "lib", "libtork.a")
    nm_out = run(["nm", rel_libtork], env=env).stdout
    assert "tkc_compile" not in nm_out, "release kit must not contain tkc_compile"
    assert "tk_loadstring" not in nm_out, "release kit must not contain tk_loadstring"
    if sys.platform == "darwin":
        sz_out = run(["size", rel_libtork], env=env).stdout
        vm_text = 0
        total_text = 0
        for line in sz_out.splitlines():
            m = re.match(r"^\s*(\d+)\s+\d+\s+\d+\s+\d+\s+[0-9a-f]+\s+.*\(([^)]+)\)", line)
            if m:
                tbytes = int(m.group(1))
                total_text += tbytes
                if m.group(2).startswith("vm_"):
                    vm_text += tbytes
        results["release_vm_text_bytes"] = vm_text
        results["release_libtork_text_bytes"] = total_text
        assert vm_text > 0 and vm_text < 160 * 1024, f"VM text {vm_text} >= 160 KiB"
        print(f"[ok] release kit {host_id}: 0 compiler symbols, VM __TEXT={vm_text/1024:.1f} KiB (<160 KiB), cold={cold_kit_ms:.0f}ms, warm={warm_kit_ms:.0f}ms")
    else:
        print(f"[ok] release kit {host_id}: 0 compiler symbols, cold={cold_kit_ms:.0f}ms, warm={warm_kit_ms:.0f}ms")

    # 3. Locked --release vs --release --modding
    prog = os.path.join(work, "release_test.tork")
    with open(prog, "w") as f:
        f.write(
            "struct Pt { var x: Double = 0.0; var y: Double = 0.0 }\n"
            "@pure @bounded func step(_ n: Double) -> Double {\n"
            "    var p = Pt(x: 1.0, y: 2.0)\n"
            "    for i in 1...n {\n"
            "        p.x = p.x + 0.5\n"
            "        p.y = p.y + 0.25\n"
            "    }\n"
            "    return p.x + p.y\n"
            "}\n"
            "let hasLoad = loadString != nil\n"
            "print(step(100), hasLoad)\n"
        )
    rel_bin = os.path.join(work, "rel_app")
    mod_bin = os.path.join(work, "mod_app")
    run([tork, "build", "--aot", "--release", prog, "-o", rel_bin], env=env)
    out_rel = run([rel_bin], env=env).stdout.strip()
    assert out_rel == "78\tfalse", f"unexpected release output: {out_rel!r}"
    # Verify zero compiler symbols in locked release executable
    nm_bin = run(["nm", rel_bin], env=env).stdout
    assert "tkc_compile" not in nm_bin, "locked release exe linked tkc_compile!"
    results["release_exe_bytes"] = os.path.getsize(rel_bin)

    run([tork, "build", "--aot", "--release", "--modding", prog, "-o", mod_bin], env=env)
    out_mod = run([mod_bin], env=env).stdout.strip()
    assert out_mod == "78\ttrue", f"unexpected modding output: {out_mod!r}"
    results["modding_exe_bytes"] = os.path.getsize(mod_bin)
    print(f"[ok] locked --release ({results['release_exe_bytes']/1024:.1f} KiB, loadString=false) vs --modding ({results['modding_exe_bytes']/1024:.1f} KiB, loadString=true)")

    # 4. WebAssembly AOT (`--target web-wasm32`) built & executed with Node!
    if avail.get("web-wasm32") and shutil.which("node"):
        wasm_prog = os.path.join(work, "wasm_test.tork")
        with open(wasm_prog, "w") as f:
            f.write(
                "struct Bullet {\n"
                "    var x: Double = 0.0\n"
                "    var y: Double = 0.0\n"
                "    var vx: Double = 1.5\n"
                "    var vy: Double = -0.5\n"
                "}\n"
                "@pure @bounded func sim(_ n: Double) -> Double {\n"
                "    var b = Bullet(x: 10.0, y: 20.0, vx: 1.5, vy: -0.5)\n"
                "    for i in 1...n {\n"
                "        b.x = b.x + b.vx\n"
                "        b.y = b.y + b.vy\n"
                "    }\n"
                "    return b.x + b.y\n"
                "}\n"
                "let (ok, err) = pcall({ error(\"boom\", 0) })\n"
                "var log = \"\"\n"
                "let t = Task { log = log .. \"A\"; await Task.yield(); log = log .. \"B\" }\n"
                "Task { log = log .. \"0\"; await t; print(sim(1000), ok, err, log) }\n"
            )
        vm_out = run([tork, "run", wasm_prog], env=env).stdout.strip()
        wasm_js = os.path.join(work, "wasm_test.js")
        run([tork, "build", "--aot", "--target", "web-wasm32", "--release", wasm_prog, "-o", wasm_js], env=env)
        assert os.path.isfile(wasm_js) and os.path.isfile(os.path.join(work, "wasm_test.wasm"))
        node_out = run(["node", wasm_js], env=env).stdout.strip()
        assert node_out == vm_out, f"Wasm AOT mismatch: {node_out!r} != {vm_out!r}"
        results["wasm_aot_bytes"] = os.path.getsize(os.path.join(work, "wasm_test.wasm"))
        print(f"[ok] web-wasm32 AOT executed in node with exact VM parity ({results['wasm_aot_bytes']/1024:.1f} KiB .wasm): {node_out}")

    # 5. iOS XCFramework (`--target ios --kind xcframework`) + vtool slice check
    if avail.get("ios") and sys.platform == "darwin":
        ios_src = os.path.join(work, "simlib.tork")
        with open(ios_src, "w") as f:
            f.write(
                "public struct Vec2 {\n"
                "    var x: Double = 0.0\n"
                "    var y: Double = 0.0\n"
                "}\n"
                "@pure @bounded public func add2(_ a: Double, _ b: Double) -> Double {\n"
                "    return a + b\n"
                "}\n"
            )
        ios_hdr = os.path.join(work, "simlib.h")
        ios_xcf = os.path.join(work, "simlib.xcframework")
        run([tork, "build", "--aot", "--target", "ios", "--kind", "xcframework",
             "--release", "--emit-header", ios_hdr, ios_src, "-o", ios_xcf], env=env)
        assert os.path.isfile(os.path.join(ios_xcf, "Info.plist"))
        dev_a = os.path.join(ios_xcf, "ios-arm64", "libsimlib.a")
        sim_a = os.path.join(ios_xcf, "ios-arm64-simulator", "libsimlib.a")
        assert os.path.isfile(dev_a), f"missing {dev_a}"
        assert os.path.isfile(sim_a), f"missing {sim_a}"
        with open(os.path.join(ios_xcf, "ios-arm64", "Headers", "module.modulemap"), "rb") as f:
            assert f.read().endswith(b"export *\n}\n")
        assert os.path.isfile(os.path.join(ios_xcf, "ios-arm64", "Headers", "simlib.h"))
        vdir = os.path.join(work, "vtool-check")
        os.makedirs(os.path.join(vdir, "dev"), exist_ok=True)
        os.makedirs(os.path.join(vdir, "sim"), exist_ok=True)
        run(["ar", "x", dev_a, "tork_aot_rt.o"], cwd=os.path.join(vdir, "dev"), env=env)
        run(["ar", "x", sim_a, "tork_aot_rt.o"], cwd=os.path.join(vdir, "sim"), env=env)
        v_dev = run(["vtool", "-show", os.path.join(vdir, "dev", "tork_aot_rt.o")], env=env).stdout
        v_sim = run(["vtool", "-show", os.path.join(vdir, "sim", "tork_aot_rt.o")], env=env).stdout
        assert "platform IOS" in v_dev and "IOSSIMULATOR" not in v_dev, v_dev
        assert "IOSSIMULATOR" in v_sim, v_sim
        print("[ok] iOS XCFramework built and verified with vtool (IOS + IOSSIMULATOR + module.modulemap + simlib.h)")

    # 6. macOS Universal binary (`--target macos`) + lipo check
    if avail.get("macos") and sys.platform == "darwin":
        uni_bin = os.path.join(work, "uni_app")
        run([tork, "build", "--aot", "--target", "macos", "--release", prog, "-o", uni_bin], env=env)
        lipo_out = run(["lipo", "-info", uni_bin], env=env).stdout.strip()
        assert "x86_64" in lipo_out and "arm64" in lipo_out, lipo_out
        uni_out = run([uni_bin], env=env).stdout.strip()
        assert uni_out == "78\tfalse", uni_out
        print(f"[ok] macOS universal binary verified via lipo + execution: {lipo_out}")

    # 7. Zero-POSIX portable-c99 (`--target portable-c99 --kind c-project`)
    cproj = os.path.join(work, "console_proj")
    run([tork, "build", "--aot", "--target", "portable-c99", "--kind", "c-project",
         "--release", prog, "-o", cproj], env=env)
    assert os.path.isfile(os.path.join(cproj, "CMakeLists.txt"))
    sjson = json.loads(open(os.path.join(cproj, "sources.json")).read())
    assert sjson["posixRequired"] is False
    assert "TORK_NO_COMPILER" in sjson["defines"]
    # Scan every emitted .c/.h for forbidden POSIX headers
    posix_re = re.compile(r"#\s*include\s*<(unistd|pthread|dlfcn|sys/[^>]+)\.h>")
    for dirpath, _, filenames in os.walk(cproj):
        for fn in filenames:
            if fn.endswith((".c", ".h")):
                txt = open(os.path.join(dirpath, fn)).read()
                m = posix_re.search(txt)
                assert not m, f"POSIX header {m.group(0)} found in portable-c99 file {fn}"
    # Compile standalone with strict C99 -Werror and execute!
    cproj_srcs = [os.path.join(cproj, s) for s in sjson["librarySources"]]
    cproj_srcs.append(os.path.join(cproj, sjson["entrySource"]))
    cproj_bin = os.path.join(work, "console_bin")
    run(["cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
         "-DTORK_NO_COMPILER", f"-I{os.path.join(cproj, 'include')}"] + cproj_srcs + ["-lm", "-o", cproj_bin], env=env)
    cproj_out = run([cproj_bin], env=env).stdout.strip()
    assert cproj_out == "78\tfalse", f"portable-c99 output mismatch: {cproj_out!r}"
    print("[ok] portable-c99 c-project: 0 POSIX headers, strict C99 -Werror standalone compile & run passed")

    # 8. Hybrid selective AOT (`Package.tork` mode: .aot + mode: .hybrid) + 5x live hot-reload under UBSan
    hpkg = os.path.join(work, "hybrid_pkg")
    os.makedirs(os.path.join(hpkg, "Sources", "Core"), exist_ok=True)
    os.makedirs(os.path.join(hpkg, "Sources", "Gameplay"), exist_ok=True)
    os.makedirs(os.path.join(hpkg, "Sources", "App"), exist_ok=True)
    with open(os.path.join(hpkg, "Package.tork"), "w") as f:
        f.write(
            "let package = Package(\n"
            "    name: \"HybridGame\",\n"
            "    products: [\n"
            "        .executable(name: \"game\", targets: [\"App\"]),\n"
            "    ],\n"
            "    targets: [\n"
            "        .library(name: \"Core\", mode: .aot),\n"
            "        .library(name: \"Gameplay\", dependencies: [\"Core\"], mode: .hybrid),\n"
            "        .executable(name: \"App\", dependencies: [\"Core\", \"Gameplay\"]),\n"
            "    ]\n"
            ")\n"
        )
    with open(os.path.join(hpkg, "Sources", "Core", "core.tork"), "w") as f:
        f.write(
            "var persistentHits = 0\n"
            "public func addHit(_ n: Double) -> Double {\n"
            "    persistentHits = persistentHits + n\n"
            "    return persistentHits\n"
            "}\n"
            "public func totalHits() -> Double { return persistentHits }\n"
        )
    gameplay_path = os.path.join(hpkg, "Sources", "Gameplay", "rules.tork")
    with open(gameplay_path, "w") as f:
        f.write(
            "import Core\n"
            "public func step() -> Double { return Core.addHit(10) }\n"
        )
    with open(os.path.join(hpkg, "Sources", "App", "main.tork"), "w") as f:
        f.write(
            "import Gameplay\n"
            "print(Gameplay.step())\n"
        )

    # 8a. Hybrid dev build (`--aot --debug`): Gameplay stays hybrid and reloads from disk!
    h_dev_out = os.path.join(hpkg, "out-dev")
    run([tork, "build", "--aot", "--debug", "--keep-c", "-o", h_dev_out], cwd=hpkg, env=env)
    h_dev_bin = os.path.join(h_dev_out, "game")
    assert run([h_dev_bin], cwd=hpkg, env=env).stdout.strip() == "10"
    # Edit Gameplay on disk WITHOUT rebuilding AOT binary -> binary immediately runs new Gameplay!
    with open(gameplay_path, "w") as f:
        f.write("import Core\npublic func step() -> Double { return Core.addHit(25) }\n")
    assert run([h_dev_bin], cwd=hpkg, env=env).stdout.strip() == "25"

    # 8b. In-process 5x hot-reload via libtorkhost.a under UBSan, verifying AOT Core state persists + bad edit rolls back!
    hyb_cdir = os.path.join(h_dev_out, "game.aot.d")
    harness_c = os.path.join(work, "hybrid_reload_test.c")
    with open(harness_c, "w") as f:
        f.write(
            "#include <stdio.h>\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "#include \"tork.h\"\n"
            "#include \"tork_lib.h\"\n"
            "#include \"tork_aot.h\"\n"
            "#include \"tork_host.h\"\n"
            "extern int tork_aot_mod_0_load(tk_State *L, int env_idx);\n"
            "static int load_core(tk_State *L) { if (tork_aot_mod_0_load(L, TK_GLOBALSINDEX) != TK_OK) tk_error(L); return 1; }\n"
            "static double call_step(tk_State *L) {\n"
            "    double v;\n"
            "    tk_getglobal(L, \"require\"); tk_pushstring(L, \"Gameplay\");\n"
            "    if (tk_pcall(L, 1, 1, TK_NOHANDLER) != TK_OK) { fprintf(stderr, \"req err: %s\\n\", tk_tostring(L, -1)); exit(1); }\n"
            "    tk_getfield(L, -1, \"step\");\n"
            "    if (tk_pcall(L, 0, 1, TK_NOHANDLER) != TK_OK) { fprintf(stderr, \"step err: %s\\n\", tk_tostring(L, -1)); exit(1); }\n"
            "    v = tk_tonumber(L, -1); tk_pop(L, 2); return v;\n"
            "}\n"
            "int main(int argc, char **argv) {\n"
            "    const char *gp_disk = argv[1];\n"
            "    (void)argc;\n"
            "    const char *core_files[] = { \"Sources/Core/core\" };\n"
            "    const char *gp_files[] = { \"Sources/Gameplay/rules\" };\n"
            "    tkh_AotModule aot_mods[] = { { \"Sources/Core/core\", load_core, 1 } };\n"
            "    tkh_HybridModule hyb_mods[] = { { \"Sources/Gameplay/rules\", gp_disk, NULL, 0 } };\n"
            "    tkh_Library libs[] = {\n"
            "        { \"Core\", core_files, 1 },\n"
            "        { \"Gameplay\", gp_files, 1 }\n"
            "    };\n"
            "    tkh_Product prod = { \"HybridGame\", aot_mods, 1, hyb_mods, 1, libs, 2, NULL, 0, 'f', \"Sources/Core/core\", 1, 0, NULL, NULL };\n"
            "    tk_State *L = tk_newstate(NULL, NULL, NULL);\n"
            "    int r;\n"
            "    tk_openlibs(L);\n"
            "    tkh_open_product(L, &prod);\n"
            "    for (r = 1; r <= 5; r++) {\n"
            "        char src[256];\n"
            "        FILE *fp = fopen(gp_disk, \"wb\");\n"
            "        snprintf(src, sizeof src, \"import Core\\npublic func step() -> Double { return Core.addHit(%d) }\\n\", r * 10);\n"
            "        fwrite(src, 1, strlen(src), fp); fclose(fp);\n"
            "        if (r > 1 && tkh_reload_module(L, &prod, \"Sources/Gameplay/rules\") != TK_OK) {\n"
            "            fprintf(stderr, \"reload %d failed: %s\\n\", r, tk_tostring(L, -1)); return 1;\n"
            "        }\n"
            "        printf(\"reload %d -> %.0f\\n\", r, call_step(L));\n"
            "    }\n"
            "    /* Verify transactional rollback on syntax error */\n"
            "    {\n"
            "        FILE *fp = fopen(gp_disk, \"wb\");\n"
            "        const char *bad = \"public func step( { BROKEN\";\n"
            "        fwrite(bad, 1, strlen(bad), fp); fclose(fp);\n"
            "        if (tkh_reload_module(L, &prod, \"Sources/Gameplay/rules\") == TK_OK) return 2;\n"
            "        tk_pop(L, 1);\n"
            "        printf(\"after rollback -> %.0f\\n\", call_step(L));\n"
            "    }\n"
            "    tk_close(L);\n"
            "    return 0;\n"
            "}\n"
        )
    hyb_test_bin = os.path.join(work, "hybrid_reload_test")
    run(["cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O1", "-g",
         "-fsanitize=undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
         f"-I{hyb_cdir}",
         f"-I{os.path.join(repo, 'libtork/include')}",
         f"-I{os.path.join(repo, 'libtork/src/vm')}",
         f"-I{os.path.join(repo, 'libtork/src/bytecode')}",
         f"-I{os.path.join(repo, 'toolchain/aot/runtime')}",
         f"-I{os.path.join(repo, 'hosts/torkhost/include')}",
         harness_c, os.path.join(hyb_cdir, "mod_000.c"),
         os.path.join(repo, "hosts/torkhost/src/tork_host.c"),
         os.path.join(repo, "toolchain/aot/runtime/tork_aot_rt.c"),
         os.path.join(repo, "build/make/libtork/libtork.a"),
         "-lm", "-o", hyb_test_bin], env=env)
    ht_out = run([hyb_test_bin, gameplay_path], env=env).stdout.strip().splitlines()
    # Cumulative persistentHits in AOT Core across 5 reloads: 10, 30, 60, 100, 150, then rollback preserves +50 => 200!
    expected = [
        "reload 1 -> 10",
        "reload 2 -> 30",
        "reload 3 -> 60",
        "reload 4 -> 100",
        "reload 5 -> 150",
        "after rollback -> 200",
    ]
    assert ht_out == expected, f"hybrid hot-reload mismatch:\n{ht_out}\nexpected:\n{expected}"

    # 8c. Locked release build (`--aot --release`): Gameplay compiled to AOT, ignores disk edits, zero compiler!
    with open(gameplay_path, "w") as f:
        f.write("import Core\npublic func step() -> Double { return Core.addHit(42) }\n")
    h_rel_out = os.path.join(hpkg, "out-rel")
    run([tork, "build", "--aot", "--release", "-o", h_rel_out], cwd=hpkg, env=env)
    h_rel_bin = os.path.join(h_rel_out, "game")
    with open(gameplay_path, "w") as f:
        f.write("import Core\npublic func step() -> Double { return Core.addHit(999) }\n")
    assert run([h_rel_bin], cwd=hpkg, env=env).stdout.strip() == "42"
    assert "tkc_compile" not in run(["nm", h_rel_bin], env=env).stdout

    # 8c1. The binary alone builds programs, also twice at once: it unpacks the
    #      runtime's sources and builds a kit, which follows edits to them.
    #      It runs outside the repository, which tork would find and use.
    alone_dir = tempfile.TemporaryDirectory()
    alone = os.path.realpath(alone_dir.name)
    shutil.copy(tork, alone)
    with open(os.path.join(alone, "p.tork"), "w") as f:
        f.write("import Math\nprint(Math.floor(4.7))\n")
    aenv = {k: v for k, v in env.items() if k not in ("TORK_REPO_ROOT", "TORK_LIB_DIR")}
    aenv["TORK_HOME"] = os.path.join(alone, "home")
    builds = [subprocess.Popen(["./tork", "build", "--aot", "p.tork", "-o", o], cwd=alone, env={**aenv, "TORK_AOT_CACHE_DIR": o + ".cache"})
              for o in ("p1", "p2")]
    assert [b.wait() for b in builds] == [0, 0]
    for o in ("p1", "p2"):
        assert run([os.path.join(alone, o)], env=aenv).stdout == "4\n"
    (unpacked,) = os.listdir(os.path.join(alone, "home/src"))
    src_root = os.path.join(alone, "home/src", unpacked)
    kits = os.path.join(alone, "home/kits/0.3.0", host_id)
    assert len(os.listdir(kits)) == 1, os.listdir(kits)
    with open(os.path.join(src_root, "batteries/math/native/math.c"), "a") as f:
        f.write("/* edited */\n")
    run(["./tork", "build", "--aot", "p.tork", "-o", "p3"], cwd=alone, env=aenv)
    assert len(os.listdir(kits)) == 2, "editing a battery kept the old kit"
    os.makedirs(os.path.join(alone, "home/src/my-project"))
    run(["./tork", "kit", "clean"], cwd=alone, env=aenv)
    assert os.listdir(os.path.join(alone, "home")) == ["src"]
    assert os.listdir(os.path.join(alone, "home/src")) == ["my-project"], "kit clean removed a user's folder, or left its own"

    # 8c2. A .hybrid program gets its arguments and sleeps without using the CPU;
    #      its C project compiles; a .hybrid library describes itself to a host.
    hprog = os.path.join(work, "hybrid_prog")
    for path, src in HYBRID_PROGRAM.items():
        os.makedirs(os.path.dirname(os.path.join(hprog, path)), exist_ok=True)
        with open(os.path.join(hprog, path), "w") as f:
            f.write(src)
    run([tork, "build", "--aot", "-o", "out"], cwd=hprog, env=env)
    cpu = resource.getrusage(resource.RUSAGE_CHILDREN).ru_utime
    assert run([os.path.join(hprog, "out/prog"), "x", "y"], cwd=hprog, env=env).stdout == "x\ty\t2\nwoke\n"
    cpu = resource.getrusage(resource.RUSAGE_CHILDREN).ru_utime - cpu
    assert cpu < 0.3, f"a sleeping hybrid program used {cpu:.2f} s of CPU"
    run([tork, "build", "--aot", "--target", "portable-c99", "-o", "c"], cwd=hprog, env=env)
    c_proj = os.path.join(hprog, "c/prog-c99")
    c_files = [os.path.join(d, n) for d, _, names in os.walk(os.path.join(c_proj, "src")) for n in names if n.endswith(".c")]
    run(["cc", "-std=c99", "-Iinclude", *sorted(c_files), "-lm", "-o", "prog"], cwd=c_proj, env=env)
    assert run([os.path.join(c_proj, "prog"), "x", "y"], cwd=hprog, env=env).stdout == "x\ty\t2\nwoke\n"
    with open(os.path.join(hprog, "Package.tork"), "w") as f:
        f.write(HYBRID_LIBRARY)
    run([tork, "build", "--aot", "--kind", "lib", "--emit-header", "rules.h", "-o", "lib"], cwd=hprog, env=env)
    run(["cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-g",
         "-fsanitize=undefined", "-fno-sanitize-recover=all", "-I.",
         f"-I{os.path.join(repo, 'libtork/include')}", f"-I{os.path.join(repo, 'hosts/torkhost/include')}",
         "host.c", "lib/libRules.a", os.path.join(repo, "hosts/torkhost/src/tork_host.c"),
         os.path.join(repo, "build/make/aot/libtork_aot.a"), os.path.join(repo, "build/make/libtork/libtork.a"),
         "-lm", "-o", "host"], cwd=hprog, env=env)
    assert run([os.path.join(hprog, "host")], cwd=hprog, env=env).stdout == "42\n1 1 1\n"
    # A release has no hybrid modules, and the same host still opens it.
    run([tork, "build", "--aot", "--release", "--kind", "lib", "--emit-header", "rules.h", "-o", "rel"], cwd=hprog, env=env)
    run(["cc", "-std=c99", "-DTORK_NO_COMPILER", "-I.",
         f"-I{os.path.join(repo, 'libtork/include')}", f"-I{os.path.join(repo, 'hosts/torkhost/include')}",
         "host.c", "rel/libRules.a", os.path.join(repo, "hosts/torkhost/src/tork_host.c"),
         os.path.join(repo, "build/make/aot/libtork_aot.a"), os.path.join(repo, "build/make/libtork/libtork.a"),
         "-lm", "-o", "host_release"], cwd=hprog, env=env)
    assert run([os.path.join(hprog, "host_release")], cwd=hprog, env=env).stdout == "42\n1 1 1\n"
    run([tork, "build", "--aot", "--release", "--target", "portable-c99", "-o", "relc"], cwd=hprog, env=env)
    products = [n for _, _, names in os.walk(os.path.join(hprog, "relc")) for n in names if n == "tork_aot_product.c"]
    assert products, "a release C project does not describe its modules"

    # 8c3. Every collection that AOT keeps outside a VM table counts towards heap_limit.
    limit = os.path.join(work, "heap-limit")
    os.makedirs(limit)
    with open(os.path.join(limit, "heap.tork"), "w") as f:
        f.write(HEAP_LIMIT)
    with open(os.path.join(limit, "host.c"), "w") as f:
        f.write(HEAP_LIMIT_HOST)
    run([tork, "build", "--aot", "-O", "2", "--emit-c", "c", "heap.tork"], cwd=limit, env=env)
    with open(os.path.join(limit, "c/mod_000.c")) as f:
        heap_c = f.read()
    for kind in ("tka_packed_new", "tka_strarr_new", "tka_nummap_new", "tka_strmap_new", "tka_strbuf_init"):
        assert kind in heap_c, f"the heap limit test no longer uses {kind}"
    run(["cc", "-std=c99", "-g", "-fsanitize=undefined", "-fno-sanitize-recover=all", "-Ic",
         f"-I{os.path.join(repo, 'libtork/include')}", f"-I{os.path.join(repo, 'libtork/src/vm')}",
         f"-I{os.path.join(repo, 'libtork/src/bytecode')}",
         "host.c", "c/mod_000.c", os.path.join(repo, "build/make/aot/libtork_aot.a"),
         os.path.join(repo, "build/make/libtork/libtork.a"), "-lm", "-o", "host"], cwd=limit, env=env)
    out = run([os.path.join(limit, "host")], cwd=limit, env=env).stdout
    assert out == "".join(f"{n} 1 1 not enough memory 1 1\n" for n in
                          ("doubles", "structs", "strings", "numbers", "names", "text")), out

    print("[ok] hybrid mode: 5x live Gameplay reloads preserved AOT Core state + rollback (UBSan) + locked --release")

    # 8d. Dev-mode frame allocation profiler (tkh_frame_profiler_* in hosts/torkhost/) under UBSan
    prof_dir = os.path.join(work, "frame-prof")
    os.makedirs(prof_dir, exist_ok=True)
    prof_tork = os.path.join(prof_dir, "frames.tork")
    with open(prof_tork, "w") as f:
        f.write("""\
struct Pt {
    var x: Double = 0.0
    var y: Double = 0.0
}

@forbid(Alloc)
public func zeroFrame(_ n: Double) -> Double {
    var s = 0.0
    for i in 1...n {
        let p = Pt(x: i, y: i * 0.5)
        s = s + p.x + p.y
    }
    return s
}

public func allocFrame(_ n: Double) -> Double {
    var total = 0.0
    for i in 1...n {
        let t = [i, i + 1.0, i + 2.0]
        total = total + t[1]
    }
    return total
}
""")
    prof_cdir = os.path.join(prof_dir, "c_out")
    run([tork, "build", "--aot", "-O", "2", "--emit-c", prof_cdir, prof_tork], cwd=repo, env=env)
    prof_host = os.path.join(prof_dir, "prof_host.c")
    with open(prof_host, "w") as f:
        f.write(r"""
#include <stdio.h>
#include <string.h>
#include "tork.h"
#include "tork_lib.h"
#include "tork_aot.h"
#include "tork_host.h"

extern int tork_aot_mod_0_load(tk_State *L, int env_idx);

typedef struct WarnLog {
    int count;
    size_t last_bytes;
    size_t last_allocs;
    const char *last_hot;
} WarnLog;

static void on_warn(tk_State *L, const tkh_FrameAllocStats *st, void *ud) {
    WarnLog *w = (WarnLog *)ud;
    (void)L;
    w->count++;
    w->last_bytes = st->bytes;
    w->last_allocs = st->allocs;
    w->last_hot = st->hot_type;
}

int main(void) {
    tk_State *L = tk_newstate(NULL, NULL, NULL);
    tkh_FrameProfiler prof;
    WarnLog wlog;
    int over0, over1;
    double r0, r1;
    memset(&wlog, 0, sizeof wlog);
    if (!L) return 1;
    tk_openlibs(L);
    tork_aot_mod_0_load(L, TK_GLOBALSINDEX);
    if (tk_pcall(L, 0, 1, TK_NOHANDLER) != TK_OK) {
        fprintf(stderr, "load err: %s\n", tk_tostring(L, -1));
        tk_close(L);
        return 1;
    }
    /* Export table is at stack index 1. */
    if (!tkh_frame_profiler_attach(L, &prof, 0, on_warn, &wlog)) {
        fprintf(stderr, "attach failed\n");
        tk_close(L);
        return 1;
    }

    /* Frame 1: zero-GC AOT struct loop (strict 0-byte budget). */
    tk_getfield(L, 1, "zeroFrame");
    tk_pushnumber(L, 100.0);
    tkh_frame_begin(&prof);
    if (tk_pcall(L, 1, 1, TK_NOHANDLER) != TK_OK) {
        fprintf(stderr, "zeroFrame err: %s\n", tk_tostring(L, -1));
        tk_close(L);
        return 1;
    }
    over0 = tkh_frame_end(L, &prof);
    r0 = tk_tonumber(L, -1);
    tk_pop(L, 1);
    printf("f1: over=%d bytes=%lu allocs=%lu hot=%s warn=%d res=%.1f\n",
           over0, (unsigned long)prof.stats.bytes, (unsigned long)prof.stats.allocs,
           prof.stats.hot_type, wlog.count, r0);

    /* Frame 2: allocating table loop (exceeds 0-byte budget). */
    tk_getfield(L, 1, "allocFrame");
    tk_pushnumber(L, 20.0);
    tkh_frame_begin(&prof);
    if (tk_pcall(L, 1, 1, TK_NOHANDLER) != TK_OK) {
        fprintf(stderr, "allocFrame err: %s\n", tk_tostring(L, -1));
        tk_close(L);
        return 1;
    }
    over1 = tkh_frame_end(L, &prof);
    r1 = tk_tonumber(L, -1);
    tk_pop(L, 1);
    printf("f2: over=%d bytes>0=%d allocs>=20=%d hot=%s warn=%d res=%.1f\n",
           over1, prof.stats.bytes > 0 ? 1 : 0, prof.stats.allocs >= 20 ? 1 : 0,
           prof.stats.hot_type, wlog.count, r1);

    /* Detach and ensure allocating frame no longer fires callback. */
    tkh_frame_profiler_detach(L, &prof);
    tk_getfield(L, 1, "allocFrame");
    tk_pushnumber(L, 5.0);
    tkh_frame_begin(&prof);
    if (tk_pcall(L, 1, 1, TK_NOHANDLER) != TK_OK) {
        tk_close(L);
        return 1;
    }
    tkh_frame_end(L, &prof);
    tk_pop(L, 1);
    printf("detached: warn=%d\n", wlog.count);

    tk_close(L);
    return 0;
}
""")
    prof_bin = os.path.join(prof_dir, "prof_host")
    run([
        "cc", "-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror", "-O2",
        "-fsanitize=undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
        f"-I{prof_cdir}",
        f"-I{repo}/libtork/include",
        f"-I{repo}/libtork/src/vm",
        f"-I{repo}/libtork/src/bytecode",
        f"-I{repo}/hosts/torkhost/include",
        os.path.join(prof_cdir, "mod_000.c"),
        prof_host,
        os.path.join(repo, "build/make/hosts/libtorkhost.a"),
        os.path.join(repo, "build/make/aot/libtork_aot.a"),
        os.path.join(repo, "build/make/libtork/libtork.a"),
        "-lm", "-lpthread", "-o", prof_bin,
    ], cwd=repo, env=env)
    prof_lines = run([prof_bin], cwd=repo, env=env).stdout.strip().splitlines()
    assert prof_lines == [
        "f1: over=0 bytes=0 allocs=0 hot=none warn=0 res=7575.0",
        "f2: over=1 bytes>0=1 allocs>=20=1 hot=table warn=1 res=210.0",
        "detached: warn=1",
    ], f"unexpected frame profiler output:\n{prof_lines}"
    print("[ok] tkh_frame_profiler: 0 B on zero-GC struct frame, warns + hot=table on allocating frame (UBSan)")

    # 9. Showcase examples: embed-gear-swarm & embed-obby (`--headless --aot` and `--wasm --aot`)
    swarm_dir = os.path.join(repo, "examples", "embed-gear-swarm")
    obby_dir = os.path.join(repo, "examples", "embed-obby")
    swarm_vm = run(["sh", "run.sh", "--headless"], cwd=swarm_dir, env=env).stdout.strip()
    swarm_aot = run(["sh", "run.sh", "--headless", "--aot"], cwd=swarm_dir, env=env).stdout.strip()
    assert swarm_aot == swarm_vm, f"gear-swarm AOT mismatch:\n{swarm_aot}\nvs VM:\n{swarm_vm}"
    obby_vm = run(["sh", "run.sh", "--headless"], cwd=obby_dir, env=env).stdout.strip()
    obby_aot = run(["sh", "run.sh", "--headless", "--aot"], cwd=obby_dir, env=env).stdout.strip()
    assert obby_aot == obby_vm, f"obby AOT mismatch:\n{obby_aot}\nvs VM:\n{obby_vm}"
    print("[ok] embed-gear-swarm & embed-obby --headless --aot match VM output byte-for-byte")

    if avail.get("web-wasm32"):
        wasm_demo_out = os.path.join(work, "wasm-demos")
        run(["sh", "run.sh", "--wasm", "--aot", "--out", wasm_demo_out], cwd=swarm_dir, env=env)
        assert os.path.isfile(os.path.join(wasm_demo_out, "swarm.js"))
        assert os.path.isfile(os.path.join(wasm_demo_out, "swarm.wasm"))
        run(["sh", "run.sh", "--wasm", "--aot", "--out", wasm_demo_out], cwd=obby_dir, env=env)
        assert os.path.isfile(os.path.join(wasm_demo_out, "obby.js"))
        assert os.path.isfile(os.path.join(wasm_demo_out, "obby.wasm"))
        results["swarm_wasm_aot_bytes"] = os.path.getsize(os.path.join(wasm_demo_out, "swarm.wasm"))
        results["obby_wasm_aot_bytes"] = os.path.getsize(os.path.join(wasm_demo_out, "obby.wasm"))
        print(f"[ok] embed-gear-swarm ({results['swarm_wasm_aot_bytes']/1024:.1f} KiB) & embed-obby ({results['obby_wasm_aot_bytes']/1024:.1f} KiB) --wasm --aot built cleanly")

    print("multi-target AOT tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
