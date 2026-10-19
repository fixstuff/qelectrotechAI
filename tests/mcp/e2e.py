#!/usr/bin/env python3
"""End-to-end check of QElectroTech's built-in MCP server.

Run it against a QElectroTech that is already up (the GUI must be showing a
diagram editor), e.g.:

    qelectrotech &                # serves http://127.0.0.1:8390/mcp by default
    python3 tests/mcp/e2e.py      # or: PORT=8391 python3 tests/mcp/e2e.py

It speaks the protocol the way a real client does — initialize, the
initialized notification, tools/list, tools/call — and builds a small
project in the running editor: a sheet, symbols, a text, a render, a
screenshot, a batch, a deliberate failure, and a save to a temp file. It
closes that project again at the end (close_project), leaving no tab behind
and prints PASS/FAIL per step. Standard library only.
"""
import base64
import json
import os
import struct
import sys
import tempfile
import urllib.error
import urllib.request
import zlib

PORT = int(os.environ.get("PORT", "8390"))
BASE = f"http://127.0.0.1:{PORT}"
SYMBOLS_DIR = os.environ.get("SYMBOLS_DIR", "/usr/local/share/qelectrotech/elements")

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


def first_common_symbol():
    """A common:// path for some stock symbol, so the test needs no fixed one."""
    for root, _dirs, files in os.walk(SYMBOLS_DIR):
        for name in sorted(files):
            if name.endswith(".elmt"):
                relative = os.path.relpath(os.path.join(root, name), SYMBOLS_DIR)
                return "common://" + relative
    return None


