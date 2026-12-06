#!/usr/bin/env python3
"""Checks the language reference's section numbers against themselves.

Four ways the numbering has gone wrong, each of which shipped at least once:

  * a number used by two headings, so `§12.32` named both Regular expressions
    and Statistics;
  * a `### N.M` section sitting after a different `## N.` chapter, which put
    TOML, statistics, randomness and INI inside the error chapter;
  * a `§N.M` reference to a heading that does not exist (`§4.5`, a hole in
    chapter 4's numbering that no section ever filled);
  * a table-of-contents anchor that does not match the heading it links to, so
    the entry scrolls nowhere (`4.10 ... (partial)`);
  * a heading that no table-of-contents entry points at, so the section is
    reachable only by scrolling (the TOC listed 13 of the 115 sections).

A reference to another document (`BACKLOG §6`, `DEVELOPMENT.md` §8) is skipped:
it is checked against that file, not this one. A reference to *this* document
written elsewhere ("`docs/language.md` §4.6") is checked, because renumbering
here would otherwise leave it pointing at whatever now carries that number.

Usage: python3 tests/docs_sections.py <repository root>
"""

import glob
import os
import re
import sys

HEADING = re.compile(r"^(#{2,4})\s+(\d+(?:\.\d+)*)\.?\s+\S")
REF = re.compile(r"§(\d+(?:\.\d+)*)")
TOC_CHAPTER = re.compile(r"^(\d+)\.\s+\[(.+?)\]\(#([^)]+)\)")
TOC_SECTION = re.compile(r"^\s*-\s+\[(\d+(?:\.\d+)*)\s+(.+?)\]\(#([^)]+)\)")
OTHER_DOCUMENT = re.compile(r"(BACKLOG|DEVELOPMENT\.md)`?\s*$")


def slug(heading):
    """GitHub's heading anchor: lowercase, no punctuation, spaces as hyphens."""
    text = heading.replace("`", "").strip().lower()
    text = re.sub(r"[^\w\- ]", "", text)
    return re.sub(r"\s+", "-", text.strip())


def table_of_contents(lines):
    """The line range of the `## Table of contents` block, anchors only."""
    start = next(i for i, line in enumerate(lines) if line.startswith("## Table of contents"))
    end = start + 1
    while end < len(lines) and not lines[end].startswith("## ") and lines[end].strip() != "---":
        end += 1
    return range(start, end)


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else "."
    with open(f"{root}/docs/language.md", encoding="utf-8") as handle:
        lines = handle.read().split("\n")

    problems = []
    headings = {}
    chapter = None
    for index, line in enumerate(lines, 1):
        match = HEADING.match(line)
        if not match:
            continue
        level, number = len(match.group(1)), match.group(2)
        if number in headings:
            problems.append(f"line {index}: §{number} is also the heading on line {headings[number][0]}")
        headings[number] = (index, line.lstrip("#").strip())
        if level == 2:
            chapter = number
        elif chapter is not None and number.split(".")[0] != chapter:
            problems.append(f"line {index}: §{number} sits under chapter {chapter}")

    references = 0
    for index, line in enumerate(lines, 1):
        for match in REF.finditer(line):
            if OTHER_DOCUMENT.search(line[max(0, match.start() - 24):match.start()]):
                continue
            references += 1
            if match.group(1) not in headings:
                problems.append(f"line {index}: §{match.group(1)} is not a heading in this file")

    anchors = 0
    listed = set()
    for index in table_of_contents(lines):
        line = lines[index]
        match = TOC_CHAPTER.match(line) or TOC_SECTION.match(line)
        if not match:
            continue
        number, anchor = match.group(1), match.group(3)
        anchors += 1
        listed.add(number)
        if number not in headings:
            problems.append(f"line {index + 1}: the table of contents lists §{number}, which has no heading")
            continue
        expected = slug(headings[number][1])
        if anchor != expected:
            problems.append(f"line {index + 1}: the anchor #{anchor} does not match §{number} (#{expected})")

    for number, (index, text) in headings.items():
        if number not in listed:
            problems.append(f"line {index}: §{number} ({text}) has no table-of-contents entry")

    elsewhere = 0
    for path in sorted(glob.glob(f"{root}/**/*.md", recursive=True)):
        if os.path.abspath(path) == os.path.abspath(f"{root}/docs/language.md"):
            continue
        with open(path, encoding="utf-8") as handle:
            for index, line in enumerate(handle.read().split("\n"), 1):
                for match in REF.finditer(line):
                    prefix = line[:match.start()]
                    # The nearest document name decides who owns the number: a
                    # line may name this file and BACKLOG.md, and `BACKLOG §6.22`
                    # is not a section of this one.
                    if prefix.rfind("language.md") <= max(prefix.rfind("BACKLOG"), prefix.rfind("DEVELOPMENT.md")):
                        continue
                    elsewhere += 1
                    if match.group(1) not in headings:
                        where = os.path.relpath(path, root)
                        problems.append(f"{where}:{index}: §{match.group(1)} is not a heading in docs/language.md")

    if problems:
        print("\n".join(problems))
        print(f"docs_sections: {len(problems)} problem(s)")
        return 1
    print(f"docs_sections: {len(headings)} headings, {references} references, {anchors} TOC anchors, "
          f"{elsewhere} references from other documents, all consistent")
    return 0


if __name__ == "__main__":
    sys.exit(main())
