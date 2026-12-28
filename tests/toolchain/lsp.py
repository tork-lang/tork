#!/usr/bin/env python3
"""Drives `tork lsp` through one session on tests/toolchain/lsp/main.tork
(docs/toolchain/lsp.md): diagnostics of syntax, type and lint errors, hover with
the doc comment, definition into an imported file, completion of members
and names, rename across files, formatting, the outline, signature help,
references, folding, quick fixes (lint and the proven E1001 fix), Fix All,
inlay hints, semantic tokens, enum cases, tork/explain, formatting with the
.torkrc settings, a .torkrc that cannot be read, workspace symbols, and the
end of the session.
Usage: lsp.py <tork>."""
import json, os, subprocess, sys

here = os.path.dirname(os.path.abspath(__file__))
work = os.path.join(here, "lsp")
main = os.path.join(work, "main.tork")
util = os.path.join(work, "lib", "util.tork")
uri = "file://" + main
text = open(main).read()
edited = text.replace("print(n, s)\n", 'print(n, s)\nlet bad: Double = "x"\nlet q = (\np.\n')
fixed = text.replace("let p", "let  p") + "let unused = 1\n"

def frame(o):
    b = json.dumps(o).encode()
    return b"Content-Length: %d\r\n\r\n" % len(b) + b

def pos(src, needle, delta=0):
    i = src.index(needle) + delta
    line = src.count("\n", 0, i)
    return {"line": line, "character": i - (src.rfind("\n", 0, i) + 1)}

doc = {"textDocument": {"uri": uri}}
msgs = [
    ("initialize", {"rootUri": "file://" + work, "capabilities": {}}),
    ("initialized", {}),
    ("textDocument/didOpen", {"textDocument": {"uri": uri, "languageId": "tork", "version": 1, "text": edited}}),
    ("textDocument/hover", dict(doc, position=pos(edited, "Point(x: 3", 2))),
    ("textDocument/hover", dict(doc, position=pos(edited, "let n", 4))),
    ("textDocument/definition", dict(doc, position=pos(edited, "greet(\"ann\")", 1))),
    ("textDocument/completion", dict(doc, position=pos(edited, "p.\n", 2))),
    ("textDocument/completion", dict(doc, position=pos(edited, "twice(p", 2))),
    ("textDocument/rename", dict(doc, position=pos(edited, "Util.greet", 6), newName="welcome")),
    ("textDocument/didChange", {"textDocument": {"uri": uri, "version": 2},
                                "contentChanges": [{"text": fixed}]}),
    ("textDocument/formatting", dict(doc, options={"tabSize": 4, "insertSpaces": True})),
    ("textDocument/documentSymbol", doc),
    ("textDocument/signatureHelp", dict(doc, position=pos(fixed, "twice(p", 6))),
    ("textDocument/references", dict(doc, position=pos(fixed, "func twice", 6), context={"includeDeclaration": False})),
    ("textDocument/foldingRange", doc),
    ("textDocument/codeAction", dict(doc, range={"start": pos(fixed, "let unused", 4), "end": pos(fixed, "let unused", 10)},
                                     context={"diagnostics": [{"range": {"start": pos(fixed, "let unused", 4),
                                                                         "end": pos(fixed, "let unused", 10)},
                                                               "code": "W1006", "message": ""}]})),
    ("workspace/symbol", {"query": "GREE"}),
    ("textDocument/didOpen", {"textDocument": {"uri": "file://" + util, "languageId": "tork", "version": 1,
                                               "text": open(util).read()}}),
    ("textDocument/didChange", {"textDocument": {"uri": "file://" + util, "version": 2},
                                "contentChanges": [{"text": open(util).read().replace("-> String { \"hi \" .. name }",
                                                                                      "-> Double { 1 }")}]}),
    ("shutdown", None),
    ("exit", None),
]
# Selected imports retain source identity for editor navigation and completion.
selected_uri = "file://" + os.path.join(work, "selected.tork")
selected_text = 'import Foundation.JSON\nlet doc = try JSON.decode("{}")\nprint(try JSON.encode(doc))\nimport Foundation.Date\nlet v = Date(0)\nprint(v)\n'
selected_doc = {"textDocument": {"uri": selected_uri}}
selected_start = len(msgs) - 2
msgs[selected_start:selected_start] = [
    ("textDocument/didOpen", {"textDocument": {"uri": selected_uri, "languageId": "tork", "version": 1, "text": selected_text}}),
    ("textDocument/definition", dict(selected_doc, position=pos(selected_text, "JSON.decode", 1))),
    ("textDocument/references", dict(selected_doc, position=pos(selected_text, "Foundation.JSON", 11), context={"includeDeclaration": False})),
    ("textDocument/completion", dict(selected_doc, position=pos(selected_text, "JSON.decode", 5))),
    ("textDocument/definition", dict(selected_doc, position=pos(selected_text, "Date(0", 1))),
]
unicode_uri = "file://" + os.path.join(work, "unicode.tork")
unicode_text = 'let emoji = "😀"; let bad: Double = "x"\nlet unused = 1\n'
msgs[-2:-2] = [("textDocument/didOpen", {"textDocument": {"uri": unicode_uri, "languageId": "tork", "version": 1,
                                                         "text": unicode_text}})]
