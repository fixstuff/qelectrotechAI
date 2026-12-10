#!/usr/bin/env python3
"""terminology_pass.py — replace QElectroTech's French-derived vocabulary in
user-facing strings with US electrical-drafting terms.

    folio → sheet · element → symbol · conductor → wire · collection → library
    unity → unit · nomenclature → bill of materials · folio report → sheet reference

What it touches, and nothing else:
  * C++: the text inside tr("…"), QObject::tr("…"), translate("ctx", "…"),
    QT_TR_NOOP("…") and QT_TRANSLATE_NOOP("ctx", "…") literals.
  * Qt Designer .ui: the text of <string>…</string> (not notr="true").
  * The AI channel (sources/ai/aicommands.cpp, mcpserver.cpp): every string
    literal — tool names, JSON keys and descriptions are all vocabulary the AI
    reads — except SQL and URLs.
  * Title block templates: the English label "Folio" → "Sheet".

Word boundaries treat "_" as a separator, so add_folio → add_sheet and
element_count → symbol_count, while %folio (a title block variable) and
identifiers such as element_nomenclature_view are protected explicitly.
Case is preserved by shape: folio/Folio/FOLIO → sheet/Sheet/SHEET.

Dry run by default: prints a unified diff and the list of distinct
replacements. --apply writes the files. Review the diff; then build, run the
tests, and check every `currentText() == tr(…)` guard still has a matching
populate-side literal (both sides are tr() literals, so they move together).
"""
import argparse
import difflib
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# Ordered: phrases first, then words. Lower-case forms; case is restored.
RULES = [
    ("collections of elements", "symbol libraries"),
    ("collection of elements", "symbol library"),
    ("elements collections", "symbol libraries"),
    ("elements collection", "symbol library"),
    ("element collections", "symbol libraries"),
    ("element collection", "symbol library"),
    ("folio reports", "sheet references"),
    ("folio report", "sheet reference"),
    ("folio-reports", "sheet-references"),
    ("folio-report", "sheet-reference"),
    ("nomenclatures", "bills of materials"),
    ("nomenclature", "bill of materials"),
    ("folios", "sheets"),
    ("folio", "sheet"),
    ("elements", "symbols"),
    ("element", "symbol"),
    ("conductors", "wires"),
    ("conductor", "wire"),
    ("collections", "libraries"),
    ("collection", "library"),
    ("unities", "units"),
    ("unity", "unit"),
]

# In the AI channel "nomenclature" is an API value (add_table kind), so it
# becomes the short token "bom" there, with the old value kept as an alias
# in the code. Everywhere else it is prose.
RULES_AI = [("nomenclature", "bom") if src == "nomenclature" else (src, dst)
            for src, dst in RULES if src != "nomenclatures"]

# A literal group containing any of these is left alone: SQL (column names
# are schema), view names, #include paths, command-line flags in help text.
PROTECTED = re.compile(r'SELECT |FROM |_view\b|\.h"\s*$|^"\.\./|--[a-z]')

BOUNDARY_BEFORE = r"(?<![A-Za-z0-9%])"
BOUNDARY_AFTER = r"(?![A-Za-z0-9])"


def compile_rules(rules):
    return [(re.compile(BOUNDARY_BEFORE + re.escape(src) + BOUNDARY_AFTER, re.IGNORECASE), dst)
            for src, dst in rules]


COMPILED = compile_rules(RULES)
COMPILED_AI = compile_rules(RULES_AI)

# "an element" → "an symbol" needs its article fixed; "n°" is French for
# number and prints as "No." in US drawings.
ARTICLE = re.compile(r"\b([Aa])n (symbol|sheet|wire|librar|unit)")
NUMERO = re.compile(BOUNDARY_BEFORE + r"([nN])°" + BOUNDARY_AFTER)


def restore_case(matched: str, replacement: str) -> str:
    if matched.isupper() and len(matched) > 1:
        return replacement.upper()
    if matched[0].isupper():
        return replacement[0].upper() + replacement[1:]
    return replacement