def make_png(path, width, height, colour=(0, 120, 200)):
    """A solid-colour PNG written by hand, so the test needs no image library."""
    raw = b"".join(b"\x00" + bytes(colour) * width for _ in range(height))

    def chunk(tag, data):
        body = tag + data
        return (struct.pack(">I", len(data)) + body
                + struct.pack(">I", zlib.crc32(body) & 0xffffffff))

    with open(path, "wb") as handle:
        handle.write(b"\x89PNG\r\n\x1a\n"
                     + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw))
                     + chunk(b"IEND", b""))
    return path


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
    expected = {"list_projects", "new_project", "add_sheet", "add_symbol", "add_wire",
                "list_symbols", "list_wires", "set_wire", "autonum_wires",
                "add_table", "render_sheet", "screenshot", "query", "batch", "link_symbols",
                "unlink_symbols", "delete_symbols", "add_symbol_text", "close_project"}
    report(expected <= set(tools), f"tools/list has the command set ({len(tools)} tools)",
           f"missing: {sorted(expected - set(tools))}" if not expected <= set(tools) else "")
    report(not any("folio" in n or "element" in n or "conductor" in n for n in tools),
           "no French-derived words in tool names",
           str([n for n in tools if "folio" in n or "element" in n or "conductor" in n]))
    schema = tools.get("add_symbol", {}).get("inputSchema", {})
    report(schema.get("type") == "object" and "path" in schema.get("required", []),
           "add_symbol schema requires path", json.dumps(schema.get("required")))

    # --- a small project in the live editor --------------------------------
    is_error, projects, _ = call("list_projects")
    report(not is_error and "projects" in projects, "list_projects", str(projects)[:80])

    workdir = tempfile.mkdtemp(prefix="qet-mcp-e2e-")
    project_path = os.path.join(workdir, "e2e.qet")
    is_error, created, _ = call("new_project", {"path": project_path, "title": "MCP e2e"})
    report(not is_error and "project" in created, "new_project", str(created))
    project = created.get("project", 0) if isinstance(created, dict) else 0

    is_error, sheet, _ = call("add_sheet", {"project": project, "title": "MCP e2e sheet", "date": "now", "size": "B"})
    report(not is_error and sheet.get("title") == "MCP e2e sheet", "add_sheet sets the title", str(sheet)[:100])
    report(isinstance(sheet, dict) and sheet.get("columns") == 19 and sheet.get("rows") == 8
           and sheet.get("width") == 1350 and sheet.get("height") == 820,
           "add_sheet size=B gives the 19×70 / 8×100 grid",
           f"{sheet.get('columns')}x{sheet.get('rows')} = {sheet.get('width')}x{sheet.get('height')}" if isinstance(sheet, dict) else str(sheet))
    sheet_index = sheet.get("index", 0) if isinstance(sheet, dict) else 0

    # Legacy names must still work: old tool name, old "folio" key.
    is_error, legacy, _ = call("list_folios", {"project": project})
    report(not is_error and len(legacy.get("sheets", [])) >= 2, "legacy tool name list_folios still answers",
           f"{len(legacy.get('sheets', []))} sheet(s)" if isinstance(legacy, dict) else str(legacy))

    symbol_path = first_common_symbol()
    report(symbol_path is not None, "found a stock symbol to place", str(symbol_path))
    is_error, symbol, _ = call("add_symbol", {
        "project": project, "sheet": sheet_index, "path": symbol_path, "x": 200, "y": 200,
        "info": {"formula": "Q%c%l", "designation": "e2e device"},
    })
    report(not is_error and "uuid" in symbol, "add_symbol places a symbol", str(symbol)[:120])
    report(isinstance(symbol, dict) and "bounding_rect" in symbol and "terminals" in symbol,
           "add_symbol reports footprint and terminals")

    # Regression: label and info given together — the label used to be dropped
    # because a short-circuit || skipped reading it once info was non-empty.
    is_error, labelled, _ = call("add_symbol", {
        "project": project, "folio": sheet_index, "path": symbol_path, "x": 500, "y": 200,
        "label": "M1", "info": {"designation": "labelled device"},
    })
    report(not is_error and labelled.get("label") == "M1"
           and labelled.get("info", {}).get("designation") == "labelled device",
           "add_symbol keeps label when info is also given (and accepts the legacy folio key)",
           f"label={labelled.get('label')!r}" if isinstance(labelled, dict) else str(labelled))

    is_error, text, _ = call("add_text", {"project": project, "sheet": sheet_index,
                                          "text": "placed over MCP", "x": 400, "y": 100})
    report(not is_error and text.get("item_type") == "text", "add_text", str(text))

    is_error, symbols, _ = call("list_symbols", {"project": project, "sheet": sheet_index})
    report(not is_error and len(symbols.get("symbols", [])) == 2, "list_symbols sees both symbols",
           f"{len(symbols.get('symbols', []))} symbol(s)")

    # A text attached to a symbol, then a delete that takes the symbol's wire with it.
    is_error, with_text, _ = call("add_symbol_text", {"project": project, "uuid": labelled.get("uuid"),
                                                      "text": "24V_1", "x": 30, "y": -20, "rotation": 0})
    report(not is_error and any(t.get("text") == "24V_1" and t.get("text_from") == "user"
                                for t in with_text.get("texts", [])),
           "add_symbol_text attaches a free text", str(with_text.get("texts"))[:120] if isinstance(with_text, dict) else str(with_text))
    is_error, doomed, _ = call("add_symbol", {"project": project, "sheet": sheet_index, "path": symbol_path,
                                              "x": 800, "y": 200, "label": "DOOMED"})
    doomed_uuid = doomed.get("uuid") if isinstance(doomed, dict) else None
    if doomed_uuid and doomed.get("terminals") and labelled.get("terminals"):
        call("add_wire", {"project": project, "from": {"symbol": doomed_uuid, "terminal": 0},
                          "to": {"symbol": labelled.get("uuid"), "terminal": 0}})
    is_error, refused, _ = call("delete_symbols", {"project": project, "uuids": [doomed_uuid, "not-a-uuid"]})
    report(is_error and "no symbol with uuid" in str(refused), "delete_symbols is all or nothing", str(refused)[:80])
    is_error, gone, _ = call("delete_symbols", {"project": project, "uuids": [doomed_uuid]})
    is_error2, after, _ = call("list_symbols", {"project": project, "sheet": sheet_index})
    is_error3, wires_after, _ = call("list_wires", {"project": project, "sheet": sheet_index})
    report(not is_error and gone.get("deleted_symbols") == 1 and not is_error2
           and len(after.get("symbols", [])) == 2
           and not any(w["from"]["symbol"] == doomed_uuid or w["to"]["symbol"] == doomed_uuid
                       for w in wires_after.get("wires", [])),
           "delete_symbols removes the symbol and its wire",
           f"deleted_symbols={gone.get('deleted_symbols')} deleted_wires={gone.get('deleted_wires')}" if isinstance(gone, dict) else str(gone))

    # A wire drawn on purpose, then removed by id — the stray-wire cleanup path.
    is_error, wire, _ = call("add_wire", {
        "project": project,
        "from": {"symbol": symbol.get("uuid"), "terminal": 0},
        "to": {"symbol": labelled.get("uuid"), "terminal": 0},
        "text": "W900"})
    wire_id = wire.get("id") if isinstance(wire, dict) else None
    report(not is_error and wire_id, "add_wire draws a wire to delete", str(wire)[:80])
    is_error, refused, _ = call("delete_wires", {"project": project, "ids": [wire_id, "not-a-wire"]})
    report(is_error and "no wire with id" in str(refused), "delete_wires is all or nothing", str(refused)[:80])
    is_error, cut, _ = call("delete_wires", {"project": project, "id": wire_id})
    is_error2, left, _ = call("list_wires", {"project": project, "sheet": sheet_index})
    report(not is_error and cut.get("deleted_wires") == 1 and not is_error2
           and not any(w.get("id") == wire_id for w in left.get("wires", [])),
           "delete_wires removes the wire",
           f"deleted_wires={cut.get('deleted_wires')}" if isinstance(cut, dict) else str(cut))

    # --- pictures ----------------------------------------------------------
    picture_path = make_png(os.path.join(workdir, "e2e.png"), 200, 100)
    is_error, dropped, _ = call("add_image", {"project": project, "sheet": sheet_index,
                                              "path": picture_path, "x": 100, "y": 600,
                                              "width": 400})
    placed = dropped.get("image", {}) if isinstance(dropped, dict) else {}
    report(not is_error and placed.get("pixel_width") == 200 and placed.get("width") == 400
           and placed.get("scale") == 2,
           "add_image places a PNG and width sets the scale",
           f"{placed.get('pixel_width')}px drawn {placed.get('width')} @ {placed.get('scale')}")
    # x/y name the drawn corner, not the item's pos: a picture scales about
    # its centre, so those differ for anything but scale 1.
    report(placed.get("x") == 100 and placed.get("y") == 600
           and placed.get("origin_x") == 200 and placed.get("origin_y") == 650,
           "add_image puts the drawn corner where it was asked, at scale 2",
           f"asked (100,600) got ({placed.get('x')},{placed.get('y')}) "
           f"origin ({placed.get('origin_x')},{placed.get('origin_y')})")
    is_error, missing, _ = call("add_image", {"project": project, "sheet": sheet_index,
                                              "path": os.path.join(workdir, "nope.png")})
    report(is_error and "no file at" in str(missing), "add_image refuses a missing file", str(missing)[:60])
    is_error, pictures, _ = call("list_images", {"project": project, "sheet": sheet_index})
    report(not is_error and pictures.get("image_count") == 1, "list_images sees the picture",
           str(pictures.get("images"))[:100] if isinstance(pictures, dict) else str(pictures))
    is_error, moved, _ = call("move_image", {"project": project, "sheet": sheet_index,
                                             "index": 0, "x": 300, "y": 700, "scale": 1})
    after_move = moved.get("image", {}) if isinstance(moved, dict) else {}
    report(not is_error and after_move.get("x") == 300 and after_move.get("width") == 200,
           "move_image moves and resizes about the centre",
           f"x={after_move.get('x')} width={after_move.get('width')}")
    is_error, shrunk, _ = call("add_image", {"project": project, "sheet": sheet_index,
                                             "path": picture_path, "x": 700, "y": 600,
                                             "resample_width": 50})
    small = shrunk.get("image", {}) if isinstance(shrunk, dict) else {}
    report(not is_error and small.get("pixel_width") == 50,
           "add_image resample_width shrinks the stored pixels",
           f"pixel_width={small.get('pixel_width')}")
    # A picture landing on a note is a collision the lint has to see: images
    # are not symbols, so they fall outside every other check.
    call("add_text", {"project": project, "sheet": sheet_index,
                      "text": "covered by a picture", "x": 720, "y": 620})
    is_error, collisions, _ = call("check_sheet", {"project": project, "sheet": sheet_index,
                                                   "checks": ["image_collision"]})
    report(not is_error and collisions.get("finding_count", 0) >= 1,
           "check_sheet sees a picture covering a note",
           collisions["findings"][0]["detail"] if collisions.get("findings") else str(collisions.get("counts")))

    is_error, cleared, _ = call("delete_images", {"project": project, "sheet": sheet_index, "all": True})
    is_error2, none_left, _ = call("list_images", {"project": project, "sheet": sheet_index})
    report(not is_error and cleared.get("deleted_images") == 2
           and not is_error2 and none_left.get("image_count") == 0,
           "delete_images clears the sheet",
           f"deleted_images={cleared.get('deleted_images')}" if isinstance(cleared, dict) else str(cleared))

    # --- shapes ------------------------------------------------------------
    is_error, boxed, _ = call("add_shape", {"project": project, "sheet": sheet_index,
                                            "kind": "rectangle", "x1": 100, "y1": 900,
                                            "x2": 400, "y2": 1000, "style": "dashed"})
    drawn = boxed.get("shape", {}) if isinstance(boxed, dict) else {}
    report(not is_error and drawn.get("kind") == "rectangle" and drawn.get("style") == "dashed"
           and drawn.get("width") == 300 and drawn.get("fill") == "none",
           "add_shape draws a dashed rectangle",
           f"{drawn.get('width')}x{drawn.get('height')} {drawn.get('style')}")
    is_error, bad, _ = call("add_shape", {"project": project, "sheet": sheet_index,
                                          "kind": "rectangle", "x1": 0, "y1": 0,
                                          "x2": 10, "y2": 10, "style": "squiggly"})
    report(is_error and "style must be one of" in str(bad),
           "add_shape refuses an unknown line style", str(bad)[:60])
    is_error, poly, _ = call("add_shape", {"project": project, "sheet": sheet_index,
                                           "kind": "polygon", "closed": True,
                                           "points": [{"x": 100, "y": 1100}, {"x": 300, "y": 1100},
                                                      {"x": 300, "y": 1200}, {"x": 100, "y": 1200}]})
    shape = poly.get("shape", {}) if isinstance(poly, dict) else {}
    report(not is_error and shape.get("kind") == "polygon"
           and len(shape.get("points", [])) == 4 and shape.get("closed"),
           "add_shape draws a closed polygon", f"{len(shape.get('points', []))} points")
    is_error, shapes, _ = call("list_shapes", {"project": project, "sheet": sheet_index})
    report(not is_error and shapes.get("shape_count") == 2, "list_shapes sees both shapes",
           str(shapes.get("shape_count")))
    before_x = shapes["shapes"][0]["bounding_rect"]["x"] if not is_error else 0
    is_error, restyled, _ = call("set_shape", {"project": project, "sheet": sheet_index,
                                               "index": 0, "dx": 50, "color": "#ff0000"})
    after = restyled.get("shape", {}) if isinstance(restyled, dict) else {}
    report(not is_error and after.get("color") == "#ff0000"
           and abs(after.get("bounding_rect", {}).get("x", 0) - (before_x + 50)) < 0.01,
           "set_shape moves and recolours a shape",
           f"x {before_x} -> {after.get('bounding_rect', {}).get('x')} {after.get('color')}")
    is_error, cleared, _ = call("delete_shapes", {"project": project, "sheet": sheet_index,
                                                  "all": True})
    is_error2, no_shapes, _ = call("list_shapes", {"project": project, "sheet": sheet_index})
    report(not is_error and cleared.get("deleted_shapes") == 2
           and not is_error2 and no_shapes.get("shape_count") == 0,
           "delete_shapes clears the sheet",
           f"deleted_shapes={cleared.get('deleted_shapes')}" if isinstance(cleared, dict) else str(cleared))

    # --- lint, with undo as the way back -----------------------------------
    is_error, before, _ = call("undo_history", {"project": project})
    base_index = before.get("index", 0) if isinstance(before, dict) else 0
    report(not is_error and before.get("count", 0) > 0,
           f"undo_history lists the stack ({before.get('count')} commands)",
           str(before.get("next_undo")))

    is_error, stacked, _ = call("add_symbol", {"project": project, "sheet": sheet_index,
                                               "path": symbol_path, "x": 200, "y": 200,
                                               "label": "STACKED"})
    report(not is_error and "uuid" in stacked, "a symbol dropped on top of another", str(stacked)[:60])
    call("add_wire", {"project": project,
                      "from": {"symbol": stacked.get("uuid"), "terminal": 0},
                      "to": {"symbol": labelled.get("uuid"), "terminal": 0}})

    is_error, audit, _ = call("check_sheet", {"project": project, "sheet": sheet_index})
    counts = audit.get("counts", {}) if isinstance(audit, dict) else {}
    report(not is_error and counts.get("symbol_overlap", 0) >= 1,
           "check_sheet catches the stacked symbol", str(counts))
    anonymous = [f for f in audit.get("findings", [])
                 if f.get("check") == "wire_without_number" and f.get("looks_auto_created")]
    report(bool(anonymous), "check_sheet flags a wire with no number and no function",
           anonymous[0]["detail"] if anonymous else str(counts))

    is_error, after_add, _ = call("undo_history", {"project": project})
    steps = (after_add.get("index", 0) if isinstance(after_add, dict) else 0) - base_index
    is_error, undone, _ = call("undo", {"project": project, "steps": steps})
    is_error2, after_undo, _ = call("list_symbols", {"project": project, "sheet": sheet_index})
    report(not is_error and undone.get("steps") == steps and not is_error2
           and not any(s.get("label") == "STACKED" for s in after_undo.get("symbols", [])),
           f"undo takes back the {steps} commands that made the violation",
           str(undone.get("undone")))
    is_error, redone, _ = call("redo", {"project": project, "steps": steps})
    is_error2, after_redo, _ = call("list_symbols", {"project": project, "sheet": sheet_index})
    report(not is_error and any(s.get("label") == "STACKED" for s in after_redo.get("symbols", [])),
           "redo puts them back", str(redone.get("redone")))
    call("undo", {"project": project, "steps": steps})
    is_error, clean, _ = call("check_sheet", {"project": project, "sheet": sheet_index,
                                              "checks": ["symbol_overlap"]})
    report(not is_error and clean.get("finding_count") == 0,
           "check_sheet is clean once the violation is undone", str(clean.get("counts")))

    is_error, render, content = call("render_sheet", {"project": project, "sheet": sheet_index, "scale": 0.5})
    image = next((c for c in content if c.get("type") == "image"), None)
    png_ok = image is not None and base64.b64decode(image["data"])[:8] == b"\x89PNG\r\n\x1a\n"
    report(not is_error and png_ok, "render_sheet returns an inline PNG image block",
           f"{render.get('width')}x{render.get('height')}" if isinstance(render, dict) else str(render))
    report(isinstance(render, dict) and "png_base64" not in render, "render text result carries no blob")

    is_error, shot, content = call("screenshot")
    image = next((c for c in content if c.get("type") == "image"), None)
    report(not is_error and image is not None and base64.b64decode(image["data"])[:8] == b"\x89PNG\r\n\x1a\n",
           "screenshot returns an inline PNG of the editor",
           f"{shot.get('width')}x{shot.get('height')}" if isinstance(shot, dict) else str(shot))

    is_error, batch, _ = call("batch", {"commands": [
        {"action": "list_sheets", "project": project},
        {"action": "list_conductors", "project": project},   # legacy name inside a batch
    ]})
    report(not is_error and batch.get("count") == 2 and batch.get("failures") == 0, "batch runs two commands",
           str({k: batch.get(k) for k in ("count", "failures")}) if isinstance(batch, dict) else str(batch))

    is_error, failed, _ = call("add_symbol", {"project": project, "path": "common://does/not/exist.elmt", "x": 0, "y": 0})
    report(is_error and "no symbol at" in str(failed), "a failing command comes back as isError", str(failed)[:80])

    status, reply = rpc("tools/call", {"name": "no_such_tool", "arguments": {}})
    report(status == 200 and (reply or {}).get("error", {}).get("code") == -32602,
           "unknown tool → JSON-RPC -32602", str((reply or {}).get("error")))

    is_error, rows, _ = call("query", {"project": project,
                                       "sql": "SELECT label, designation FROM element_nomenclature_view"})
    report(not is_error and rows.get("row_count", 0) >= 1, "query reads the bill-of-materials view",
           str(rows.get("rows"))[:100] if isinstance(rows, dict) else str(rows))

    is_error, saved, _ = call("save_project", {"project": project})
    report(not is_error and os.path.isfile(project_path) and os.path.getsize(project_path) > 0,
           "save_project writes the .qet", project_path)

    # Close it again so the run leaves no tab behind. It was just saved, so
    # no discard is needed; then prove the refusal path on a dirty project.
    is_error, closed, _ = call("close_project", {"project": project})
    report(not is_error and closed.get("closed") is True, "close_project closes the saved project",
           str(closed)[:80])
    is_error, scratch, _ = call("new_project", {"title": "MCP e2e scratch"})
    scratch_index = scratch.get("project", 0) if isinstance(scratch, dict) else 0
    call("add_text", {"project": scratch_index, "sheet": 0, "text": "dirty", "x": 100, "y": 100})
    is_error, refused, _ = call("close_project", {"project": scratch_index})
    report(is_error and "unsaved" in str(refused), "close_project refuses a dirty project without discard",
           str(refused)[:80])
    is_error, dropped, _ = call("close_project", {"project": scratch_index, "discard": True})
    report(not is_error and dropped.get("closed") is True, "close_project discard drops it without a dialog",
           str(dropped)[:80])

    # --- hygiene ---------------------------------------------------------------
    status, body = http("POST", "/mcp", "not json")
    report(status == 400, "malformed JSON → 400", f"HTTP {status}")
    status, body = http("GET", "/mcp")
    report(status == 405, "GET /mcp → 405", f"HTTP {status}")
    status, body = http("POST", "/mcp", json.dumps({"jsonrpc": "2.0", "id": 1, "method": "ping"}),
                        {"Origin": "http://evil.example"})
    report(status == 403, "foreign Origin → 403", f"HTTP {status}")

    print()
    print(f"{'ALL PASSED' if failures == 0 else f'{failures} FAILED'}  (test project saved and closed: {project_path})")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except urllib.error.URLError as error:
        print(f"cannot reach {BASE}: {error.reason} — is QElectroTech running with the MCP server on?")
        sys.exit(2)