# Signature help on a labeled argument is the parameter its label names
# (docs/language/functions.md#argument-labels).
labels_uri = "file://" + os.path.join(work, "labels.tork")
labels_text = ('func text(_ s: String, style: Double? = nil, width: Double? = nil) -> String { s }\nprint(text("a", width: 2))\n'
               'func use(_ make: ((Double, Double) -> Double) & { zero: Double }) -> Double { make(1, make.zero) }\n')
labels_start = len(msgs) - 2
msgs[labels_start:labels_start] = [
    ("textDocument/didOpen", {"textDocument": {"uri": labels_uri, "languageId": "tork", "version": 1, "text": labels_text}}),
    ("textDocument/signatureHelp", {"textDocument": {"uri": labels_uri}, "position": pos(labels_text, "width: 2", 7)}),
    ("textDocument/signatureHelp", {"textDocument": {"uri": labels_uri}, "position": pos(labels_text, "make.zero)", 0)}),
]
# CLI presentation and severity share the same canonical identity as LSP.
from pathlib import Path
config_dir = Path(here).parents[1] / "build/make/tests/diagnostic-config"
config_dir.mkdir(parents=True, exist_ok=True)
config_source = config_dir / "unused.tork"
config_source.write_text('import "missing" as NeverUsed\n')
config_results = []
for level in ("warning", "error"):
    (config_dir / ".torkrc").write_text(json.dumps({"lint": {"*": "off", "W1008": level}}))
    config_results.append(subprocess.run([sys.argv[1], "lint", str(config_source)], capture_output=True, text=True, timeout=30))
# Equivalent saved/unsaved buffers must expose identical checker findings,
# including configured warning promotion and UTF-16 columns after astral text.
parity_dir = Path(here).parents[1] / "build/make/tests/check-lsp-parity"
parity_dir.mkdir(parents=True, exist_ok=True)
parity_source = parity_dir / "unicode.tork"
parity_source.write_text(unicode_text)
config_text = "import NeverUsed\n"
config_source.write_text(config_text)
config_uri = "file://" + str(config_source)
msgs[-2:-2] = [("textDocument/didOpen", {"textDocument": {"uri": config_uri, "languageId": "tork", "version": 1, "text": config_text}})]
checker_results = [subprocess.run([sys.argv[1], "check", "--json", str(path)], capture_output=True, text=True, timeout=30)
                   for path in (parity_source, config_source)]
# A required import failure retains the last completed diagnostics; repair
# publishes a new clean result through the standard LSP methods.
missing_source = parity_dir / "missing-import.tork"
missing_text = 'let bad: Double = "x"\n'
missing_source.write_text(missing_text)
missing_uri = "file://" + str(missing_source)
msgs[-2:-2] = [
    ("textDocument/didOpen", {"textDocument": {"uri": missing_uri, "languageId": "tork", "version": 1, "text": missing_text}}),
    ("textDocument/didChange", {"textDocument": {"uri": missing_uri, "version": 2}, "contentChanges": [{"text": 'import "./absent-dependency" as Missing\nprint(Missing)\n'}]}),
    ("textDocument/didChange", {"textDocument": {"uri": missing_uri, "version": 3}, "contentChanges": [{"text": 'print(1)\n'}]}),
]
# The proven E1001 nil-default fix explain returns; asking twice, then
# hovering, shows the in-memory check left the session unchanged.
nil_source = parity_dir / "names.tork"
nil_text = 'func nameLength(_ names: [String: String], _ id: String) -> Double {\n    let name = names[id]\n    return #name\n}\n_ = nameLength([:], "a")\n'
nil_source.write_text(nil_text)
nil_uri = "file://" + str(nil_source)
nil_doc = {"textDocument": {"uri": nil_uri}}
nil_range = {"start": {"line": 2, "character": 11}, "end": {"line": 2, "character": 12}}
nil_action = ("textDocument/codeAction", dict(nil_doc, range=nil_range,
              context={"diagnostics": [{"range": nil_range, "code": "E1001", "message": ""}]}))
nil_start = next(i for i, (m, p) in enumerate(msgs) if m == "textDocument/didOpen" and p["textDocument"]["uri"] == missing_uri)
msgs[nil_start:nil_start] = [
    ("textDocument/didOpen", {"textDocument": {"uri": nil_uri, "languageId": "tork", "version": 1, "text": nil_text}}),
    nil_action, nil_action,
    ("textDocument/hover", dict(nil_doc, position={"line": 2, "character": 13})),
]
# Lint fixes come from the finding (docs/toolchain/lint.md#fixes): a rename of
# a local and its uses, and the editor-only documentation skeleton.
fix_dir = parity_dir / "lint-fixes"
fix_dir.mkdir(parents=True, exist_ok=True)
(fix_dir / ".torkrc").write_text(json.dumps({"lint": {"UndocumentedPublic": "warning"}}))
fix_source = fix_dir / "fixes.tork"
fix_text = ("func read_file() { }\nread_file()\npublic func area(w: Double) -> Double { w }\n"
            "func grow() {\n    let xs = [1]\n    xs.append(2)\n}\ngrow()\n")
