"""Every Tork file of the repository is exactly what `tork fmt` writes
(docs/toolchain/fmt.md).
Usage: fmt_repo.py TORK. Exits 1 on a difference."""
import os
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

# Files whose exact bytes are under test, listed by name.
EXCEPTIONS = {
    "tests/toolchain/fmt/input.tork",      # the formatter's input
    "tests/toolchain/lint/multiline.tork",  # MultilineStatement's deliberate line breaks
}
SKIP_DIRS = ("build", ".git", "node_modules")


def main():
    tork = sys.argv[1]
    bad = []
    for dirpath, dirs, files in os.walk(ROOT):
        rel = os.path.relpath(dirpath, ROOT)
        dirs[:] = [d for d in dirs if os.path.normpath(os.path.join(rel, d)) not in SKIP_DIRS]
        for f in files:
            if not f.endswith(".tork"):
                continue
            path = os.path.normpath(os.path.join(rel, f))
            if path.replace(os.sep, "/") in EXCEPTIONS:
                continue
            r = subprocess.run([tork, "fmt", "--check", os.path.join(ROOT, path)], capture_output=True, text=True)
            if r.returncode != 0:
                bad.append(path)
    for b in bad:
        print("not formatted: " + b)
    if bad:
        sys.exit(1)
    print("every Tork file is formatted")


if __name__ == "__main__":
    main()
