#!/usr/bin/env python3
"""Bounded queries over Ghidra Vita export files in $HOME/GE2RB_USA/decompiled.

Large pseudocode exports must never be printed whole.  Every query here has a
hard output budget (lines and characters) and reports when it truncated.
"""
import argparse
import re
import sys
from pathlib import Path

WORKSPACE = Path.home() / "GE2RB_USA" / "decompiled"
HEADER = re.compile(r"^// ([0-9A-Fa-f]{5,16}) (.*)$")


def resolve(module):
    stem = module
    for suffix in (".self.elf", ".bin.elf", ".elf"):
        if stem.endswith(suffix):
            stem = stem[: -len(suffix)]
    if stem == "eboot":
        stem = "eboot.bin"
    for candidate in (module, stem, stem + ".elf", stem + ".bin.elf"):
        path = WORKSPACE / f"{candidate}.c"
        if path.exists():
            return candidate
    matches = sorted(p.name[:-2] for p in WORKSPACE.glob("*.c") if stem in p.name)
    if len(matches) == 1:
        return matches[0]
    raise SystemExit(f"module {module!r} not found; available: " +
                     ", ".join(sorted(p.name[:-2] for p in WORKSPACE.glob("*.c"))))


def read_tsv(path, limit):
    rows = []
    if not path.exists():
        return rows
    with path.open(errors="replace") as stream:
        head = stream.readline().rstrip("\n").split("\t")
        for line in stream:
            rows.append(dict(zip(head, line.rstrip("\n").split("\t"))))
            if len(rows) >= limit:
                break
    return rows


def functions_report(module, pattern, max_rows):
    rows = read_tsv(WORKSPACE / f"{module}.functions.tsv", 10**9)
    regex = re.compile(pattern, re.I) if pattern else None
    shown = 0
    for row in rows:
        if regex and not regex.search(row.get("name", "")) and not regex.search(row.get("address", "")):
            continue
        print("\t".join(row.get(k, "") for k in
                        ("address", "name", "body_bytes", "status", "error")))
        shown += 1
        if shown >= max_rows:
            print(f"... truncated at {max_rows} function rows")
            break
    if not shown:
        print("no matching functions")


def strings_report(module, pattern, max_rows):
    regex = re.compile(pattern, re.I)
    seen = 0
    path = WORKSPACE / f"{module}.strings.tsv"
    with path.open(errors="replace") as stream:
        stream.readline()
        for line in stream:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 2:
                continue
            if regex.search(parts[1]):
                print(parts[0], parts[1][:200], "refs=" + parts[2][:160])
                seen += 1
                if seen >= max_rows:
                    print(f"... truncated at {max_rows} strings")
                    break
    if not seen:
        print("no matching strings")


def code_functions(module):
    """Yield (address, name, lines) for each function block without loading file."""
    path = WORKSPACE / f"{module}.c"
    header = None
    body = []
    with path.open(errors="replace") as stream:
        for line in stream:
            match = HEADER.match(line)
            if match and (match.group(2) == "" or not line.startswith("// DECOMPILATION")):
                # Header lines are emitted as '// <addr> <name>' before each function.
                if header is not None:
                    yield header, body
                header = (match.group(1), match.group(2).strip())
                body = []
            else:
                if header is not None:
                    body.append(line.rstrip("\n"))
        if header is not None:
            yield header, body


def show_function(module, target, max_lines):
    address = re.compile(r"^[0-9A-Fa-f]+$")
    want_addr = target.lower() if address.match(target) else None
    name_re = re.compile(target, re.I)
    matches = []
    for (addr, name), body in code_functions(module):
        if (want_addr and addr.lower() == want_addr) or (not want_addr and name_re.search(name)):
            matches.append(((addr, name), body))
    if not matches:
        print("no matching function; search names with --functions REGEX")
        return
    if len(matches) > 1:
        print(f"{len(matches)} matches; showing first {min(len(matches), 8)}")
    for (addr, name), body in matches[:8]:
        print(f"\n// {addr} {name}")
        for line in body[:max_lines]:
            print(line[:240])
        if len(body) > max_lines:
            print(f"... truncated ({len(body) - max_lines} more lines; raise --lines)")
        if len(matches) > 1:
            print("---")


def search_code(module, pattern, max_hits, context):
    regex = re.compile(pattern, re.I)
    hits = 0
    for (addr, name), body in code_functions(module):
        positions = [i for i, line in enumerate(body) if regex.search(line)]
        if not positions:
            continue
        relevant = set()
        for pos in positions:
            relevant.update(range(max(0, pos - context), min(len(body), pos + context + 1)))
        lines = sorted(relevant)
        # Avoid printing the same region repeatedly within a huge function.
        groups, current = [], []
        for index in lines:
            if current and index > current[-1] + context + 1:
                groups.append(current)
                current = []
            current.append(index)
        if current:
            groups.append(current)
        for group in groups[:1]:
            print(f"\n// {addr} {name}")
            for index in range(group[0], min(len(body), group[0] + max_hits + 2 * context)):
                print(f"{index:5d}: {body[index][:240]}")
                hits += 1
                if hits >= max_hits:
                    print(f"... truncated at {max_hits} lines")
                    return
        if len(groups) > 1:
            print(f"({len(groups) - 1} more matching regions in this function)")
    if not hits:
        print("no matches")


def text_report(module, suffix, max_lines):
    path = WORKSPACE / f"{module}.{suffix}"
    if not path.exists():
        print(f"missing {path}")
        return
    with path.open(errors="replace") as stream:
        for index, line in enumerate(stream):
            if index >= max_lines:
                print(f"... truncated at {max_lines} lines")
                break
            sys.stdout.write(line[:240].rstrip("\n") + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("module", help="module stem, e.g. eboot | god | missionorder")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--report", action="store_true", help="analysis.txt")
    group.add_argument("--functions", nargs="?", const="", metavar="REGEX",
                       help="list matching functions.tsv rows")
    group.add_argument("--function", metavar="ADDR_OR_NAME_REGEX",
                       help="print one function by address or matching name")
    group.add_argument("--search", metavar="REGEX", help="search pseudocode C bounded")
    group.add_argument("--strings", metavar="REGEX", help="search strings.tsv")
    group.add_argument("--nids", metavar="REGEX", help="search nids.tsv (empty = all)")
    parser.add_argument("--lines", type=int, default=160, help="max output lines")
    parser.add_argument("--rows", type=int, default=80, help="max table rows")
    parser.add_argument("--context", type=int, default=2, help="code search context lines")
    args = parser.parse_args()
    module = resolve(args.module)
    if args.report:
        path = WORKSPACE / f"{module}.analysis.txt"
        print(path.read_text(errors="replace")[:8000] if path.exists() else f"missing {path}")
    elif args.functions is not None:
        functions_report(module, args.functions, args.rows)
    elif args.function:
        show_function(module, args.function, args.lines)
    elif args.search:
        search_code(module, args.search, args.lines, args.context)
    elif args.strings:
        strings_report(module, args.strings, args.rows)
    elif args.nids is not None:
        path = WORKSPACE / f"{module}.nids.tsv"
        regex = re.compile(args.nids, re.I) if args.nids else None
        shown = 0
        with path.open(errors="replace") as stream:
            for line in stream:
                if regex is None or regex.search(line):
                    print(line.rstrip("\n")[:260])
                    shown += 1
                    if shown >= args.rows:
                        print(f"... truncated at {args.rows} rows")
                        break


if __name__ == "__main__":
    main()
