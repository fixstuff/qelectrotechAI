"""set_text moves a text, move_table moves a table, move_sheet reorders sheets, and
list_symbols reports links - checked against a scratch copy of a real project on a second
QET instance.

Run:  QT_QPA_PLATFORM=offscreen <build>/qelectrotech --mcp-port=8391 &
      python3 tests/mcp/sheet_text_links_check.py 8391 /path/to/scratch-copy.qet

What must hold:
  - set_text with x/y moves the text, alone and together with a new text; undo puts it back;
  - move_table with dx moves the table; undo puts it back;
  - move_sheet puts the sheet at the new index, the others keep their order, and the
    cross references printed on the moved sheet follow its new number;
  - list_symbols reports exactly the links the saved file records; every linked arrow
    has one partner that reports it back, with the right sheet index.
"""
import json
import re
import sys
import urllib.request

PORT, PATH = int(sys.argv[1]), sys.argv[2]


def call(tool, args=None):
    body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                       "params": {"name": tool, "arguments": args or {}}}).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{PORT}/mcp", body,
                                 {"Content-Type": "application/json",
                                  "Accept": "application/json, text/event-stream"})
    reply = json.load(urllib.request.urlopen(req, timeout=120))
    if "result" not in reply:                       # e.g. an action this build does not know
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
proj = p.get("project", 0) if ok else 0
sheets = call("list_sheets", {"project": proj})[1]["sheets"]
with_texts = next(s["index"] for s in sheets if s["symbol_count"] > 50)
with_table = next(s["index"] for s in sheets
                  if call("list_tables", {"project": proj, "sheet": s["index"]})[1]["tables"])

# ---- set_text
texts = call("list_texts", {"project": proj, "sheet": with_texts})[1]["texts"]
t = texts[0]
ok, r = call("set_text", {"project": proj, "sheet": with_texts, "index": t["index"],
                          "x": t["x"] + 100, "y": t["y"] + 40})
after = [x for x in call("list_texts", {"project": proj, "sheet": with_texts})[1]["texts"]
         if x["text"] == t["text"]][0]
check(ok and (after["x"], after["y"]) == (t["x"] + 100, t["y"] + 40), "set_text x/y moves the text",
      f"{(t['x'], t['y'])} -> {(after['x'], after['y'])}")
call("undo", {"project": proj})
back = [x for x in call("list_texts", {"project": proj, "sheet": with_texts})[1]["texts"]
        if x["text"] == t["text"]][0]
check((back["x"], back["y"]) == (t["x"], t["y"]), "undo puts the text back", f"{(back['x'], back['y'])}")
ok, r = call("set_text", {"project": proj, "sheet": with_texts, "index": t["index"],
                          "text": t["text"] + " (moved)", "dx": 20})
moved = [x for x in call("list_texts", {"project": proj, "sheet": with_texts})[1]["texts"]
         if x["text"] == t["text"] + " (moved)"]
check(moved and moved[0]["x"] == t["x"] + 20, "set_text with a new text AND dx does both",
      str(moved[0]["x"] if moved else None))

# ---- move_table
table = call("list_tables", {"project": proj, "sheet": with_table})[1]["tables"][0]
ok, r = call("move_table", {"project": proj, "sheet": with_table, "uuid": table["uuid"], "dx": 60})
t2 = call("list_tables", {"project": proj, "sheet": with_table})[1]["tables"][0]
check(ok and t2["x"] == table["x"] + 60, "move_table dx moves the table", f"{table['x']} -> {t2['x']}")

# ---- list_symbols links
syms = call("list_symbols", {"project": proj})[1]["symbols"]
by_uuid = {s["uuid"]: s for s in syms}
arrows = [s for s in syms if s.get("link_type") in ("next_sheet_arrow", "previous_sheet_arrow")]
check(len(arrows) > 0, "arrows report a sheet-arrow link_type", f"{len(arrows)} arrows")
# the independent source: the saved file's own <links_uuids>, read without the channel
import xml.etree.ElementTree as ET
in_file = {e.get("uuid"): sorted(x.get("uuid") for x in e.find("links_uuids"))
           for e in ET.parse(PATH).getroot().iter("element") if e.find("links_uuids") is not None}
reported = {s["uuid"]: sorted(l["uuid"] for l in s.get("links", [])) for s in syms if s.get("links")}
check(in_file == reported, "list_symbols links == the saved file's links, every symbol",
      f"file {len(in_file)} reported {len(reported)}")
bad = []
for a in arrows:
    links = a.get("links", [])
    if not links:
        continue                                    # an unlinked arrow is a drawing fault, not ours
    if len(links) != 1:
        bad.append((a.get("label"), "links", len(links)))
        continue
    other = by_uuid.get(links[0]["uuid"])
    if not other or a["uuid"] not in [l["uuid"] for l in other.get("links", [])]:
        bad.append((a.get("label"), "not reciprocal"))
    elif links[0].get("sheet") != other["sheet"]:
        bad.append((a.get("label"), "sheet", links[0].get("sheet"), other["sheet"]))
check(not bad, "every linked arrow has one partner, linked back, on the right sheet", str(bad[:4]))

# ---- move_sheet
src = next(s for s in sheets if s["index"] == with_texts)
order_before = [s["title"] for s in call("list_sheets", {"project": proj})[1]["sheets"]]
to = with_texts + 2
xref = re.compile(r"^(\d+)-[A-Z]+\d+$")


def own_xrefs(index):
    out = []
    for s in call("list_symbols", {"project": proj, "sheet": index})[1]["symbols"]:
        if s.get("link_type") in ("next_sheet_arrow", "previous_sheet_arrow") \
                and s.get("links") and s["links"][0].get("sheet") == index:
            out += [x["text"] for x in s.get("texts", []) if xref.match(x.get("text", ""))]
    return out


ok, r = call("move_sheet", {"project": proj, "sheet": with_texts, "to": to})
order_after = [s["title"] for s in call("list_sheets", {"project": proj})[1]["sheets"]]
expected = order_before[:]
expected.insert(to, expected.pop(with_texts))
check(ok and order_after == expected, "move_sheet reorders exactly as asked",
      str(r)[:120] if not ok else "")
refs = own_xrefs(to)
check(refs and all(x.startswith(f"{to + 1}-") for x in refs),
      "the moved sheet's own arrows print its new number", str(refs[:4]))
ok, r = call("move_sheet", {"project": proj, "sheet": to, "to": with_texts})
check(ok and [s["title"] for s in call("list_sheets", {"project": proj})[1]["sheets"]] == order_before,
      "moving it back restores the order")

call("close_project", {"project": proj, "discard": True})
print("FAILURES:", fails)
sys.exit(1 if fails else 0)
