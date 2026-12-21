#!/usr/bin/env python3
"""Checker discovery, complete results and retained JSONL; output under build/."""
import itertools
import errno
import json
import os
from pathlib import Path
import pty
import re
import select
import shutil
import signal
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
TOOL = Path(sys.argv[1]).resolve()


def invoke(args, cwd=ROOT, **kwargs):
    return subprocess.run([str(TOOL), *args], cwd=cwd, capture_output=True, timeout=30, **kwargs)


if len(sys.argv) > 2:
    # The existing conformance/battery gate checks type correctness. Default
    # lint findings now also affect CLI exits; verify that exit independently.
    result = invoke(["check", "--json", *sys.argv[2:]])
    response = json.loads(result.stdout)
    assert "error" not in response["data"], response
    findings = [d for f in response["data"]["files"] for d in f["diagnostics"]]
    assert not [d for d in findings if d["code"].startswith("E")], response
    assert result.returncode == bool(findings)
    print("checker source gate ok")
    sys.exit(0)

OUT = Path(os.environ.get("TORK_CHECK_EVIDENCE", ROOT / "build/make/tests/check-protocol")).resolve()
assert OUT.is_relative_to(ROOT / "build")
WORK = OUT / "workspace"
OUT.mkdir(parents=True, exist_ok=True)
if WORK.exists():
    shutil.rmtree(WORK)
WORK.mkdir()
captures = []


def write(name, source):
    path = WORK / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(source, encoding="utf-8")
    return path


def call(*args, status=0, document=True):
    result = invoke(args, WORK)
    assert result.returncode == status, (args, result.returncode, result.stdout, result.stderr)
    if document:
        response = json.loads(result.stdout)
        captures.append(response)
        return response
    return result


# A file with many imports used many times, and a module that writes thousands
# of distinct fields, stay within the default limits: each import binding and
# each effect path is found by an index, not by a scan of the earlier ones.
for i in range(40):
    write(f"wide/m{i}.tork", f"public func f{i}(_ x: Double) -> Double {{ x + {i} }}\n")
write("wide/imports.tork", "".join(f'import "./m{i}" as M{i}\n' for i in range(40)) +
      "".join(f"print(M{i % 40}.f{i % 40}(1))\n" for i in range(1400)))
write("wide/paths.tork", "var cfg: [String: Double] = [:]\n" + "".join(f"cfg.k{i} = {i}\n" for i in range(3600)))
for name in ("wide/imports.tork", "wide/paths.tork"):
    wide = call("check", "--json", name, status=0)
    assert "error" not in wide["data"], (name, wide["data"].get("error"))
    assert not [d for f in wide["data"]["files"] for d in f["diagnostics"]], wide

# IO battery exports IORead and IOWrite capability effects checked by @forbid.
write("io_effects_ok.tork", """import IO

@forbid(IOWrite)
public async func readOnly(_ path: String) throws -> String {
    return try await IO.readText(path)
}
""")
io_ok = call("check", "--json", "io_effects_ok.tork", status=0)
assert not [d for f in io_ok["data"]["files"] for d in f["diagnostics"]], io_ok

write("io_effects_bad.tork", """import IO

@forbid(IOWrite)
public async func badWrite(_ path: String) throws {
    try await IO.writeText(path, "x")
}
""")
io_bad = call("check", "--json", "io_effects_bad.tork", status=1)
io_bad_codes = [d["code"] for f in io_bad["data"]["files"] for d in f["diagnostics"]]
assert "E1179" in io_bad_codes, io_bad_codes

# Stdlib and batteries expose @pure/@bounded/@ensures and capability effects across modules.
write("stdlib_pure_ok.tork", """import Foundation
import Math

@pure
@bounded
public func pureCompute(_ s: String, _ v: Vector, _ x: Double) -> Double {
    let u = s.uppercased()
    let clamped = Math.clamped(x, 0, 1)
    let eased = Math.Easing.outQuad(clamped)
    let ic = Int.clamped(9i, 0i, 5i)
    let ibits = Int.nonzeroBitCount(ic)
    let bbits = Bit32.nonzeroBitCount(0xF0F0)
    let p = Foundation.Path("/a/b/file.tork")
    let stem = p.stem() ?? ""
    let d = Foundation.Duration.seconds(1)
    let total = d + Foundation.Duration.milliseconds(500)
    return Math.abs(#u + #stem + Vector.magnitude(v) + eased + bbits + Double(ibits) + total.seconds)
}
""")
pure_ok = call("check", "--json", "stdlib_pure_ok.tork", status=0)
assert not [d for f in pure_ok["data"]["files"] for d in f["diagnostics"]], pure_ok

write("stdlib_effects_bad.tork", """import Foundation
import Logging
import Math
import System

@forbid(Console)
public func noPrint() { print("hi") }

@forbid(Clock)
public func noClock() -> Double { OS.clock() }

@forbid(Random)
public func noRand() -> Double { Math.random() }

@forbid(Random)
public func noUUID() -> Foundation.UUID { Foundation.UUID() }

@forbid(Log)
public func noLog() {
    let log = Logging.Logger("app")
    log.info("hi")
}

@forbid(ProcessSpawn)
public func noSpawn() throws {
    let _ = try System.Process.launch("true", [])
}

@forbid(ProcessExit)
public func noExit() {
    System.exit(0)
}
""")
eff_bad = call("check", "--json", "stdlib_effects_bad.tork", status=1)
eff_bad_codes = [d["code"] for f in eff_bad["data"]["files"] for d in f["diagnostics"]]
assert eff_bad_codes.count("E1179") == 7, eff_bad_codes

# Dictionary reads are optional while stores and array reads retain their contracts.
write("dictionary.tork", """
let values: [String: Double] = [:]
let unsafe: Double = values["missing"]
values["missing"] = nil
values["missing"] = "bad"
let safe: Double = values["missing"] ?? 0
let array: [Double] = [1]
let element: Double = array[1]
let optional: [String: Double?] = [:]
let flattened: Double? = optional["missing"]
if let value = values["missing"] { let n: Double = value; print(n) }
let field: Double = values.missing
values.missing = nil
values.missing = "bad"
typealias Map<T> = [String: T]
let generic: Map<Double> = [:]
let substituted: Double = generic["missing"]
let inferred = [2: 1]
let inferredRead: Double = inferred[2]
let inferredArray = [1, 2]
let arrayRead: Double = inferredArray[1]
let shape: { value: Double } = [value: 1]
let declared: Double = shape.value
print(unsafe, safe, element, flattened, field, substituted, inferredRead, arrayRead, declared)
""")
dictionary = call("check", "--json", "dictionary.tork", status=1)
errors = [d for f in dictionary["data"]["files"] for d in f["diagnostics"] if d["code"].startswith("E")]
assert [d["code"] for d in errors] == ["E1001", "E1002", "E1001", "E1002", "E1001", "E1001"], errors
(WORK / "dictionary.tork").unlink()

