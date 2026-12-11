# `oskel-lsp` — the Oskel language server

`oskel-lsp` speaks the Language Server Protocol over stdin/stdout. It is a
front-end executable like `oskelc` and `oskel-fmt`: it links no VM, no JIT and
no AOT backend, and it does not run a program.

```sh
oskel-lsp --stdio
```

The server is started by the editor, not by hand. `--stdio` is the default and
the only transport; `--version` prints the version.

## Implementation

The protocol layer is `tools/lsp/src/oskel_lsp/main.oskl`, written in Oskel. It
owns JSON-RPC framing, the document store, the capabilities, diagnostics,
formatting and the dispatch of completion, signature help, hover, definition and
rename. The lexer,
parser, checker, formatter and symbol index remain the C++ front end behind the
versioned C ABI in `include/oskel_frontend_c.h`; a query the server needs is an
ABI endpoint, never a second grammar. `oskel_frontend_read_stdin` reads an exact
byte count for the body because JSON-RPC bodies are not newline-terminated.

CMake builds the Oskel image as `oskel-lsp-oskl` on x86-64 and runs the same
session against it (`oskel.lsp_oskl`). On those platforms the installed
`oskel-lsp` **is** the Oskel image: the image and its private
`oskel-frontend` library are installed together, and the image carries an
rpath (`$ORIGIN` on Linux, `@loader_path` on macOS) so no
`LD_LIBRARY_PATH`/`DYLD_LIBRARY_PATH` is needed. `oskel.lsp_install` runs the
session from a staged install to prove that. The C++ server remains the
fallback on arm64, where the hosted backend has no x86-64 image to execute. The
migration plan is in [tooling-migration.md](tooling-migration.md).

## What it supports

| Capability | Behaviour |
| --- | --- |
| `initialize` / `shutdown` / `exit` | Standard lifecycle. `exit` after `shutdown` exits 0; before it exits 1. |
| `textDocument/didOpen`, `didChange`, `didSave`, `didClose` | Incremental sync (`change: 2`). A `contentChanges` entry without `range` replaces the document; one with `range` applies that UTF-16 range in order, so a burst of edits from the editor is applied exactly. |
| `textDocument/publishDiagnostics` | Parse errors, compile errors and compiler warnings, from the same `checkProgram` the `oskel --check` path uses. |
| `textDocument/formatting` | One full-document edit from the `oskel-fmt` core, or `[]` when the buffer is already canonical or does not lex. |
| `textDocument/completion` | Top-level declarations, locals and parameters in scope, members after `.`, keywords, builtins, annotations after `@`. |
| `textDocument/signatureHelp` | The signature of a function, constructor or method call whose argument list contains the cursor, with the active parameter from the top-level comma count. |
| `textDocument/hover` | A Markdown signature or type for the name under the cursor: functions, methods, fields, enum members, locals, parameters, types, keywords and builtins. An imported name shows the declaration's signature from its module. |
| `textDocument/definition` | The declaration of a top-level name, local, parameter, member or struct-literal field, including an imported export in another file. |
| `textDocument/documentHighlight` | Every occurrence of the symbol under the cursor in the open document, classified as a read, a write or neutral text. Uses the same resolver and conservative refusals as references. |
| `textDocument/foldingRange` | Foldable regions: every multi-line brace block and each run of consecutive `import` statements. Lines are zero-based; a brace fold keeps the closing brace visible. |
| `textDocument/documentSymbol` | The document outline: every top-level declaration, private names included, with class, struct and enum members as children. Each node carries the LSP `SymbolKind` and both the declaration range and the name selection range. |
| `textDocument/references` | Every reference to a function, type, local, parameter, field, method or enum member, in the open document and, for an imported export, in its defining module. `context.includeDeclaration` controls whether the declaration is part of the answer. |
| `textDocument/prepareRename` / `textDocument/rename` | A rename of a function, type, local, parameter, field, method or enum member; an imported export is renamed in its defining module and in every reference in the open document. |
| `workspace/symbol` | Top-level declarations across every `.oskl` file under the workspace root, filtered by a case-insensitive substring. VCS metadata, build output and dependency directories are skipped; the result is capped at 200. |

