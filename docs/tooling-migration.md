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

`include/oskel_frontend_c.h` is ABI version 1:

```c
int oskel_frontend_abi_version(void);
oskel_frontend_result *oskel_frontend_check(const char *source, const char *name,
                                            const char *argv0);
oskel_frontend_result *oskel_frontend_format(const char *source);
const char *oskel_frontend_result_json(const oskel_frontend_result *result);
void oskel_frontend_result_free(oskel_frontend_result *result);
```

A result is an **opaque handle**, not a `const char *` the caller frees. That is
deliberate: an Oskel `cstring` parameter is copied by the FFI thunk, so passing
a C-owned pointer back to `free` would free a copy. The handle keeps the
allocation identity in C, and the Oskel side only reads the JSON.

The JSON shape:

```json
{"ok": true, "diagnostics": [{"severity": 2, "line": 1, "col": 1, "message": "..."}]}
{"ok": false, "diagnostics": [{"severity": 1, "line": 1, "col": 1, "message": "..."}]}
{"ok": true, "text": "<formatted source>"}
{"ok": false, "line": 1, "col": 1, "message": "..."}
```

Severity 1 is an error, 2 a warning. `check` runs the same `checkProgram` as
`oskel --check`; `format` runs the same `formatSource` as `oskel-fmt` and
`oskel fmt`. No diagnostic or formatting rule is reimplemented in Oskel.

The library is built as `liboskel_frontend_c` (a DLL on Windows) and links the
static `oskel_frontend`. A hosted Oskel image links it with
`-L <dir> --link-lib oskel_frontend_c`; the shared library carries the C++
runtime, so the image itself stays a plain C-ABI consumer.

## Roadmap

| Phase | Oskel owns | C++ still owns | Exit criterion |
| --- | --- | --- | --- |
| 0 | Spike `tools/lsp/spike/check.oskl` | ABI + front end | ABI test and spike green |
| 1 | JSON-RPC, document store, capabilities, diagnostics, formatting | front end | `lsp_session.py` green against the Oskel server |
| 2 | completion, hover, definition, rename policy | front end + symbol index | parity with the C++ server; delete `oskel_lsp_main.cpp` and `lsp_completion.cpp` |
| 3 | `oskel-fmt` CLI wrapper | `format.cpp` | `oskel fmt` and `oskel-fmt` green |
| 4 | `oskelint` over a lint/diagnostic ABI | front end | diagnostic parity |
| 5 | lexer/parser/checker, component by component | C++ bootstrap | differential tests; self-hosting |

Phase 5 is the compiler rewrite, not a tool migration. It is the last step and
needs a bootstrap plan; the earlier phases do not.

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

CMake builds `oskel_frontend_c` beside `oskel_frontend`. The Oskel spike is
built by a test with `oskel build --mode hosted -L <dir> --link-lib
oskel_frontend_c`. A future `oskel-lsp` target follows the same command and
installs the binary plus the shared library (or links a static ABI archive,
once the hosted linker accepts it without a C++ driver).

## Non-goals

- A second Oskel parser for the editor.
- Moving `oskelc`, the VM, the JIT or the AOT backend to Oskel now.
- Rewriting diagnostics or formatting in Oskel; they must keep coming from the
  compiler.
- Keeping two language servers alive indefinitely.
