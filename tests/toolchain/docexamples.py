"""Every example in a documentation comment of the standard library's
definition file and of the batteries' sources runs, and each line that calls `print` and ends in
`// text` prints `text` (docs/toolchain/doc.md#markup). Usage: docexamples.py TORK."""
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.join(ROOT, "build", "make", "tests", "docexamples")
FILES = [os.path.join(ROOT, "toolchain", "check", "types.tork")] + sorted(
    glob.glob(os.path.join(ROOT, "libtork", "src", "lib", "*", "*.tork"))) + sorted(
    glob.glob(os.path.join(ROOT, "batteries", "*", "*.tork")) + glob.glob(os.path.join(ROOT, "batteries", "*", "src", "*.tork")))
PRINT = re.compile(r"^.*\b(?:print|dump)\(.*\).*?//\s?(.*)$")


def examples(path):
    """(line, code) of each example: a run of `///     ` lines."""
    block, start, blank = [], 0, False
    for n, line in enumerate(open(path, encoding="utf-8"), 1):
        s = line.strip()
        m = re.match(r"^///     (.*)$", s)
        if m and (block or blank):
            # Markdown: an indented block starts after a blank line, so a
            # list item's continuation is not an example.
            if not block:
                start = n
            block.append(m.group(1))
            continue
        blank = s == "///"
        if block:
            yield start, block
            block = []
    if block:
        yield start, block


def main():
    tork = sys.argv[1]
    os.makedirs(OUT, exist_ok=True)
    bad = count = 0
    for path in FILES:
        for line, code in examples(path):
            count += 1
            want = [PRINT.match(c).group(1) for c in code if PRINT.match(c)]
            src = os.path.join(OUT, "example.tork")
            with open(src, "w", encoding="utf-8") as f:
                f.write("\n".join(code) + "\n")
            r = subprocess.run([tork, "run", src], capture_output=True, text=True)
            got = [l.replace("\t", " ") for l in r.stdout.splitlines()]
            if r.returncode != 0 or got != want:
                bad += 1
                print("%s:%d: the example prints %r, its comments say %r%s" % (
                    os.path.relpath(path, ROOT), line, got, want, (" (" + r.stderr.strip() + ")") if r.stderr else ""))
    if bad:
        sys.exit(1)
    print("%d documentation examples print what their comments say" % count)


if __name__ == "__main__":
    main()
