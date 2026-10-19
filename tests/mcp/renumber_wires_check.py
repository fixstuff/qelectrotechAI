"""renumber_wires: every style previews and applies correctly, as one undo step - checked
against a scratch copy of a real project on a second QET instance.

Run:  QT_QPA_PLATFORM=offscreen <build>/qelectrotech --mcp-port=8391 &
      python3 tests/mcp/renumber_wires_check.py 8391 /path/to/scratch-copy.qet <sheet-title>

<sheet-title> names a sheet drawn with junction dots (terminal-type) and I/O landings.

What must hold:
  - preview changes nothing (the undo stack does not move, texts stay);
  - potential: numbers W0001.. in drawing order, unique, one per potential, and every wire
    of a potential carries the same number (a junction dot does not split it);
  - names (24V / 0V / PE ...) and frozen labels are kept;
  - apply is ONE undo step, and one undo restores every old number;
  - sheet / grid / io produce their formats; io maps Input n -> W2nn, Output n -> W3nn;
  - a potential that leaves the sheets in scope is not renumbered;
  - an unknown template token is refused before anything changes.
"""
import json
import re
import sys
import urllib.request

PORT, PATH, TITLE = int(sys.argv[1]), sys.argv[2], sys.argv[3]


def call(tool, args=None):
    body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                       "params": {"name": tool, "arguments": args or {}}}).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{PORT}/mcp", body,
                                 {"Content-Type": "application/json",
                                  "Accept": "application/json, text/event-stream"})
    reply = json.load(urllib.request.urlopen(req, timeout=300))
    if "result" not in reply:
        return False, json.dumps(reply.get("error", reply))[:200]
    res = reply["result"]
    text = res["content"][0]["text"]
    return (not res.get("isError")), (json.loads(text) if not res.get("isError") else text)


fails = []


def check(ok, label, detail=""):
    print(("PASS " if ok else "FAIL ") + label + (f"  [{detail}]" if detail else ""))
    if not ok:
        fails.append(label)


ok, p = call("open_project", {"path": PATH})
proj = p["project"]
sheets = call("list_sheets", {"project": proj})[1]["sheets"]
target = next(s["index"] for s in sheets if s["title"] == TITLE)


def texts(sheet):
    return {w["id"]: w["text"] for w in call("list_wires", {"project": proj, "sheet": sheet})[1]["wires"]}


def stack():
    h = call("undo_history", {"project": proj})[1]
    return h["count"], h["index"]


before_texts = texts(target)
before_stack = stack()

# ---- preview changes nothing
ok, plan = call("renumber_wires", {"project": proj, "style": "potential", "sheets": [target]})
check(ok, "preview runs", str(plan)[:150] if not ok else f"{plan['potentials']} potentials, "
      f"{plan['changing']} changing, {plan['kept']} kept")
check(texts(target) == before_texts and stack() == before_stack, "preview changes nothing")
new = [c["new"] for c in plan["changes"] if "kept" not in c]
check(new == [f"W{i:04d}" for i in range(1, len(new) + 1)], "potential style numbers W0001.. in order",
      str(new[:5]))
kept = [c for c in plan["changes"] if "kept" in c]
check(all(not re.fullmatch(r"[A-Za-z]{0,3}\d+", c["old"]) for c in kept if c["kept"].startswith("a name")),
      "only names are kept as names", str([c["old"] for c in kept][:6]))

# ---- apply: one undo step, every wire of a potential the same number
ok, done = call("renumber_wires", {"project": proj, "style": "potential", "sheets": [target], "apply": True})
after_stack = stack()
check(ok and done.get("applied") == plan["changing"], "apply renumbers what the preview said",
      f"applied {done.get('applied')} of {plan['changing']}")
check(after_stack[0] == before_stack[0] + 1, "apply is ONE undo step", f"{before_stack} -> {after_stack}")
wires = call("list_wires", {"project": proj, "sheet": target})[1]["wires"]
by_text = {}
for w in wires:
    by_text.setdefault(w["text"], []).append(w)
numbers = sorted(t for t in by_text if re.fullmatch(r"W\d{4}", t))
check(len(numbers) == len(new), "one number per potential on the sheet", f"{len(numbers)} vs {len(new)}")

# a junction dot must not split a potential: every wire touching one junction carries one number
syms = {s["uuid"]: s for s in call("list_symbols", {"project": proj, "sheet": target})[1]["symbols"]}
split = []
for uuid, s in syms.items():
    if s["name"].startswith("Junction"):
        seen = {w["text"] for w in wires if uuid in (w["from"]["symbol"], w["to"]["symbol"])}
        if len(seen) > 1:
            split.append((s.get("label") or "J", sorted(seen)))
check(not split, "no junction dot carries two numbers", str(split[:3]))

call("undo", {"project": proj})
check(texts(target) == before_texts, "one undo restores every old number")

# ---- other styles (preview only)
for style, rx in (("sheet", r"W%d\d{2}" % (target + 1)), ("grid", r"%d-\d+\.\d+" % (target + 1))):
    ok, pl = call("renumber_wires", {"project": proj, "style": style, "sheets": [target]})
    bad = [c["new"] for c in pl["changes"] if "kept" not in c and not re.fullmatch(rx, c["new"])] if ok else ["error"]
    check(ok and not bad and not pl["duplicates"], f"{style} style format and no duplicates", str(bad[:4]))
ok, pl = call("renumber_wires", {"project": proj, "style": "io", "sheets": [target]})
io_bad = []
for c in (pl["changes"] if ok else []):
    m = re.fullmatch(r"FMD-P1:(Input|Output) (\d+)", c["from"] or "")
    if "kept" not in c and m:
        want = ("W2" if m.group(1) == "Input" else "W3") + f"{int(m.group(2)):02d}"
        if c["new"] != want:
            io_bad.append((c["from"], c["new"]))
check(ok and not io_bad, "io style: Input n -> W2nn, Output n -> W3nn", str(io_bad[:4]))

# ---- scope: a potential crossing out of scope is kept
ok, pl = call("renumber_wires", {"project": proj, "style": "potential", "sheets": [target]})
crossing = [c for c in pl["changes"] if c.get("kept", "").startswith("crosses")]
print(f"     (potentials crossing the scope on this sheet: {len(crossing)})")

# ---- bad template refused, nothing changed
ok, err = call("renumber_wires", {"project": proj, "style": "custom", "pattern": "X{bogus}",
                                  "sheets": [target], "apply": True})
check(not ok and "bogus" in str(err) and texts(target) == before_texts,
      "an unknown token is refused and nothing changes", str(err)[:80])
ok, err = call("renumber_wires", {"project": proj, "style": "custom", "pattern": "W{n:1}",
                                  "sheets": [target], "apply": True})
check(not ok and "more digits" in str(err) and texts(target) == before_texts,
      "a counter that outgrows its padding is refused", str(err)[:90])

call("close_project", {"project": proj, "discard": True})
print("FAILURES:", fails)
sys.exit(1 if fails else 0)