# A host module is typed from the files its package lists, in packages that
# depend on it by path (docs/toolchain/packages.md#types-of-host-modules);
# elsewhere it is Any, and a dependency that cannot be read fails the check.
write("hosted/framework/Package.tork", """let package = Package(
    name: "Widgets",
    types: [Widgets: ["types.tork", "widgets.tork"]],
)
""")
write("hosted/framework/types.tork", "let make: (String, size: Double? = nil, bold: Bool? = nil) -> String\n")
write("hosted/framework/widgets.tork", "let W = ...\nW.version = 1.0\n")
# The framework is reached directly and through a second package; it is one
# package, read once (docs/toolchain/packages.md#dependencies).
write("hosted/app/Package.tork", 'let package = Package(name: "app", dependencies: [.package(path: "../framework"), .package(path: "../middle")])\n')
write("hosted/middle/Package.tork", 'let package = Package(name: "middle", dependencies: [.package(path: "../framework")])\n')
write("hosted/app/main.tork", """import Widgets
let a: String = Widgets.make("a", bold: true, size: 2)
let b = Widgets.make("a", sise: 2)
let c: Double = Widgets.version
let d: String = Widgets.version
print(a, b, c, d)
""")
# A group of labeled parameters is declared once and pasted into function
# types, also through another group
# (docs/language/type-annotations.md#groups-of-labeled-parameters).
write("hosted/framework/groups.tork", """typealias Frame = (width: Double? = nil, height: Double? = nil)
typealias Box = (...Frame, padding: Double? = nil)
let label: (String, ...Box, font: String? = nil) -> String
""")
write("hosted/framework/Package.tork", """let package = Package(
    name: "Widgets",
    types: [Widgets: ["types.tork", "widgets.tork"], Boxes: ["groups.tork"], Routes: .source("Scripts/routes.tork")],
)
""")
# A module the host registers from Tork source is typed from that file's
# interface, its own imports relative to it.
write("hosted/framework/Scripts/units.tork", "public func meters(_ x: Double) -> Double { x }\n")
write("hosted/framework/Scripts/routes.tork", """import "./units" as Units
public class Route {
    var length: Double = 0
    init(_ length: Double) { self.length = length }
}
public func find(_ from: Double, _ to: Double) -> Route { Route(Units.meters(to - from)) }
public typealias Leg = { from: Double, to: Double }
""")
# A name declared only as a type is selected for annotations; reading it as a
# value is an error at the read (docs/language/modules.md#selective-imports).
write("hosted/app/routes.tork", """import Routes
import Routes.Leg
let r = Routes.find(1, 3)
let n: Double = r.length
let s: String = r.length
let t = Routes.lost(1)
let g: Leg = 1
let h = Leg
print(n, s, t, g, h)
""")
routed = call("check", "--json", "hosted/app/routes.tork", status=1)
codes = [(d["code"], d["range"]["start"]["line"]) for f in routed["data"]["files"] for d in f["diagnostics"]
         if d["code"].startswith("E")]
assert codes == [("E1002", 4), ("E1011", 5), ("E1002", 6), ("E1011", 7)], codes
write("hosted/app/boxes.tork", """import Boxes
let a: String = Boxes.label("a", font: "x", height: 2, padding: 1)
let b = Boxes.label("a", hieght: 2)
let c = Boxes.label("a", padding: "wide")
let d: Boxes.Frame = 1
typealias Pair = (Double, b: Double)
typealias Size = (width: Double? = nil)
let e: (String, ...Size, width: Double?) -> () = { (s) in print(s) }
print(a, b, c, d, e)
""")
grouped = call("check", "--json", "hosted/app/boxes.tork", status=1)
codes = [(d["code"], d["range"]["start"]["line"]) for f in grouped["data"]["files"] for d in f["diagnostics"]
         if d["code"].startswith("E")]
assert sorted(codes, key=lambda c: c[1]) == [("E1025", 2), ("E1002", 3), ("E1173", 4), ("E1173", 5),
                                            ("E1174", 7)], codes
write("hosted/lone.tork", "import Widgets\nlet x: Double = Widgets.anything()\nprint(x)\n")
write("hosted/broken/Package.tork", 'let package = Package(name: "broken", dependencies: [.package(path: "../missing")])\n')
write("hosted/broken/main.tork", "import Widgets\nprint(Widgets)\n")
hosted = call("check", "--json", "hosted/app/main.tork", status=1)
codes = [(d["code"], d["range"]["start"]["line"]) for f in hosted["data"]["files"] for d in f["diagnostics"]
         if d["code"].startswith("E")]
assert codes == [("E1025", 2), ("E1002", 4)], codes
lone = call("check", "--json", "hosted/lone.tork")
assert not [d for f in lone["data"]["files"] for d in f["diagnostics"] if d["code"].startswith("E")], lone
broken = call("check", "--json", "hosted/broken/main.tork", status=2)
assert broken["data"]["error"]["reason"] == "unavailable-input", broken
assert "broken/Package.tork: no dependency folder" in broken["data"]["error"]["message"], broken
# A definition names another package's types through its own package's
# dependencies; a package that does not depend on it gets Any, even after
# another file imported the module (docs/toolchain/packages.md#types-of-host-modules).
write("hosted/engine/Package.tork", 'let package = Package(name: "engine", types: [Engine: ["types.tork"]])\n')
write("hosted/engine/types.tork", "protocol Component {\n    var enabled: Bool\n}\nlet find: (String) -> Component\n")
write("hosted/physics/Package.tork", 'let package = Package(name: "physics", dependencies: [.package(path: "../engine")], '
      'types: [Physics: ["types.tork"]])\n')
write("hosted/physics/types.tork", "import Engine.{ Component }\nprotocol Body: Component {\n    var mass: Double\n}\n"
      "let body: (String) -> Body\n")
write("hosted/rogue/Package.tork", 'let package = Package(name: "rogue", types: [Rogue: ["types.tork"]])\n')
write("hosted/rogue/types.tork", "import Engine.{ Component }\nlet thing: () -> Component\n")
write("hosted/game/Package.tork", 'let package = Package(name: "game", dependencies: [.package(path: "../physics"), '
      '.package(path: "../rogue")])\n')
write("hosted/game/main.tork", """import Engine
import Physics
import Rogue
let b = Physics.body("x")
let m: Double = b.mass
let w: String = b.enabled
let r: String = Rogue.thing().enabled
print(m, w, r, Engine.find("y"))
""")
# A namespace's modules are imported one at a time, typed and called plainly
# (docs/language/modules.md#sub-modules).
write("hosted/store/Package.tork", """let package = Package(
    name: "store",
    types: [Store: [Cart: .source("Scripts/cart.tork"), Money: .source("Scripts/money.tork")]],
)
""")
write("hosted/store/Scripts/money.tork", "public typealias Amount = { cents: Double }\n"
      "public func amount(_ c: Double) -> Amount { return [cents: c] }\n")
write("hosted/store/Scripts/cart.tork", "import Store.Money\npublic func total(_ a: Money.Amount, _ b: Money.Amount) -> "
      "Money.Amount { return Money.amount(a.cents + b.cents) }\n")
write("hosted/shop/Package.tork", 'let package = Package(name: "shop", dependencies: [.package(path: "../store")])\n')
write("hosted/shop/main.tork", """import Store.Money
import Store.Cart
import Store
let a: Money.Amount = Money.amount(2)
let b = Cart.total(a, Money.amount(3))
let c: String = b.cents
let d: String = Store.Money.amount(1).cents
let f: Money.Price = a
let g = Store.Basket
print(c, d, f, g)
""")
# Without the namespace's own import, uses still read the selected module.
write("hosted/shop/selected.tork", "import Store.Money\nlet bad: String = Money.amount(2)\nprint(bad)\n")
for path, expected in (("hosted/game/main.tork", [("E1002", 5)]),
                       ("hosted/shop/main.tork", [("E1002", 5), ("E1002", 6), ("E1043", 7), ("E1011", 8)]),
                       ("hosted/shop/selected.tork", [("E1002", 1)])):
    result = call("check", "--json", path, status=1)
    codes = [(d["code"], d["range"]["start"]["line"]) for f in result["data"]["files"] for d in f["diagnostics"]
             if d["code"].startswith("E")]
    assert codes == expected, (path, codes)