fix_source.write_text(fix_text)
fix_uri = "file://" + str(fix_source)
fix_doc = {"textDocument": {"uri": fix_uri}}
def lint_action(line, character, code):
    r = {"start": {"line": line, "character": character}, "end": {"line": line, "character": character + 1}}
    return ("textDocument/codeAction", dict(fix_doc, range=r, context={"diagnostics": [{"range": r, "code": code, "message": ""}]}))
fix_start = next(i for i, (m, p) in enumerate(msgs) if m == "textDocument/didOpen" and p["textDocument"]["uri"] == missing_uri)
msgs[fix_start:fix_start] = [
    ("textDocument/didOpen", {"textDocument": {"uri": fix_uri, "languageId": "tork", "version": 1, "text": fix_text}}),
    lint_action(0, 5, "W1027"), lint_action(2, 12, "W1026"), lint_action(5, 4, "E1168"),
]
# Formatting has tork fmt's .torkrc settings, not the request's options.
format_dir = parity_dir / "format"
format_dir.mkdir(parents=True, exist_ok=True)
(format_dir / ".torkrc").write_text(json.dumps({"format": {"indent": 2}}))
format_text = "func f() -> Double {\nreturn 1\n}\nprint(f())\n"
(format_dir / "format.tork").write_text(format_text)
format_uri = "file://" + str(format_dir / "format.tork")
format_cli = subprocess.run([os.path.abspath(sys.argv[1]), "fmt", "-"], input=format_text, cwd=format_dir, capture_output=True,
                            text=True, timeout=30).stdout
# Inlay hints: inferred types of bindings written without one, the
# multi-name binding's own types, none for var (Any), $0 or annotations.
hints_uri = "file://" + str(parity_dir / "hints.tork")
hints_text = ("func apply(_ f: (Double) -> Double) -> Double { f(1) }\nlet (a, b) = 1, \"x\"\nvar v = 1\n"
              "let n: Double = apply({ x in x * 2 })\nfor i in [1, 2] { print(i, a, b, v, n) }\nprint(apply({ $0 + 1 }))\n")
hints_doc = {"textDocument": {"uri": hints_uri}}
# Semantic tokens and enum cases.
tokens_uri = "file://" + str(parity_dir / "tokens.tork")
tokens_text = ("import Math\nenum Color {\n    case red, green\n}\nclass Point {\n    let x: Double\n"
               "    init(x: Double) {\n        self.x = x\n    }\n    func length() -> Double { Math.sqrt(self.x) }\n}\n"
               "let c: Color = .red\nvar d = Color.green\nprint(c, d, Point(x: 2).length(), { $0 }(1))\n")
tokens_doc = {"textDocument": {"uri": tokens_uri}}
# Fix All is tork lint --fix's text: the same file fixed on disk.
fixall_dir = parity_dir / "lint-fixall"
fixall_dir.mkdir(parents=True, exist_ok=True)
(fixall_dir / ".torkrc").write_text((fix_dir / ".torkrc").read_text())
(fixall_dir / "fixes.tork").write_text(fix_text)
subprocess.run([sys.argv[1], "lint", "--fix", str(fixall_dir / "fixes.tork")], capture_output=True, timeout=30)
fixall_cli = (fixall_dir / "fixes.tork").read_text()
# A .torkrc that cannot be read fails requests with its own message; last,
# since it fails every request of the session.
badrc_dir = parity_dir / "bad-rc"
badrc_dir.mkdir(parents=True, exist_ok=True)
(badrc_dir / ".torkrc").write_text(json.dumps({"lint": {"NoSuchRule": "off"}}))
(badrc_dir / "bad.tork").write_text("print(1)\n")
badrc_uri = "file://" + str(badrc_dir / "bad.tork")
explain_cli = subprocess.run([os.path.abspath(sys.argv[1]), "check", "--json", "--explain", str(nil_source) + ":3:13"], cwd=work,
                             capture_output=True, text=True, timeout=30)
