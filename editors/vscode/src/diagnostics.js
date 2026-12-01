'use strict';

// Turns the compiler's stderr into VS Code diagnostics.
//
// The compiler prints one header per problem and then a three-line snippet:
//
//   bad.oskl:3:7: error: cannot assign 'string' to 'int' in 'x'
//     |
//   3 |   x = "no";
//     |       ^
//
// Only the header carries a position, so the snippet lines are ignored. The
// file name is greedy up to the last `:<line>:<col>:` triple because a Windows
// path holds a colon of its own (`C:\src\a.oskl:3:7: ...`).
//
// The compiler counts its column in **UTF-8 bytes**, but a VS Code `Range`
// counts UTF-16 code units. They agree only while the line is ASCII: `aññ`
// before the error moves the byte column two ahead of the character the author
// sees, and an emoji moves it two the other way (4 bytes, 2 units). The header's
// column is therefore converted against the document text, which the caller
// already has.
//
// This module deliberately does not import `vscode`: it is pure text in, plain
// objects out, so `node --test` can exercise it without a running editor.

const HEADER = /^(.*):(\d+):(\d+): (error|warning|runtime error): (.*)$/;

// A diagnostic that points past the end of the document would be dropped by the
// editor, so the position is clamped to a line that exists. That happens with a
// real compiler behaviour: an error inside an imported module is reported under
// the *root* file's name with the module's line and column (see
// `Compiler::ImportLoader`), so the position can name a line the open document
// does not have.
//
// The clamp only catches the case where the module's line is past the root's
// last one. When the module's line number also exists in the root — the usual
// case, both files being short — the squiggle lands on an unrelated line and
// nothing here can tell: a *compile* error inside a module carries no marker in
// the output, so `root.oskl:5:16` is indistinguishable from a real root error on
// line 5. A *parse* error is marked ("in module 'x': ..."), but the marker is in
// the message, not in the position. Fixing this properly needs the compiler to
// emit the module's file name in the header, which is out of scope here.
function clamp(position, lengths) {
  const line = Math.min(Math.max(position.line, 1), Math.max(lengths.length, 1));
  // The column is clamped against the line that survived the clamp above, not
  // against the line the compiler named.
  const column = Math.min(Math.max(position.column, 1), (lengths[line - 1] || 0) + 1);
  return { line, column };
}

function linesOf(source) {
  return source.split('\n');
}

function lineLengthsOf(lines) {
  return lines.map((text) => (text.endsWith('\r') ? text.length - 1 : text.length));
}

function utf8Length(codePoint) {
  if (codePoint < 0x80) return 1;
  if (codePoint < 0x800) return 2;
  if (codePoint < 0x10000) return 3;
  return 4;
}

// 1-based UTF-8 byte column -> 1-based UTF-16 column on that line. A byte that
// lands inside a multi-byte character snaps back to the character's first unit,
// so the squiggle covers the character rather than splitting a surrogate pair.
function byteColumnToUtf16(lineText, byteColumn) {
  const target = byteColumn - 1;
  let bytes = 0;
  let units = 0;
  while (units < lineText.length) {
    const codePoint = lineText.codePointAt(units);
    const width = utf8Length(codePoint);
    if (bytes + width > target) break;
    bytes += width;
    units += codePoint > 0xffff ? 2 : 1;
  }
  return units + 1;
}

// `parseDiagnostics` returns `{ line, column, severity, message }` with both
// positions 1-based, which is what the compiler reports and what VS Code's
// `Range` does not use — the caller subtracts one.
function parseDiagnostics(output, source) {
  const lines = linesOf(source);
  const lengths = lineLengthsOf(lines);
  const found = [];
  for (const raw of String(output).split(/\r?\n/)) {
    const match = HEADER.exec(raw);
    if (!match) continue;
    const [, , lineText, columnText, kind, message] = match;
    const line = Number(lineText);
    const text = lines[line - 1];
    // A line the document does not have (an error inside an imported module)
    // cannot be converted, so `clamp` brings it into range instead.
    const column =
      text === undefined
        ? Number(columnText)
        : byteColumnToUtf16(
            text.endsWith('\r') ? text.slice(0, -1) : text,
            Number(columnText)
          );
    const position = clamp({ line, column }, lengths);
    found.push({
      line: position.line,
      column: position.column,
      severity: kind === 'error' || kind === 'runtime error' ? 'error' : 'warning',
      message: message.trim(),
    });
  }
  return found;
}

// The compiler exits 65 for a compile error and 0 otherwise, warnings included.
// A non-zero exit with nothing parsed means the binary itself refused the
// invocation (a stale `oskelc -c`, a bad flag), and the user has to see why
// instead of a silent "no problems".
function messageForFailure(output, exitCode) {
  const text = String(output).trim();
  if (!text) return `oskel exited with code ${exitCode} and printed nothing.`;
  return text.split(/\r?\n/)[0].trim();
}

module.exports = { parseDiagnostics, messageForFailure, clamp, byteColumnToUtf16, HEADER };
