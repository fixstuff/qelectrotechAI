"""renumber_symbols: recount device tags in their current style - checked against a scratch
copy of a real project on a second QET instance.

Run:  QT_QPA_PLATFORM=offscreen <build>/qelectrotech --mcp-port=8391 &
      python3 tests/mcp/renumber_symbols_check.py 8391 /path/to/scratch-copy.qet

What must hold:
  - preview changes nothing;
  - per type the new numbers run 1..N in the plan's order, each type keeping its padding;
  - apply is ONE undo step; afterwards every symbol of a device carries the device's new base
    tag with its own suffix unchanged; tags not shaped TYPE+NUMBER are untouched;
  - links (arrow pairs, master/slave) are the same before and after;
  - one undo restores every tag;
  - when a new tag would collide with a device outside the scope, apply is refused and
    nothing changes;
  - a note that quotes a tag is reported in mentioned_in;
  - names on the keep list (TB24, TB0V) stay as they are.
"""
import json
import re
import sys
import urllib.request
from collections import defaultdict

PORT, PATH = int(sys.argv[1]), sys.argv[2]
SHAPE = re.compile(r"^([A-Za-z]+)(\d+)(.*)$")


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


def labels():
    return {s["uuid"]: (s.get("label") or "") for s in call("list_symbols", {"project": proj})[1]["symbols"]}


def links():
    return {s["uuid"]: sorted(l["uuid"] for l in s.get("links", []))
            for s in call("list_symbols", {"project": proj})[1]["symbols"] if s.get("links")}


def stack():
    h = call("undo_history", {"project": proj})[1]
    return h["count"], h["index"]


before, before_links, before_stack = labels(), links(), stack()

ok, plan = call("renumber_symbols", {"project": proj})
check(ok, "preview runs", str(plan)[:160] if not ok else
      f"{plan['devices']} devices, {plan['changing']} changing, {plan['kept']} kept, dups {plan['duplicates']}")
check(labels() == before and stack() == before_stack, "preview changes nothing")

per_type = defaultdict(list)
for c in plan["changes"]:
    if "kept" not in c:
        per_type[c["type"]].append(c)
bad = []
for t, rows in per_type.items():
    nums = [int(SHAPE.match(r["new"]).group(2)) for r in rows]
    if nums != list(range(1, len(nums) + 1)):
        bad.append((t, nums[:6]))
    old_padded = any(len(SHAPE.match(r["old"]).group(2)) > 1 and SHAPE.match(r["old"]).group(2).startswith("0") for r in rows)
    if old_padded and any(len(SHAPE.match(r["new"]).group(2)) < 2 for r in rows):
        bad.append((t, "padding lost"))
check(not bad, "per type 1..N in order, padding kept", str(bad[:4]))

quoted = [c for c in plan["changes"] if c.get("mentioned_in")]
check(len(quoted) > 0, "notes that quote a tag are reported", f"{len(quoted)} devices quoted, e.g. "
      + (f"{quoted[0]['old']}: {quoted[0]['mentioned_in'][0][:50]}" if quoted else ""))

# ---- apply over the whole project
if plan["duplicates"]:
    print("     (whole-project plan has duplicates; apply must be refused)")
ok, done = call("renumber_symbols", {"project": proj, "apply": True})
if plan["duplicates"]:
    check(not ok and labels() == before, "apply refused on duplicates, nothing changed", str(done)[:100])
else:
    check(ok and done.get("applied") == plan["changing"], "apply renumbers what the preview said",
          f"{done.get('applied') if ok else done}")
    check(stack()[0] == before_stack[0] + 1, "apply is ONE undo step")
    after = labels()
    new_base = {c["old"]: c["new"] for c in plan["changes"]}
    wrong = []
    for uuid, old in before.items():
        m = SHAPE.match(old.strip())
        if not m:
            if after[uuid] != old:
                wrong.append(("unshaped changed", old, after[uuid]))
            continue
        base, suffix = m.group(1) + m.group(2), m.group(3)
        want = new_base.get(base, base) + suffix
        if base in new_base and after[uuid].strip() != want:
            wrong.append((old, after[uuid], want))
    check(not wrong, "every symbol takes its device's new tag, suffix kept; unshaped tags untouched",
          str(wrong[:3]))
    check(links() == before_links, "links unchanged")
    call("undo", {"project": proj})
    check(labels() == before, "one undo restores every tag")

# ---- names on the keep list are not renumbered (voltage banks look numbered: TB24, TB0V)
ok, pk = call("renumber_symbols", {"project": proj, "keep": ["TB24", "TB0V"]})
banks = [c for c in pk["changes"] if c["old"] in ("TB24", "TB0")] if ok else []
check(banks and all(c.get("kept", "").startswith("a name") and c["new"] == c["old"] for c in banks),
      "keep list holds names that only look numbered", str([(c["old"], c["new"], c.get("kept")) for c in banks]))

# ---- a collision with a device outside the scope is refused
sheets = call("list_sheets", {"project": proj})[1]["sheets"]
refused_checked = False
for s in sheets:
    ok, pl = call("renumber_symbols", {"project": proj, "sheets": [s["index"]]})
    if ok and pl["duplicates"]:
        ok2, err = call("renumber_symbols", {"project": proj, "sheets": [s["index"]], "apply": True})
        check(not ok2 and "collide" in str(err) and labels() == before,
              f"collision with a device outside sheet {s['index'] + 1} refuses apply, nothing changes",
              f"dups {pl['duplicates'][:4]}")
        refused_checked = True
        break
check(refused_checked, "found a scope that collides (to prove the refusal)")

call("close_project", {"project": proj, "discard": True})
print("FAILURES:", fails)
sys.exit(1 if fails else 0)
