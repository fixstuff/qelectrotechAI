"""copy_symbols: the editor's copy and paste, driven over the channel - checked against a
scratch copy of a real project on a second QET instance.

Run:  QT_QPA_PLATFORM=offscreen <build>/qelectrotech --mcp-port=8391 &
      python3 tests/mcp/copy_symbols_check.py 8391 /path/to/scratch-copy.qet

Uses SW1A and V1A on the sheet titled "Sample Sheet 3" (wire W501 between them), copied onto an empty sheet.
What must hold:
  - labels keep: the copies carry the tags, new uuids, the wire between them comes along with
    its number, positions = originals + (dx, dy); the source sheet is unchanged;
  - ONE undo step, and one undo empties the target again;
  - labels erase (the editor's default): the copies' tags are cleared - which also proves the
    keep call put the editor's erase-on-copy setting back;
  - an unknown uuid is refused and nothing changes.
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
sheets = call("list_sheets", {"project": proj})[1]["sheets"]
src = next(s["index"] for s in sheets if s["title"] == "Sample Sheet 3")
dst = next(s["index"] for s in sheets if s["symbol_count"] == 0 and s["wire_count"] == 0
           and not s["title"].startswith(("Cover", "Sheet Index", "Section Wire List")))
syms = {s.get("label"): s for s in call("list_symbols", {"project": proj, "sheet": src})[1]["symbols"]}
picked = [syms["SW1A"], syms["V1A"]]
src_before = call("list_symbols", {"project": proj, "sheet": src})[1]["symbols"]
count_before = call("undo_history", {"project": proj})[1]["count"]

ok, r = call("copy_symbols", {"project": proj, "sheet": src, "uuids": [s["uuid"] for s in picked],
                              "to_sheet": dst, "dx": 100, "dy": 40, "labels": "keep"})
check(ok, "copy runs", str(r)[:150] if not ok else f"{len(r['symbols'])} symbols, {r['wires']} wires")
new = {s.get("label"): s for s in r["symbols"]} if ok else {}
check(set(new) == {"SW1A", "V1A"}, "labels keep: the copies carry the tags", str(sorted(new)))
check(all(new[t]["uuid"] != syms[t]["uuid"] for t in new), "the copies have new uuids")
check(all((new[t]["x"], new[t]["y"]) == (syms[t]["x"] + 100, syms[t]["y"] + 40) for t in new),
      "positions are the originals + (dx, dy)",
      str([(t, new[t]["x"] - syms[t]["x"], new[t]["y"] - syms[t]["y"]) for t in new]))
wires = call("list_wires", {"project": proj, "sheet": dst})[1]["wires"]
check(len(wires) == 1 and wires[0]["text"] == "W501", "the wire between them comes along, numbered",
      str([w["text"] for w in wires]))
check(call("list_symbols", {"project": proj, "sheet": src})[1]["symbols"] == src_before, "the source sheet is unchanged")
check(call("undo_history", {"project": proj})[1]["count"] == count_before + 1, "ONE undo step")
call("undo", {"project": proj})
target = call("list_sheets", {"project": proj})[1]["sheets"][dst]
check(target["symbol_count"] == 0 and target["wire_count"] == 0, "one undo empties the target again")

ok, r = call("copy_symbols", {"project": proj, "sheet": src, "uuids": [s["uuid"] for s in picked],
                              "to_sheet": dst})
check(ok and all(not s.get("label") for s in r["symbols"]),
      "labels erase (default): tags cleared - the keep call put the editor's setting back",
      str([s.get("label") for s in r["symbols"]]) if ok else str(r)[:100])
call("undo", {"project": proj})

ok, err = call("copy_symbols", {"project": proj, "sheet": src, "uuids": ["{00000000-0000-0000-0000-000000000000}"],
                                "to_sheet": dst})
target = call("list_sheets", {"project": proj})[1]["sheets"][dst]
check(not ok and target["symbol_count"] == 0, "an unknown uuid is refused, nothing changes", str(err)[:80])

call("close_project", {"project": proj, "discard": True})
print("FAILURES:", fails)
sys.exit(1 if fails else 0)