def convert_text(text: str, rules=None) -> str:
    for pattern, replacement in (rules or COMPILED):
        text = pattern.sub(lambda m: restore_case(m.group(0), replacement), text)
    text = ARTICLE.sub(r"\1 \2", text)
    text = NUMERO.sub(lambda m: m.group(1) + "o.", text)
    return text


# --- C++ ------------------------------------------------------------------
STRING_LITERAL = r'"(?:[^"\\]|\\.)*"'
LITERAL_GROUP = rf'{STRING_LITERAL}(?:\s*{STRING_LITERAL})*'   # adjacent literals
TR_CALL = re.compile(
    rf'(\btr\(\s*|\bQT_TR_NOOP\(\s*|\btranslate\(\s*{STRING_LITERAL}\s*,\s*|\bQT_TRANSLATE_NOOP\(\s*{STRING_LITERAL}\s*,\s*)({LITERAL_GROUP})')
ANY_LITERAL = re.compile(STRING_LITERAL)


def convert_literal_group(group: str, rules=None) -> str:
        # Adjacent literals form one string at run time (a SQL query split
        # over lines), so protection is decided on the whole group.
    if PROTECTED.search(group):
        return group
    return ANY_LITERAL.sub(lambda m: '"' + convert_text(m.group(0)[1:-1], rules) + '"', group)


def convert_cpp_tr(source: str) -> str:
    return TR_CALL.sub(lambda m: m.group(1) + convert_literal_group(m.group(2)), source)


LITERAL_GROUP_RE = re.compile(LITERAL_GROUP)


def convert_cpp_all_literals(source: str) -> str:
    return LITERAL_GROUP_RE.sub(lambda m: convert_literal_group(m.group(0), COMPILED_AI), source)


# --- Qt Designer ----------------------------------------------------------
# Not notr="true", not self-closing (<string/> would otherwise swallow the
# XML up to the next </string>), and text never contains a raw "<".
UI_STRING = re.compile(r'(<string(?![^>]*notr="true")(?![^>]*/>)[^>]*>)([^<]*)(</string>)')


def convert_ui(source: str) -> str:
    return UI_STRING.sub(lambda m: m.group(1) + convert_text(m.group(2)) + m.group(3), source)


# --- Title blocks ---------------------------------------------------------
TB_LABEL = re.compile(r'(<translation lang="en">)Folio(</translation>)')


def convert_titleblock(source: str) -> str:
    return TB_LABEL.sub(r'\1Sheet\2', source)


# --- targets --------------------------------------------------------------
AI_FILES = {ROOT / "sources/ai/aicommands.cpp", ROOT / "sources/ai/mcpserver.cpp"}


def targets():
    for path in sorted((ROOT / "sources").rglob("*")):
        if path.suffix in (".cpp", ".h") and path.is_file():
            yield path, (convert_cpp_all_literals if path in AI_FILES else convert_cpp_tr)
        elif path.suffix == ".ui":
            yield path, convert_ui
    for path in sorted((ROOT / "titleblocks").glob("*.titleblock")):
        yield path, convert_titleblock


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--apply", action="store_true", help="write the changes")
    parser.add_argument("--diff", type=Path, help="write the unified diff here")
    args = parser.parse_args()

    diff_lines = []
    replacements = {}
    changed_files = 0
    for path, convert in targets():
        original = path.read_text(encoding="utf-8")
        converted = convert(original)
        if converted == original:
            continue
        changed_files += 1
        rel = str(path.relative_to(ROOT))
        diff_lines.extend(difflib.unified_diff(
            original.splitlines(keepends=True), converted.splitlines(keepends=True),
            fromfile=f"a/{rel}", tofile=f"b/{rel}"))
            # distinct before→after pairs, for a review shorter than the diff
        for old, new in zip(original.splitlines(), converted.splitlines()):
            if old != new:
                replacements.setdefault((old.strip(), new.strip()), []).append(rel)
        if args.apply:
            path.write_text(converted, encoding="utf-8")

    if args.diff:
        args.diff.write_text("".join(diff_lines), encoding="utf-8")
    else:
        sys.stdout.writelines(diff_lines)

    print(f"\n{changed_files} file(s) changed, {len(replacements)} distinct line replacements"
          + (" — APPLIED" if args.apply else " — dry run"), file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
