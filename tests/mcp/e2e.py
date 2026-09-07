#!/usr/bin/env python3
"""End-to-end check of QElectroTech's built-in MCP server.

Run it against a QElectroTech that is already up (the GUI must be showing a
diagram editor), e.g.:

    qelectrotech &                # serves http://127.0.0.1:8390/mcp by default
    python3 tests/mcp/e2e.py      # or: PORT=8391 python3 tests/mcp/e2e.py

It speaks the protocol the way a real client does — initialize, the
initialized notification, tools/list, tools/call — and builds a small
project in the running editor: a folio, one symbol, one text, a render, a
screenshot, a batch, a deliberate failure, and a save to a temp file. It
leaves that project open in the editor (there is no close_project action)
and prints PASS/FAIL per step. Standard library only.
"""
import base64
import json
import os
import sys
import tempfile
import urllib.error
import urllib.request

PORT = int(os.environ.get("PORT", "8390"))
BASE = f"http://127.0.0.1:{PORT}"
ELEMENTS_DIR = os.environ.get("ELEMENTS_DIR", "/usr/local/share/qelectrotech/elements")

failures = 0
next_id = 0


def report(ok, label, detail=""):
    global failures
    if not ok:
        failures += 1
    print(f"{'PASS' if ok else 'FAIL'}  {label}" + (f"  — {detail}" if detail else ""))


def http(method, path, body=None, headers=None):
    data = body.encode() if isinstance(body, str) else body
    request = urllib.request.Request(BASE + path, data=data, method=method)
    for key, value in (headers or {}).items():
        request.add_header(key, value)
    if data is not None:
        request.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(request, timeout=60) as response:
            return response.status, response.read()
    except urllib.error.HTTPError as error:
        return error.code, error.read()


def rpc(method, params=None, notification=False):
    global next_id
    payload = {"jsonrpc": "2.0", "method": method}
    if params is not None:
        payload["params"] = params
    if not notification:
        next_id += 1
        payload["id"] = next_id
    status, body = http("POST", "/mcp", json.dumps(payload))
    return status, (json.loads(body) if body else None)


def call(tool, arguments=None):
    """tools/call → (isError, text-result-as-dict-or-str, content list)."""
    status, reply = rpc("tools/call", {"name": tool, "arguments": arguments or {}})
    if status != 200 or reply is None or "result" not in reply:
        return True, f"HTTP {status}: {reply}", []
    result = reply["result"]
    content = result.get("content", [])
    text = next((c["text"] for c in content if c.get("type") == "text"), "")
    try:
        parsed = json.loads(text)
    except ValueError:
        parsed = text
    return bool(result.get("isError")), parsed, content


def first_common_element():
    """A common:// path for some stock element, so the test needs no fixed one."""
    for root, _dirs, files in os.walk(ELEMENTS_DIR):
        for name in sorted(files):
            if name.endswith(".elmt"):
                relative = os.path.relpath(os.path.join(root, name), ELEMENTS_DIR)
                return "common://" + relative
    return None


