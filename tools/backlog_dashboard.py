#!/usr/bin/env python3
"""Render the priority dashboard at the top of ``docs/BACKLOG.md``.

The dashboard is generated, never edited by hand: it is the count of active
items per priority and per area, so a contributor can see where the work is
before reading 1,400 lines. ``tests/check_backlog_dashboard.cmake`` runs
``--check`` on every platform and fails when the block is stale.

Usage::

    python3 tools/backlog_dashboard.py            # print the block
    python3 tools/backlog_dashboard.py --write    # rewrite docs/BACKLOG.md
    python3 tools/backlog_dashboard.py --check    # exit 1 when stale

The priority columns count the active list in ``docs/BACKLOG.md``; the ``Done``
column counts what ``docs/BACKLOG_CLOSED.md`` records for the same area, so the
table still says how much of each area is finished. A numbered item without a
``[P0]``..``[P3]`` tag is an error: the backlog header promises every active item
carries one.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BACKLOG = ROOT / "docs" / "BACKLOG.md"
CLOSED = ROOT / "docs" / "BACKLOG_CLOSED.md"
START = "<!-- backlog-dashboard:start -->"
END = "<!-- backlog-dashboard:end -->"
PRIORITIES = ("P0", "P1", "P2", "P3")
CLOSED_HEADING = "## Closed items"
CLOSED_SECTION_RE = re.compile(r"^### (\d+)\. (.+)$")
CLOSED_WRITEUP_RE = re.compile(r"^\d+\.\s+\*\*\[P[0-3]\]")
CLOSED_INDEX_RE = re.compile(r"^- #\d+ ")

SECTION_RE = re.compile(r"^## (\d+)\. (.+)$")
ITEM_RE = re.compile(r"^(\d+)\.\s")
TAG_RE = re.compile(r"\[(P[0-3])\]")


class BacklogError(Exception):
    pass


def parse(text: str) -> list[dict]:
    active = text.split("\n" + CLOSED_HEADING, 1)[0]
    sections: list[dict] = []
    current: dict | None = None
    untagged: list[str] = []
    for line in active.splitlines():
        heading = SECTION_RE.match(line)
        if heading:
            current = {
                "number": int(heading.group(1)),
                "title": heading.group(2),
                "counts": {priority: 0 for priority in PRIORITIES},
                "done": 0,
            }
            sections.append(current)
            continue
        if current is None:
            continue
        item = ITEM_RE.match(line)
        if not item:
            continue
        tag = TAG_RE.search(line)
        if not tag:
            untagged.append(f"§{current['number']} #{item.group(1)}: {line.strip()}")
            continue
        current["counts"][tag.group(1)] += 1
    if untagged:
        raise BacklogError("active items without a [P0]..[P3] tag:\n  " + "\n  ".join(untagged))
    return sections


def parse_closed(text: str) -> dict[int, dict]:
    """Closed items per area, from the write-ups and the one-line index.

    An area whose every item is closed has no heading left in the active file,
    so its title comes from here and the table keeps showing what it finished.
    """
    closed: dict[int, dict] = {}
    current: int | None = None
    for line in text.splitlines():
        heading = CLOSED_SECTION_RE.match(line)
        if heading:
            current = int(heading.group(1))
            closed.setdefault(current, {"title": heading.group(2), "count": 0})
            continue
        if line.startswith("## "):
            current = None
            continue
        if current is None:
            continue
        if CLOSED_WRITEUP_RE.match(line) or CLOSED_INDEX_RE.match(line):
            closed[current]["count"] += 1
    return closed


def render(sections: list[dict], closed: dict[int, dict] | None = None) -> str:
    rows = ["| # | Area | P0 | P1 | P2 | P3 | Done | Open |",
            "| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |"]
    totals = {priority: 0 for priority in PRIORITIES}
    total_done = 0
    closed = closed or {}
    table: dict[int, tuple] = {}
    for section in sections:
        total = sum(section["counts"].values())
        done = closed.get(section["number"], {}).get("count", 0)
        if total == 0 and done == 0:
            continue
        table[section["number"]] = (section["title"], section["counts"], done, total)
        for priority in PRIORITIES:
            totals[priority] += section["counts"][priority]
        total_done += done
    for number, area in closed.items():
        if number in table:
            continue
        table[number] = (area["title"], {priority: 0 for priority in PRIORITIES}, area["count"], 0)
        total_done += area["count"]
    for number in sorted(table):
        title, counts, done, total = table[number]
        rows.append(
            f"| {number} | {title} | "
            + " | ".join(str(counts[priority]) for priority in PRIORITIES)
            + f" | {done} | {total} |"
        )
    total_open = sum(totals.values())
    rows.append(
        "| | **Total** | "
        + " | ".join(f"**{totals[priority]}**" for priority in PRIORITIES)
        + f" | **{total_done}** | **{total_open}** |"
    )
    return "\n".join([
        START,
        "<!-- Generated by tools/backlog_dashboard.py; tests/check_backlog_dashboard.cmake fails when stale. -->",
        "",
        *rows,
        "",
        END,
    ])


def locate(text: str) -> tuple[int, int] | None:
    start = text.find(START)
    if start < 0:
        return None
    end = text.find(END, start)
    if end < 0:
        raise BacklogError(f"{BACKLOG} has {START} without {END}")
    return start, end + len(END)


def main(argv: list[str]) -> int:
    mode = argv[1] if len(argv) > 1 else "--print"
    if mode not in ("--print", "--write", "--check"):
        print(__doc__, file=sys.stderr)
        return 2
    text = BACKLOG.read_text(encoding="utf-8")
    closed_text = CLOSED.read_text(encoding="utf-8") if CLOSED.exists() else ""
    try:
        block = render(parse(text), parse_closed(closed_text))
    except BacklogError as error:
        print(f"backlog_dashboard: {error}", file=sys.stderr)
        return 1

    if mode == "--print":
        print(block)
        return 0

    span = locate(text)
    if mode == "--check":
        if span is None:
            print(f"backlog_dashboard: {BACKLOG} has no dashboard block; run "
                  "python3 tools/backlog_dashboard.py --write", file=sys.stderr)
            return 1
        current = text[span[0]:span[1]]
        if current != block:
            print("backlog_dashboard: the dashboard is stale; run "
                  "python3 tools/backlog_dashboard.py --write", file=sys.stderr)
            return 1
        return 0

    if span is None:
        heading = re.search(r"^## \d+\.", text, re.MULTILINE)
        if heading is None:
            raise BacklogError("no numbered section heading to insert before")
        text = text[:heading.start()] + block + "\n\n" + text[heading.start():]
    else:
        text = text[:span[0]] + block + text[span[1]:]
    BACKLOG.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
