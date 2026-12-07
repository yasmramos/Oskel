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

Completion, hover, go-to-definition, rename and signature help are not
implemented yet; they need the parser's symbol table to be exposed, which is a
later slice (BACKLOG §20 #22).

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
  formatting edit, `shutdown` and `exit`. It is skipped where Python 3 is
  absent, the same policy as the icon check.
