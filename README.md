# QElectroTech with a built-in MCP server

A fork of [QElectroTech](https://github.com/qelectrotech/qelectrotech-source-mirror) that adds a
[Model Context Protocol](https://modelcontextprotocol.io) (MCP) server so AI
assistants can drive it. The running editor serves an "AI control channel" on
`http://127.0.0.1:8390/mcp`. An MCP client on the same computer can open
projects, place symbols, draw and number wires, fill in symbol information, add
bill-of-materials and wire-list tables, and render the sheets to check its work.
Commands run in the editor the user has open, and drawing changes land on its
undo stack. A few sheet-level operations are not undoable, as in the editor
itself; each tool's description says so.

![The editor showing the Emergency Stop Circuit sheet of the stock industrial example](docs/screenshots/editor.png)

## Branches

`master` carries the MCP server and the first tool set. The rest of the work
sits on feature branches. Each branch is stacked on the one before it, so
`export-project` contains all of them. None of them is merged into `master` yet.

| Branch | Adds, on top of the branch above |
| --- | --- |
| `master` | The MCP server inside the application, the Settings page, 25 tools (listed below). |
| `ai-channel` | Renames the tools to plain terms (folio → sheet, element → symbol, conductor → wire), and adds 26 more: `close_project`, `duplicate_sheet`, `delete_sheet`, `delete_symbols`, `unlink_symbols`, `add_symbol_text`, `delete_wires`, text, table, shape and image editing, `check_sheet` (a drafting-rule audit), `undo`, `redo`, `undo_history` and `read_log`. 51 tools. |
| `sheet-text-links` | `move_sheet`; `set_text` and `move_table` really move the item; `list_symbols` reports links. |
| `wire-renumber` | `renumber_wires`: renumber every wire in a chosen style, with a preview, as one undo step. |
| `component-renumber` | `renumber_symbols`: recount device tags in their current style, as one undo step. |
| `copy-symbols` | `copy_symbols`: the editor's copy and paste, wires included. |
| `project-defaults` | `project_defaults`: the title block, grid and wire properties a new sheet starts with. |
| `export-project` | `export_project`: PDF, PNG, SVG, CSV and JSON exports of the open project. 57 tools. |

Already in `master`: an earlier command-line transport
(`qelectrotech --ai-cmd '<json>'`) and the `english-native` work, which makes English the source language of the user
interface and removes the translation files and tooling. **This fork's UI is
English only.**

## What you can do

The running server lists its tools with `tools/list` (or the `capabilities`
tool). These are the 25 tools on `master`:

**Projects**

- `list_projects`: the open projects and the index other tools use.
- `new_project`, `open_project`, `save_project`: project life cycle.

**Sheets (folios)**

- `add_folio`, `set_folio`, `list_folios`: add sheets and set their title block and grid.

**Symbols (elements)**

- `add_element`: place a symbol from the stock collection or the user's own.
- `move_element`, `move_element_text`: move or rotate a symbol, or move one of its texts.
- `set_element_info`: designation, manufacturer, reference, label and the other fields that feed the bill of materials.
- `link_elements`: link sheet-reference arrows and master/slave pairs (a coil and its contacts), which adds the cross references.
- `list_elements`: every placed symbol with position, bounding box, texts and terminals.
- `add_text`: a free text on a sheet.

**Wires (conductors)**

- `add_conductor`: draw a wire between two terminals, as drawing it by hand would.
- `list_conductors`: every wire with its number, both ends and its route.
- `set_conductor`, `autonum_conductors`: label wires, or number them once per potential.

**Tables, data and pictures**

- `add_table`: a live bill of materials, sheet summary or wire list.
- `query`: run one SELECT over the project database. `update_database` rebuilds that database from the sheets.
- `render_folio`: a PNG of a sheet, returned to the client as an image.
- `screenshot`: a PNG of the editor window.

**Plumbing**

- `batch`: run many commands in one call. A real drawing is hundreds of commands.
- `capabilities`: the same list as `tools/list`.

The branches above add the rest. The screenshots below were taken with a
build of `export-project`, so they use its tool names (`render_sheet`,
`add_symbol`, `add_wire`).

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
git checkout master            # or export-project for every tool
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
