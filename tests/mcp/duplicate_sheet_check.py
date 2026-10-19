"""duplicate_sheet against a scratch copy of the real project, on a second QET instance.
Records what must hold BEFORE running: copy has the same counts, symbol uuids disjoint
from the source, wires dock only to copies, arrow pairs linked on the copy, later
sheets' cross-reference texts follow the renumber, source sheet unchanged."""
import json, sys, urllib.request, re
PORT = int(sys.argv[1]); PATH = sys.argv[2]
def call(tool, args=None):
    body = json.dumps({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":tool,"arguments":args or {}}}).encode()
    r = json.load(urllib.request.urlopen(urllib.request.Request(f"http://127.0.0.1:{PORT}/mcp", body, {"Content-Type":"application/json","Accept":"application/json, text/event-stream"}), timeout=120))
    res = r["result"]; txt = res["content"][0]["text"]
    if res.get("isError"): raise SystemExit(f"{tool} ERROR: {txt}")
    return json.loads(txt)
fails = []
def check(ok, label, detail=""):
    print(("PASS " if ok else "FAIL ") + label + (f"  [{detail}]" if detail else "")); ok or fails.append(label)
p = call("open_project", {"path": PATH}); proj = p.get("project", p.get("index", 0))
before = call("list_sheets", {"project": proj})["sheets"]
src_syms_before = call("list_symbols", {"project": proj, "sheet": 3})
def xref_texts(sheet):
    out = {}
    for s in call("list_symbols", {"project": proj, "sheet": sheet})["symbols"]:
        out[s["uuid"]] = sorted(t.get("text","") for t in s.get("texts", []) if re.fullmatch(r"\d+-[A-Z]+\d+", t.get("text","")))
    return out
# a later sheet with cross references, found by title so the check survives sheets being added
LATER = "Sample Sheet 4"
later_index = [s["index"] for s in before if s["title"] == LATER][0]
later_before = xref_texts(later_index)
d = call("duplicate_sheet", {"project": proj, "sheet": 3, "title": "Sample Sheet 3"})
print(json.dumps({k: d[k] for k in ("index","title","symbol_count","wire_count","source_symbols","source_wires","dropped_links")}))
after = call("list_sheets", {"project": proj})["sheets"]
check(len(after) == len(before) + 1, "one sheet added", f"{len(before)}->{len(after)}")
check(d["index"] == 4, "copy inserted at index 4 (sheet 5)", str(d["index"]))
check([s["title"] for s in after[5:]] == [s["title"] for s in before[4:]], "later sheets moved up one, order kept")
check(after[3]["title"] == before[3]["title"], "source still at index 3")
check(d["symbol_count"] == d["source_symbols"] and d["wire_count"] == d["source_wires"], "same symbol and wire counts", f'{d["symbol_count"]}/{d["wire_count"]}')
src = call("list_symbols", {"project": proj, "sheet": 3})["symbols"]; cp = call("list_symbols", {"project": proj, "sheet": 4})["symbols"]
su = {s["uuid"] for s in src}; cu = {s["uuid"] for s in cp}
allu = [s["uuid"] for s in call("list_symbols", {"project": proj})["symbols"]]
check(not (su & cu), "copy symbol uuids disjoint from source", f"{len(su & cu)} shared")
check(len(allu) == len(set(allu)), "symbol uuids unique project-wide", f"{len(allu)-len(set(allu))} dupes")
check(sorted((s["name"], s.get("label",""), round(s["x"]), round(s["y"])) for s in src) == sorted((s["name"], s.get("label",""), round(s["x"]), round(s["y"])) for s in cp), "same symbols at same places with same labels")
check(json.dumps(src_syms_before["symbols"], sort_keys=True) == json.dumps(src, sort_keys=True), "source sheet's symbols unchanged")
w = call("list_wires", {"project": proj, "sheet": 4})["wires"]
ends = set()
for x in w:
    for k in ("from","to"):
        e = x.get(k) or {}; ends.add(e.get("symbol") or e.get("uuid"))
check(ends and ends <= cu, "copy's wires dock only to copied symbols", f"{len(ends - cu)} foreign ends")
sw = call("list_wires", {"project": proj, "sheet": 3})["wires"]
check(sorted(x.get("text","") for x in sw) == sorted(x.get("text","") for x in w), "wire numbers match source")
for sh in (3, 4):
    r = call("check_sheet", {"project": proj, "sheet": sh, "checks": ["arrow_unlinked"]})
    n = len(r.get("findings", [])); print(f"  sheet {sh} arrow_unlinked findings: {n}")
    if sh == 3: n_src = n
    else: check(n == n_src, "copy has no more unlinked arrows than the source", f"src {n_src} copy {n}")
later_after = xref_texts(later_index + 1)
ch = [(later_before[u], later_after.get(u)) for u in later_before if later_before[u]]
moved = all(a and all(int(t.split("-")[0]) == int(b0.split("-")[0]) + 1 for t, b0 in zip(a, b)) for b, a in ch)
check(ch and moved, "cross-reference texts on a later sheet renumbered +1", str(ch[:3]))
copy_xref = [t for s in cp for t in (x.get("text","") for x in s.get("texts",[])) if re.fullmatch(r"\d+-[A-Z]+\d+", t)]
check(copy_xref and all(t.startswith("5-") for t in copy_xref), "copy's own arrows point at sheet 5", str(copy_xref[:4]))
call("render_sheet", {"project": proj, "sheet": 4, "path": PATH.replace(".qet", "_sheet5.png")})
call("save_project", {"project": proj, "path": PATH.replace(".qet", "_dup.qet")})
# close it, so stopping the test instance leaves no autosave for an editor to restore
call("close_project", {"project": proj, "discard": True})
print("FAILURES:", fails); sys.exit(1 if fails else 0)
