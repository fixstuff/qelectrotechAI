# QElectroTech with a built-in MCP server

> **Shared as-is.** This is published so the work stays available to anyone who
> finds it useful. It is not actively maintained: issues and pull requests may go
> unanswered, and it comes with no warranty (see the license).

A fork of [QElectroTech](https://github.com/qelectrotech/qelectrotech-source-mirror) that adds a
[Model Context Protocol](https://modelcontextprotocol.io) (MCP) server so AI
assistants can drive it. The running editor serves an "AI control channel" on
`http://127.0.0.1:8390/mcp`. An MCP client on the same computer can open
projects, place symbols, draw and number wires, fill in symbol information, add
bill-of-materials and wire-list tables, and render the sheets to check its work.
Commands run in the editor the user has open. Drawing changes (symbols, wires,
texts, tables, shapes, pictures, numbering) land on its undo stack. Sheet and
project setup does not: `add_sheet`, `set_sheet`, `duplicate_sheet`,
`move_sheet`, `delete_sheet` and `project_defaults` cannot be undone with
`undo` or Ctrl+Z.

![The editor showing the Emergency Stop Circuit sheet of the stock industrial example](docs/screenshots/editor.png)

## This fork

`master` carries everything: the MCP server inside the application, the
Settings page and all 57 tools, named in US drafting terms (sheet, symbol,
wire). The work was built on a stack of feature branches (`ai-channel`,
`sheet-text-links`, `wire-renumber`, `component-renumber`, `copy-symbols`,
`project-defaults`, `export-project`), all merged into `master`; they remain
only as history.

Also in `master`: an earlier command-line transport
(`qelectrotech --ai-cmd '<json>'`) and the `english-native` work, which makes
English the source language of the user interface and removes the translation
files and tooling. **This fork's UI is English only.** The user interface uses
US drafting vocabulary (sheet, symbol, wire, library, bill of materials) in
place of QET's French-derived terms (folio, element, conductor, collection,
nomenclature). The old tool and field names are still accepted and mapped to
the new ones.

The AI-control work in this fork is by James Belcher ([fixstuff](https://github.com/fixstuff)), with Claude (Anthropic).

### Automatic wire creation is off by default (this fork)

Upstream starts every project with "Automatic wire creation" on, so moving
or dropping a single symbol draws a wire between any of its free terminals
and the nearest opposed free terminal — anywhere along that pin's line
across the sheet, not within a snap radius. On a drawing where a terminal
strip faces a block, that silently connects a spare strip position to
whatever pin shares its y, and the wire it makes carries no number and no
function. This fork defaults the flag off; the toolbar button (the
"Automatic wire creation" toggle in the Diagram toolbar) still turns it on
per project.

## What you can do

The running server lists its tools with `tools/list` (or the `capabilities`
tool), each with its description and JSON Schema. The 57 tools:

**Projects**

- `list_projects`: the open projects and the index other tools use.
- `new_project`, `open_project`, `save_project`, `close_project`: project life cycle. `close_project` refuses unsaved changes unless told to discard them.
- `project_defaults`: the title block, grid and wire properties a new sheet starts with, and the project's title.
- `export_project`: PDF, PNG and SVG of the sheets; bill of materials, cable and wire lists as CSV; nets as JSON; links as CSV. Unsaved changes included.

**Sheets**

- `add_sheet`, `set_sheet`, `list_sheets`: add sheets and set their title block and grid (`size` picks an ANSI A–E preset).
- `duplicate_sheet`, `move_sheet`, `delete_sheet`: copy a sheet with everything on it, reorder sheets (cross references follow), delete a sheet.
- `check_sheet`: audit a sheet against drafting rules (wires over symbols, overlaps, unnumbered wires between devices).

**Symbols**

- `add_symbol`: place a symbol from the stock library or the user's own.
- `move_symbol`, `move_symbol_text`, `add_symbol_text`: move or rotate a symbol, move one of its texts, or attach a text to it.
- `set_symbol_info`: designation, manufacturer, reference, label and the other fields that feed the bill of materials.
- `link_symbols`, `unlink_symbols`: sheet-reference arrows and master/slave pairs (a coil and its contacts), which carry the cross references.
- `list_symbols`: every placed symbol with position, bounding box, texts, terminals and links.
- `copy_symbols`: the editor's copy and paste, wires between the copied symbols included.
- `delete_symbols`: delete symbols and the wires on them.
- `renumber_symbols`: recount device tags in their current style, with a preview, as one undo step.

**Wires**

- `add_wire`: draw a wire between two terminals, as drawing it by hand would.
- `list_wires`: every wire with its number, both ends and its route.
- `set_wire`, `delete_wires`: label, restyle or delete wires.
- `autonum_wires`: number wires once per potential.
- `renumber_wires`: renumber every wire in a chosen style, with a preview, as one undo step.

**Texts, shapes and pictures**

- `add_text`, `list_texts`, `set_text`, `delete_texts`: free texts on a sheet.
- `add_shape`, `list_shapes`, `set_shape`, `delete_shapes`: lines, rectangles, ellipses and polygons (enclosure outlines, rails, boundaries).
- `add_image`, `list_images`, `move_image`, `delete_images`: pictures (PNG, JPG, BMP, SVG).

**Tables and data**

- `add_table`, `list_tables`, `move_table`, `delete_tables`: live bill-of-materials, sheet-summary and wire-list tables.
- `query`: run one SELECT over the project database. `update_database` rebuilds that database from the sheets.

**Looking at the work**

- `render_sheet`: a PNG of a sheet, returned to the client as an image.
- `screenshot`: a PNG of the editor window.
- `read_log`: the last lines of the editor's log.

**Undo**

- `undo`, `redo`, `undo_history`: the project's undo stack, the same one Ctrl+Z uses.

**Plumbing**

- `batch`: run many commands in one call. A real drawing is hundreds of commands.
- `capabilities`: the same list as `tools/list`.

The screenshots below were taken with a build of `master`. The settings page
text has since been reworded to say which changes can be undone.

## Screenshots

A small start/stop circuit built entirely over MCP from stock symbols:
`new_project`, `add_symbol`, `add_wire`, `renumber_wires`, `add_table` (a live
bill of materials) and `set_sheet`, then `render_sheet` to look at the result:

![A start/stop circuit drawn over MCP, rendered by render_sheet](docs/screenshots/built-over-mcp.png)

Settings > Configure QElectroTech > General > AI control:

![The AI control settings tab](docs/screenshots/ai-control-settings.png)

The editor screenshot at the top shows `examples/industrial.qet`, an example
project that ships with QElectroTech.

## Build and run

Build it with CMake, Qt 5 and SQLite, as upstream QElectroTech builds (see the
[upstream repository](https://github.com/qelectrotech/qelectrotech-source-mirror)).
Use CMake, not the qmake recipe in `INSTALL`: the qmake project file does not
list the MCP sources.
The MCP server needs no extra dependency: it uses Qt Network, which the editor
already links.

```sh
git clone --recursive <this repository> qelectrotech
cd qelectrotech
git checkout master
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build build -j"$(nproc)"
sudo cmake --install build
```

By default CMake downloads several dependencies while it configures: KDE
Frameworks 5 pieces (extra-cmake-modules, kcoreaddons, kwidgetsaddons),
SingleApplication, pugixml, and the test frameworks. See `cmake/` for the
switches, such as `-DBUILD_KF5=OFF` to use the system's KF5 libraries.

Start `qelectrotech` as usual.

### Turning the server on

The server is **on by default** and starts with the application on
`http://127.0.0.1:8390/mcp`.

- **Settings > Configure QElectroTech > General > AI control** has the on/off switch, the port, a
  status line and the registration command. A change applies immediately, with no restart, unless a
  command-line flag below set the port for this launch.
- The settings are stored as `ai/mcp_enabled` (default true) and `ai/mcp_port` (default 8390).
- For one launch the command line wins:

  ```sh
  qelectrotech --mcp-port=8391   # serve on another port
  qelectrotech --mcp-port=0      # do not serve
  qelectrotech --no-mcp          # do not serve
  ```

If the port is taken (for example by a second QElectroTech), the application
logs a warning and runs without the server.

Check that it is up:

```sh
curl http://127.0.0.1:8390/health
```

## Connecting a client

Any MCP client that speaks streamable HTTP can connect. A generic configuration:

```json
{
  "mcpServers": {
    "qelectrotech": {
      "type": "http",
      "url": "http://127.0.0.1:8390/mcp"
    }
  }
}
```

With Claude Code:

```sh
claude mcp add --transport http --scope user qelectrotech http://127.0.0.1:8390/mcp
```

Plain JSON-RPC over HTTP works too:

```sh
curl -s http://127.0.0.1:8390/mcp \
  -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}'

curl -s http://127.0.0.1:8390/mcp \
  -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"list_projects","arguments":{}}}'
```

Protocol details: streamable HTTP with JSON responses (no SSE stream).
Revisions `2024-11-05`, `2025-03-26` and `2025-06-18` are accepted. A command
that fails returns `isError: true` with the reason. More in
[docs/MCP.md](docs/MCP.md).

## Security

The server binds to `127.0.0.1` only and is never reachable from the network.
A request with an `Origin` header that names any other host is refused with
403, so a web page cannot use DNS rebinding to reach it. **There is no
authentication.** Any program running on this computer can drive the editor
through it, the same way a person could through the GUI. It is meant for local
use. Turn it off in Settings when you do not want it.

## Tests

- `tests/catch/src/mcpprotocol_test.cpp`: protocol unit tests.
- `tests/mcp/e2e.py`: drives a running QElectroTech over the real protocol. Uses only the Python standard library.

## License

The same license as upstream QElectroTech: GPL-2.0-or-later. See
[LICENSE](LICENSE). The element collection has its own terms in
[ELEMENTS.LICENSE](ELEMENTS.LICENSE).

Not affiliated with or endorsed by the QElectroTech project.

The upstream QElectroTech README is kept unchanged in
[README.upstream.md](README.upstream.md).
