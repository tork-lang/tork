#!/usr/bin/env python3
"""End-to-end tests for Category 1 release hardening (docs/toolchain/build.md):
1. --strip + --symbol-map + `tork symbolicate` (including package relative/@alias/lib imports)
2. --profile <seed> (all 4 TORK_WORD0_LAYOUT variants, amalgamated TORK_NO_COMPILER host)
3. --encrypt (ChaCha20 strings, code words & bundle container; cross-load rejection)
4. --mangle[=safe|strict] + --keep-symbols (inheritance, override, super, labels, enums, Any)

All generated outputs go under the given outdir (R5).
"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("CC", "cc")
WARN = ["-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror"]


def run(cmd, cwd=None, input_text=None, check=True):
    r = subprocess.run(cmd, cwd=cwd, input=input_text, capture_output=True, text=True)
    if check and r.returncode != 0:
        sys.exit(f"FAILED: {' '.join(cmd)}\nstdout:\n{r.stdout}\nstderr:\n{r.stderr}")
    return r


def write_file(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def make_game_package(pkgdir):
    write_file(os.path.join(pkgdir, "Package.tork"), """\
Package(
    name: "Game",
    products: [
        .executable(name: "game", targets: ["App"]),
    ],
    targets: [
        .library(name: "Combat"),
        .executable(name: "App", dependencies: ["Combat"]),
    ]
)
""")
    write_file(os.path.join(pkgdir, ".torkrc"), """\
{
    "aliases": {
        "shared": "./Sources/Combat/Shared"
    }
}
""")
    write_file(os.path.join(pkgdir, "Sources/Combat/Shared/formula.tork"), """\
public func scaleDamage(_ base: Double, factor: Double = 1.5) -> Double {
    return base * factor
}
""")
    write_file(os.path.join(pkgdir, "Sources/Combat/combat.tork"), """\
import "@shared/formula" as Formula

public enum CombatState {
    case idle
    case attacking
}

public class Entity {
    var healthPoints = 100.0
    var state: CombatState = .idle
    var engineHook = 7.0

    func takeDamage(_ amount: Double, critical: Bool = false) -> Double {
        let dmg = critical ? Formula.scaleDamage(amount, factor: 2.0) : amount
        healthPoints -= dmg
        state = .attacking
        return healthPoints
    }
}

public class BossEntity: Entity {
    var armorRating = 0.5

    override func takeDamage(_ amount: Double, critical: Bool = false) -> Double {
        return super.takeDamage(amount * armorRating, critical: critical)
    }
}
""")
    write_file(os.path.join(pkgdir, "Sources/App/helper.tork"), """\
public func triggerCrash() {
    error("BOOM_SECRET_99")
}
""")
    write_file(os.path.join(pkgdir, "Sources/App/main.tork"), """\
import Combat
import "./helper" as Helper

let mode = select(1, ...)
if mode == "crash" {
    Helper.triggerCrash()
}
let boss = Combat.BossEntity()
let rem = boss.takeDamage(20, critical: true)
let raw = Combat.Entity(healthPoints: 50, state: .idle, engineHook: 9)
func readAny(_ obj: Any) -> Double {
    return obj.engineHook
}
let xs = [3, 1, 2]
xs.sort()
let xorVal = Bit32.bitXor(0xFF, 0x0F)
let vec = Vector(1, 2, 3)
print(rem, boss.state == .attacking, raw.healthPoints, readAny(raw), xs[1], xs[3], xorVal, vec.z)
""")
    write_file(os.path.join(pkgdir, "keep.txt"), """\
# Host/engine callback boundary
engineHook
""")


HOST_C = """\
#include <stdio.h>
#include <stdlib.h>
#include "tork.h"