shutil.rmtree(WORK / "hosted")

# Finite coverage uses whole enum variants, nil and literals; guards stay partial.
write("switch.tork", """
enum Status { case idle; case busy(Double) }
func missing(_ x: Status?) {
    switch x { case .idle: print(1); case .busy(let n): print(n) }
}
func guarded(_ x: Status) {
    switch x { case .idle: print(1); case .busy(let n) where n > 0: print(n) }
}
func good(_ x: Status?) -> Double {
    switch x { case .idle: return 0; case .busy(let n): return n; case nil: return 1 }
}
func boolean(_ x: Bool) {
    switch x { case true: print(1); case true: print(2); case false: print(3) }
}
func literals(_ x: "a" | "b" | Nil) {
    switch x { case "a": print(1); case "b": print(2) }
}
func restricted(_ x: Status) {
    switch x { case .idle: print(1); case .busy(0): print(2) }
}
func open(_ x) { switch x { case 1: print(1) } }
func defaults(_ x: Status) { switch x { case .idle: print(1); default: print(2) } }
func deadDefault(_ x: Bool) -> Double {
    switch x { case true: return 1; case false: return 0; default: print(0) }
}
func deadPayload(_ x: Status) -> Double {
    switch x { case .idle: return 0; case .busy(let n): return n; case .busy(1): print(1) }
}
enum Raw: Double { case a = 1; case b = 2 }
func rawPattern(_ x: Raw) -> Double {
    switch x { case 1: return 1; case 2: return 2 }
}
func typePattern(_ x: Bool?) -> Double {
    switch x { case is Bool: return 1; case nil: return 0 }
}
""")
coverage = call("check", "--json", "switch.tork", status=1)
findings = [d for f in coverage["data"]["files"] for d in f["diagnostics"]]
assert [d["code"] for d in findings if d["code"].startswith("E")] == ["E1003"] * 4, findings
assert len([d for d in findings if d["code"] == "W1025" and d.get("related")]) == 1, findings
assert [r["message"] for d in findings if d["code"] == "W1025" for r in d.get("related", [])] == ["first covered here"], findings
assert not any(d["code"] == "W1015" for d in findings), findings
for severity in ("off", "warning", "error"):
    write(".torkrc", json.dumps({"lint": {"*": "off", "W1025": severity}}))
    configured = call("check", "--json", "switch.tork", status=1)
    duplicates = [d for f in configured["data"]["files"] for d in f["diagnostics"] if d["code"] == "W1025"]
    assert len(duplicates) == (severity != "off"), configured
    if duplicates:
        assert duplicates[0]["severity"] == severity
(WORK / ".torkrc").unlink()
(WORK / "switch.tork").unlink()

# Checker-backed lint (docs/toolchain/lint.md): a redundant conversion with its
# fix, a nil read on one path of an unannotated var, an unused new instance and
# an unused method result; Any, a typed var and a used instance are not reported.
write("backed.tork", """class Counter {
    var n: Double = 0
    func next() -> Double {
        n += 1
        return n
    }
}
func run(_ ready: Bool, _ c: Counter, _ e: Any) -> String {
    let s: String = "a"
    var label
    if ready {
        label = "go"
    }
    print(label, String(s .. "b"), String(e), Double(2.5))
    c.next()
    Counter()
    let _ = Counter()
    return String(s)
}
print(run(true, Counter(), 1))
""")
backed = call("check", "--json", "backed.tork", status=1)
found = [(d["code"], d["range"]["start"]["line"]) for f in backed["data"]["files"] for d in f["diagnostics"]]
assert sorted(found) == [("W1001", 14), ("W1001", 15), ("W1018", 13), ("W1028", 13), ("W1028", 13), ("W1028", 17)], found
redundant = [d for f in backed["data"]["files"] for d in f["diagnostics"] if d["code"] == "W1028"]
assert any("Double" in d["message"] for d in redundant) and all("Any" not in d["message"] for d in redundant), redundant

# tork lint --fix applies the safe fixes and formats the file
# (docs/toolchain/lint.md#fixes); what is not safe or not fixable stays reported.
write("fixme.tork", """import Missing
func read_file() -> String { "x" }
let name = "n"
let total = String(name .. "x") .. read_file()
let items = [1, 2, 3]
for i in 1...#items { print(items[i]) }
let unused = 0
print(total, items)
do { print(1) } catch { }
""")
fixed = invoke(["lint", "--fix", "fixme.tork"], WORK)
assert fixed.returncode == 0, (fixed.stdout, fixed.stderr)
assert (WORK / "fixme.tork").read_text() == """func readFile() -> String { "x" }
let name = "n"
let total = (name .. "x") .. readFile()
let items = [1, 2, 3]
for item in items { print(item) }
let _unused = 0
print(total, items)
do { print(1) } catch { }
""", (WORK / "fixme.tork").read_text()
out = fixed.stdout.decode()
assert out.count(" fixed: ") == 5 and "warn[W1029]" in out, out
assert invoke(["fmt", "--check", "fixme.tork"], WORK).returncode == 0
(WORK / "backed.tork").unlink()
(WORK / "fixme.tork").unlink()

# UnusedImport in a group removes only the unused names, and the statement
# when none is used (docs/language/modules.md#selective-imports).
write("groups.tork", "import Foundation.{JSON, Set, Duration}\nimport Foundation.{\n    Date,\n    UUID,\n}\nimport Foundation.{Data, Path}\nprint(Set, Date)\n")
assert invoke(["lint", "--fix", "groups.tork"], WORK).returncode == 0
assert (WORK / "groups.tork").read_text() == "import Foundation.{ Set }\nimport Foundation.{\n    Date,\n}\nprint(Set, Date)\n", (WORK / "groups.tork").read_text()
(WORK / "groups.tork").unlink()

# E1168's fix declares a written let table var (docs/language/variables.md#constant-tables).
write("letvar.tork", "func f() {\n    let xs = [1]\n    xs.append(2)\n    print(xs)\n}\nf()\n")
assert invoke(["lint", "--fix", "letvar.tork"], WORK).returncode == 0
assert (WORK / "letvar.tork").read_text() == "func f() {\n    var xs = [1]\n    xs.append(2)\n    print(xs)\n}\nf()\n"
(WORK / "letvar.tork").unlink()

# Discovery must not touch a malformed configuration or execute a manifest.
write(".torkrc", "invalid configuration")
roothelp = call("--help", document=False).stdout.decode()
for command in ("repl", "run", "build", "test", "bench", "disasm", "new", "fmt", "lint", "check", "lsp", "doc", "debug"):
    assert "tork " + command in roothelp
for entry in ("check --help", "check --help --json", "check --schema", "check --stdio", "check --explain", "check --verify"):
    assert entry in roothelp
