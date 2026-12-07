# `oskel-lsp` — the Oskel language server

`oskel-lsp` speaks the Language Server Protocol over stdin/stdout. It is a
front-end executable like `oskelc` and `oskel-fmt`: it links no VM, no JIT and
no AOT backend, and it does not run a program.

```sh
oskel-lsp --stdio
```

The server is started by the editor, not by hand. `--stdio` is the default and
the only transport; `--version` prints the version.

## What it supports

| Capability | Behaviour |
| --- | --- |
| `initialize` / `shutdown` / `exit` | Standard lifecycle. `exit` after `shutdown` exits 0; before it exits 1. |
| `textDocument/didOpen`, `didChange`, `didSave`, `didClose` | Full-document sync (`change: 1`). The last `contentChanges` entry is the new text. |
| `textDocument/publishDiagnostics` | Parse errors, compile errors and compiler warnings, from the same `checkProgram` the `oskel --check` path uses. |
| `textDocument/formatting` | One full-document edit from the `oskel-fmt` core, or `[]` when the buffer is already canonical or does not lex. |
| `textDocument/completion` | Top-level declarations, locals and parameters in scope, members after `.`, keywords, builtins, annotations after `@`. |

Hover, go-to-definition, rename and signature help are not implemented yet;
they need the parser's symbol table to be exposed more deeply, which is a later
slice (BACKLOG §20 #22).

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
- **Annotation** (`@`): `@MustUse`, `@Test` and the module's own
  `@interface` declarations.
- **Typing**: a buffer that does not parse yet still answers the keyword and
  builtin lists, so completion works while an expression is half written.
  Member completion needs a parse, because the receiver's type comes from the
  syntax tree.

The list is a hint, not a type check: it is filtered by the identifier prefix
before the cursor, and the editor is free to re-rank it. The extension's client
(`editors/vscode/src/lsp-client.js`) registers a completion provider with `.`
and `@` triggers, and translates the LSP kinds (numbered from 1) to VS Code's
(numbered from 0).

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
- `tests/lsp_session.py` (CTest `oskel.lsp_cli`) drives the real executable:
  `initialize`, a parse error, a clean buffer, a `@MustUse` warning, a
  formatting edit, the four completion shapes (local, member, top-level,
  annotation), completion on a buffer that does not parse, `shutdown` and
  `exit`. It is skipped where Python 3 is absent, the same policy as the icon
  check.
- `editors/vscode/test/lsp-client.test.js` (part of CTest
  `vscode_diagnostics`) checks the client half: the LSP-to-VS-Code kind
  mapping, the `.`/`@` triggers and a reply with no items.