int main(int argc, char **argv) {
    FILE *f;
    long sz;
    char *buf;
    tk_State *L;
    int i, st;
    if (argc < 2 || (f = fopen(argv[1], "rb")) == NULL)
        return 2;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    rewind(f);
    buf = (char *)malloc((size_t)sz);
    if (buf == NULL || fread(buf, 1, (size_t)sz, f) != (size_t)sz)
        return 2;
    fclose(f);
    L = tkL_newstate();
    tk_openlibs(L);
    tkL_openrequire(L);
    st = tkL_loadbundle(L, buf, (size_t)sz);
    free(buf);
    if (st == TK_OK) {
        for (i = 2; i < argc; i++)
            tk_pushstring(L, argv[i]);
        st = tk_pcall(L, argc - 2, 0, TK_NOHANDLER);
    }
    if (st != TK_OK)
        fprintf(stderr, "%s\\n", tk_tostring(L, -1));
    tk_close(L);
    return st == TK_OK ? 0 : 1;
}
"""


def find_seeds_for_layouts(tork, workdir):
    """Find 4 seeds that exercise all 4 TORK_WORD0_LAYOUT values (0, 1, 2, 3)."""
    dummy = os.path.join(workdir, "dummy.tork")
    write_file(dummy, "let x = 1\n")
    found = {}
    seed = 1
    while len(found) < 4 and seed < 1000:
        prof = os.path.join(workdir, f"probe_{seed}.h")
        out = os.path.join(workdir, f"probe_{seed}.tkb")
        run([tork, "build", "--profile", hex(seed), "--profile-out", prof, dummy, "-o", out])
        with open(prof) as f:
            txt = f.read()
        for lay in range(4):
            if f"#define TORK_WORD0_LAYOUT {lay}\n" in txt and lay not in found:
                found[lay] = hex(seed)
                break
        seed += 1
    assert len(found) == 4, f"only found layouts {found}"
    return found


def main():
    tork = os.path.abspath(sys.argv[1])
    outdir = os.path.abspath(sys.argv[2])
    shutil.rmtree(outdir, ignore_errors=True)
    os.makedirs(outdir, exist_ok=True)

    pkgdir = os.path.join(outdir, "pkg")
    make_game_package(pkgdir)

    # Baseline plain output
    plain_out = run([tork, "run", "game"], cwd=pkgdir).stdout.strip()
    assert plain_out == "80\ttrue\t50\t9\t1\t3\t240\t3", f"unexpected baseline: {plain_out!r}"

    # Plain bundle for cross-load rejection tests
    plain_dir = os.path.join(outdir, "plain")
    run([tork, "build", "-o", plain_dir], cwd=pkgdir)
    plain_tkb = os.path.join(plain_dir, "game.tkb")

    # 1. M1 + M4: --strip --mangle --keep-symbols --symbol-map + symbolication
    strip_dir = os.path.join(outdir, "stripped")
    symmap = os.path.join(outdir, "game.map")
    run([tork, "build", "--strip", "--mangle", "--keep-symbols", "keep.txt",
         "--symbol-map", symmap, "-o", strip_dir], cwd=pkgdir)
    strip_tkb = os.path.join(strip_dir, "game.tkb")

    got = run([tork, "run", "--bytecode", strip_tkb]).stdout.strip()
    assert got == plain_out, f"stripped+mangled mismatch: {got!r} != {plain_out!r}"

    with open(strip_tkb, "rb") as f:
        raw = f.read()
    for leaked in (b"Sources/", b"CombatState", b"BossEntity", b"healthPoints",
                   b"takeDamage", b"armorRating", b"triggerCrash", b"scaleDamage", b"attacking"):
        assert leaked not in raw, f"leaked {leaked!r} in stripped+mangled bundle"

    # Crash trace -> tork symbolicate recovers original file & line
    crash = run([tork, "run", "--bytecode", strip_tkb, "crash"], check=False)
    assert crash.returncode != 0 and "#" in crash.stderr and "+" in crash.stderr, crash.stderr
    symd = run([tork, "symbolicate", symmap], input_text=crash.stderr).stdout
    assert "Sources/App/helper.tork:2" in symd, f"symbolication failed: {symd!r}"

    # --mangle=strict fails without --keep-symbols on dynamic Any boundary
    strict_res = run([tork, "build", "--mangle=strict", "-o", os.path.join(outdir, "strict_fail")],
                     cwd=pkgdir, check=False)
    assert strict_res.returncode != 0 and "engineHook" in strict_res.stderr, strict_res.stderr

    # 2 & 3. M2 + M3 across ALL 4 TORK_WORD0_LAYOUT values on amalgamated TORK_NO_COMPILER host
    layouts = find_seeds_for_layouts(tork, os.path.join(outdir, "probe"))
    host_c = os.path.join(outdir, "bundle_host.c")
    write_file(host_c, HOST_C)

    for lay, seed in sorted(layouts.items()):
        ldir = os.path.join(outdir, f"layout_{lay}")
        prof_h = os.path.join(ldir, "prof.h")
        bdir = os.path.join(ldir, "bundle")
        dist_dir = os.path.join(ldir, "dist")
        host_bin = os.path.join(ldir, "host")
        os.makedirs(ldir, exist_ok=True)

        run([tork, "build", "--strip", "--mangle", "--keep-symbols", "keep.txt",
             "--profile", seed, "--profile-out", prof_h, "--encrypt", "-o", bdir], cwd=pkgdir)
        hard_tkb = os.path.join(bdir, "game.tkb")

        with open(hard_tkb, "rb") as f:
            hraw = f.read()
        for secret in (b"TORK", b"TKBN", b"BOOM_SECRET_99", b"engineHook", b"Sources/", b"BossEntity"):
            assert secret not in hraw, f"layout {lay}: leaked {secret!r} in encrypted bundle"

        # Standard VM must reject hardened bundle
        rej1 = run([tork, "run", "--bytecode", hard_tkb], check=False)
        assert rej1.returncode != 0, f"layout {lay}: standard VM accepted profiled bundle!"

        # Amalgamate libtork with profile & compile TORK_NO_COMPILER host
        run([sys.executable, os.path.join(ROOT, "libtork", "amalgamate.py"),
             "--profile", prof_h, dist_dir])
        run([CC] + WARN + ["-O1", "-g", "-fsanitize=undefined", "-fno-sanitize-recover=all",
             "-DTORK_NO_COMPILER", f'-DTORK_PROFILE_HEADER="{prof_h}"',
             "-I" + dist_dir, host_c, os.path.join(dist_dir, "tork.c"), "-lm", "-o", host_bin])

        # Hardened bundle runs identically on profiled host
        hout = run([host_bin, hard_tkb]).stdout.strip()
        assert hout == plain_out, f"layout {lay}: {hout!r} != {plain_out!r}"

        # Profiled host must reject plain bundle
        rej2 = run([host_bin, plain_tkb], check=False)
        assert rej2.returncode != 0, f"layout {lay}: profiled host accepted plain bundle!"

    print("harden tests passed (all 4 word0 layouts, strip+mangle+profile+encrypt+symbolicate)")


if __name__ == "__main__":
    main()
