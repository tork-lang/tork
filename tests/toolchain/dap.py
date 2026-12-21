#!/usr/bin/env python3
"""Drives `tork debug --dap` through one session on tests/toolchain/debug/
program.tork (docs/toolchain/debug.md) and checks the protocol: a conditional
breakpoint, stack, scopes, variables, setVariable, evaluate, stepping, a
logpoint, output and the end; then a second session on spin.tork: a caught
error under the "all" filter, and a pause of a running loop.
Usage: dap.py <tork>."""
import json, os, queue, subprocess, sys, threading, time

here = os.path.dirname(os.path.abspath(__file__))
prog = os.path.join(here, "debug", "program.tork")

def frame(o):
    b = json.dumps(o).encode()
    return b"Content-Length: %d\r\n\r\n" % len(b) + b

requests = [
    ("initialize", {"adapterID": "tork"}),
    ("launch", {"program": prog, "cwd": os.path.dirname(prog)}),
    ("setBreakpoints", {"source": {"path": prog}, "breakpoints": [{"line": 5, "condition": "a == 3"}]}),
    ("configurationDone", {}),
    ("stackTrace", {"threadId": 1}),
    ("scopes", {"frameId": 1}),
    ("variables", {"variablesReference": 3}),
    ("setVariable", {"variablesReference": 1, "name": "b", "value": "b + 10"}),
    ("evaluate", {"expression": "a + b", "frameId": 0}),
    ("setBreakpoints", {"source": {"path": prog}, "breakpoints": [{"line": 21, "logMessage": "total is {total}"}]}),
    ("next", {"threadId": 1}),
    ("stepOut", {"threadId": 1}),
    ("continue", {"threadId": 1}),
    ("evaluate", {"expression": "point", "frameId": 0}),
    ("variables", {"variablesReference": 100001}),
    ("continue", {"threadId": 1}),
    ("disconnect", {}),
]
data = b"".join(frame({"seq": i + 1, "type": "request", "command": c, "arguments": a})
                for i, (c, a) in enumerate(requests))
r = subprocess.run([sys.argv[1], "debug", "--dap"], input=data, capture_output=True, timeout=60)
out, msgs = r.stdout.decode(), []
while out:
    head, _, rest = out.partition("\r\n\r\n")
    n = int(head.split(":")[1])
    msgs.append(json.loads(rest[:n]))
    out = rest[n:]

def response(seq):
    return next(m for m in msgs if m["type"] == "response" and m["request_seq"] == seq)

events = [m for m in msgs if m["type"] == "event"]
failures = []
def check(ok, what):
    if not ok:
        failures.append(what)

check(all(m["success"] for m in msgs if m["type"] == "response"), "every request succeeds")
check(response(3)["body"]["breakpoints"] == [{"verified": True, "line": 5}],
      "breakpoints set before the program loads")
frames = response(5)["body"]["stackFrames"]
check([f["name"] for f in frames] == ["add", "sumto", "main chunk"], "stack trace")
check(frames[0]["line"] == 5 and frames[0]["source"]["path"] == os.path.realpath(prog), "frame source")
check([s["name"] for s in response(6)["body"]["scopes"]] == ["Locals", "Upvalues"], "scopes")
check([(v["name"], v["value"]) for v in response(7)["body"]["variables"]] == [("n", "3"), ("s", "3"), ("i", "3")],
      "the condition holds only at the third call: locals of the calling frame")
check(response(8)["body"]["value"] == "13", "setVariable")
check(response(9)["body"]["result"] == "16", "evaluate in a frame, after setVariable")
check(response(14)["body"]["result"] == "[x: 1, y: [2, 3]]", "evaluate a table")
check(sorted((v["name"], v["value"]) for v in response(15)["body"]["variables"]) == [("x", "1"), ("y", "[2, 3]")],
      "a table expands")
reasons = [e["body"]["reason"] for e in events if e["event"] == "stopped"]
check(reasons == ["breakpoint", "step", "step", "exception"], "stops: %s" % reasons)
output = "".join(e["body"]["output"] for e in events if e["event"] == "output")
check("total is 26\ntotal\t26\n" in output and "boom" in output, "program output, after a logpoint")
check([e["event"] for e in events][-2:] == ["exited", "terminated"] and
      next(e for e in events if e["event"] == "exited")["body"]["exitCode"] == 1, "the end")