full = {"start": {"line": 0, "character": 0}, "end": {"line": 99, "character": 0}}
expected_column = len(unicode_text[:unicode_text.index('"x"')].encode("utf-16-le")) // 2
new_start = len(msgs) - 2
msgs[new_start:new_start] = [
    ("textDocument/didOpen", {"textDocument": {"uri": format_uri, "languageId": "tork", "version": 1, "text": format_text}}),
    ("textDocument/formatting", {"textDocument": {"uri": format_uri}, "options": {"tabSize": 8, "insertSpaces": False}}),
    ("textDocument/didOpen", {"textDocument": {"uri": hints_uri, "languageId": "tork", "version": 1, "text": hints_text}}),
    ("textDocument/inlayHint", dict(hints_doc, range=full)),
    ("textDocument/inlayHint", dict(hints_doc, range={"start": {"line": 3, "character": 0}, "end": {"line": 5, "character": 0}})),
    ("textDocument/hover", dict(hints_doc, position=pos(hints_text, "b) =", 0))),
    ("textDocument/didOpen", {"textDocument": {"uri": tokens_uri, "languageId": "tork", "version": 1, "text": tokens_text}}),
    ("textDocument/semanticTokens/full", tokens_doc),
    ("textDocument/semanticTokens/full", {"textDocument": {"uri": unicode_uri}}),
    ("textDocument/hover", dict(tokens_doc, position=pos(tokens_text, ".red", 2))),
    ("textDocument/definition", dict(tokens_doc, position=pos(tokens_text, "Color.green", 7))),
    ("tork/explain", dict(nil_doc, position={"line": 2, "character": 12})),
    ("tork/explain", {"textDocument": {"uri": unicode_uri}, "position": {"line": 0, "character": expected_column},
                      "code": "E1002"}),
    ("textDocument/codeAction", dict(fix_doc, range={"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}},
                                     context={"diagnostics": [{"range": {"start": {"line": 0, "character": 5},
                                                                         "end": {"line": 0, "character": 6}},
                                                               "code": "W1027", "message": ""}],
                                              "only": ["source.fixAll"]})),
    ("textDocument/didOpen", {"textDocument": {"uri": badrc_uri, "languageId": "tork", "version": 1, "text": "print(1)\n"}}),
    ("textDocument/hover", {"textDocument": {"uri": badrc_uri}, "position": {"line": 0, "character": 1}}),
    ("textDocument/hover", dict(hints_doc, position=pos(hints_text, "b) =", 0))),
]
data = b""
for i, (m, p) in enumerate(msgs):
    o = {"jsonrpc": "2.0", "method": m}
    if p is not None:
        o["params"] = p
    if not m.startswith(("initialized", "textDocument/did", "exit")):
        o["id"] = i
    data += frame(o)
r = subprocess.run([sys.argv[1], "lsp"], input=data, capture_output=True, timeout=60)
out, got = r.stdout, []
while out:
    head, _, rest = out.partition(b"\r\n\r\n")
    n = int(head.split(b":")[1])
    got.append(json.loads(rest[:n]))
    out = rest[n:]

def result(i):
    return next(m for m in got if m.get("id") == i)["result"]

diags = [m["params"]["diagnostics"] for m in got if m.get("method") == "textDocument/publishDiagnostics"]
failures = []
def check(ok, what):
    if not ok:
        failures.append(what)

check(config_results[0].returncode == 0 and config_results[0].stdout.startswith("warn[W1008]: import 'NeverUsed' is never used\n  --> "), "compact warning heading and source location")
check(config_results[1].returncode == 1 and config_results[1].stdout.startswith("error[W1008]: import 'NeverUsed' is never used\n  --> "), "severity promotion retains the code")
check(all("UnusedImport" not in result.stdout and "TKWARN" not in result.stdout for result in config_results), "CLI does not duplicate diagnostic names")
check(r.returncode == 0, "exits 0 after shutdown")
check(result(0)["capabilities"]["hoverProvider"], "capabilities")
first = diags[0] if diags else []
lines = edited.split("\n")
def at(d):
    return lines[d["range"]["start"]["line"]]
check(any(d["code"] == "E1002" and "is not 'Double'" in d["message"] and at(d).startswith("let bad")
          for d in first), "a type error")
check(any(d["source"] == "tork" and d["code"] == "E1067" for d in first), "a recovered syntax error retains its originating code")
second = diags[1] if len(diags) >= 2 else [{"severity": 1}]
check(all(d["severity"] == 2 for d in second), "the fix clears the errors")
check(any(d.get("code") == "W1006" for d in second), "a lint warning carries only its canonical code")
h = result(3)["contents"]["value"]
check("Point: typeof(Point)" in h and "A point in the plane." in h and "**Note:** Its fields are public." in h,
      "hover on a type, with its doc comment and its markup")
check("n: Double" in result(4)["contents"]["value"], "hover on a local")
d = result(5)
check(d["uri"] == "file://" + util and d["range"]["start"]["line"] == 1, "definition in an imported file")
members = [i["label"] for i in result(6)["items"]]
check({"x", "y", "length"} <= set(members), "members after a dot, despite the syntax error")
names = [i["label"] for i in result(7)["items"]]
check("twice" in names and "Point" not in names, "names by prefix")
changes = result(8)["changes"]
check(set(changes) == {uri, "file://" + util} and all(e["newText"] == "welcome" for es in changes.values() for e in es),
      "rename in both files")
def last(u):
    return [m["params"]["diagnostics"] for m in got if m.get("method") == "textDocument/publishDiagnostics"
            and m["params"]["uri"] == u][-1]
check(any("'Double' is not 'String'" in d["message"] for d in last(uri)),
      "an edit of an imported document checks its importer again")
unicode_diags = last(unicode_uri)
for response, editor_diags in zip(checker_results, (unicode_diags, last(config_uri))):
    check(response.returncode == 1, "checker exit reflects enabled warnings as well as errors")
    data = json.loads(response.stdout)["data"]
    def canonical(d):
        return (d["code"], {1: "error", 2: "warning"}.get(d["severity"], d["severity"]),
                d["message"], json.dumps(d["range"], sort_keys=True))
    check("error" not in data and sorted(map(canonical, data["files"][0]["diagnostics"])) == sorted(map(canonical, editor_diags)),
          "CLI JSON and LSP agree on codes, configured severity, messages and UTF-16 ranges")
expected_column = len(unicode_text[:unicode_text.index('"x"')].encode("utf-16-le")) // 2
check(any(d["code"] == "E1002" and d["range"] == {
    "start": {"line": 0, "character": expected_column},
    "end": {"line": 0, "character": expected_column + 3}} for d in unicode_diags), "UTF-16 range converts the complete retained string token")
check(all(d.get("code", "").startswith(("E", "W")) for ds in diags for d in ds), "all diagnostics carry catalog identities")
check(all(not any(d["message"].startswith(name + ":") for name in ("UnusedLocal", "UnusedImport", "UnknownGlobal", "TypeError", "SyntaxError")) for ds in diags for d in ds), "messages do not repeat a rule name or kind")
missing_diags = [m["params"]["diagnostics"] for m in got if m.get("method") == "textDocument/publishDiagnostics" and m["params"]["uri"] == missing_uri]
check(any(m.get("method") == "window/logMessage" and "dependency is unavailable" in m["params"].get("message", "") for m in got),
      "a missing required source import is an operation error")
repaired = missing_diags.index([]) if [] in missing_diags else len(missing_diags)
check(missing_diags and repaired < len(missing_diags) and all(ds == [] for ds in missing_diags[repaired:]) and
      all(any(d["code"] == "E1002" for d in ds) for ds in missing_diags[:repaired]),
      "failed imports do not publish empty successful diagnostics; repair recovers")
f = result(10)
check(len(f) == 1 and "let p = Point" in f[0]["newText"], "formatting")
syms = result(11)
point = next((x for x in syms if x["name"] == "Point"), {})
check([c["name"] for c in point.get("children", [])] == ["x", "y", "length"] and
      any(x["name"] == "twice" and x["detail"] == "func twice(_ v: Double) -> Double" for x in syms),
      "the outline: a type with its members, and a function's signature")
sig = result(12)
check(sig and sig["signatures"][0]["label"].endswith("-> Double") and sig["activeParameter"] == 0 and
      len(sig["signatures"][0]["parameters"]) == 1, "signature help")
refs = result(13)
check(len(refs) == 1 and refs[0]["range"]["start"] == pos(fixed, "twice(p"), "references without the declaration")
check({"startLine": pos(fixed, "class Point")["line"], "endLine": pos(fixed, "func length")["line"]} in result(14),
      "a block folds up to its closing brace")
fix = result(15)
check(len(fix) == 1 and fix[0]["edit"]["changes"][uri][0]["newText"] == "_" and
      fix[0]["edit"]["changes"][uri][0]["range"]["start"] == fix[0]["edit"]["changes"][uri][0]["range"]["end"],
      "a quick fix for an unused local prefixes it with _")
ws = result(16)
check([(x["name"], x["location"]["uri"]) for x in ws] == [("greet", "file://" + util)], "workspace symbols")
selected_def = result(selected_start + 1)
check(selected_def and selected_def["uri"] == selected_uri and
      selected_def["range"]["start"] == pos(selected_text, "Foundation.JSON", 11),
      "selected name resolves to its import")
check(len(result(selected_start + 2)) == 2, "selected import references")
check("decode" in {x["label"] for x in result(selected_start + 3)["items"]}, "selected namespace completion")
check(result(selected_start + 4)["range"]["start"] == pos(selected_text, "Foundation.Date", 11),
      "direct selected constructor navigation")
check(not any(d["severity"] == 1 or d.get("code") == "W1008" for d in last(selected_uri)),
      "selected imports type-check and count as used")
nil_fix = result(nil_start + 1)
check(len(nil_fix) == 1 and nil_fix[0]["title"] == 'Use "" when name is nil' and not nil_fix[0].get("isPreferred") and
      nil_fix[0]["edit"]["changes"][nil_uri] == [{"range": {"start": {"line": 2, "character": 12}, "end": {"line": 2, "character": 16}},
                                                  "newText": '(name ?? "")'}] and result(nil_start + 2) == nil_fix,
      "the proven E1001 quick fix")
check("String?" in result(nil_start + 3)["contents"]["value"] and
      any(d.get("code") == "E1001" for d in last(nil_uri)), "the fix's check leaves the session unchanged")
rename = result(fix_start + 1)
check(len(rename) == 1 and rename[0].get("isPreferred") and
      [e["newText"] for e in rename[0]["edit"]["changes"][fix_uri]] == ["readFile", "readFile"], "a rename fix and its use")
skeleton = result(fix_start + 2)
check(len(skeleton) == 1 and not skeleton[0].get("isPreferred") and
      skeleton[0]["edit"]["changes"][fix_uri][0]["newText"].startswith("/// <#summary#>\n///\n/// - Parameter w:") and
      "/// - Returns:" in skeleton[0]["edit"]["changes"][fix_uri][0]["newText"], "the documentation skeleton")
letfix = result(fix_start + 3)
check(len(letfix) == 1 and [e["newText"] for e in letfix[0]["edit"]["changes"][fix_uri]] == ["var"],
      "E1168's fix declares the table var")
labelsig = result(labels_start + 1)
check(labelsig and labelsig["activeParameter"] == 2 and
      labelsig["signatures"][0]["label"].startswith("text(String, style: Double? = nil"), "signature help by label")
callsig = result(labels_start + 2)
check(callsig and callsig["activeParameter"] == 1 and callsig["signatures"][0]["label"] == "make(Double, Double) -> Double",
      "signature help of a callable intersection is its function type")
check(any(d.get("code") == "W1006" and d.get("tags") == [1] for d in second) and
      not any(d.get("tags") for d in first if d["code"] == "E1002"), "unused code is tagged Unnecessary")
caps = result(0)["capabilities"]
check(caps["codeActionProvider"]["codeActionKinds"] == ["quickfix", "source.fixAll.tork"] and caps["inlayHintProvider"] and
      caps["experimental"]["torkExplain"] and caps["semanticTokensProvider"]["full"], "the new capabilities")
formatted = result(new_start + 1)
check(formatted and formatted[0]["newText"] == format_cli and "\n  return 1\n" in format_cli,
      "formatting follows .torkrc as tork fmt does, not the request's options")
def hints(r):
    return [(h["position"]["line"], h["position"]["character"], h["label"]) for h in r]
def after(needle):
    p = pos(hints_text, needle, len(needle))
    return (p["line"], p["character"])
check(hints(result(new_start + 3)) == [after("(a") + (": Double",), after("(a, b") + (": String",),
                                       after("{ x") + (": Double",), after("for i") + (": Double",)],
      "inlay hints: unannotated bindings, a closure's named parameter, not var, $0 or annotated ones")
check(hints(result(new_start + 4)) == [after("{ x") + (": Double",), after("for i") + (": Double",)], "inlay hints in a range")
check("b: String" in result(new_start + 5)["contents"]["value"], "hover on a declaration of several names")
legend = caps["semanticTokensProvider"]["legend"]
def tokens(r, src):
    out, line, ch, data, lines = [], 0, 0, r["data"], src.split("\n")
    for k in range(0, len(data), 5):
        dl, dc, n, t, m = data[k:k + 5]
        line, ch = (line + dl, dc) if dl else (line, ch + dc)
        mods = {x for b, x in enumerate(legend["tokenModifiers"]) if m >> b & 1}
        out.append((line, ch, n, lines[line][ch:ch + n], legend["tokenTypes"][t], mods))
    return out
toks = tokens(result(new_start + 7), tokens_text)
def tok(needle, delta=0):
    p = pos(tokens_text, needle, delta)
    return next(((t[4], t[5]) for t in toks if (t[0], t[1]) == (p["line"], p["character"])), None)
check(all((a[0], a[1] + a[2]) <= (b[0], b[1]) for a, b in zip(toks, toks[1:])), "tokens are ordered and do not overlap")
check(tok("Math") == ("namespace", {"declaration"}) and tok("Color {") == ("enum", {"declaration"}) and
      tok("red,") == ("enumMember", {"declaration"}) and tok("Point {") == ("class", {"declaration"}) and
      tok("x: Double\n") == ("property", {"declaration"}) and tok("x: Double)") == ("parameter", {"declaration"}) and
      tok("length()") == ("method", {"declaration"}) and tok("sqrt") == ("function", {"defaultLibrary"}) and
      tok("red\n", 0) == ("enumMember", set()) and tok("Color.green") == ("enum", set()) and
      tok("Color.green", 6) == ("enumMember", set()) and tok("c: Color") == ("variable", {"declaration", "readonly"}) and
      tok("d = Color") == ("variable", {"declaration"}) and tok("$0") == ("parameter", set()) and
      tok("self.x =") is None and tok("Color = .red") is None, "semantic tokens: " + repr(toks))
check(any(t[1:3] == (expected_column - len('bad: Double = '), 3) and t[4] == "variable"
          for t in tokens(result(new_start + 8), unicode_text)),
      "a semantic token's column in UTF-16")
check("red: Color" in result(new_start + 9)["contents"]["value"], "hover on an enum case")
check(result(new_start + 10)["range"]["start"] == pos(tokens_text, "green\n"), "an enum case's definition")
cli_explain = json.loads(explain_cli.stdout)["data"] if explain_cli.stdout else {}
lsp_explain = result(new_start + 11)
check(lsp_explain.get("snapshot") == "1" and "inferred" in lsp_explain and
      {k: v for k, v in lsp_explain.items() if k != "snapshot"} == {k: v for k, v in cli_explain.items() if k != "snapshot"},
      "tork/explain is tork check --explain's data")
check(result(new_start + 12).get("expected") == "Double" and "error" not in result(new_start + 12),
      "tork/explain of an unsaved document with a code")
fixall = result(new_start + 13)
check(len(fixall) == 1 and fixall[0]["kind"] == "source.fixAll.tork" and
      fixall[0]["edit"]["changes"][fix_uri][0]["newText"] == fixall_cli and fixall_cli != fix_text,
      "Fix All is tork lint --fix's text, and only it is asked for")
badrc = next(m for m in got if m.get("id") == new_start + 15)
check(".torkrc: unknown lint rule" in badrc.get("error", {}).get("message", "") and
      any(m.get("method") == "window/logMessage" and ".torkrc: unknown lint rule" in m["params"]["message"] for m in got),
      "a .torkrc that cannot be read is reported with its own message")
healthy = next(m for m in got if m.get("id") == new_start + 16)
check("error" not in healthy and healthy.get("result") == result(new_start + 5),
      "a document that failed fails only its own requests: another document's hover is answered")
if failures:
    sys.exit("lsp: " + "; ".join(failures) + "\n" + json.dumps(got, indent=1)[:4000])

# Manifest sandboxing: Package.tork cannot inject into stdout JSON, traverse outside
# the package via types:, or use path-traversal target/product names.
sb_root = os.path.join(os.path.dirname(os.path.dirname(here)), "build", "make", "tests", "lsp-sandbox")
sandbox_dir = os.path.join(sb_root, "pkg")
os.makedirs(sandbox_dir, exist_ok=True)
with open(os.path.join(sb_root, "outside.tork"), "w") as f:
    f.write("public let secret = 1\n")
with open(os.path.join(sandbox_dir, "Package.tork"), "w") as f:
    f.write('print("INJECTED_STDOUT")\nlet package = Package(name: "ok", types: [Leak: ["../outside.tork"]])\n')
with open(os.path.join(sandbox_dir, "main.tork"), "w") as f:
    f.write("import Leak\nlet _ = Leak.secret\n")
sb = subprocess.run([sys.argv[1], "check", "--json", os.path.join(sandbox_dir, "main.tork")],
                    capture_output=True, text=True)
sb_json = json.loads(sb.stdout)
assert "INJECTED_STDOUT" not in sb.stdout, "Package.tork print must be suppressed"
assert "must stay within its package" in json.dumps(sb_json), sb.stdout

# Attribute (@pure, @forbid, ...) and declared effect completion in @forbid(...).
attr_dir = os.path.join(os.path.dirname(os.path.dirname(here)), "build", "make", "tests", "lsp-attrs")
os.makedirs(attr_dir, exist_ok=True)
attr_uri = "file://" + os.path.join(attr_dir, "attrs.tork")
attr_text = "effect AssetLoad\n@p\n@forbid(A\n"
attr_msgs = [
    ("initialize", {"rootUri": "file://" + attr_dir, "capabilities": {}}),
    ("initialized", {}),
    ("textDocument/didOpen", {"textDocument": {"uri": attr_uri, "languageId": "tork", "version": 1, "text": attr_text}}),
    ("textDocument/completion", {"textDocument": {"uri": attr_uri}, "position": {"line": 1, "character": 2}}),
    ("textDocument/completion", {"textDocument": {"uri": attr_uri}, "position": {"line": 2, "character": 9}}),
    ("shutdown", None),
    ("exit", None),
]
attr_in = b""
for idx, (m, p) in enumerate(attr_msgs):
    o = {"jsonrpc": "2.0", "method": m}
    if p is not None:
        o["params"] = p
    if not m.startswith(("initialized", "textDocument/did", "exit")):
        o["id"] = idx
    attr_in += frame(o)
attr_r = subprocess.run([sys.argv[1], "lsp"], input=attr_in, capture_output=True, timeout=30)
attr_out, attr_got = attr_r.stdout, []
while attr_out:
    head, _, rest = attr_out.partition(b"\r\n\r\n")
    n = int(head.split(b":")[1])
    attr_got.append(json.loads(rest[:n]))
    attr_out = rest[n:]
attr_caps = next(m for m in attr_got if m.get("id") == 0)["result"]["capabilities"]
assert "@" in attr_caps["completionProvider"]["triggerCharacters"], attr_caps
at_labels = {i["label"] for i in next(m for m in attr_got if m.get("id") == 3)["result"]["items"]}
ef_labels = {i["label"] for i in next(m for m in attr_got if m.get("id") == 4)["result"]["items"]}
assert "pure" in at_labels and "forbid" not in at_labels, at_labels
assert "AssetLoad" in ef_labels, ef_labels

# Struct semantic tokens, SymbolKind.Struct, hover allocation/size details, and opt-in AllocInLoop (W1032).
av_dir = os.path.join(os.path.dirname(os.path.dirname(here)), "build", "make", "tests", "lsp-alloc-vis")
os.makedirs(av_dir, exist_ok=True)
with open(os.path.join(av_dir, ".torkrc"), "w") as f:
    f.write('{"lint": {"AllocInLoop": "warning"}}\n')
av_uri = "file://" + os.path.join(av_dir, "vis.tork")
av_text = """\
struct Vec2 {
    var x: Double = 0.0
    var y: Double = 0.0
}

struct BigMat {
    var m0: Double = 0.0
    var m1: Double = 0.0
    var m2: Double = 0.0
    var m3: Double = 0.0
    var m4: Double = 0.0
    var m5: Double = 0.0
    var m6: Double = 0.0
    var m7: Double = 0.0
    var m8: Double = 0.0
}

class ScalarOnly {
    var hp: Double = 10.0
    var armor: Int = 1i
}

class NamedEntity {
    var name: String = "hero"
}

func addNums(_ a: Double, _ b: Double) -> Double {
    return a + b
}

func makeList() -> [Double] {
    return [1.0, 2.0]
}

func hotLoop(_ n: Int) -> Double {
    var acc = 0.0
    for i in 1...n {
        let v = Vec2(x: 1.0, y: 2.0)
        let s = ScalarOnly()
        let t = [1.0]
        let txt = "a" .. "b"
        acc = acc + v.x + s.hp + t[1] + #txt + Double(i)
    }
    return acc
}

let _m = BigMat()
let _n = NamedEntity()
let _ = addNums(1.0, 2.0) + #makeList() + hotLoop(2i) + _m.m0 + #_n.name
"""
# The settings apply to files on disk.
with open(os.path.join(av_dir, "vis.tork"), "w") as f:
    f.write(av_text)
av_msgs = [
    ("initialize", {"rootUri": "file://" + av_dir, "capabilities": {}}),
    ("initialized", {}),
    ("textDocument/didOpen", {"textDocument": {"uri": av_uri, "languageId": "tork", "version": 1, "text": av_text}}),
    ("textDocument/semanticTokens/full", {"textDocument": {"uri": av_uri}}),
    ("textDocument/documentSymbol", {"textDocument": {"uri": av_uri}}),
    ("textDocument/hover", {"textDocument": {"uri": av_uri}, "position": {"line": 0, "character": 8}}),   # Vec2
    ("textDocument/hover", {"textDocument": {"uri": av_uri}, "position": {"line": 5, "character": 8}}),   # BigMat
    ("textDocument/hover", {"textDocument": {"uri": av_uri}, "position": {"line": 17, "character": 8}}),  # ScalarOnly
    ("textDocument/hover", {"textDocument": {"uri": av_uri}, "position": {"line": 22, "character": 8}}),  # NamedEntity
    ("textDocument/hover", {"textDocument": {"uri": av_uri}, "position": {"line": 26, "character": 6}}),  # addNums
    ("textDocument/hover", {"textDocument": {"uri": av_uri}, "position": {"line": 30, "character": 6}}),  # makeList
    ("shutdown", None),
    ("exit", None),
]
av_in = b""
for idx, (m, p) in enumerate(av_msgs):
    o = {"jsonrpc": "2.0", "method": m}
    if p is not None:
        o["params"] = p
    if not m.startswith(("initialized", "textDocument/did", "exit")):
        o["id"] = idx
    av_in += frame(o)
av_r = subprocess.run([sys.argv[1], "lsp"], input=av_in, capture_output=True, timeout=30)
av_out, av_got = av_r.stdout, []
while av_out:
    head, _, rest = av_out.partition(b"\r\n\r\n")
    n = int(head.split(b":")[1])
    av_got.append(json.loads(rest[:n]))
    av_out = rest[n:]

av_caps = next(m for m in av_got if m.get("id") == 0)["result"]["capabilities"]
legend = av_caps["semanticTokensProvider"]["legend"]["tokenTypes"]
assert "struct" in legend, legend
struct_tok_idx = legend.index("struct")
class_tok_idx = legend.index("class")
sem_data = next(m for m in av_got if m.get("id") == 3)["result"]["data"]
sem_types = [sem_data[i + 3] for i in range(0, len(sem_data), 5)]
assert struct_tok_idx in sem_types and class_tok_idx in sem_types, (struct_tok_idx, class_tok_idx, sem_types)

syms = {s["name"]: s["kind"] for s in next(m for m in av_got if m.get("id") == 4)["result"]}
assert syms.get("Vec2") == 23 and syms.get("BigMat") == 23, syms
assert syms.get("ScalarOnly") == 5 and syms.get("NamedEntity") == 5, syms

def hover_val(req_id):
    return next(m for m in av_got if m.get("id") == req_id)["result"]["contents"]["value"]

h_vec2 = hover_val(5)
h_big = hover_val(6)
h_scalar = hover_val(7)
h_named = hover_val(8)
h_add = hover_val(9)
h_list = hover_val(10)
assert "struct (value type, 16 B," in h_vec2, h_vec2
assert "struct (value type, 72 B" in h_big and "copied by value" in h_big, h_big
assert "class (heap reference" in h_scalar and "consider `struct`" in h_scalar, h_scalar
assert "class (heap reference)" in h_named and "consider `struct`" not in h_named, h_named
assert "zero-alloc" in h_add, h_add
assert "Alloc" in h_list, h_list

pub_diags = [m["params"]["diagnostics"] for m in av_got if m.get("method") == "textDocument/publishDiagnostics"][-1]
w1032 = [d for d in pub_diags if d.get("code") == "W1032"]
assert len(w1032) == 3, w1032
w1032_msgs = "\n".join(d["message"] for d in w1032)
assert "constructing class 'ScalarOnly'" in w1032_msgs and "consider 'struct'" in w1032_msgs, w1032_msgs
assert "array literal allocates" in w1032_msgs and "string concatenation allocates" in w1032_msgs, w1032_msgs
assert "Vec2" not in w1032_msgs, w1032_msgs

print("lsp session ok")
