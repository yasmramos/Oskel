#!/usr/bin/env python3
"""A small FileCheck for the Oskel front end.

A case is an `.oskl` file whose comments carry the directives:

    // RUN: %oskel -c %s
    // EXIT: 65
    // CHECK: expected an expression, found ';'
    // CHECK-NEXT:   |
    // CHECK-NEXT: 1 | let x = ;

`%oskel`, `%oskelc`, `%s` (the case path) and `%t` (a temporary path) are
substituted into the command. The command's standard output and standard error
are merged, because a diagnostic goes to stderr while `--list-tests` goes to
stdout.

Directives:

    CHECK:        the pattern appears at or after the previous match
    CHECK-NEXT:   the pattern appears on the line after the previous match
    CHECK-SAME:   the pattern appears on the same line as the previous match
    CHECK-NOT:    the pattern does not appear before the next CHECK
    CHECK-LABEL:  like CHECK, and starts a new region

A pattern is literal text; `{{regex}}` embeds a regular expression, so a value
that changes (a path, a count) can still be pinned.

Exit status: 0 when every directive matched, 1 otherwise. The script is used by
CTest (`filecheck.<case>`) and can be run by hand:

    python3 tests/filecheck/filecheck.py --oskel build/oskel tests/filecheck/*.oskl
"""

import argparse
import os
import re
import shlex
import subprocess
import sys
import tempfile


class Directive:
    def __init__(self, kind, pattern, line):
        self.kind = kind
        self.pattern = pattern
        self.line = line
        self.regex = compile_pattern(pattern)


def compile_pattern(pattern):
    """Turn a FileCheck pattern into a regex: literal text plus `{{regex}}`."""
    parts = []
    pos = 0
    while True:
        start = pattern.find("{{", pos)
        if start < 0:
            parts.append(re.escape(pattern[pos:]))
            break
        end = pattern.find("}}", start + 2)
        if end < 0:
            parts.append(re.escape(pattern[pos:]))
            break
        parts.append(re.escape(pattern[pos:start]))
        parts.append("(?:" + pattern[start + 2:end] + ")")
        pos = end + 2
    return re.compile("".join(parts))


def parse_case(path):
    run = None
    expected_exit = 0
    directives = []
    with open(path, "r", encoding="utf-8") as handle:
        for number, line in enumerate(handle, start=1):
            match = re.match(r"\s*//\s*(RUN|EXIT|CHECK(?:-NEXT|-NOT|-SAME|-LABEL)?)\s*:\s?(.*?)\s*$", line)
            if not match:
                continue
            kind, value = match.group(1), match.group(2)
            if kind == "RUN":
                run = value
            elif kind == "EXIT":
                expected_exit = int(value)
            else:
                directives.append(Directive(kind, value, number))
    if run is None:
        raise SystemExit(f"{path}: no RUN directive")
    return run, expected_exit, directives


def shell_word(value):
    """Quote one shell word for the host the tests run on."""
    if os.name == "nt":
        return subprocess.list2cmdline([value])
    return shlex.quote(value)


def run_command(run, path, oskel, oskelc, temp_path):
    command = run
    for token, value in (("%oskelc", oskelc), ("%oskel", oskel), ("%s", path), ("%t", temp_path)):
        command = command.replace(token, shell_word(value))
    if os.name == "nt":
        # `cmd.exe /c` strips the first and last quote of its command, so a
        # command that starts with a quoted path needs the extra pair.
        command = '"' + command + '"'
    completed = subprocess.run(command, shell=True, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True)
    return completed.returncode, completed.stdout


def fail(path, directive, output, reason):
    sys.stderr.write(f"{path}:{directive.line}: error: {reason}: {directive.kind}: {directive.pattern}\n")
    tail = output[-2000:]
    if tail:
        sys.stderr.write("--- command output (tail) ---\n")
        sys.stderr.write(tail)
        if not tail.endswith("\n"):
            sys.stderr.write("\n")
    return 1


def check(path, output, directives):
    position = 0
    pending_not = []  # (directive, start) awaiting the next match
    for directive in directives:
        kind = directive.kind
        if kind == "CHECK-NOT":
            pending_not.append((directive, position))
            continue
        if kind == "CHECK-NEXT":
            line_end = output.find("\n", position)
            start = len(output) if line_end < 0 else line_end + 1
            end = output.find("\n", start)
            end = len(output) if end < 0 else end
            match = directive.regex.search(output, start, end)
        elif kind == "CHECK-SAME":
            line_start = output.rfind("\n", 0, position) + 1
            line_end = output.find("\n", position)
            line_end = len(output) if line_end < 0 else line_end
            match = directive.regex.search(output, line_start, line_end)
        else:  # CHECK and CHECK-LABEL
            match = directive.regex.search(output, position)

        if match is None:
            return fail(path, directive, output, "pattern not found")
        for negative, not_start in pending_not:
            if negative.regex.search(output, not_start, match.start()):
                return fail(path, negative, output, "forbidden pattern matched")
        pending_not = []
        position = match.end()

    for negative, not_start in pending_not:
        if negative.regex.search(output, not_start):
            return fail(path, negative, output, "forbidden pattern matched")
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description="Run FileCheck-style front-end cases.")
    parser.add_argument("--oskel", required=True, help="path to the oskel executable")
    parser.add_argument("--oskelc", required=True, help="path to the oskelc executable")
    parser.add_argument("cases", nargs="+", help=".oskl cases with RUN/CHECK directives")
    args = parser.parse_args(argv)

    failures = 0
    for case in args.cases:
        path = os.path.abspath(case)
        run, expected_exit, directives = parse_case(path)
        with tempfile.TemporaryDirectory() as temp_dir:
            temp_path = os.path.join(temp_dir, "out")
            code, output = run_command(run, path, os.path.abspath(args.oskel),
                                       os.path.abspath(args.oskelc), temp_path)
        if code != expected_exit:
            failures += fail(path, Directive("EXIT", str(expected_exit), 1), output,
                             f"exit {code}, expected {expected_exit}")
            continue
        if check(path, output, directives) != 0:
            failures += 1
        else:
            print(f"PASS: {os.path.basename(path)}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
