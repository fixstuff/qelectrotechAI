# AI channel — what it cannot do yet

2026-10-19. Audit of `sources/ai/aicommands.cpp` against the editor, done
while adding `duplicate_sheet`. Paths are relative to `sources/`. Ranked
by what the current drawing work actually needs.

## Done in this pass

| What | Where | Proof |
|---|---|---|
| `duplicate_sheet` — copy a sheet, insert it (default: right after the source), later sheets move up | `ai/aicommands.cpp` action + tool spec; the copier is `QETProject::duplicateDiagram` (`qetproject.cpp`) | `tests/mcp/duplicate_sheet_check.py`, 14 checks, on a copy of a real 20-sheet project: sheet 4 → new sheet 5, 94 symbols / 120 wires, symbol uuids disjoint and unique project-wide, wires dock only to copies, source unchanged, the copy's arrows print 5-…. The saved file shows all 28 arrow symbols as 14 reciprocal pairs inside the copy (read from the XML by the reviewer; the test itself only checks no arrow is unlinked) |
| Tables copy correctly | same copier | `tests/mcp/duplicate_sheet_tables_check.py`, 5 checks: copying "Wire List" (a chain head) and "Wire List (2)" (a continuation) leaves table uuids unique, every chain intact, and the continuation copy becomes a table of its own with the head's query. A mutant without the table handling fails 3 of the 5 (2 duplicate uuids, source chain changed, copy still points into the source chain) |
| The panel's stock "Copy and paste" folio action now uses the same copier | `elementspanelwidget.cpp` `duplicateDiagram()` | Before: the copy kept the source's symbol and table uuids (`Element::fromXml` keeps the `uuid` attribute, `qetgraphicsitem/element.cpp:748`; tables the same) and never re-ran `initLink`, so the copy's arrows were not linked to each other. The copier now ends with `Diagram::refreshContents()`, what the project loader runs: links, label connections, tables, terminal strip items |
| Inserting a sheet mid-project refreshes every sheet-number text | `QETProject::addNewDiagram` emits `projectDiagramsOrderChanged` when `pos` is not the end | In the test run the cross references on the sheet after the insert went 15-B25 → 16-B25 (test stdout; the check itself is "every one +1"). Before: these texts refresh on that signal or on `diagramRemoved` (`crossrefitem.cpp:123-131`, `dynamicelementtextitem.cpp:952,1018,1378`, `conductor.cpp:1800-1810`); an insert emits neither, and only a tab move emitted the order signal, so `add_sheet` with `index` left them stale. The panel takes the signal as a move of the inserted sheet onto itself; the only visible effect is that the inserted sheet becomes selected in the panel |

Not on the undo stack (same as `add_sheet`/`delete_sheet`). A terminal strip item on a copied sheet is a second drawing of the same project-level strip, as a copy should be.

## Done 2026-10-19, second pass (branch `sheet-text-links`)

