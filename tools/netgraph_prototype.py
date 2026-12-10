#!/usr/bin/env python3
"""Net model v2 — built from the AI channel's JSON, not from the .qet file.

This is the shape the real thing should take: the model consumer never parses
the drawing format, it consumes list_symbols / list_wires. Terminal NAMES only
exist in the app (terminal uuids are shared by every instance of a symbol), so
the channel is the only honest source anyway.

Rules, as ruled:
  conductor joins its two terminals · a LINKED ARROW PAIR joins its two
  terminals · a symbol is FEED-THROUGH (no internal bridge) or ALL-COMMON
  (every terminal is one net). Jumpers = a different symbol, never a table.
"""
import json
import sys
import urllib.request
import xml.etree.ElementTree as ET
from collections import defaultdict

URL = "http://127.0.0.1:8390/mcp"
_id = [0]

ALL_COMMON = ("junction_4way", "junction_3way", "bus_bar", "_common")


def call(action, **kw):
    _id[0] += 1
    body = json.dumps({"jsonrpc": "2.0", "id": _id[0], "method": "tools/call",
                       "params": {"name": action, "arguments": kw}}).encode()
    req = urllib.request.Request(URL, body, {"Content-Type": "application/json",
                                             "Accept": "application/json, text/event-stream"})
    raw = urllib.request.urlopen(req, timeout=60).read().decode()
    for line in raw.splitlines():
        if line.startswith("data:"):
            raw = line[5:].strip()
            break
    out = json.loads(raw)
    if "error" in out:
        raise RuntimeError(out["error"])
    return json.loads(out["result"]["content"][0]["text"])


class Union:
    def __init__(self):
        self.p = {}

    def find(self, a):
        self.p.setdefault(a, a)
        while self.p[a] != a:
            self.p[a] = self.p[self.p[a]]
            a = self.p[a]
        return a

    def join(self, a, b):
        ra, rb = self.find(a), self.find(b)
        if ra != rb:
            self.p[ra] = rb


def arrow_links(qet_path, sheet):
    """Arrow pairs. The channel does not report links in list_symbols yet —
    that is a real gap to close in the fork; until then, read them here."""
    diagram = ET.parse(qet_path).getroot().findall("diagram")[sheet]
    links = {}
    for e in diagram.findall(".//element"):
        partners = [l.get("uuid") for l in e.iter("link_uuid")]
        if partners:
            links[e.get("uuid")] = partners
    return links


def build(project, sheet, qet_path):
    symbols = {s["uuid"]: s for s in call("list_symbols", project=project, sheet=sheet)["symbols"]}
    wires = call("list_wires", project=project, sheet=sheet)["wires"]
    links = arrow_links(qet_path, sheet)

    def is_arrow(s):
        return "folio_referencing" in s.get("location", "")

    def is_common(s):
        return any(k in s.get("location", "") for k in ALL_COMMON)

    u = Union()
    for uuid, s in symbols.items():
        for t in s["terminals"]:
            u.find((uuid, t["name"]))

    for w in wires:
        u.join((w["from"]["symbol"], w["from"]["terminal"]),
               (w["to"]["symbol"], w["to"]["terminal"]))

    pairs = 0
    for uuid, partners in links.items():
        if uuid not in symbols:
            continue
        for other in partners:
            if other in symbols and symbols[uuid]["terminals"] and symbols[other]["terminals"]:
                u.join((uuid, symbols[uuid]["terminals"][0]["name"]),
                       (other, symbols[other]["terminals"][0]["name"]))
                pairs += 1

    commoned = 0
    for uuid, s in symbols.items():
        if is_common(s) and len(s["terminals"]) > 1:
            commoned += 1
            first = (uuid, s["terminals"][0]["name"])
            for t in s["terminals"][1:]:
                u.join(first, (uuid, t["name"]))

    nets = defaultdict(set)
    for node in list(u.p):
        nets[u.find(node)].add(node)

    numbers, functions = defaultdict(set), defaultdict(set)
    for w in wires:
        key = u.find((w["from"]["symbol"], w["from"]["terminal"]))
        if w.get("text"):
            numbers[key].add(w["text"])
        if w.get("function"):
            functions[key].add(w["function"])

    return symbols, nets, numbers, functions, pairs // 2, commoned, is_arrow


def main(project, sheet, qet_path):
    symbols, nets, numbers, functions, pairs, commoned, is_arrow = build(project, sheet, qet_path)

    rows, conflicts, unnumbered = [], [], []
    for key, members in nets.items():
        landings = sorted(
            f"{symbols[e]['label'] or symbols[e]['name'][:18]} [{t}]"
            for e, t in members if not is_arrow(symbols[e])
        )
        if len(landings) < 2:
            continue
        nums = sorted(numbers.get(key, ()))
        if len(nums) > 1:
            conflicts.append((nums, landings))
        if not nums:
            unnumbered.append(landings)
        rows.append(("/".join(nums) or "—",
                     "/".join(sorted(functions.get(key, ()))), landings))

    rows.sort(key=lambda r: (r[0], r[1], r[2]))
    print(f"sheet {sheet}: {len(symbols)} symbols · {pairs} linked arrow pairs "
          f"· {commoned} all-common symbols")
    print(f"{len(rows)} nets with two or more landings\n")
    for num, fn, landings in rows:
        print(f"  {num:<7} {fn:<10} {'  ·  '.join(landings)}")

    print(f"\n⚠ nets carrying CONFLICTING numbers: {len(conflicts)}")
    for nums, landings in conflicts:
        print(f"    {nums}  ->  {'  ·  '.join(landings)}")
    print(f"⚠ nets with NO number: {len(unnumbered)}")
    for landings in unnumbered[:10]:
        print(f"    {'  ·  '.join(landings)}")


if __name__ == "__main__":
    main(int(sys.argv[1]), int(sys.argv[2]), sys.argv[3])
