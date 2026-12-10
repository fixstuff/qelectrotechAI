"""project_defaults: what a new sheet starts with - checked against a scratch copy of a real
project on a second QET instance.

Run:  QT_QPA_PLATFORM=offscreen <build>/qelectrotech --mcp-port=8391 &
      python3 tests/mcp/project_defaults_check.py 8391 /path/to/scratch-copy.qet

What must hold:
  - with no fields it only reads, and changes nothing;
  - author, filename, size C (29 x 60 / 16 x 80) and a wire colour set as defaults are what a
    NEW sheet gets, and a wire drawn on that sheet carries the colour;
  - existing sheets keep their own title block and grid.
"""
import json
import sys
import urllib.request

PORT, PATH = int(sys.argv[1]), sys.argv[2]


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
sheets_before = call("list_sheets", {"project": proj})[1]["sheets"]

ok, d0 = call("project_defaults", {"project": proj})
check(ok and call("list_sheets", {"project": proj})[1]["sheets"] == sheets_before,
      "reading the defaults changes nothing", json.dumps(d0)[:120] if ok else str(d0)[:120])

ok, d1 = call("project_defaults", {"project": proj, "author": "Defaults Test", "filename": "DEFAULTS.QET",
                                   "size": "C", "wire_color": "BU"})
check(ok and d1["author"] == "Defaults Test" and d1["columns"] == 29 and d1["rows"] == 16
      and d1["wire_color"] == "BU", "the reply shows the new defaults", json.dumps(d1)[:160] if ok else str(d1)[:120])

ok, sheet = call("add_sheet", {"project": proj, "title": "defaults probe"})
check(ok and sheet["author"] == "Defaults Test" and sheet["columns"] == 29 and sheet["rows"] == 16
      and sheet["width"] == 1760, "a NEW sheet starts with the defaults",
      f"{sheet.get('author')} {sheet.get('columns')}x{sheet.get('rows')} {sheet.get('width')}" if ok else str(sheet)[:100])

after = {s["index"]: s for s in call("list_sheets", {"project": proj})[1]["sheets"]}
changed = [s["title"] for s in sheets_before if (after[s["index"]]["author"], after[s["index"]]["columns"])
           != (s["author"], s["columns"])]
check(not changed, "existing sheets keep their own title block and grid", str(changed[:3]))

# a wire drawn on the new sheet carries the default colour
lib = "common://10_electric/10_allpole/100_folio_referencing/m_cable_folio_next_h.elmt"
ok1, a = call("add_symbol", {"project": proj, "sheet": sheet["index"], "path": lib, "x": 200, "y": 200})
ok2, b = call("add_symbol", {"project": proj, "sheet": sheet["index"], "path": lib, "x": 400, "y": 200, "rotation": 180})
ok3, w = call("add_wire", {"project": proj, "from": {"symbol": a["uuid"], "terminal": 0},
                           "to": {"symbol": b["uuid"], "terminal": 0}}) if ok1 and ok2 else (False, "no symbols")
wires = call("list_wires", {"project": proj, "sheet": sheet["index"]})[1]["wires"]
check(ok3 and wires and wires[0].get("wire_color") == "BU", "a wire on the new sheet takes the default colour",
      str([x.get("wire_color") for x in wires]) if wires else str(w)[:100])

call("close_project", {"project": proj, "discard": True})
print("FAILURES:", fails)
sys.exit(1 if fails else 0)