assert "--exe" not in roothelp and "Content-Length" in roothelp
humanhelp = call("check", "--help", document=False).stdout.decode()
helpdoc = call("check", "--help", "--json")
assert helpdoc["type"] == "help.response"
metadata = helpdoc["data"]
assert metadata["schemas"] == ["check.request", "check.response", "explain.request", "explain.response",
                               "verify.request", "verify.response", "fix", "help.response"]
assert metadata["session"]["operations"] == ["check", "explain", "verify"]
for s in metadata["usage"] + metadata["session"]["rules"] + list(metadata["options"].values()):
    assert s in humanhelp
full = call("check", "--schema")
schemas = {name: call("check", "--schema", name) for name in metadata["schemas"]}
for name, schema in [("full", full), *schemas.items()]:
    (OUT / (name + ".schema.json")).write_text(json.dumps(schema, indent=2))
    assert schema["$schema"] == "https://json-schema.org/draft/2020-12/schema"

    def references(value):
        if isinstance(value, dict):
            for key, item in value.items():
                if key == "$ref":
                    assert item.startswith("#/$defs/") and item[8:] in schema["$defs"]
                references(item)
        elif isinstance(value, list):
            for item in value:
                references(item)

    references(schema)
assert {item["$ref"] for item in full["oneOf"]} == {"#/$defs/" + name for name in schemas}
write("Package.tork", 'error("discovery must never execute this")\n')
assert call("check", "--help", "--json") == helpdoc
assert call("check", "--schema") == full
(WORK / "Package.tork").unlink()

# Every combination in the installed option matrix, plus exact selectors and
# unavailable operations, must fail before the bad configuration is read.
invalid = [
    ["--help", "extra"], ["--help", "--json"], ["--json"],
    ["check"], ["check", "--json"], ["check", "--unknown"],
    ["check", "--json=1"], ["check", "--effects"], ["check", "--effects="],
    ["check", "--effects", "--json"], ["check", "--effects", "strict"],
    ["check", "--effects=strict"], ["check", "--effects=other"],
    ["check", "--explain"], ["check", "--explain", "a.tork"], ["check", "--explain", "a.tork:1"],
    ["check", "--explain", "a.tork:0:1"], ["check", "--explain", "a.tork:1:x"], ["check", "--explain", ":1:1"],
    ["check", "--explain", "a.tork:1:1", "path"], ["check", "--explain", "a.tork:1:1", "--stdio"],
    ["check", "--explain", "a.tork:1:1", "--"], ["check", "--explain", "a.tork:1:1", "--help"],
    ["check", "--explain", "a.tork:1:1", "--explain", "a.tork:1:1"], ["check", "--verify"],
    ["check", "--verify", "p.diff", "--stdio"], ["check", "--verify", "p.diff", "--explain", "a.tork:1:1"],
    ["check", "--verify", "p.diff", "--schema"], ["check", "--verify", "p.diff", "--verify", "q.diff"],
    ["check", "--help", "--verify", "patch.diff"], ["check", "--version"],
    ["check", "--json", "--json"], ["check", "--effects=gradual", "--effects", "gradual"],
    ["check", "--effects=strict", "--effects=gradual", "a.tork"],
]
flags = ["--json", "--stdio", "--help", "--schema", "--effects=gradual", "--"]
for a, b in itertools.combinations(flags, 2):
    if {a, b} not in ({"--json", "--help"}, {"--json", "--effects=gradual"}, {"--stdio", "--effects=gradual"}, {"--json", "--"}, {"--effects=gradual", "--"}):
        # -- ends parsing; only test it last in invalid combinations.
        invalid.append(["check", *sorted((a, b), key=lambda s: s == "--")])
for mode in ("--help", "--schema", "--stdio"):
    invalid.append(["check", mode, "some-path"])
for name in ("edit", "repair.request", "check", "Check.request", "*", "1"):
    invalid.append(["check", "--schema", name])
for args in invalid:
    result = call(*args, status=2, document=False)
    assert not result.stdout and result.stderr, (args, result)
    assert b".torkrc" not in result.stderr, (args, result.stderr)
assert call("check", "--json", "--help") == helpdoc
for args in (["check", "--effects=gradual", "--stdio"], ["check", "--stdio"]):
    result = invoke(args, WORK, input=b"")
    assert result.returncode == 0 and not result.stdout and not result.stderr

write(".torkrc", '{"lint":{"*":"off"}}')
write("src/main.tork", "print(1)\n")
write("clean.tork", "print(1)\n")
write("-dash.tork", "print(1)\n")
for args in (("check", "--json", "src/main.tork"), ("check", "src/main.tork", "--json"),
             ("check", "--json", "--effects", "gradual", "src/main.tork"),
             ("check", "--effects=gradual", "src/main.tork", "--json"),
             ("check", "--json", "--", "-dash.tork")):
    response = call(*args)
    assert response["data"]["files"][0]["diagnostics"] == []
for args in (("check", "--json", "-dash.tork"),):
    assert not call(*args, status=2, document=False).stdout
(WORK / "empty").mkdir()
assert call("check", "--json", "empty")["data"]["files"] == []
(OUT / "external.tork").write_text("print(1)\n")
external = call("check", "--json", "--", "-dash.tork", "../external.tork", "../workspace/clean.tork")
assert [f["file"] for f in external["data"]["files"]] == ["-dash.tork", "../external.tork", "clean.tork"]
for path in ("no-file.tork", "-"):
    response = call("check", "--json", path, status=2)
    assert set(response["data"]) == {"error"} and response["data"]["error"]["reason"] == "unavailable-input"
unreadable = write("unreadable.tork", "print(1)\n")
unreadable.chmod(0)
try:
    if not os.access(unreadable, os.R_OK):
        assert call("check", "--json", "unreadable.tork", status=2)["data"]["error"]["reason"] == "unavailable-input"
finally:
    unreadable.chmod(0o600)
rawpath = os.fsencode(WORK) + b"/\xff.tork"
created_raw = False
try:
    with open(rawpath, "wb") as f:
        f.write(b"print(1)\n")
    created_raw = True
except OSError as e:
    assert e.errno in (errno.EILSEQ, errno.EINVAL), e
try:
    result = invoke(["check", "--json", b"\xff.tork"], WORK)
    assert result.returncode == 2 and set(json.loads(result.stdout)["data"]) == {"error"}
finally:
    if created_raw:
        os.unlink(rawpath)