def main():
    # --- transport and handshake -------------------------------------------
    status, body = http("GET", "/health")
    report(status == 200 and b"tools:" in body, "GET /health", body.decode().strip().replace("\n", " | "))

    status, reply = rpc("initialize", {
        "protocolVersion": "2025-06-18",
        "capabilities": {},
        "clientInfo": {"name": "e2e", "version": "0"},
    })
    result = (reply or {}).get("result", {})
    report(status == 200 and result.get("protocolVersion") == "2025-06-18",
           "initialize negotiates 2025-06-18", str(result.get("protocolVersion")))
    report(result.get("serverInfo", {}).get("name") == "qelectrotech",
           "serverInfo.name is qelectrotech", str(result.get("serverInfo")))
    report("instructions" in result, "initialize carries instructions")

    status, reply = rpc("notifications/initialized", notification=True)
    report(status == 202 and reply is None, "initialized notification → 202 empty", f"HTTP {status}")

    status, reply = rpc("tools/list")
    tools = {t["name"]: t for t in (reply or {}).get("result", {}).get("tools", [])}
    expected = {"list_projects", "new_project", "add_folio", "add_element", "add_conductor",
                "list_elements", "list_conductors", "set_conductor", "autonum_conductors",
                "add_table", "render_folio", "screenshot", "query", "batch", "link_elements"}
    report(expected <= set(tools), f"tools/list has the command set ({len(tools)} tools)",
           f"missing: {sorted(expected - set(tools))}" if not expected <= set(tools) else "")
    schema = tools.get("add_element", {}).get("inputSchema", {})
    report(schema.get("type") == "object" and "path" in schema.get("required", []),
           "add_element schema requires path", json.dumps(schema.get("required")))

    # --- a small project in the live editor --------------------------------
    is_error, projects, _ = call("list_projects")
    report(not is_error and "projects" in projects, "list_projects", str(projects)[:80])

    workdir = tempfile.mkdtemp(prefix="qet-mcp-e2e-")
    project_path = os.path.join(workdir, "e2e.qet")
    is_error, created, _ = call("new_project", {"path": project_path, "title": "MCP e2e"})
    report(not is_error and "project" in created, "new_project", str(created))
    project = created.get("project", 0) if isinstance(created, dict) else 0

    is_error, folio, _ = call("add_folio", {"project": project, "title": "MCP e2e folio", "date": "now"})
    report(not is_error and folio.get("title") == "MCP e2e folio", "add_folio sets the title", str(folio)[:100])
    folio_index = folio.get("index", 0) if isinstance(folio, dict) else 0

    element_path = first_common_element()
    report(element_path is not None, "found a stock element to place", str(element_path))
    is_error, element, _ = call("add_element", {
        "project": project, "folio": folio_index, "path": element_path, "x": 200, "y": 200,
        "info": {"formula": "Q%c%l", "designation": "e2e device"},
    })
    report(not is_error and "uuid" in element, "add_element places a symbol", str(element)[:120])
    report(isinstance(element, dict) and "bounding_rect" in element and "terminals" in element,
           "add_element reports footprint and terminals")

    # Regression: label and info given together — the label used to be dropped
    # because a short-circuit || skipped reading it once info was non-empty.
    is_error, labelled, _ = call("add_element", {
        "project": project, "folio": folio_index, "path": element_path, "x": 500, "y": 200,
        "label": "M1", "info": {"designation": "labelled device"},
    })
    report(not is_error and labelled.get("label") == "M1"
           and labelled.get("info", {}).get("designation") == "labelled device",
           "add_element keeps label when info is also given",
           f"label={labelled.get('label')!r}" if isinstance(labelled, dict) else str(labelled))

    is_error, text, _ = call("add_text", {"project": project, "folio": folio_index,
                                          "text": "placed over MCP", "x": 400, "y": 100})
    report(not is_error and text.get("item_type") == "text", "add_text", str(text))

    is_error, elements, _ = call("list_elements", {"project": project, "folio": folio_index})
    report(not is_error and len(elements.get("elements", [])) == 2, "list_elements sees both symbols",
           f"{len(elements.get('elements', []))} element(s)")

    is_error, render, content = call("render_folio", {"project": project, "folio": folio_index, "scale": 0.5})
    image = next((c for c in content if c.get("type") == "image"), None)
    png_ok = image is not None and base64.b64decode(image["data"])[:8] == b"\x89PNG\r\n\x1a\n"
    report(not is_error and png_ok, "render_folio returns an inline PNG image block",
           f"{render.get('width')}x{render.get('height')}" if isinstance(render, dict) else str(render))
    report(isinstance(render, dict) and "png_base64" not in render, "render text result carries no blob")

    is_error, shot, content = call("screenshot")
    image = next((c for c in content if c.get("type") == "image"), None)
    report(not is_error and image is not None and base64.b64decode(image["data"])[:8] == b"\x89PNG\r\n\x1a\n",
           "screenshot returns an inline PNG of the editor",
           f"{shot.get('width')}x{shot.get('height')}" if isinstance(shot, dict) else str(shot))

    is_error, batch, _ = call("batch", {"commands": [
        {"action": "list_folios", "project": project},
        {"action": "list_conductors", "project": project},
    ]})
    report(not is_error and batch.get("count") == 2 and batch.get("failures") == 0, "batch runs two commands",
           str({k: batch.get(k) for k in ("count", "failures")}) if isinstance(batch, dict) else str(batch))

    is_error, failed, _ = call("add_element", {"project": project, "path": "common://does/not/exist.elmt", "x": 0, "y": 0})
    report(is_error and "no element at" in str(failed), "a failing command comes back as isError", str(failed)[:80])

    status, reply = rpc("tools/call", {"name": "no_such_tool", "arguments": {}})
    report(status == 200 and (reply or {}).get("error", {}).get("code") == -32602,
           "unknown tool → JSON-RPC -32602", str((reply or {}).get("error")))

    is_error, rows, _ = call("query", {"project": project,
                                       "sql": "SELECT label, designation FROM element_nomenclature_view"})
    report(not is_error and rows.get("row_count", 0) >= 1, "query reads the nomenclature view",
           str(rows.get("rows"))[:100] if isinstance(rows, dict) else str(rows))

    is_error, saved, _ = call("save_project", {"project": project})
    report(not is_error and os.path.isfile(project_path) and os.path.getsize(project_path) > 0,
           "save_project writes the .qet", project_path)

    # --- hygiene ---------------------------------------------------------------
    status, body = http("POST", "/mcp", "not json")
    report(status == 400, "malformed JSON → 400", f"HTTP {status}")
    status, body = http("GET", "/mcp")
    report(status == 405, "GET /mcp → 405", f"HTTP {status}")
    status, body = http("POST", "/mcp", json.dumps({"jsonrpc": "2.0", "id": 1, "method": "ping"}),
                        {"Origin": "http://evil.example"})
    report(status == 403, "foreign Origin → 403", f"HTTP {status}")

    print()
    print(f"{'ALL PASSED' if failures == 0 else f'{failures} FAILED'}  (project left open: {project_path})")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except urllib.error.URLError as error:
        print(f"cannot reach {BASE}: {error.reason} — is QElectroTech running with the MCP server on?")
        sys.exit(2)
