#!/usr/bin/env python3
"""docs/embedding/README.md: builds the amalgamation (docs/embedding/README.md) and, from
build/dist/tork.c and tork.h alone, every configuration of docs/embedding/README.md;
runs dist_test.c on each, and checks that each left-out part makes the
machine code smaller. Output goes under build/make/tests/libtork/dist (R5).

    python3 tests/libtork/dist.py
"""
import concurrent.futures
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DIST = os.path.join(ROOT, "build", "dist")
OUT = os.path.join(ROOT, "build", "make", "tests", "libtork", "dist")
CC = os.environ.get("CC", "cc")
LIBS = ["BASE", "COROUTINE", "STRING", "TABLE", "BIT32", "INTEGER",
        "VECTOR", "BUFFER", "UTF8", "OS", "DEBUG"]
# The full build runs first: it saves the bytecode the runtime-only one loads.
CONFIGS = [("full", []), ("no-compiler", ["TORK_NO_COMPILER"]), ("no-task", ["TORK_NO_TASK"]),
           ("switch", ["TORK_USE_COMPUTED_GOTO=0"])] + \
          [("no-" + n.lower(), ["TORK_NO_LIB_" + n]) for n in LIBS]
WARN = ["-std=c99", "-Wall", "-Wextra", "-pedantic", "-Werror"]
# The sanitizers: the Makefiles' SAN when make passes it (a machine where
# AddressSanitizer cannot start uses UBSan alone), else both.
SAN = ["-O1", "-g"] + os.environ.get("SAN", "-fsanitize=address,undefined -fno-sanitize-recover=all").split()


def sh(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit("failed: %s\n%s%s" % (" ".join(cmd), r.stdout, r.stderr))
    return r.stdout


def build(config):
    name, defs = config
    flags = ["-D" + d for d in defs]
    exe = os.path.join(OUT, name)
    obj = os.path.join(OUT, name + ".o")
    # The test host needs POSIX for readdir; the amalgamation itself is C99.
    sh([CC] + WARN + SAN + flags + ["-D_POSIX_C_SOURCE=200809L", "-I" + DIST,
       os.path.join(HERE, "dist_test.c"), os.path.join(DIST, "tork.c"), "-lm", "-o", exe])
    sh([CC] + WARN + ["-O2"] + flags + ["-c", os.path.join(DIST, "tork.c"), "-o", obj])
    text = int(sh(["size", obj]).splitlines()[1].split()[0])
    return name, exe, text


def batteries():
    configs = [("battery-full", []), ("battery-no-compiler", ["TORK_NO_COMPILER"]),
               ("battery-no-math", ["TORK_NO_LIB_MATH"]), ("battery-no-task", ["TORK_NO_TASK"]),
               ("battery-no-base", ["TORK_NO_LIB_BASE"]), ("battery-no-table", ["TORK_NO_LIB_TABLE"])]
    import glob
    sources = [os.path.join(ROOT, "tests/batteries/host.c"), os.path.join(DIST, "tork.c")]
    includes = ["-I" + os.path.join(ROOT, "libtork/include")]
    for battery in ("math", "concurrency", "foundation"):
        includes.append("-I" + os.path.join(ROOT, "batteries", battery, "include"))
        sources += sorted(glob.glob(os.path.join(ROOT, "batteries", battery, "native", "*.c")))
        sources.append(os.path.join(ROOT, "build/make/batteries", battery, "embedded.c"))
    for name, defs in configs:
        exe = os.path.join(OUT, name)
        sh([CC] + WARN + SAN + ["-D" + d for d in defs] + includes + sources + ["-lm", "-o", exe])
        print(name + ": " + sh([exe]).strip())


def main():
    sh([sys.executable, os.path.join(ROOT, "libtork", "amalgamate.py"), DIST])
    bc = os.path.join(OUT, "bytecode")
    os.makedirs(bc, exist_ok=True)
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 4) as ex:
        built = list(ex.map(build, CONFIGS))
    full = built[0][2]
    failed = 0
    for (name, exe, text), (_, defs) in zip(built, CONFIGS):
        r = subprocess.run([exe, os.path.join(ROOT, "tests", "conformance"), bc],
                           capture_output=True, text=True)
        smaller = name in ("full", "switch") or text < full
        print("%-12s %7.1f KB %s" % (name, text / 1024, r.stdout.strip()))
        if r.returncode != 0 or not smaller:
            failed += 1
            sys.stdout.write(r.stderr)
            if not smaller:
                print("  leaving out %s does not shrink the code" % " ".join(defs))
    if failed:
        sys.exit("%d configurations failed" % failed)
    batteries()
    print("all configurations passed")


if __name__ == "__main__":
    main()
