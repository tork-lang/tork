#!/usr/bin/env python3
"""Generates the libtork amalgamation (docs/embedding/README.md).

    python3 libtork/amalgamate.py [outdir]

writes tork.h (every public header) and tork.c (every source file, with each
internal header inlined once where it is first included) into outdir, by
default build/dist/ at the repository root (docs/embedding/README.md). Compile
tork.c with any C99 compiler; the TORK_NO_* macros (torkconf.h) work on it
as on the source folder.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PUBLIC = ["torkconf.h", "tork.h", "tork_lib.h", "tork_compile.h"]
PARTS = ["vm", "lib", "compiler"]
INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"')
# A file-scope static: its name is the identifier before the first ( [ = ;
STATIC = re.compile(r'^(?:[A-Z_]+\s+)*static\b(?:[^=;({]*?|.*\})\s*\b([A-Za-z_]\w*)\s*[\[(=;]')
DEFINE = re.compile(r'^\s*#\s*define\s+([A-Za-z_]\w*)')
# Includes, comments, string and character literals are kept as they are; any other
# identifier is a candidate for renaming unless it follows . or -> (a field).
TOKEN = re.compile(r'^[ \t]*#[ \t]*include[^\n]*|/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|'
                   r'(?P<field>(?:\.|->)\s*)?(?P<id>[A-Za-z_]\w*)', re.S | re.M)


PUSH = "#if defined(__GNUC__) || defined(__clang__)\n#pragma GCC diagnostic push\n" \
       "#pragma GCC diagnostic ignored \"-Wunused-function\"\n#endif\n"
POP = "#if defined(__GNUC__) || defined(__clang__)\n#pragma GCC diagnostic pop\n#endif\n"


def version():
    with open(os.path.join(HERE, "include", "tork.h")) as f:
        m = re.search(r'#define\s+TORK_VERSION\s+"([^"]+)"', f.read())
    return m.group(1) if m else "unknown"


def headers():
    """Every header by name, so an include resolves whatever folder it is in."""
    found = {}
    for d in ["include"] + ["src/" + p for p in PARTS + ["bytecode"]]:
        for f in sorted(os.listdir(os.path.join(HERE, d))):
            if f.endswith(".h"):
                found[f] = os.path.join(HERE, d, f)
    return found


def sources(chunks):
    paths = []
    for part in PARTS:
        paths.extend(os.path.join(HERE, "src", part, f)
                     for f in sorted(os.listdir(os.path.join(HERE, "src", part))) if f.endswith(".c"))
        if part == "lib":
            paths.extend(chunks)
    return paths


def statics(paths):
    """For each source file, its file-scope statics that another source file
    also defines. Separately compiled they never meet; in one file they
    would."""
    defined = {}
    for p in paths:
        with open(p) as f:
            defined[p] = {m.group(1) for m in map(STATIC.match, f) if m}
    return {p: {n for n in names if any(n in defined[q] for q in paths if q != p)}
            for p, names in defined.items()}


def rename(text, names, prefix):
    def sub(m):
        name = m.group("id")
        if name is None or m.group("field") is not None or name not in names:
            return m.group(0)
        return prefix + name
    return TOKEN.sub(sub, text)


def expand(path, found, done, out, names=()):
    """Appends the file to out with its local includes inlined once each.
    In a source file, the clashing statics get the file's prefix and the
    file's own macros are undefined at its end."""
    rel = os.path.relpath(path, ROOT)
    out.append("/* ---- %s ---- */\n" % rel)
    with open(path) as f:
        lines = f.readlines()
    if path.endswith(".c"):
        stem = re.sub(r"^(tklib_|tkc_|tk_)", "", os.path.basename(path)[:-2])
        lines = rename("".join(lines), names, stem + "_").splitlines(True)
    macros = []
    for line in lines:
        m = INCLUDE.match(line)
        if not m:
            d = DEFINE.match(line)
            if d and path.endswith(".c") and d.group(1) not in macros:
                macros.append(d.group(1))
            out.append(line)
            continue
        name = m.group(1)
        if name == "tools/tkt_diagnostics.def":
            # The ordinary compiler needs only the explicit numeric projection.
            # Tooling strings and documentation stay outside the amalgamation.
            with open(os.path.join(HERE, "src/compiler", name)) as registry:
                for entry in registry:
                    allocation = re.match(r'TKT_DIAG\((\w+), (\d+),', entry)
                    if allocation:
                        out.append("    %s = %s,\n" % allocation.groups())
            continue
        if name not in found:
            sys.exit("%s: unknown include \"%s\"" % (rel, name))
        if name not in done:
            done.add(name)
            # A header's inline helpers may go unused in one configuration;
            # included they would not warn, so inlined they do not either.
            out.append(PUSH)
            expand(found[name], found, done, out)
            out.append(POP)
    if out and not out[-1].endswith("\n"):
        out.append("\n")
    out.extend("#undef %s\n" % m for m in macros)


def main():
    args = sys.argv[1:]
    profile = None
    if "--profile" in args:
        idx = args.index("--profile")
        if idx + 1 >= len(args):
            sys.exit("usage: amalgamate.py [--profile header.h] [outdir]")
        profile = os.path.abspath(args[idx + 1])
        del args[idx:idx + 2]
    outdir = args[0] if args else os.path.join(ROOT, "build", "dist")
    os.makedirs(outdir, exist_ok=True)
    chunkdir = os.path.join(os.path.abspath(outdir), "stdlib")
    cmd = ["make", "-s", "-C", HERE, "stdlib-chunks", "BUILD=" + chunkdir]
    if profile:
        cmd.append("TORK_PROFILE_HEADER=" + profile)
    subprocess.run(cmd, check=True)
    found = headers()
    banner = "/*\n** Tork %s, amalgamated from libtork/ by libtork/amalgamate.py.\n" \
             "** Generated: edit the sources, not this file.\n*/\n" % version()

    done, h = set(PUBLIC), [banner]  # tork.c includes tork.h, which has them all
    for name in PUBLIC:
        expand(found[name], found, set(PUBLIC), h)

    c = [banner, '#include "tork.h"\n']
    if profile:
        with open(profile) as pf:
            ptext = pf.read()
        if ptext and not ptext.endswith("\n"):
            ptext += "\n"
        c.append("#ifndef TORK_PROFILE_HEADER\n/* ---- %s ---- */\n%s#endif\n" %
                 (os.path.basename(profile), ptext))
    paths = sources([os.path.join(chunkdir, "stdlib_" + name + ".c") for name in ("table",)])
    names = statics(paths)
    # Sources come part by part (vm, lib, compiler). The compiler's private
    # headers come in with its first file, so leaving the compiler out
    # leaves them out too.
    compiler = os.path.join(HERE, "src", "compiler")
    for p in paths:
        if os.path.dirname(p) == compiler and "#ifndef TORK_NO_COMPILER\n" not in c:
            c.append("#ifndef TORK_NO_COMPILER\n")
        expand(p, found, done, c, names[p])
    c.append("#endif\n")

    for name, text in (("tork.h", h), ("tork.c", c)):
        with open(os.path.join(outdir, name), "w") as f:
            f.write("".join(text))
    print(os.path.join(outdir, "tork.c"))


if __name__ == "__main__":
    main()