write("lib/bad.tork", 'public let answer: Double = "bad"\n')
write("src/main.tork", 'import "../lib/bad" as Bad\nlet value: Double = Bad.answer\nplugin()\nplugin()\n')
write('escape"\\雪.tork', 'let emoji = "😀"; let bad: Double = "a\\\"b"\nprint(emoji, bad)\n')
(WORK / "lib/loop").symlink_to(WORK / "lib", target_is_directory=True)
(WORK / "src/alias.tork").symlink_to(WORK / "lib/bad.tork")
response = call("check", "--json", "src", "src/main.tork", "lib", "clean.tork", 'escape"\\雪.tork', status=1)
files = response["data"]["files"]
assert [f["file"] for f in files] == sorted({f["file"] for f in files})
grouped = {f["file"]: f for f in files}
assert set(grouped) == {"lib/bad.tork", "src/main.tork", "clean.tork", 'escape"\\雪.tork'}
assert grouped["clean.tork"]["diagnostics"] == []
assert grouped["lib/bad.tork"]["diagnostics"][0]["code"] == "E1002"
assert grouped["src/main.tork"]["diagnostics"] == []
assert [item["reason"] for item in grouped["src/main.tork"]["limitations"]] == ["unknown-effects"]
unicode = grouped['escape"\\雪.tork']["diagnostics"][0]
source = (WORK / 'escape"\\雪.tork').read_text()
offset = source.index('"a\\\"b"')
assert unicode["range"]["start"] == {"line": 0, "character": len(source[:offset].encode("utf-16-le")) // 2}
assert '"' in unicode["message"]
assert call("check", "--json", "clean.tork", "no-file.tork", status=2)["data"].keys() == {"error"}
write("missing.tork", 'import "./absent" as Absent\nprint(Absent)\n')
assert call("check", "--json", "missing.tork", status=2)["data"]["error"]["reason"] == "missing-dependency"
write("dynamic.tork", "plugin()\n")
assert call("check", "--json", "dynamic.tork")["data"]["files"][0]["diagnostics"] == []
for module in ("Foundation", "HostModule"):
    write("module-name.tork", f'import "{module}" as Native\nprint(Native)\n')
    assert call("check", "--json", "module-name.tork")["data"]["files"][0]["diagnostics"] == []
for severity in ("warning", "error"):
    write(".torkrc", json.dumps({"lint": {"*": "off", "W1008": severity}}))
    write("warning.tork", "import NeverUsed\n")
    finding = call("check", "--json", "warning.tork", status=1)["data"]["files"][0]["diagnostics"][0]
    assert finding["code"] == "W1008" and finding["severity"] == severity
    human = call("check", "warning.tork", status=1, document=False).stdout.decode()
    assert human.startswith(("warn" if severity == "warning" else "error") + "[W1008]: ")
write(".torkrc", "{")
assert call("check", "--json", "clean.tork", status=2)["data"]["error"]["reason"] == "unavailable-input"
write(".torkrc", '{"lint":{"Nonexistent":"warning"}}')
assert set(call("check", "--json", "clean.tork", status=2)["data"]) == {"error"}
write(".torkrc", '{"lint":{"*":"off"}}')


class Session:
    def __init__(self):
        self.p = subprocess.Popen([str(TOOL), "check", "--stdio", "--effects", "gradual"], cwd=WORK,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def request(self, request):
        data = request if isinstance(request, bytes) else json.dumps(request).encode() + b"\n"
        self.p.stdin.write(data)
        self.p.stdin.flush()
        assert select.select([self.p.stdout], [], [], 20)[0], "checker response timed out"
        line = self.p.stdout.readline()
        assert line.endswith(b"\n"), (line, self.p.poll())
        response = json.loads(line)
        kind = (json.loads(request) if isinstance(request, bytes) else request).get("type", "")
        assert response["type"] == kind.replace(".request", ".response") and set(response) == {"type", "data"}
        captures.append(response)
        return response

    def close(self):
        self.p.stdin.close()
        assert self.p.wait(timeout=20) == 0, self.p.stderr.read()
        assert not self.p.stdout.read(), "unsolicited JSONL output"


session = Session()
for example in metadata["examples"]:
    # The explain and verify examples' snapshots are documented placeholders.
    data = session.request(example)["data"]
    assert "error" not in data if example["type"] == "check.request" else data["error"]["reason"] == "stale-snapshot"
assert session.request({"type": "check.request", "data": {"files": ["empty"]}})["data"]["files"] == []
invalid_requests = [
    {"type": "check.request"}, {"type": "check.request", "data": None},
    {"type": "check.request", "data": {}}, {"type": "check.request", "data": {"files": []}},
    {"type": "check.request", "data": {"files": [""]}}, {"type": "check.request", "data": {"files": [1]}},
    {"type": "check.request", "data": {"files": ["clean.tork"], "snapshot": "token"}},
    {"type": "check.request", "data": {"files": ["clean.tork"], "effects": "gradual"}},
    {"type": "check.request", "data": {"files": ["clean.tork"]}, "id": 1},
    b'{"type":"check.request","data":{"files":["clean.tork"],"files":["other"]}}\n',
    b'{"type":"check.request","type":"check.request","data":{"files":["clean.tork"]}}\n',
    b'{"type":"check.request","data":{"files":["clean.tork"],"files\\u0000":["other"]}}\n',
    b'{"type":"check.request","data":{"files":[1e9999]}}\n',
    ('{"type":"check.request","data":{"files":[' + '1' * 100 + ']}}\n').encode(),
    {"type": "explain.request", "data": {}},
    {"type": "explain.request", "data": {"snapshot": "s", "at": {"file": "a.tork", "range": {"start": {"line": -1, "character": 0}, "end": {"line": 0, "character": 0}}}}},
    {"type": "explain.request", "data": {"snapshot": "s", "at": {"file": "a.tork", "range": {"start": {"line": 0, "character": 0.5}, "end": {"line": 0, "character": 1}}}}},
    {"type": "explain.request", "data": {"snapshot": "s", "at": {"file": "a.tork", "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}}}, "code": "E1"}},
    {"type": "explain.request", "data": {"snapshot": "s", "at": {"file": "a.tork", "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0, "x": 1}}}}},
    {"type": "verify.request", "data": {}}, {"type": "verify.request", "data": {"snapshot": "s", "edits": []}},
    {"type": "verify.request", "data": {"snapshot": "s", "edits": [{"file": "a.tork", "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}}}]}},
    {"type": "verify.request", "data": {"snapshot": "s", "edits": [{"file": "a.tork", "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}}, "text": "", "behavior": "changes"}]}},
]
for request in invalid_requests:
    response = session.request(request)
    assert set(response["data"]) == {"error"} and response["data"]["error"]["reason"] == "invalid-request"
assert session.request({"type": "check.request", "data": {"files": ["clean.tork\0suffix"]}})["data"]["error"]["reason"] == "unavailable-input"

# Explain answers from the latest snapshot without changing the session's
# results, agrees with the one-shot forms, and rejects stale snapshots and
# locations outside the checked sources.
names = 'func nameLength(_ names: [String: String], _ id: String) -> Double {\n    let name = names[id]\n    return #name\n}\n_ = nameLength([:], "a")\n'
write("names.tork", names)
names_check = {"type": "check.request", "data": {"files": ["names.tork"]}}
checked = session.request(names_check)["data"]
at = {"file": "names.tork", "range": {"start": {"line": 2, "character": 11}, "end": {"line": 2, "character": 16}}}
explain = lambda snapshot, where, **extra: session.request({"type": "explain.request", "data": {"snapshot": snapshot, "at": where, **extra}})["data"]
explained = explain(checked["snapshot"], at, code="E1001")
assert explained["inferred"] == "String?" and len(explained["choices"]) == 3, explained
assert explained["facts"][0]["at"] == {"file": "names.tork", "range": {"start": {"line": 1, "character": 15}, "end": {"line": 1, "character": 24}}}
latest = session.request(names_check)["data"]
assert latest["files"] == checked["files"] and latest["snapshot"] != checked["snapshot"]
oneshot = call("check", "--json", "--explain", "names.tork:3:12")
assert oneshot["type"] == "explain.response"
assert {k: v for k, v in oneshot["data"].items() if k != "snapshot"} == {k: v for k, v in explained.items() if k != "snapshot"}
human = call("check", "--explain", "names.tork:3:12", document=False).stdout.decode()
assert "name has type String?" in human and "(names.tork:2:16)" in human and "No files changed." in human
assert explain(checked["snapshot"], at)["error"]["reason"] == "stale-snapshot"
assert explain(latest["snapshot"], dict(at, range={"start": {"line": 40, "character": 0}, "end": {"line": 40, "character": 0}}))["error"]["reason"] == "invalid-location"
assert explain(latest["snapshot"], dict(at, file="clean.tork"))["error"]["reason"] == "invalid-location"
assert call("check", "--json", "--explain", "names.tork:40:1", status=2)["data"]["error"]["reason"] == "invalid-location"
# UnusedResult: only a discarded known result warns; @discardableResult,
# explicit discards, implicit returns, unknown results and Task stay quiet.
write("results/.torkrc", '{"lint":{"*":"off","UnusedResult":"warning"}}')
write("results/results.tork", '''func save() -> Bool { return false }
@discardableResult
func remove(_ id: String) -> Bool { return true }
func untyped() { return 1 }
func ok() -> Bool { save() }
save()
let _ = save()
remove("tmp")
untyped()
Task { print(ok()) }
protocol Control {
    @discardableResult
    func onClick(_ handler: () -> ()) -> Bool
    func focus() -> Bool
}
func use(_ c: Control) {
    c.onClick {}
    c.focus()
}
''')
unused = call("check", "--json", "results/results.tork", status=1)["data"]["files"][0]["diagnostics"]
assert [(d["code"], d["range"]["start"]["line"]) for d in unused] == [("W1001", 5), ("W1001", 17)], unused
write("attribute.tork", '@discardableResult\nlet x = 1\nprint(x)\n')
assert [d["code"] for d in call("check", "--json", "attribute.tork", status=1)["data"]["files"][0]["diagnostics"]] == ["E1158"]
write("attribute.tork", '@discardableResult @discardableResult\nfunc f() -> Bool { true }\nprint(f())\n')
assert [d["code"] for d in call("check", "--json", "attribute.tork", status=1)["data"]["files"][0]["diagnostics"]] == ["E1159"]
# Effects of known callables: try, propagation, suspension context and
# function-value contracts; handled, declared and closure forms stay quiet.
write("effects.tork", '''func parse(_ s: String) throws -> Double {
    guard let n = Double(s) else { throw "bad" }
    return n
}
func a() -> Double { return parse("1") }
func b() -> Double { return try parse("1") }
func c() -> Double {
    do { return try parse("1") } catch { return 0 }
}
func d() -> Double? { return try? parse("1") }
func e() throws -> Double { return try parse("1") }
async func load() -> Double { return 1 }
func h() -> Double { return load() }
async func i() -> Double { return await load() }
let cb = { () in load() }
let s: () -> Double = load
let t: (String) -> Double = parse
print(try parse("2"), a, b, c, d, e, h, i, cb, s, t)
''')
effects = call("check", "--json", "effects.tork", status=1)["data"]["files"][0]["diagnostics"]
assert [(d["code"], d["range"]["start"]["line"]) for d in effects] == [
    ("E1006", 4), ("E1163", 5), ("E1160", 12), ("E1161", 15), ("E1162", 16)], effects
# UUID() is infallible, UUID.fromString returns UUID?, and UUID.parse throws.
write("uuid.tork", '''import Foundation
func text() throws -> Any { return Foundation.UUID.parse("00000000-0000-0000-0000-000000000000") }
func random() -> Foundation.UUID { return Foundation.UUID() }
let recovered = Foundation.UUID.fromString("invalid")
let valid = try Foundation.UUID.parse("e621e1f8-c36c-495a-93fc-0c247a3e6e5f")
let path: Foundation.Path = Foundation.Path("a//b")
print(text, random, recovered, valid, path)
''')
uuid = call("check", "--json", "uuid.tork", status=1)["data"]["files"][0]["diagnostics"]
assert [(d["code"], d["range"]["start"]["line"]) for d in uuid] == [("E1006", 1)], uuid
(WORK / "uuid.tork").unlink()
# Safety attributes (@pure, @nothrow, @bounded), host-declared effects (effect Name,
# @effect, @forbid across types.tork and transitive helpers), and decidable contracts
# (@requires, @ensures, branch narrowing, override variance, and --check-contracts)
# live in tests/toolchain/contracts/*.tork.
contracts_dir = ROOT / "tests/toolchain/contracts"
contracts_res = invoke(["check", "--json", "negative.tork"], contracts_dir)
assert contracts_res.returncode == 1, contracts_res
contracts_diags = json.loads(contracts_res.stdout)["data"]["files"][0]["diagnostics"]
contracts_codes = sorted(d["code"] for d in contracts_diags)
assert contracts_codes == ["E1175", "E1176", "E1177", "E1178", "E1178", "E1179", "E1179", "E1179", "E1180", "E1181", "E1182", "E1182", "E1182"], contracts_diags
contracts_exp = invoke(["check", "--json", "--explain", "negative.tork:55:41"], contracts_dir)
assert contracts_exp.returncode == 0 and json.loads(contracts_exp.stdout)["data"]["inferred"] == "Entity", contracts_exp.stdout
strict_attr_res = invoke(["check", "--json", "--effects=strict", "strict_attr.tork"], contracts_dir)
assert strict_attr_res.returncode == 1, strict_attr_res
strict_attr = json.loads(strict_attr_res.stdout)["data"]["files"][0]["diagnostics"]
assert [d["code"] for d in strict_attr] == ["E1164"], strict_attr
assert invoke(["test", "--check-contracts", "contracts_test.tork"], contracts_dir).returncode == 0
assert invoke(["test", "erased_test.tork"], contracts_dir).returncode == 0

# --effects=strict: an untyped callee in a func that promises no suspension or
# error is E1164; typed parameters, async throws funcs and closures are not.
write("strict.tork", '''func run(_ f: Any, _ g: (Double) -> Double) -> Double {
    f(1)
    return g(2)
}
async func later(_ f: Any) throws { f() }
let cb = { (h: Any) in h() }
print(run, later, cb)
''')
strict = call("check", "--json", "--effects=strict", "strict.tork", status=1)["data"]
assert [(d["code"], d["range"]["start"]["line"]) for d in strict["files"][0]["diagnostics"]] == [("E1164", 1)], strict
assert strict["snapshot"].endswith("-strict-1")
assert call("check", "--json", "strict.tork")["data"]["files"][0]["diagnostics"] == []
# Human columns count UTF-16 code units, like JSON ranges and editors.
write("emoji.tork", 'let e = "😀"; let bad: Double = "x"\nprint(e, bad)\n')
emoji_json = call("check", "--json", "emoji.tork", status=1)["data"]["files"][0]["diagnostics"][0]["range"]["start"]
emoji_human = call("check", "emoji.tork", status=1, document=False).stdout.decode()
assert "--> emoji.tork:1:%d\n" % (emoji_json["character"] + 1) in emoji_human, emoji_human
# A nil left operand of a binary operator is the subject, not the operand
# evaluated last, and gets the same proven fix.
write("score.tork", 'func double(_ scores: [String: Double], _ id: String) -> Double {\n    let s = scores[id]\n    return s * 2\n}\n_ = double([:], "a")\n')
scored = call("check", "--json", "--explain", "score.tork:3:14")["data"]
assert scored["inferred"] == "Double?" and scored["facts"], scored
assert scored["fixes"][0]["data"]["edits"] == [{"file": "score.tork", "range": {"start": {"line": 2, "character": 11}, "end": {"line": 2, "character": 12}}, "text": "(s ?? 0)"}], scored

# A verified fix: its edits are complete and reusable in verify; verify
# checks candidates in memory, rejects invalid edit sets, never writes files,
# and agrees with the one-shot diff form.
fix = explained["fixes"][0]
assert fix["type"] == "fix" and fix["data"]["behavior"] == "changes"
assert fix["data"]["edits"] == [{"file": "names.tork", "range": {"start": {"line": 2, "character": 12}, "end": {"line": 2, "character": 16}}, "text": '(name ?? "")'}]
latest = session.request(names_check)["data"]
verify = lambda snapshot, edits: session.request({"type": "verify.request", "data": {"snapshot": snapshot, "edits": edits}})["data"]
verified = verify(latest["snapshot"], fix["data"]["edits"])
assert verified["snapshot"] == latest["snapshot"] and verified["files"] == [{"file": "names.tork", "diagnostics": []}], verified
assert (WORK / "names.tork").read_text() == names
breaking = verify(latest["snapshot"], [dict(fix["data"]["edits"][0], text="true")])
assert breaking["files"][0]["diagnostics"] and breaking["files"][0]["diagnostics"][0]["severity"] == "error", breaking
edit = fix["data"]["edits"][0]
for edits in ([edit, edit], [dict(edit, file="clean.tork")], [dict(edit, range={"start": {"line": 30, "character": 0}, "end": {"line": 30, "character": 0}})],
              [dict(edit, file="../outside.tork")]):
    assert verify(latest["snapshot"], edits)["error"]["reason"] == "invalid-edits", edits
assert session.request(names_check)["data"]["files"] == latest["files"]
latest = session.request(names_check)["data"]
write("fix.diff", '--- a/names.tork\n+++ b/names.tork\n@@ -3,1 +3,1 @@\n-    return #name\n+    return #(name ?? "")\n')
assert call("check", "--json", "--verify", "fix.diff", "names.tork")["data"]["files"] == verified["files"]
human = call("check", "--verify", "fix.diff", "names.tork", document=False).stdout.decode()
assert human.startswith("Checked proposed edits without changing files.") and "tests were not evaluated" in human
write("stale.diff", '--- a/names.tork\n+++ b/names.tork\n@@ -3,1 +3,1 @@\n-    return #nam\n+    return 0\n')
assert call("check", "--json", "--verify", "stale.diff", "names.tork", status=2)["data"]["error"]["reason"] == "invalid-edits"
write("create.diff", '--- /dev/null\n+++ b/new.tork\n@@ -0,0 +1,1 @@\n+print(1)\n')
assert call("check", "--json", "--verify", "create.diff", "names.tork", status=2)["data"]["error"]["reason"] == "invalid-edits"
assert (WORK / "names.tork").read_text() == names and not (WORK / "new.tork").exists()
write("names.tork", names + "\n")
assert explain(latest["snapshot"], at)["error"]["reason"] == "stale-snapshot"
assert verify(latest["snapshot"], fix["data"]["edits"])["error"]["reason"] == "stale-snapshot"

snapshots = set()


def incremental(paths):
    response = session.request({"type": "check.request", "data": {"files": paths}})
    fresh = invoke(["check", "--json", *paths], WORK)
    expected = json.loads(fresh.stdout)
    captures.append(expected)
    a, b = dict(response["data"]), dict(expected["data"])
    if "snapshot" in a:
        snapshot = a.pop("snapshot")
        assert snapshot not in snapshots
        snapshots.add(snapshot)
        assert b.pop("snapshot") != snapshot
    assert a == b, (a, b)
    return response


# Imported finite domains invalidate retained coverage after an enum edit.
write("lib/status.tork", "public enum Status { case idle; case busy }\n")
write("enum-use.tork", 'import "./lib/status" as Types\nfunc label(_ x: Types.Status) -> String { switch x { case .idle: return "idle"; case .busy: return "busy" } }\n')
assert not any(f["diagnostics"] for f in incremental(["enum-use.tork"])["data"]["files"])
write("lib/status.tork", "public enum Status { case idle; case busy; case done }\n")
changed = incremental(["enum-use.tork"])
assert [d["code"] for f in changed["data"]["files"] for d in f["diagnostics"]] == ["E1003"], changed
write("lib/status.tork", "public enum Status { case idle; case busy }\n")
assert not any(f["diagnostics"] for f in incremental(["enum-use.tork"])["data"]["files"])
(WORK / "enum-use.tork").unlink()
(WORK / "lib/status.tork").unlink()

for text in ('public let answer = "changed"\n', "let x = )\n", "public let answer = 1\n"):
    write("lib/bad.tork", text)
    incremental(["src/main.tork"])
assert set(incremental(["clean.tork", "not-available.tork"])["data"]) == {"error"}
for config in ({"lint": {"*": "off", "W1006": "warning"}}, {"lint": {"*": "off", "W1006": "error"}}, {"lint": {"*": "off"}}):
    write(".torkrc", json.dumps(config))
    incremental(["src/main.tork"])
write(".torkrc", '{"lint":{"*":"off"},"aliases":{"lib":"lib"}}')
write("src/main.tork", 'import "@lib/bad" as Bad\nlet answer: Double = Bad.answer\n')
incremental(["src/main.tork"])
write("lib/other.tork", 'public let answer = "alias changed"\n')
write(".torkrc", '{"lint":{"*":"off"},"aliases":{"lib":"lib/other"}}')
write("src/main.tork", 'import "@lib" as Bad\nlet answer: Double = Bad.answer\n')
incremental(["src/main.tork"])
write("src/main.tork", "print(1)\n")
(WORK / "lib/bad.tork").unlink()
assert len(incremental(["src/main.tork"])["data"]["files"]) == 1
incremental(["warning.tork"])  # scope change evicts retained roots
incremental(["src/main.tork"])
write("src/main.tork", 'import "../lib/bad" as Bad\nprint(Bad)\n')
assert incremental(["src/main.tork"])["data"]["error"]["reason"] == "missing-dependency"
write("lib/bad.tork", "public let answer = 1\n")
incremental(["src/main.tork"])
write(".torkrc", "{")
assert set(incremental(["src/main.tork"])["data"]) == {"error"}
write(".torkrc", '{"lint":{"*":"off"}}')
incremental(["src/main.tork"])
write("batch-a.tork", "print(1)\n")
write("batch-b.tork", 'import "@batch" as Batch\nprint(Batch)\n')
write(".torkrc", '{"lint":{"*":"off"},"aliases":{"batch":"lib/bad"}}')
incremental(["batch-a.tork", "batch-b.tork"])
write("batch-b.tork", "print(2)\n")
write(".torkrc", '{"lint":{"*":"off"},"aliases":{"batch":"no-longer-used"}}')
incremental(["batch-a.tork", "batch-b.tork"])
# A new closure can expose several formerly cached, independently edited
# imports. Every member must be current, even across more than three passes.
for i in range(6):
    write(f"chain/node{i}.tork", "public let value = 1\n")
write("chain/main.tork", "".join(f'import "./node{i}" as N{i}\n' for i in range(6)) + "let value: Double = N0.value\nprint(value)\n")
incremental(["chain/main.tork"])
write("chain/main.tork", 'import "./node0" as N0\nlet value: Double = N0.value\nprint(value)\n')
incremental(["chain/main.tork"])
for i in range(5):
    write(f"chain/node{i}.tork", f'import "./node{i + 1}" as Next\npublic let value = Next.value\n')
write("chain/node5.tork", 'public let value = "changed"\n')
incremental(["chain/main.tork"])
# Import resolution itself is an input: an added higher-priority file or a
# retargeted symlink must invalidate an unchanged importer's cached module.
write("resolution/switch/init.tork", "public let n = 1\n")
write("resolution/main.tork", 'import "./switch" as Switch\nlet n: Double = Switch.n\nprint(n)\n')
incremental(["resolution/main.tork"])
write("resolution/switch.tork", 'public let n = "changed"\n')
incremental(["resolution/main.tork"])
write("resolution/left.tork", "public let n = 1\n")
write("resolution/right.tork", 'public let n = "changed"\n')
link = WORK / "resolution/link.tork"
link.symlink_to("left.tork")
write("resolution/main.tork", 'import "./link" as Switch\nlet n: Double = Switch.n\nprint(n)\n')
incremental(["resolution/main.tork"])
link.unlink()
link.symlink_to("right.tork")
incremental(["resolution/main.tork"])
session.close()

# Omitted package paths remain a read-only source selection, not a sandbox run.
write("Package.tork", 'error("must not run")\n')
package = call("check", "--json")
assert {f["file"] for f in package["data"]["files"]} == {"Package.tork"}
write("Sources/app.tork", "print(1)\n")
assert {f["file"] for f in call("check", "--json")["data"]["files"]} == {"Package.tork", "Sources/app.tork"}

malformed = [b"\n", b" \r\n", b"[]\n", b"null\n", b"{}\n", b'{"type":1}\n',
             b'{"type":"help.request","data":{}}\n', b'{"type":"repair.request","data":{}}\n',
             b'{"type":"check.request","data":{}}', b'{"type":"check.request",\n"data":{}}\n',
             b'{"type":"check.request","data":{"files":[+1]}}\n',
             b'{"type":"check.request","data":{"files":[01]}}\n',
             b'{"type":"check.request","data":{"files":["\\ud800"]}}\n',
             b'{"type":"check.request","data":{"files":["\xff"]}}\n',
             b'{"type":"check.request\\u0000suffix","data":{}}\n', b" " * (1024 * 1024 + 1) + b"\n"]
for data in malformed:
    result = invoke(["check", "--stdio"], WORK, input=data)
    assert result.returncode == 2 and not result.stdout and result.stderr, (data[:100], result)
assert invoke(["check", "--stdio"], WORK, input=b"").returncode == 0

# The platform host cancels an in-flight analysis; a later request still works.
write("large.tork", "".join(f"let item{i}: Double = {i}\n" for i in range(100000)))
cancel = Session()
# A completed request establishes that startup and signal-handler installation
# finished before measuring cancellation of an in-flight analysis.
assert "error" not in cancel.request({"type": "check.request", "data": {"files": ["clean.tork"]}})["data"]
cancel.p.stdin.write(b'{"type":"check.request","data":{"files":["large.tork"]}}\n')
cancel.p.stdin.flush()
for _ in range(400):
    if select.select([cancel.p.stdout], [], [], 0.005)[0]:
        break
    cancel.p.send_signal(signal.SIGINT)
assert select.select([cancel.p.stdout], [], [], 20)[0]
cancel_line = cancel.p.stdout.readline()
assert cancel_line.endswith(b"\n"), (cancel_line, cancel.p.poll())
cancelled = json.loads(cancel_line)
captures.append(cancelled)
assert cancelled["data"]["error"]["reason"] == "cancelled", cancelled
assert "error" not in cancel.request({"type": "check.request", "data": {"files": ["clean.tork"]}})["data"]
cancel.close()

# Writes may appear to succeed into stdio buffering; flushing must also fail.
for args in (["--help"], ["check", "--help", "--json"], ["check", "--schema"],
             ["check", "--json", "clean.tork"], ["check", "--stdio"]):
    p = subprocess.Popen([str(TOOL), *args], cwd=WORK, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    p.stdout.close()
    if "--stdio" in args:
        p.stdin.write(b'{"type":"check.request","data":{"files":["clean.tork"]}}\n')
        p.stdin.flush()
    p.stdin.close()
    assert p.wait(timeout=20) == 2, (args, p.stderr.read())
    assert p.stderr.read(), args

# Preserve every old human error and underline while adding configured lint,
# source dependencies, limitations and a completed summary to the command.
old = (ROOT / "tests/toolchain/check/check.out").read_text()
current = invoke(["check", "tests/toolchain/check"])
assert current.returncode == 1
blocks = lambda text: re.findall(r"^error\[E\d+\]:.*?(?:\n\n|\Z)", text, re.M | re.S)
assert blocks(current.stdout.decode()) == blocks(old)
assert "Checked " in current.stdout.decode()

# Human output is colored only on a terminal, and never with NO_COLOR
# (docs/toolchain/check.md#human-output); piped runs above stay plain.


def terminal(env):
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(ROOT)
        os.execve(str(TOOL), [str(TOOL), "check", "tests/toolchain/check/related.tork"], env)
    out = b""
    while True:
        try:
            chunk = os.read(fd, 65536)
        except OSError:
            break
        if not chunk:
            break
        out += chunk
    os.waitpid(pid, 0)
    return out


plain = {k: v for k, v in os.environ.items() if k != "NO_COLOR"}
assert b"\x1b[1;34m-\x1b[0m" in terminal(plain)
assert b"\x1b[" not in terminal({**plain, "NO_COLOR": "1"})
assert b"\x1b[" not in current.stdout

# A standard validator is optional for the repository test runner.
# Structural references and live examples run above
# even when the Python test environment has no jsonschema installation.
try:
    from jsonschema import Draft202012Validator
except ImportError:
    print("check: offline Draft 2020-12 validation requires Python jsonschema")
else:
    for schema in [full, *schemas.values()]:
        Draft202012Validator.check_schema(schema)
    for response in captures:
        if response.get("type") in schemas:
            Draft202012Validator(full).validate(response)
            Draft202012Validator(schemas[response["type"]]).validate(response)
    for example in metadata["examples"]:
        Draft202012Validator(full).validate(example)
        Draft202012Validator(schemas[example["type"]]).validate(example)
    for request in invalid_requests:
        if isinstance(request, dict):
            assert not Draft202012Validator(schemas[request["type"]]).is_valid(request)
    bad_response = {"type": "check.response", "data": {"snapshot": "x", "files": [], "error": {"reason": "cancelled", "message": "cancelled"}}}
    assert not Draft202012Validator(schemas["check.response"]).is_valid(bad_response)
    future = {"type": "repair.request", "data": {}}
    assert not Draft202012Validator(full).is_valid(future)
    compatible = {"type": "check.response", "data": {"snapshot": "x", "files": [], "futureOptional": True}}
    Draft202012Validator(schemas["check.response"]).validate(compatible)

(OUT / "captures.json").write_text(json.dumps(captures, indent=2, ensure_ascii=False))
(OUT / "help.json").write_text(json.dumps(helpdoc, indent=2))
print(f"checker protocol ok: {len(invalid)} usage failures, {len(malformed)} framing failures, {len(captures)} captured documents")
