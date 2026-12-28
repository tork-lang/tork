"""Verify every runnable example in skills/tork/examples/:
- standalone scripts pass `tork check --effects=strict` and `tork run --check-contracts`
- `*_test.tork` files pass `tork check --effects=strict` and `tork test --check-contracts`
- `cli_pkg/` passes `tork check --effects=strict`, `tork run`, and `tork test`
- `structs_aot.tork` builds with `tork build --aot -O 2` and matches VM output verbatim.
Usage: skill_examples.py TORK."""
import glob
import os
import shutil
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
EXAMPLES_DIR = os.path.join(ROOT, "skills", "tork", "examples")
OUT = os.path.join(ROOT, "build", "make", "tests", "skill-examples")


def run(tork, args, cwd=ROOT):
    return subprocess.run([tork] + args, cwd=cwd, capture_output=True, text=True)


def check_clean(tork, args, label, cwd=ROOT):
    r = run(tork, args, cwd=cwd)
    findings = [line for line in r.stdout.splitlines() if line.startswith(("error[", "warn["))]
    if r.returncode != 0 or findings:
        sys.exit("%s failed:\n%s%s" % (label, r.stdout, r.stderr))
    return r


def main():
    tork = os.path.abspath(sys.argv[1])
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(OUT, exist_ok=True)

    scripts = sorted(glob.glob(os.path.join(EXAMPLES_DIR, "*.tork")))
    if not scripts:
        sys.exit("no examples found under " + EXAMPLES_DIR)

    aot_expected = None
    for path in scripts:
        rel = os.path.relpath(path, ROOT)
        check_clean(tork, ["check", "--effects=strict", path], "check " + rel)
        if path.endswith("_test.tork"):
            r = run(tork, ["test", "--check-contracts", path])
            if r.returncode != 0:
                sys.exit("test %s failed:\n%s%s" % (rel, r.stdout, r.stderr))
        else:
            r = run(tork, ["run", "--check-contracts", path])
            if r.returncode != 0:
                sys.exit("run %s failed:\n%s%s" % (rel, r.stdout, r.stderr))
            if os.path.basename(path) == "structs_aot.tork":
                aot_expected = r.stdout

    # Verify the minimal package example.
    pkg_dir = os.path.join(EXAMPLES_DIR, "cli_pkg")
    check_clean(tork, ["check", "--effects=strict"], "check cli_pkg", cwd=pkg_dir)
    for cmd in (["run"], ["test", "--check-contracts"]):
        r = run(tork, cmd, cwd=pkg_dir)
        if r.returncode != 0:
            sys.exit("cli_pkg %s failed:\n%s%s" % (" ".join(cmd), r.stdout, r.stderr))

    # Verify AOT native compilation and output parity on structs_aot.tork.
    aot_src = os.path.join(EXAMPLES_DIR, "structs_aot.tork")
    aot_bin = os.path.join(OUT, "structs_aot")
    r = run(tork, ["build", "--aot", "-O", "2", aot_src, "-o", aot_bin])
    if r.returncode != 0:
        sys.exit("aot build structs_aot.tork failed:\n%s%s" % (r.stdout, r.stderr))
    ar = subprocess.run([aot_bin], capture_output=True, text=True)
    if ar.returncode != 0 or ar.stdout != aot_expected:
        sys.exit("aot run structs_aot mismatch: rc=%d got=%r want=%r stderr=%s" % (
            ar.returncode, ar.stdout, aot_expected, ar.stderr))

    print("%d skill examples + cli_pkg + AOT build verified" % len(scripts))


if __name__ == "__main__":
    main()
