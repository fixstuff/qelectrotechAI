# AI control: the built-in MCP server

QElectroTech serves its AI control channel as a [Model Context Protocol](https://modelcontextprotocol.io)
endpoint from inside the running application. An MCP client on the same
machine — Claude Code, or anything else that speaks the protocol — connects
to it and finds every AI command as a tool with a real schema. Calls run on
the GUI thread against the projects the user has open. Drawing changes
(symbols, wires, texts, tables, shapes, pictures, numbering) land on the
project's undo stack. Sheet and project setup does not: `add_sheet`,
`set_sheet`, `duplicate_sheet`, `move_sheet`, `delete_sheet` and
`project_defaults` cannot be undone.

There is no second process and no gateway. The server is the application.

## Vocabulary

This fork uses US electrical-drafting words throughout: **sheet** (QET's
"folio"), **symbol** ("element"), **wire** ("conductor"), **library**
("collection"), **bill of materials** ("nomenclature"), **unit** ("unity").
The AI tools follow the same vocabulary. The old tool names and field names
still work — `add_folio`, `list_elements`, `add_conductor`, a `folio` field,
an `element` key inside a wire end, `kind: "nomenclature"` — they are mapped
to the new names on the way in (`modernize()` in `aicommands.cpp`). New
scripts should use the new names; results always use the new names.

## Connecting

The server starts with the application and listens on
`http://127.0.0.1:8390/mcp`. Register it with Claude Code once:

```
claude mcp add --transport http --scope user qelectrotech http://127.0.0.1:8390/mcp
```

Then start QElectroTech and, in Claude Code, `/mcp` shows it connected.
When QElectroTech is not running the client reports the server as
unreachable, which is the truth: the tools act on a live editor.

A browser on the same machine can check it is alive at
`http://127.0.0.1:8390/health`.

## Settings and flags

Settings → General → **AI control** has the switch and the port. A change
is applied immediately, no relaunch. The keys in the configuration file are
`ai/mcp_enabled` (default true) and `ai/mcp_port` (default 8390).

For one launch, the command line wins:

```
qelectrotech --mcp-port=8391      # serve on another port
qelectrotech --mcp-port=0         # do not serve
qelectrotech --no-mcp             # do not serve
```

If the port cannot be bound (another QElectroTech is already serving it, or
something else owns the port) the application logs a warning and runs
without the server; the settings page shows "not serving".

## Security

The server binds to the loopback interface only. It is never reachable from
the network. A request carrying an `Origin` header naming any host other
than this machine is refused with 403, which closes the DNS-rebinding hole
a web page could otherwise use. There is no authentication beyond that:
anything running as you on this computer can drive the editor, exactly as
it could through the GUI.

## The tools

Ask the server: `tools/list` (or the `capabilities` tool) returns every
action with its description and JSON Schema. The set, in workflow order:

| Tool | What it does |
|---|---|
| `list_projects` | the projects open in the editor and their index |
| `new_project`, `open_project`, `save_project`, `close_project` | project life cycle — `close_project` refuses a project with unsaved changes unless `discard: true` |
| `project_defaults` | the title block, grid and wire properties a new sheet starts with, and the project's title (not undoable) |
| `add_sheet`, `set_sheet`, `list_sheets` | sheets, title blocks, grid — `size: "A".."E"` picks an ANSI preset (adding a sheet and editing its title block or grid are not undoable) |
| `duplicate_sheet`, `move_sheet`, `delete_sheet` | copy a sheet with everything on it, reorder sheets (cross references and sheet numbers follow), delete a sheet — none of the three is undoable, so `delete_sheet` refuses a sheet holding symbols or wires unless `force: true` |
| `add_symbol`, `move_symbol`, `set_symbol_info`, `move_symbol_text`, `add_symbol_text`, `list_symbols` | symbols and their information — `add_symbol_text` attaches a free text or an information text to a placed symbol. When the project already embeds a *different* symbol under the same file name (a regenerated library file), `add_symbol` decides by `on_conflict`: `coexist` (default), `replace` or `keep` — the GUI's "Integration of a symbol" dialog is never raised on this path |
| `copy_symbols` | the editor's copy and paste: symbols and the wires between them, to the same or another sheet, as one undo step |
| `renumber_symbols` | recount device tags in their current style, previewed first, applied as one undo step |
| `delete_symbols` | delete placed symbols and every wire on them (the editor's Delete key; all or nothing) |
| `link_symbols`, `unlink_symbols` | sheet-reference pairs (cross references) and master/slave links — a "next sheet" arrow only pairs with a "previous sheet" arrow, and a linked arrow's label text becomes the partner's zone |
| `add_text`, `list_texts`, `set_text`, `delete_texts` | free texts — they have no uuid, so `set_text`/`delete_texts` address them by the index `list_texts` reports (top-to-bottom, left-to-right), by exact content (`match_text`) or by `prefix`; `set_text` edits one text (content, position, rotation), `delete_texts` takes every match or `all: true` |
| `add_wire`, `list_wires`, `set_wire`, `autonum_wires` | wires and wire numbers — `line_weight` (default 1) draws a heavier line, e.g. 3 for network cabling |
| `renumber_wires` | renumber every wire in one numbering style, previewed first, applied as one undo step |
| `delete_wires` | delete wires by the `id` `list_wires` reports (all or nothing), or every wire on a sheet with `all: true` — how a wire that landed on the wrong terminal goes away |
| `add_image`, `list_images`, `move_image`, `delete_images` | pictures on a sheet (PNG, JPG, BMP, SVG) — isometric views, photographs, a scan to trace over. `width`/`height` set the drawn size, `resample_width` shrinks the stored pixels, and images address by the `index` `list_images` reports, as free texts do |
| `add_table`, `list_tables`, `move_table`, `delete_tables` | live bill-of-materials (`bom`) / `summary` / `wirelist` tables, with a custom `query` — a table whose query was wrong is replaced with `delete_tables` + `add_table` |
| `add_shape`, `list_shapes`, `set_shape`, `delete_shapes` | drawn shapes — lines, rectangles, ellipses, polygons — for enclosure outlines, rails, boundaries and leader lines. Drawing only: no terminals, no potential, never in a wire list or bill of materials |
| `check_sheet` | audit a sheet against the drafting rules — wires crossing symbols, symbols and texts overlapping, wires with no number — with the geometry done for you |
| `undo`, `redo`, `undo_history` | the project's undo stack: step back from a build pass that went wrong, and see what it did |
| `render_sheet`, `screenshot` | a PNG of a sheet, or of the editor window, returned inline as an image |
| `export_project` | PDF, PNG or SVG of the sheets, and CSV/JSON exports (bill of materials, cables, wires, nets, links) of the open project, unsaved changes included |
| `read_log` | the last lines of the editor's log, including warnings never shown on screen |
| `query`, `update_database` | read the project database (single SELECT) |
| `batch` | many commands in one call |
| `capabilities` | this list |

### Sheet sizes

`add_sheet` and `set_sheet` take `size`, an ANSI landscape sheet. QET sheets
have no paper size of their own — the grid sets the pixel area and printing
scales it to the paper — so each preset's grid is chosen to give the paper's
proportions at about 80 px per printed inch, so text prints the same size on
every sheet of a set. Printed area = grid + 10 px margin + 60 px title block.

| Size | Paper (in) | Grid | Printed px |
|---|---|---|---|
| A | 8.5 × 11 | 17 columns × 50, 6 rows × 100 | 880 × 680 |
| B | 11 × 17 | 19 × 70, 8 × 100 | 1360 × 880 |
| C | 17 × 22 | 29 × 60, 16 × 80 | 1770 × 1360 |
| D | 22 × 34 | 45 × 60, 21 × 80 | 2730 × 1760 |
| E | 34 × 44 | 50 × 70, 33 × 80 | 3530 × 2720 |

Explicit `rows`, `columns`, `rows_height`, `columns_width` override the preset.

### Shapes

`add_shape` draws a line, rectangle, ellipse or polygon. These are drawing,
not circuit: a shape has no terminals, carries no potential, and never
reaches a wire list or a bill of materials — so an enclosure outline, a DIN
rail, a dashed boundary round a subassembly or a leader line onto a
photograph is a shape, and anything that is a *part* is a symbol.

Geometry is in scene coordinates and the item is left at the origin, the
way the editor's own shape tools build them, so a rectangle's corners read
like a wire's path. A line and a rectangle both take two points
(`x1,y1,x2,y2`); a polygon takes `points` and an optional `closed`. Style is
`style` (solid, dashed, dotted, dash_dot, dash_dot_dot, none),
`line_weight`, `color`, and `fill` — which defaults to `none`, because an
outline drawn round existing symbols has to let them show through.

### Checking a sheet

`check_sheet` runs the rules this channel is held to and returns findings
that read as sentences — "wire W12 runs over K3", not a pair of
rectangles. The checks are `wire_over_symbol`, `symbol_overlap`,
`text_overlap`, `text_over_symbol` and `wire_without_number`.

Its defaults were calibrated against real drawings, because the naive
version of each check is useless:

* **Wires graze symbols constantly.** Terminals dock *on* a symbol's
  boundary and QET routes orthogonally along grid lines, so a raw
  segment-in-rectangle test reported **143 crossings on a sheet that has
  one** — 142 were wires running exactly along an edge. `wire_margin`
  (default 1 scene unit) is how far inside the footprint a wire must get
  before it counts.
* **A symbol's rectangle includes its terminal stubs**, so neighbours in a
  staggered row always clip each other — about a fifth of their box on a
  40 px pitch. `overlap_ratio` (default 0.4) is how much of the *smaller*
  symbol must be covered before `symbol_overlap` reports.
* **Rails are unnumbered on purpose.** A chain of junction dots carries the
  potential of the strip it is, so its segments have no number and that is
  not a defect. What is not normal is an anonymous wire **between two named
  symbols** — no number, no function, both ends a tagged device. That is
  what QET's automatic wire creation makes when a symbol is moved, and it
  is the one finding `wire_without_number` raises to an error
  (`looks_auto_created`).

### Undoing

`undo`, `redo` and `undo_history` drive the project's one undo stack — the
same one Ctrl+Z uses, shared by every sheet. Sheet and project setup
(`add_sheet`, `set_sheet`, `duplicate_sheet`, `move_sheet`, `delete_sheet`,
`project_defaults`) is not on it, so undo does not reverse those. `undo_history` lists the
commands in the editor's own wording, marks which are already undone, and
gives the stack position, so the way back from a build pass is: read the
position before the pass, read it after, undo the difference. A command
that pushes more than one entry (`add_wire` pushes three — the wire and two
property edits) is why the count is read rather than assumed.

### Pictures

`add_image` takes a file on this machine — PNG, JPG, BMP or SVG — and places
it on a sheet, the way the editor's "Add a picture" does. The project file
carries the picture inside it as base64 PNG, so a 4 MB photograph grows the
`.qet` by about that much no matter how small it is drawn: `resample_width`
resizes the stored pixels first, and is the difference between a document
that stays openable and one that does not.

Sizing is separate from that. `width` (or `height`) is the size wanted on
the sheet and sets the scale factor from the image's own pixel width;
`scale` sets it directly. Images draw under the symbols and wires, so one
dropped behind a drawing stays a backdrop to trace over.

**`x` and `y` are the picture's drawn top-left corner** — the same corner
`list_images` reports, next to the `width` and `height` it really covers, so
the four are one box. They are deliberately *not* the graphics item's own
position: a picture scales about its centre, so for anything but scale 1 the
item sits somewhere off the drawn corner, and the tools compensate. The
item's position is still reported, as `origin_x` / `origin_y`. (Getting this
wrong is not theoretical — the first layout built on the old semantics put
three photographs on top of each other and on top of the sheet's notes.)

Pictures have no uuid. `list_images` numbers them top-to-bottom then
left-to-right; `move_image` and `delete_images` take that index. `move_image`
resizes before it repositions, so a resize and a move in one call land
together.

The server's `initialize` reply carries `instructions` that state the
workflow rules the channel was built around: symbols in, the user wires,
the AI labels and tabulates; wires must not run over components (check
the reported rectangles and paths, do not eyeball a picture); link
sheet-reference pairs before drawing wires to them; use `batch` for
anything real.

## Wire protocol notes

Streamable HTTP, JSON responses only (no SSE stream, so `GET /mcp` is 405).
Requests are plain `POST /mcp` with a JSON-RPC 2.0 body; batches (arrays)
are accepted. Notifications are answered with `202` and an empty body.
There are no sessions; `DELETE /mcp` is accepted and does nothing. Bodies
are capped at 64 MiB and chunked request encoding is refused with 411.

Protocol revisions `2024-11-05`, `2025-03-26` and `2025-06-18` are accepted
and echoed; anything else is answered with `2025-06-18`.

A command that fails (no project open, unknown symbol path…) is a normal
tool result with `isError: true` and the reason as text. A call to a tool
that does not exist is a JSON-RPC `-32602` error.

## The older transport

`qelectrotech --ai-cmd '<json>'` still works: a second invocation forwards
the command to the running instance over the single-instance socket, and
the reply is written to `$TMPDIR/qelectrotechai-ai-responses/<request_id>.json`.
It exists for scripts that predate the server; the MCP endpoint is the
supported way in.

## Where it lives

- `sources/ai/aicommands.*` — the commands, the tool table (`toolSpecs()`) and the legacy-name mapping (`modernize()`)
- `sources/ai/mcpprotocol.*` — HTTP and JSON-RPC, no sockets, no application; unit tested in `tests/catch/src/mcpprotocol_test.cpp`
- `sources/ai/mcpserver.*` — the QTcpServer that binds the two
- `tests/mcp/e2e.py` — drives a running QElectroTech through the real protocol, legacy names included
- `tools/terminology_pass.py` — the scripted, diff-reviewed rename that produced the US vocabulary (2026-09-07); rerunnable