| What | Where | Proof |
|---|---|---|
| `set_text` and `move_table` really move | `moveWithUndo()` in `ai/aicommands.cpp`: `MoveGraphicsItemCommand` is built for a drag, so its first redo only records a move the user already made; the channel now moves the item first. Before, nothing moved and undo sent the item the reverse way (a text at (50,750) went to (-50,710)) | `tests/mcp/sheet_text_links_check.py` |
| `move_sheet` | `ProjectView::moveDiagram(diagram, position)`: moves the tab, then delivers the queued `tabMoved()` at once so the project order is final when the call returns; cross references follow (the moved sheet's arrows print its new number) | same test |
| `list_symbols` reports `link_type` and `links` (partner uuid, label, sheet) | `elementToJson`; link types in plain words (`next_sheet_arrow`, `previous_sheet_arrow`, `master`, `slave`, …) | same test: the reported links equal the saved file's `<links_uuids>` for all 180 linked symbols |
| One lookup for "the view showing this project" | `projectViewFor()`, used by `close_project`, `delete_sheet`, `move_sheet` | the duplicate_sheet checks still pass (14/14, 5/5) |

The new test was run first against the 2026-10-05 binary: 9 of 10 checks fail there (the tenth has nothing to check without links).

## Done 2026-10-19, third pass (branch `wire-renumber`) - item 3

| What | Where | Proof |
|---|---|---|
| Wire numbering by STYLE, whole project or one sheet, preview then ONE undo step | `autoNum/wirerenumber.{h,cpp}`: presets potential `W{n:4}` · sheet `W{sheet}{sn:2}` · grid `{sheet}-{column}.{cn}` · io (`Input n` -> `W2nn`, `Output n` -> `W3nn`, others `W1{sn:2}`) · custom template. Potentials from QET's own walk; locked labels, names (24V/0V/PE/EDM-1) and potentials leaving the scope are kept; a counter that outgrows its padding (`W4100` = sheet 41?) is refused | `tests/mcp/renumber_wires_check.py`, 14 checks on a sample sheet; on a sheet whose junctions are still `simple` the junction check FAILS (one dot, three numbers) - that is the check biting, and why junctions had to change |
| Project > Renumber wires... dialog | `autoNum/ui/wirerenumberdialog.{h,cpp}`, menu in `qetdiagrameditor.cpp`: style selector, template, fallback, scope, preview table, Apply | builds; the dialog itself has NOT been seen or clicked (modal, test instances run off-screen) |
| Channel `renumber_wires(style, pattern, fallback, sheets, apply)` | `ai/aicommands.cpp`, same engine | same test |
| Junction dots are ONE point (item 9, for the drawing library that uses them) | the symbol library's generator now writes junctions as `link_type="terminal"`, which QET's walk already joins (`relatedPotentialTerminal`); no QET code change | QET's own `--export-nets`: a sample sheet went from 118 fragments to 57 real connections |

Not done from item 3's list: applying a supplied old -> new MAP (needs a way to name a potential that two sheets both call W101; the per-sheet key would be "sheet:number").

## Gaps, in the order I would build them

3. **Wire numbering STYLE SELECTOR + whole-project renumber** (requested 2026-10-19). Design agreed; presets confirmed 2026-10-19 as listed below:
   - **Selector** in the autonumbering dock and Project properties, presets: project-wide by potential `W0001…` · per sheet `W501…` (sheet + counter, restarts each sheet) · sheet + grid position `5-12.3` (EPLAN-style source reference) · I/O point `W2nn` = input nn, `W3nn` = output nn · custom = any rule from QET's existing rule editor. Presets are expressed as QET numbering rules where they can be (`NumPartEditorW` parts: unit/ten/hundred with digits, string, folio/idfolio, plant, locmach, element line/column — `autoNum/ui/numparteditorw.cpp:62-88`); the I/O-point style needs a terminal-based part that does not exist yet.
   - **Renumber the whole project** in the chosen style: an old → new preview list first, then applied as ONE undo step; numbered once per potential through the existing `ConductorAutoNumerotation` path (no second numbering mechanism), so a potential that crosses sheets on arrow pairs keeps one number; named potentials (24V, 0V, PE) and wires marked locked keep their names.
   - **Channel action** `renumber_wires(style, preview)` with the same semantics.
   - Sheets already numbered W2nn/W3nn (the I/O-point preset) keep that until this exists.

   - **Implementation decisions (recorded 2026-10-19 before building):**
     every preset is a numbering TEMPLATE over a potential: `W{n:4}` (by potential, project order) · `W{sheet}{sn:2}` (per sheet) · `{sheet}-{column}.{cn}` (sheet + grid column) · I/O point = the number comes from the terminal the potential lands on (`Input nn` → `W2nn`, `Output nn` → `W3nn`), a fallback template for the rest · custom = any template. Tokens: `{n}` project counter, `{sn}` counter within the sheet, `{cn}` counter within the grid column, `{sheet}`, `{column}`, `{row}`, `:k` = zero-pad to k digits. Potentials come from QET's own walk (`Conductor::relatedPotentialConductors(true)`), ordered by first sheet, then row, then x of their top-left landing. KEPT unchanged: a potential with any frozen wire label (QET's own lock), and a potential whose text is a NAME rather than a number (anything not matching `^([A-Z]{0,3}\d+|\d+-\d+(\.\d+)?)$`, so 24V/0V/PE stay). Applied as ONE undo step of `QPropertyUndoCommand`s on each wire's properties, text set and formula CLEARED (a wire with a formula recomputes its text from it). A `sheets` scope limits which potentials are touched. Deviation from the list above: "custom" is a template, not a QET autonum rule — a QET rule carries a running counter in the project and cannot be previewed without advancing it; templates are deterministic and previewable.
   - **Prerequisite (item 9):** junction symbols must be `link_type="terminal"` so QET's own walk treats a junction dot as one point; otherwise one connection gets several numbers.
   Underneath it, today's gap: `autonum_wires` numbers once per potential using `ConductorAutoNumerotation` (undoable, `conductorautonumerotation.cpp:97-144`) but cannot renumber already-numbered wires in a chosen order, and cannot pick or define the sheet's numbering rule (`Diagram::setConductorsAutonumName`, `QETProject::setCurrentConductorAutoNum`). A project's own scheme (e.g. W0001… by potential, banks named) can live in its scripts and a numbering file, so the same action should also accept a **supplied map** (potential → number) and apply it deterministically, not invent numbers.