## Document highlights

`textDocument/documentHighlight` returns the occurrences of the symbol under the
cursor in the open document, so an editor can shade them. It reuses the
references resolver, including its refusals: an unknown symbol, a shadowed
local or an unknown receiver type answers `null` instead of a partial list.
The declaration and every assignment (`=`, `+=`, `++`, ...) are `Write`;
other uses are `Read`. The cursor may sit on the declaration or on any use.

## Folding ranges

`textDocument/foldingRange` answers the regions an editor can collapse. A
multi-line brace block (a function body, a class, a struct, an enum, a control
flow block or a multi-line literal) folds from its opening line to the line
before the closing brace, so the closing brace stays visible. Consecutive
`import` statements fold as one `imports` region; a blank line ends the run.
The query uses the lexer rather than the parser, so a document with a syntax
error still folds its braces.

## Document symbols

`textDocument/documentSymbol` is the outline behind the editor's file tree. It
uses the same parsed program as completion, so it lists every top-level
declaration rather than only the public exports: functions, classes, structs,
enums, annotations, constants, variables and `extern` declarations. Private
names are part of the outline even though they are not exported. A class or
struct carries its fields and methods as children, and an enum carries its
members. The `range` spans the declaration (to the closing brace when the parser
knows it) while `selectionRange` is the declaration's name, so "go to symbol in
file" jumps to the name rather than to the line start.

## References

`textDocument/references` shares the resolver behind definition and rename, so
the same conservative rules apply: a shadowed local, an unknown receiver type
or a symbol that cannot be renamed answers `null` instead of a partial list.
For an imported export the answer spans the defining module and every qualified,
selective, alias or wildcard use in the open document. The import line itself is
a reference to the binding, so it is included. `context.includeDeclaration`
defaults to `true`; when it is `false`, the declaration location is removed from
the answer.

## Workspace symbols

`workspace/symbol` scans the workspace root for `.oskl` files, parses each with
the compiler's parser and returns its public top-level declarations. It does
not need the file to be imported by an open document, which is the gap the
import-graph index leaves: a function in a sibling package is findable before
any file references it. The query is a case-insensitive substring; an empty
query lists the first 200 symbols. The scan skips `.git`, `.oskel`,
`.openhands`, `node_modules`, `target`, `build`, `out` and `dist`.

## Workspace configuration

The project queries resolve imports from a workspace root and a package root.
Both can be set without restarting the server:

- `initialize` reads `rootUri` (or the deprecated `rootPath`) as the default
  module root and `initializationOptions` for overrides.
- `workspace/didChangeConfiguration` reads `settings` with the same shape.
- The accepted shape is `{"oskel": {"moduleRoot": "...", "packagesDir": "..."}}`
  or the two keys at the top level.
- `moduleRoot` overrides the document's directory and `$OSKEL_MODULE_ROOT`;
  `packagesDir` overrides `$OSKEL_PACKAGES`. An omitted or empty value clears
  that override and falls back to the environment/document directory.

One server owns one workspace, so the last configuration wins. The setting is
the ABI call `oskel_frontend_set_project_config`, which the C++ server reaches
through `lsp_project::setProjectConfig` and the Oskel image through the C ABI.

## Completion

Completion parses the buffer with the compiler's own `Parser`, so a name it
offers is a name the compiler sees. It answers four shapes:

- **General** (no trigger): the document's top-level functions, structs,
  classes, enums, annotations, globals and imports; the locals and parameters
  of the enclosing function; the lexer's keyword table (`keywords()` in
  `src/frontend/lexer.cpp`, so a new keyword cannot be missed); and a curated
  builtin list.
- **Member** (`obj.`): the fields and methods of a struct, class or enum, or
  the built-in methods of an `array`, `string`, `map` or `range`. The receiver
  is resolved from its `let`/`var` annotation, a parameter type, a global type
  or `self` inside a class body. A receiver of unknown type answers nothing
  rather than guessing. Compiler-private helpers (`$class$...`,
  `__oskel...`) never appear in the list.
