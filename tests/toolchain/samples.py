#!/usr/bin/env python3
"""Checks that every Tork sample in docs/language/ is formatted
(docs/toolchain/fmt.md): each ```swift block is written to build/make/tests/samples/ and
`tork fmt --check` must print nothing. Usage: samples.py <tork> <outdir>."""
import glob, os, re, subprocess, sys

tork, out = sys.argv[1], sys.argv[2]
here = os.path.dirname(os.path.abspath(__file__))
text = "".join(open(p).read() for p in sorted(glob.glob(os.path.join(here, "..", "..", "docs", "language", "*.md"))))
os.makedirs(out, exist_ok=True)
files = []
for i, block in enumerate(re.findall(r"^```swift\n(.*?)^```", text, re.S | re.M)):
    path = os.path.join(out, "sample%02d.tork" % (i + 1))
    with open(path, "w") as f:
        f.write(block)
    files.append(path)
r = subprocess.run([tork, "fmt", "--check"] + files, capture_output=True, text=True)
if r.stdout or r.returncode != 0:
    sys.stderr.write(r.stdout + r.stderr)
    for path in r.stdout.split():
        got = subprocess.run([tork, "fmt", "-"], input=open(path).read(), capture_output=True, text=True).stdout
        sys.stderr.write("--- %s formats as:\n%s" % (path, got))
    sys.exit(1)
print("docs/language: %d samples formatted" % len(files))
