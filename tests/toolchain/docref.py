"""The reference sections of docs/library/README.md and docs/batteries/*.md
are `tork doc` output (docs/toolchain/doc.md): regenerated into build/ and
compared. Usage: docref.py TORK [--write]; --write updates the pages instead
(a developer's command, never run by make test)."""
import glob
import os
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.join(ROOT, "build", "make", "tests", "docref")
BEGIN, END = "<!-- tork doc begin -->\n", "<!-- tork doc end -->\n"


def battery(name, folder):
    """A battery's reference: its Tork sources, then its definition file."""
    d = os.path.join("batteries", folder)
    srcs = sorted(glob.glob(os.path.join(ROOT, d, "src", "*.tork"))) or [os.path.join(ROOT, d, folder + ".tork")]
    if folder == "math":
        srcs.append(os.path.join(ROOT, d, "math.tork"))
    runs = [["--module", name] + srcs]
    defs = os.path.join(ROOT, d, "types.tork")
    if os.path.exists(defs):
        runs.append((["--module", name] if name == "Math" else []) + ["--definitions", defs])
    return runs


PAGES = {
    "docs/library/README.md": [["--definitions", os.path.join(ROOT, "toolchain", "check", "types.tork")]],
    "docs/batteries/math.md": battery("Math", "math"),
    "docs/batteries/concurrency.md": battery("Concurrency", "concurrency"),
    "docs/batteries/foundation.md": battery("Foundation", "foundation"),
    "docs/batteries/inspect.md": battery("Inspect", "inspect"),
    "docs/batteries/logging.md": battery("Logging", "logging"),
    "docs/batteries/io.md": battery("IO", "io"),
    "docs/batteries/system.md": battery("System", "system"),
    "docs/batteries/testing.md": battery("Testing", "testing"),
}


def generate(tork, runs):
    parts = []
    for args in runs:
        r = subprocess.run([tork, "doc"] + args + ["--fragment"], capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit("tork doc %s failed: %s" % (" ".join(args[:2]), r.stderr))
        parts.append(r.stdout.strip("\n"))
    return "\n\n".join(p for p in parts if p) + "\n"


def main():
    tork = sys.argv[1]
    os.makedirs(OUT, exist_ok=True)
    stale = []
    for rel, runs in PAGES.items():
        generated = generate(tork, runs)
        out = os.path.join(OUT, os.path.basename(os.path.dirname(rel)) + "-" + os.path.basename(rel))
        with open(out, "w", encoding="utf-8") as f:
            f.write(generated)
        path = os.path.join(ROOT, rel)
        page = open(path, encoding="utf-8").read()
        if BEGIN not in page or END not in page:
            sys.exit("%s has no %s block" % (rel, BEGIN.strip()))
        head, rest = page.split(BEGIN, 1)
        current, tail = rest.split(END, 1)
        if "--write" in sys.argv:
            with open(path, "w", encoding="utf-8") as f:
                f.write(head + BEGIN + "\n" + generated + "\n" + END + tail)
        elif current.strip("\n") != generated.strip("\n"):
            stale.append("%s (%s)" % (rel, out))
    if stale:
        sys.exit("these references differ from tork doc's output: %s; run tests/toolchain/docref.py %s --write"
                 % (", ".join(stale), tork))
    if "--write" not in sys.argv:
        print("the library and battery references are tork doc's output")


if __name__ == "__main__":
    main()