- **Annotation** (`@`): `@MustUse`, `@Deprecated`, `@Test`, `@Public` and the
  module's own `@interface` declarations.
- **Typing**: a buffer that does not parse yet still answers the keyword and
  builtin lists, so completion works while an expression is half written.
  Member completion needs a parse, because the receiver's type comes from the
  syntax tree.

The list is a hint, not a type check: it is filtered by the identifier prefix
before the cursor, and the editor is free to re-rank it. The extension's client
(`editors/vscode/src/lsp-client.js`) registers a completion provider with `.`
and `@` triggers, and translates the LSP kinds (numbered from 1) to VS Code's
(numbered from 0).

## Hover, definition and rename

The three share one resolver, so the name under the cursor means the same thing
to all of them. It parses the buffer with the compiler's `Parser`, indexes the
top-level declarations and the locals and parameters of the enclosing function,
and resolves an identifier in this order:

- a member after `.` (or `?.`), from the receiver's type (`self` inside a class
  body is the enclosing class);
- a member declaration inside a struct, class, enum or `@interface` body;
- a field name in a struct literal (`Point { x: 1 }`), from the type before
  `{`; a map key is not a reference and answers nothing;
- a local or parameter in scope (the nearest declaration at or before the
  cursor);
- a top-level function, type, global or import;
- a bare enum member, when exactly one enum declares it;
- a builtin or a keyword.

**Hover** renders the resolved signature or type as Markdown in an `oskel`
code fence: `fn helper(value: int): int`, `field x: int`,
`local total: int`, `self: Counter`, `struct Point`, `keyword \`fn\`` or
`builtin \`print\``.

**Definition** returns the declaration's location. A builtin, a keyword, `self`
and a map key have no declaration and answer `null`.

The document store applies every `contentChanges` entry, not only the last one.
A range edit is converted from LSP's UTF-16 columns to a byte offset in the
UTF-8 buffer, so an emoji or an accent before the edit does not shift it. A
full-document change (no `range`) still replaces the whole buffer.

**Rename** returns a `WorkspaceEdit` with every occurrence that resolves to the
same declaration. A field rename follows `obj.x`, `self.x` and the field name in
a `Point { x: ... }` literal; a map key with the same spelling is left alone
because it is a literal key, not a reference. The rename is deliberately
conservative: it refuses a builtin, a keyword, a compiler-private name, `self`,
a local shadowed by another declaration in the same function, and a member
reached through a receiver whose type is unknown (including `any`). Those
refusals are errors rather than a partial edit, because a rename that misses a
reference produces a program that no longer compiles. Renames of import aliases
are not supported.

### Cross-file navigation

Definition and hover resolve through the document's import graph. The project
index parses the open buffer, resolves every `import` with the compiler's own
`ModuleResolver` (`$OSKEL_MODULE_ROOT`, the standard library and the installed
packages, exactly as `oskel --check` does), and indexes each module's public
top-level names. It understands all four import forms:

- `import helper;` binds both `helper` and the full path (`std.math`) and
  resolves `helper.greet` and `std.math.PI`;
- `import helper as h;` resolves `h.greet`;
- `import { greet } from helper;` resolves the imported name and its uses;
- `import helper.*;` resolves a name exported by exactly one wildcard module.

A module name itself goes to the module file, and a class module such as
`import std.io.StringReader;` goes to the class declaration. A same-document
declaration still wins over an imported name, so a local shadow keeps its own
definition.

Cross-file rename edits the defining module (through the same single-file
resolver, so its private references move too) and the open document. It refuses
when another loaded module imports the target module, because that reference
would be left stale; a full workspace rename needs a workspace index, not the
import graph of one open file.

## Signature help

