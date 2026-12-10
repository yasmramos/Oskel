# Tooling migration: moving Oskel tools to Oskel

The goal is not to rewrite the compiler. It is to **remove C++ from the tools
first**, behind a stable seam, and leave the compiler and runtime in C++ until
they can be replaced component by component.

The first customer is `oskel-lsp`. The language server needs the lexer, parser,
type checker, formatter and symbol table, and those are the C++ front end. A
second parser written in Oskel would drift from the compiler on every grammar
change. Instead, the front end exposes a C ABI and the tool is written in
Oskel.

## The seam

`include/oskel_frontend_c.h` is ABI version 2:

```c
int oskel_frontend_abi_version(void);
const char *oskel_frontend_version(void);
oskel_frontend_result *oskel_frontend_check(const char *source, const char *name,
                                            const char *argv0);
oskel_frontend_result *oskel_frontend_format(const char *source);
oskel_frontend_result *oskel_frontend_complete(const char *source, const char *name,
                                               int line, int character);
oskel_frontend_result *oskel_frontend_signature_help(const char *source, const char *name,
                                                     int line, int character);
oskel_frontend_result *oskel_frontend_hover(const char *source, const char *name,
                                            int line, int character);
oskel_frontend_result *oskel_frontend_definition(const char *source, const char *name,
                                                 int line, int character);
oskel_frontend_result *oskel_frontend_definition_project(const char *source, const char *name,
                                                         const char *argv0, int line,
                                                         int character);
oskel_frontend_result *oskel_frontend_prepare_rename(const char *source, const char *name,
                                                     int line, int character);
oskel_frontend_result *oskel_frontend_prepare_rename_project(const char *source, const char *name,
                                                             const char *argv0, int line,
                                                             int character);
oskel_frontend_result *oskel_frontend_rename(const char *source, const char *name,
                                             int line, int character, const char *new_name);
oskel_frontend_result *oskel_frontend_rename_project(const char *source, const char *name,
                                                     const char *argv0, int line, int character,
                                                     const char *new_name);
oskel_frontend_result *oskel_frontend_references_project(const char *source, const char *name,
                                                         const char *argv0, int line,
                                                         int character,
                                                         int include_declaration);
oskel_frontend_result *oskel_frontend_document_symbols(const char *source, const char *name);
oskel_frontend_result *oskel_frontend_document_highlights(const char *source, const char *name,
                                                          int line, int character);
oskel_frontend_result *oskel_frontend_folding_ranges(const char *source, const char *name);
void oskel_frontend_set_project_config(const char *module_root,
                                       const char *packages_dir);
oskel_frontend_result *oskel_frontend_workspace_symbols(const char *root, const char *query);
oskel_frontend_result *oskel_frontend_read_stdin(int length);
const char *oskel_frontend_result_json(const oskel_frontend_result *result);
void oskel_frontend_result_free(oskel_frontend_result *result);
```

The navigation queries use the same zero-based UTF-16 position as LSP and
return compact JSON: `{"items":[...]}` for completion, `{"signatures":[...]}`
for signature help, `{"found":...}` for hover, `{"valid":...,"range":...}` for
definition and prepare-rename, and
`{"valid":...,"locations":[...]}` or `{"valid":false,"error":"..."}` for
rename. The `_project` variants take `argv0` (for the shipped standard
library) and answer with a file path: `{"valid":...,"file":...,"range":...}`
for definition and `{"valid":...,"files":[{"file":...,"locations":[...]}]}`
for rename. `oskel_frontend_references_project` answers the same `files`
shape for every reference, and `include_declaration` controls whether the
declaration itself is listed. `oskel_frontend_document_symbols` answers the
outline as `{"symbols":[...]}` with nested `children`, LSP ranges and
`selectionRange`. `oskel_frontend_document_highlights` answers the occurrences
of the symbol under the cursor as `{"highlights":[{"range":...,"kind":...}]}`.
`oskel_frontend_folding_ranges` answers the foldable brace blocks and import
runs as `{"ranges":[{"startLine":...,"endLine":...,"kind":...}]}`.
`oskel_frontend_workspace_symbols` scans a workspace root and
answers `{"symbols":[{"name":...,"kind":...,"file":...,"range":...}]}`.
`oskel_frontend_read_stdin` is the one host primitive: it reads exactly
`length` bytes without iostream buffering, because a JSON-RPC body is not
newline-terminated even though its headers are. `oskel_frontend_set_project_config`
sets the workspace and package roots used by the `_project` queries; an empty
string clears the override and falls back to `$OSKEL_MODULE_ROOT`/`$OSKEL_PACKAGES`.

A result is an **opaque handle**, not a `const char *` the caller frees. That is
deliberate: an Oskel `cstring` parameter is copied by the FFI thunk, so passing
a C-owned pointer back to `free` would free a copy. The handle keeps the
allocation identity in C, and the Oskel side only reads the JSON.

The check and format shape:

```json
{"ok": true, "diagnostics": [{"severity": 2, "line": 1, "col": 1, "message": "..."}]}
{"ok": false, "diagnostics": [{"severity": 1, "line": 1, "col": 1, "message": "..."}]}
{"ok": true, "text": "<formatted source>"}
{"ok": false, "line": 1, "col": 1, "message": "..."}
{"ok": true, "text": "<exact stdin bytes>"}
```

Severity 1 is an error, 2 a warning. `check` runs the same `checkProgram` as
`oskel --check`; `format` runs the same `formatSource` as `oskel-fmt` and
`oskel fmt`. No diagnostic or formatting rule is reimplemented in Oskel.

The library is built as `oskel-frontend` (`liboskel-frontend.so`,
`liboskel-frontend.dylib`, `oskel-frontend.dll` on Windows) and links the
static `oskel_frontend`. A hosted Oskel image links it with
`-L <dir> --link-lib oskel-frontend`; the shared library carries the C++
runtime, so the image itself stays a plain C-ABI consumer.

## Roadmap

| Phase | Oskel owns | C++ still owns | Exit criterion |
| --- | --- | --- | --- |
| 0 | Spike `tools/lsp/spike/check.oskl` | ABI + front end | ABI test and spike green — **done** |
| 1 | JSON-RPC, document store, capabilities, diagnostics, formatting | front end | `lsp_session.py` green against the Oskel server — **done** |
| 2 | completion, hover, definition, rename policy | front end + symbol index | the Oskel server answers all four through ABI queries and passes the same session — **done at the protocol layer**; the symbol index remains C++ |
| 3 | install the Oskel server as `oskel-lsp` on x86-64 and package the shared ABI library | C++ fallback on arm64 | `oskel.lsp_install` starts the staged binary with no library path; the three platform packages ship the pair — **implemented** |
| 4 | `oskel-fmt` CLI wrapper | `format.cpp` | `oskel fmt` and `oskel-fmt` green |
| 5 | `oskelint` over a lint/diagnostic ABI | front end | diagnostic parity |
| 6 | lexer/parser/checker, component by component | C++ bootstrap | differential tests; self-hosting |

Phase 6 is the compiler rewrite, not a tool migration. It is the last step and
needs a bootstrap plan; the earlier phases do not.

Phase 1 and 2 are implemented in `tools/lsp/src/oskel_lsp/main.oskl`. The server
owns JSON-RPC, the document store, capabilities, diagnostics, formatting and
the dispatch of completion, signature help, hover, definition and rename; the language answers come
from the ABI. CMake builds it as `oskel-lsp-oskl` on x86-64 and registers
`oskel.lsp_oskl` against the same `tests/lsp_session.py`. On those platforms
the image is installed as `oskel-lsp` beside its private
`oskel-frontend`; `oskel.lsp_install` runs the session from a staged
install with no library path, and the Linux, Windows and macOS packages ship
the pair. The C++ server remains the fallback on arm64, where the hosted image
cannot execute.

## What disappears first

- `tools/oskel_lsp_main.cpp`
- `tools/lsp_completion.cpp`
- `tools/lsp_json.cpp` once `std.json` covers the protocol
- `tools/oskel_fmt_main.cpp` (the wrapper; the core may stay)

`tools/oskelp` is already Oskel. `tools/bindgen` needs a C parser and stays C++
for now.

## Migration rules

- **One active implementation at a time.** During a migration, a flag selects
  C++ or Oskel and a parity test compares both on a corpus. The C++ side is
  deleted in the same change that reaches parity, not later.
- **`tests/lsp_session.py` stays black-box.** It drives the executable, so it
  does not care which language implements it.
- **No second parser.** The ABI is the only seam. A missing query is added to
  the ABI, not answered by a second grammar.
- **No C++ type in the ABI.** Opaque handles and JSON; no `std::string`, AST
  pointer or exception crosses the boundary.
- **Every phase runs on Linux, Windows and macOS.** The ABI test is
  platform-independent; the hosted spike is x86-64 only because the hosted
  image is x86-64 (the same rule as the other hosted tests).

## Build

CMake builds the `oskel-frontend` library beside `oskel_frontend`. The Oskel
spike is built by a test with `oskel build --mode hosted -L <dir> --link-lib
oskel-frontend`; `tools/build_lsp_oskl.cmake` does the same for
`oskel-lsp-oskl`, through the hosted compiler wrapper on Windows. The image is
x86-64 only, so the target is registered only where the hosted backend can run
it; an arm64 host keeps the C++ server. The image is linked with an `$ORIGIN`
rpath (`@loader_path` on macOS) and installed beside the shared library, so the
staged binary starts without `LD_LIBRARY_PATH`/`DYLD_LIBRARY_PATH`; Windows
puts the DLL in the same `bin`.

## Non-goals

- A second Oskel parser for the editor.
- Moving `oskelc`, the VM, the JIT or the AOT backend to Oskel now.
- Rewriting diagnostics or formatting in Oskel; they must keep coming from the
  compiler.
- Keeping two language servers alive indefinitely.