4. **Component labeling STYLE SELECTOR + whole-project relabel** (requested 2026-10-19) — the same shape as item 3, for device tags, and built on the same preview/apply/undo machinery:
   - **Selector**, presets (confirmed 2026-10-19, as listed): TYPE + 2-digit machine-wide number `CB05`, `K03`, `SW12` (letters only for parts of one physical package) · per sheet `K501…` (type + sheet + counter) · sheet + grid position `-K5.12` (EPLAN-style) · IEC 81346 with plant/location `=A1+PNL-K03` · custom = any rule from QET's element autonumbering editor.
   - QET already has the pieces for most of it: element label formulas with `%prefix` (the symbol's type prefix, `Element::getPrefix`, `autoNum/assignvariables.cpp:358,593`), `%f`/`%F` sheet, `%l`/`%c` row/column, plant/location, sequence counters; but a formula is applied when a symbol is PLACED (`Element::setUpFormula`, `element.cpp:1456-1497`) and nothing re-applies one to every symbol already on the drawing.
   - **Relabel the whole project**: old → new preview list, then ONE undo step (`ChangeElementInformationCommand`), numbering order by sheet then position; a device drawn as several symbols (master/slave, a board split into _L/_R parts, a cable's two ends) gets ONE tag; everything that prints a tag follows (cross references and folio reports already recompute from the link; free texts and notes that quote a tag are listed in the preview for review, not rewritten silently); locked/frozen labels keep theirs.
   - **Channel action** `relabel_symbols(style, preview)`, and the same "apply a supplied map" mode as wires.
   - Type prefixes per symbol (`CB`, `K`, `SW`, `V`/`D`?…) need ONE table: today the prefix is per element definition and the type list lives in external scripts. Still open: the type-code table itself (e.g. diode `V` vs `D` — `D` may already be in use for drives).

   **Project-wide rename of one tag** — rename a tag everywhere (symbol info, folio-report texts, free texts) as one undo step. Search & Replace has the undo commands (`SearchAndReplace/searchandreplaceworker.cpp`: `ChangeElementInformationCommand`, `ChangeDiagramTextCommand`) but its worker reads state only its dialog fills; the reusable piece is the static `applyChange()` regex helper. I found no "re-run every label formula" command; `Diagram::refreshContents()` and each text's `updateLabel()` are the building blocks.
5. **Copy symbols between sheets** — `Diagram::toXml(false, true)` / `fromXml` + `PasteDiagramCommand` (`diagramview.cpp:424-430`) is the undoable path; the uuid remap in `duplicateDiagram` is the part that must be shared.
6. **Project defaults** — default title block, border and wire properties for new sheets (`QETProject::setDefault*Properties`, `qetproject.h:128-137`), cross-reference display (`setDefaultXRefProperties`), project properties. Clean setters, not undoable.
7. **Export** — PDF/BOM/nets/cables from the live project. `cli_export.cpp` already does it headless; the channel only has `render_sheet` (PNG).
8. **Terminal strips** — full model with undo commands (`TerminalStrip/`), nothing in the channel. Only matters if we move off long all-common symbols for jumpers (decided 2026-09-12).
9. **Junction dots as ONE node in QET's net walk** (found 2026-10-19 building wire lists): `Conductor::relatedPotentialConductors` and `--export-nets` treat each pin of a junction symbol (n/w/e/s) as a separate terminal, so every connection drawn through a junction dot comes out in pieces. The fix is a declared "all pins common" property on the symbol (the 2026-09-12 "all-common" item), honoured by the potential walk; until then an external wire-list script has to union junction pins itself.

## Not checked

- `updateDiagramsFolioData` calls `addFolioAutoNum` on every refresh for `%autonum` sheet labels (`qetproject.cpp`, inside `updateDiagramsFolioData`); whether that drifts numbering was not run. Our sheets use `%id/%total`, so it does not touch them.
- A wire formula with only `%f` is not connected to any refresh signal (`conductor.cpp:1796-1811`) — read, not run.