`textDocument/signatureHelp` finds the innermost unmatched `(` before the
cursor and resolves the token before it. A direct name answers the function or
class constructor signature; `obj.method(` answers the method when `obj` has a
known type, using the same type index as completion and hover. The active
parameter is the number of top-level commas between the `(` and the cursor, so
nested calls, arrays and maps inside an argument do not advance it. A
parenthesis that starts a declaration (`fn f(`) or a control-flow statement
(`if (`, `while (`, `for (`, `switch (`) answers no signature.

The result is the LSP `SignatureHelp` shape: one signature with its parameter
labels and `activeSignature`/`activeParameter`. A receiver whose type is
unknown (including `any`), a builtin without a curated signature and a buffer
that does not parse answer no help rather than guessing.

## Diagnostics

A document is compiled with its imports resolved, exactly as `oskel --check`
does, so a missing module or a type error in a dependency is reported too.
Because the compiler reports a module error with the module's line and column
under the root file's name, the server clamps a position past the end of the
open buffer to its last line instead of dropping the diagnostic. A warning is
published at severity 2 and an error at severity 1; the source is `oskel`.

The compiler counts a column in UTF-8 bytes and LSP counts UTF-16 code units.
The server converts the column against the line's text, so an accent or an
emoji earlier in the line does not move the squiggle. This is the same
correction the VS Code extension applies to the CLI's stderr.

## Formatting

Formatting calls `oskel_fmt::formatSource`, the function behind the
`oskel-fmt` executable, so the editor and the command line cannot disagree. A
buffer that does not lex is left untouched: the diagnostics already explain
why, and a formatter must not rewrite a program it cannot read.

`options.tabSize` and `options.insertSpaces` are ignored: the layout is the
canonical two-space form documented in [oskel-fmt.md](oskel-fmt.md).

## Editor setup

Neovim (0.8+) with the built-in LSP client:

```lua
vim.api.nvim_create_autocmd("FileType", {
  pattern = "oskel",
  callback = function()
    vim.lsp.start({ name = "oskel-lsp", cmd = { "oskel-lsp", "--stdio" } })
  end,
})
```

VS Code: the extension in `editors/vscode` can start the server through the
`Oskel: Start Language Server` command; the existing save-time check remains
as the fallback when the server is not installed.

## Testing

- `tests/lsp_json_test.cpp` (CTest `lsp_json_test`) covers the JSON reader and
  writer: integers, doubles, escapes, surrogate pairs, duplicate keys and the
  rejection paths.
- `tests/lsp_session.py` (CTest `oskel.lsp_cli`, `oskel.lsp_oskl` and
  `oskel.lsp_install`) drives the real executable:
  `initialize`, a parse error, a clean buffer, a `@MustUse` warning, a
  formatting edit, the four completion shapes (local, member, top-level,
  annotation), completion on a buffer that does not parse, signature help on a
  function, method and constructor (including the second active parameter and
  the declaration/outside-call refusals), hover on a function, field, local,
  parameter, enum member, type, keyword and builtin, definition of each, `self`
  and class members, prepare/rename of a function, field, parameter, local,
  enum member, method and class, the refusals (keyword, builtin, shadowed
  local, unknown receiver), and a temporary imported module that exercises
  cross-file definition, hover, qualified/selective/alias/wildcard imports,
  a cross-file rename of both a qualified and a selective name, incremental
  range edits including a UTF-16 insertion after an emoji, a workspace
  `moduleRoot` supplied by `workspace/didChangeConfiguration`, a
  `workspace/symbol` query over a file outside the import graph, cross-file
  references with and without the declaration, document highlights, the
  document outline, the folding ranges, and `shutdown`/`exit`. `oskel.lsp_install` repeats the session against
  `cmake --install` output with the library path variables unset, so a missing
  rpath or an unshipped library fails the suite. It is skipped where Python 3
  is absent, the same policy as the icon check.
- `editors/vscode/test/lsp-client.test.js` (part of CTest
  `vscode_diagnostics`) checks the client half: the LSP-to-VS-Code kind
  mapping, the `.`/`@` triggers, a reply with no items, hover/definition/
  rename translation and the registered providers.
