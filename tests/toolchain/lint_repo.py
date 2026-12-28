"""Tork's own library-facing code passes its lint rules (docs/toolchain/lint.md):
the batteries, the standard library's definition file, the examples, and the
agent skill snippets, with the levels of their .torkrc files.
Usage: lint_repo.py TORK."""
import glob
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
STANDARD_SOURCES = sorted(glob.glob(os.path.join("libtork", "src", "lib", "*", "*.tork")))
SKILL_EXAMPLE_SOURCES = sorted(glob.glob(os.path.join("skills", "tork", "examples", "*.tork")))
LINTED = STANDARD_SOURCES + ["batteries", "examples", os.path.join("toolchain", "check", "types.tork")] + SKILL_EXAMPLE_SOURCES
# The checker-backed rules (RedundantConversion, UnusedResult, ...) need tork check.
CHECKED = STANDARD_SOURCES + ["batteries", "examples"] + SKILL_EXAMPLE_SOURCES
SKILL_SAMPLES = os.path.join(ROOT, "build", "make", "tests", "skill-samples")


def run(args, cwd=ROOT):
    r = subprocess.run([os.path.abspath(sys.argv[1])] + args, cwd=cwd, capture_output=True, text=True)
    findings = [line for line in r.stdout.splitlines() if line.startswith(("warn[", "error["))]
    return r, findings


def skill_samples():
    """Tork code blocks inside skills/tork/ (validated with tork fmt & check)."""
    shutil.rmtree(SKILL_SAMPLES, ignore_errors=True)
    os.makedirs(SKILL_SAMPLES)
    skill_root = os.path.join(ROOT, "skills", "tork")
    if not os.path.isdir(skill_root):
        return []
    checked = []
    for page in sorted(glob.glob(os.path.join(skill_root, "**", "*.md"), recursive=True)):
        name = os.path.relpath(page, skill_root).replace(os.sep, "-")[:-3]
        blocks = re.finditer(r'```(?:swift|tork)\n(.*?)```', open(page, encoding="utf-8").read(), re.S)
        for i, m in enumerate(blocks):
            code = m.group(1)
            out = os.path.join(SKILL_SAMPLES, "%s-%02d.tork" % (name, i))
            with open(out, "w", encoding="utf-8") as f:
                f.write(code)
            # Complete program snippets (not Package.tork or types.tork excerpts) are also checked.
            if not code.lstrip().startswith(("Package(", "// Engine/types.tork")):
                checked.append(out)
    return checked


def main():
    failed = []
    r, findings = run(["lint"] + LINTED)
    if findings or r.returncode != 0:
        failed.append("tork lint:\n" + r.stdout + r.stderr)
    r, findings = run(["check"] + CHECKED)
    if findings or r.returncode != 0:
        failed.append("tork check:\n" + r.stdout + r.stderr)
    skill_checked = skill_samples()
    if os.path.isdir(SKILL_SAMPLES) and os.listdir(SKILL_SAMPLES):
        r, _ = run(["fmt", "--check", "."], SKILL_SAMPLES)
        if r.returncode != 0:
            failed.append("skills/tork/ formatting:\n" + r.stdout + r.stderr)
    if skill_checked:
        r, findings = run(["check"] + skill_checked)
        # Allow W1007 (unused helper in standalone reference snippet), fail on any error or other warning.
        bad = [line for line in findings if not line.startswith("warn[W1007]:")]
        if bad:
            failed.append("skills/tork/ check:\n" + "\n".join(bad))
    if failed:
        sys.exit("Tork's own code has lint findings:\n" + "\n".join(failed))
    print("Tork's own code passes its lint rules")


if __name__ == "__main__":
    main()
