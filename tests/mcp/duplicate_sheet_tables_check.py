"""duplicate_sheet on table sheets. Must hold: table uuids unique in the saved file; every
previous_table resolves; no table is the previous of two tables (a copy stole a source chain);
the copy of a continuation sheet has its own model (a head) or a previous inside its own sheet;
source chains identical to before."""
import json, sys, urllib.request, xml.etree.ElementTree as ET
PORT = int(sys.argv[1]); PATH = sys.argv[2]
def call(tool, args=None):
    body = json.dumps({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":tool,"arguments":args or {}}}).encode()
    r = json.load(urllib.request.urlopen(urllib.request.Request(f"http://127.0.0.1:{PORT}/mcp", body, {"Content-Type":"application/json","Accept":"application/json, text/event-stream"}), timeout=120))
    res = r["result"]; txt = res["content"][0]["text"]
    if res.get("isError"): raise SystemExit(f"{tool} ERROR: {txt}")
    return json.loads(txt)
def chains(path):
    root = ET.parse(path).getroot(); out = []
    for d in root.iter("diagram"):
        for t in d.iter("graphics_table"):
            p = t.find("previous_table")
            out.append(dict(sheet=d.get("title"), uuid=t.get("uuid"), prev=None if p is None else p.get("uuid"), model=t.find("model") is not None))
    return out
fails = []
def check(ok, label, detail=""):
    print(("PASS " if ok else "FAIL ") + label + (f"  [{detail}]" if detail else "")); ok or fails.append(label)
before = chains(PATH)
p = call("open_project", {"path": PATH}); proj = p.get("project", 0)
sheets = call("list_sheets", {"project": proj})["sheets"]
i_head = [s["index"] for s in sheets if s["title"] == "Wire List"][0]
d1 = call("duplicate_sheet", {"project": proj, "sheet": i_head, "index": len(sheets), "title": "COPY head"})
i_cont = [s["index"] for s in call("list_sheets", {"project": proj})["sheets"] if s["title"] == "Wire List (2)"][0]
d2 = call("duplicate_sheet", {"project": proj, "sheet": i_cont, "index": len(sheets) + 1, "title": "COPY cont"})
print("dropped", d1["dropped_links"], d2["dropped_links"])
lt = call("list_tables", {"project": proj, "sheet": len(sheets) + 1})
print("copy cont tables:", json.dumps(lt)[:300])
out = PATH.replace(".qet", "_tables.qet"); call("save_project", {"project": proj, "path": out})
after = chains(out)
uu = [t["uuid"] for t in after]
check(len(uu) == len(set(uu)), "table uuids unique in saved file", f"{len(uu)-len(set(uu))} dupes")
known = set(uu)
check(all(t["prev"] in known for t in after if t["prev"]), "every previous_table resolves")
prevs = [t["prev"] for t in after if t["prev"]]
check(len(prevs) == len(set(prevs)), "no table is the previous of two tables", f"{len(prevs)-len(set(prevs))} shared")
src_before = sorted((t["sheet"], t["uuid"], t["prev"], t["model"]) for t in before)
src_after = sorted((t["sheet"], t["uuid"], t["prev"], t["model"]) for t in after if not t["sheet"].startswith("COPY"))
check(src_before == src_after, "source tables and chains unchanged")
cc = [t for t in after if t["sheet"] == "COPY cont"]
cu = {t["uuid"] for t in cc}
check(cc and all(t["model"] or t["prev"] in cu for t in cc), "copied continuation is its own head", str(cc))
# close it, so stopping the test instance leaves no autosave for an editor to restore
call("close_project", {"project": proj, "discard": True})
print("FAILURES:", fails); sys.exit(1 if fails else 0)