# The second session, driven as a client does: requests after the events.
spin = os.path.join(here, "debug", "spin.tork")
p = subprocess.Popen([sys.argv[1], "debug", "--dap"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
inbox = queue.Queue()
def read():
    while True:
        head = b""
        while not head.endswith(b"\r\n\r\n"):
            c = p.stdout.read(1)
            if not c:
                inbox.put(None)
                return
            head += c
        inbox.put(json.loads(p.stdout.read(int(head.split(b":")[1]))))
threading.Thread(target=read, daemon=True).start()
def send(seq, command, args):
    p.stdin.write(frame({"seq": seq, "type": "request", "command": command, "arguments": args}))
    p.stdin.flush()
def until(event):
    end = time.time() + 20
    while time.time() < end:
        try:
            m = inbox.get(timeout=1)
        except queue.Empty:
            continue
        if m is None:
            return None
        if m["type"] == "event" and m["event"] == event or m["type"] == "response" and m["request_seq"] == event:
            return m
    return None
send(1, "initialize", {"adapterID": "tork"})
send(2, "launch", {"program": spin})
send(3, "setExceptionBreakpoints", {"filters": ["all"]})
send(4, "configurationDone", {})
m = until("stopped")
check(m is not None and m["body"]["reason"] == "exception" and m["body"]["text"].endswith("caught"),
      "the all filter stops at a caught error")
send(5, "continue", {"threadId": 1})
time.sleep(0.3)
send(6, "pause", {"threadId": 1})
m = until("stopped")
check(m is not None and m["body"]["reason"] == "pause", "pause stops a running loop")
send(7, "evaluate", {"expression": "n > 0", "frameId": 0})
m = until(7)
check(m is not None and m["body"]["result"] == "true", "evaluate after a pause")
send(8, "disconnect", {})
check(until(8) is not None and p.wait(10) == 0, "disconnect ends the paused program")

# Third session: launch with checkContracts=true stops on a violated @requires.
cdir = os.path.join(os.path.dirname(os.path.dirname(here)), "build", "make", "tests", "dap-contracts")
os.makedirs(cdir, exist_ok=True)
cprog = os.path.join(cdir, "req.tork")
with open(cprog, "w") as f:
    f.write("@requires(x > 0)\nfunc f(_ x: Double) -> Double { x }\nprint(f(-1))\n")
cp = subprocess.Popen([sys.argv[1], "debug", "--dap"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
cinbox = queue.Queue()
def cread():
    while True:
        head = b""
        while not head.endswith(b"\r\n\r\n"):
            c = cp.stdout.read(1)
            if not c:
                cinbox.put(None)
                return
            head += c
        cinbox.put(json.loads(cp.stdout.read(int(head.split(b":")[1]))))
threading.Thread(target=cread, daemon=True).start()
def csend(seq, command, args):
    cp.stdin.write(frame({"seq": seq, "type": "request", "command": command, "arguments": args}))
    cp.stdin.flush()
def cuntil(event):
    end = time.time() + 20
    while time.time() < end:
        try:
            m = cinbox.get(timeout=1)
        except queue.Empty:
            continue
        if m is None:
            return None
        if m["type"] == "event" and m["event"] == event or m["type"] == "response" and m["request_seq"] == event:
            return m
    return None
csend(1, "initialize", {"adapterID": "tork"})
csend(2, "launch", {"program": cprog, "checkContracts": True})
csend(3, "configurationDone", {})
cm = cuntil("stopped")
check(cm is not None and cm["body"]["reason"] == "exception" and "@requires" in cm["body"].get("text", ""),
      "checkContracts stops at a violated @requires")
csend(4, "disconnect", {})
check(cuntil(4) is not None and cp.wait(10) == 0, "disconnect ends the contract session")

if failures or r.returncode != 1:
    sys.stderr.write("dap.py: failed: %s (exit %d)\n%s\n" % (", ".join(failures), r.returncode,
                                                         "\n".join(json.dumps(m) for m in msgs)))
    sys.exit(1)
print("dap: %d messages ok" % len(msgs))
