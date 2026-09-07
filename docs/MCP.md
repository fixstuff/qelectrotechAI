# AI control: the built-in MCP server

QElectroTech serves its AI control channel as a [Model Context Protocol](https://modelcontextprotocol.io)
endpoint from inside the running application. An MCP client on the same
machine — Claude Code, or anything else that speaks the protocol — connects
to it and finds every AI command as a tool with a real schema. Calls run on
the GUI thread against the projects the user has open, and every change
lands on the folio's undo stack.

There is no second process and no gateway. The server is the application.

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
| `new_project`, `open_project`, `save_project` | project life cycle |
| `add_folio`, `set_folio`, `list_folios` | sheets, title blocks, grid |
| `add_element`, `move_element`, `set_element_info`, `move_element_text`, `list_elements` | symbols and their information |
| `link_elements` | folio-report pairs (cross references) and master/slave links |
| `add_text` | free text |
| `add_conductor`, `list_conductors`, `set_conductor`, `autonum_conductors` | wires and wire numbers |
| `add_table` | live nomenclature / summary / wire-list tables |
| `render_folio`, `screenshot` | a PNG of a folio, or of the editor window, returned inline as an image |
| `query`, `update_database` | read the project database (single SELECT) |
| `batch` | many commands in one call |
| `capabilities` | this list |

The server's `initialize` reply carries `instructions` that state the
workflow rules the channel was built around: symbols in, the user wires,
the AI labels and tabulates; wires must not run over components (check
the reported rectangles and paths, do not eyeball a picture); link report
pairs before drawing conductors to them; use `batch` for anything real.

## Wire protocol notes

Streamable HTTP, JSON responses only (no SSE stream, so `GET /mcp` is 405).
Requests are plain `POST /mcp` with a JSON-RPC 2.0 body; batches (arrays)
are accepted. Notifications are answered with `202` and an empty body.
There are no sessions; `DELETE /mcp` is accepted and does nothing. Bodies
are capped at 64 MiB and chunked request encoding is refused with 411.

Protocol revisions `2024-11-05`, `2025-03-26` and `2025-06-18` are accepted
and echoed; anything else is answered with `2025-06-18`.

A command that fails (no project open, unknown element path…) is a normal
tool result with `isError: true` and the reason as text. A call to a tool
that does not exist is a JSON-RPC `-32602` error.

## The older transport

`qelectrotech --ai-cmd '<json>'` still works: a second invocation forwards
the command to the running instance over the single-instance socket, and
the reply is written to `$TMPDIR/qelectrotechai-ai-responses/<request_id>.json`.
It exists for scripts that predate the server; the MCP endpoint is the
supported way in.

## Where it lives

- `sources/ai/aicommands.*` — the commands and the tool table (`toolSpecs()`)
- `sources/ai/mcpprotocol.*` — HTTP and JSON-RPC, no sockets, no application; unit tested in `tests/catch/src/mcpprotocol_test.cpp`
- `sources/ai/mcpserver.*` — the QTcpServer that binds the two
- `tests/mcp/e2e.py` — drives a running QElectroTech through the real protocol
