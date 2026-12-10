"""export_project: the command line's writers on the OPEN project - checked against a scratch
copy of a real project on a second QET instance.

Run:  QT_QPA_PLATFORM=offscreen <build>/qelectrotech --mcp-port=8391 &
      python3 tests/mcp/export_project_check.py 8391 /path/to/scratch-copy.qet /path/to/out-dir

Needs pdfinfo and pdftotext (poppler-utils).
What must hold:
  - pdf of ONE sheet on paper B: one page, 1224 x 792 pt, with that sheet's text;
  - an unsaved change is in the export (it is the open project, not the file);
  - pdf with no options: one page per sheet, each the sheet's own size (the CLI behaviour);
  - bom is CSV with a header and rows; nets is JSON with nets in it;
  - an unknown paper and a relative path are refused.
"""
import csv
import json
import os
import subprocess
import sys
import urllib.request

PORT, PATH, OUT = int(sys.argv[1]), sys.argv[2], sys.argv[3]
os.makedirs(OUT, exist_ok=True)


def call(tool, args=None):
    body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                       "params": {"name": tool, "arguments": args or {}}}).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{PORT}/mcp", body,
                                 {"Content-Type": "application/json",
                                  "Accept": "application/json, text/event-stream"})
    reply = json.load(urllib.request.urlopen(req, timeout=600))
    if "result" not in reply:
        return False, json.dumps(reply.get("error", reply))[:200]
    res = reply["result"]
    text = res["content"][0]["text"]
    return (not res.get("isError")), (json.loads(text) if not res.get("isError") else text)


def pdfinfo(path):
    lines = subprocess.run(["pdfinfo", "-f", "1", "-l", "999", path], capture_output=True, text=True).stdout
    pages = [l for l in lines.splitlines() if l.startswith("Page") and "size:" in l]
    count = int(next(l.split()[-1] for l in lines.splitlines() if l.startswith("Pages:")))
    return count, pages


fails = []


def check(ok, label, detail=""):
    print(("PASS " if ok else "FAIL ") + label + (f"  [{detail}]" if detail else ""))
    if not ok:
        fails.append(label)


ok, p = call("open_project", {"path": PATH})
proj = p["project"]
sheets = call("list_sheets", {"project": proj})[1]["sheets"]
target = next(s["index"] for s in sheets if s["title"] == "Sample Sheet 3")
call("add_text", {"project": proj, "sheet": target, "text": "UNSAVED EXPORT PROBE", "x": 300, "y": 1600})

one = os.path.join(OUT, "one_sheet_B.pdf")
ok, r = call("export_project", {"project": proj, "kind": "pdf", "path": one, "sheets": [target], "paper": "B"})
count, pages = pdfinfo(one) if ok else (0, [])
check(ok and count == 1 and "1224 x 792" in pages[0], "pdf of one sheet on paper B: one page, 17 x 11 in",
      f"{count} page(s) {pages[:1]}" if ok else str(r)[:100])
text = subprocess.run(["pdftotext", one, "-"], capture_output=True, text=True).stdout if ok else ""
check("SW1A" in text and "Sample Sheet 3" in text, "the page holds that sheet")
check("UNSAVED EXPORT PROBE" in text, "an unsaved change is in the export")

whole = os.path.join(OUT, "whole.pdf")
ok, r = call("export_project", {"project": proj, "kind": "pdf", "path": whole})
count, pages = pdfinfo(whole) if ok else (0, [])
sizes = {l.split("size:")[1].split("pts")[0].strip() for l in pages}
check(ok and count == len(sheets) and len(sizes) > 1, "pdf with no options: one page per sheet at its own size",
      f"{count} pages, {len(sizes)} distinct sizes")

bom = os.path.join(OUT, "bom.csv")
ok, r = call("export_project", {"project": proj, "kind": "bom", "path": bom})
rows = list(csv.reader(open(bom, encoding="utf-8", errors="replace"), delimiter=";")) if ok else []
if rows and len(rows[0]) < 2:
    rows = list(csv.reader(open(bom, encoding="utf-8", errors="replace")))
check(ok and len(rows) > 10 and len(rows[0]) > 2, "bom is CSV with a header and rows", f"{len(rows)} rows" if ok else str(r)[:100])

nets = os.path.join(OUT, "nets.json")
ok, r = call("export_project", {"project": proj, "kind": "nets", "path": nets})
data = json.load(open(nets)) if ok else {}
check(ok and data.get("nets", 0) > 100, "nets is JSON with nets in it", f"{data.get('nets')} nets" if ok else str(r)[:100])

ok, err = call("export_project", {"project": proj, "kind": "pdf", "path": os.path.join(OUT, "x.pdf"), "paper": "Q"})
check(not ok, "an unknown paper is refused", str(err)[:80])
ok, err = call("export_project", {"project": proj, "kind": "pdf", "path": "relative.pdf"})
check(not ok and "absolute" in str(err), "a relative path is refused", str(err)[:80])

call("close_project", {"project": proj, "discard": True})
print("FAILURES:", fails)
sys.exit(1 if fails else 0)
