#pragma once

#include <cstdint>
#include <vector>

#include "bytecode.h"
#include "native/target.h"

// WebAssembly backend (PHASE 9).
//
// The AOT backend has two front ends: the x86-64 lowering (`native/lower.h`)
// and this one. Both consume the same `Bytecode` and share the *semantics* of
// the runtime (what `+` does, what is truthy, how a value renders), but not one
// line of emission code: WASM is a stack machine with its own instruction set,
// so reusing `CodeGen` (an x86-64 encoder) would mean emitting x86 bytes into a
// `.wasm` container. What is reused is the value model and the contract, not the
// encoder.
//
// The emitted module imports the `oskel` namespace: `write`, `exit`, `fail`,
// `time`, `clock`, `memSize`, `input`, `argc`, `arg`, `pcall` and the
// transcendental `pow`, `sin`, `cos`, `tan`, `log` and `exp`. A browser, an
// edge runtime, a WASI adapter or a test harness supplies them. `_start`,
// `memory`, `__oskel_invoke` (the `pcall` trampoline) and `__oskel_alloc` (a
// host scratch allocator) are exported.
//
// `hosts/wasm/oskel_host.mjs` is the portable JavaScript host;
// `hosts/wasm/browser.html` and `hosts/wasm/wasi.mjs` are the browser and WASI
// entry points, and `tests/run_wasm.cjs` is the Node CLI.
//
// The value model mirrors `native/value.h`: a value is a (tag, payload) pair of
// i64, exactly the `AotValue` the x86-64 runtime uses, so the two backends agree
// on tags and on the on-image layouts of strings, closures, ranges and errors.
// A value is passed and returned as two WASM values (multi-value), not boxed in
// linear memory, so arithmetic does not allocate.
//
// The backend covers the scalar core, arrays, maps, slicing, closures,
// variadic functions, the collection methods, `random`/`seed` and most of the
// standard library (see `wasm.cpp` and PHASE 9 in `DEVELOPMENT.md`). A builtin
// the runtime does not bind is a clean run-time error rather than a
// mis-compiled program; the remaining gaps are tracked in `docs/BACKLOG.md`
// §6 item 26.
std::vector<std::uint8_t> lowerToWasm(const Target& target, const Bytecode& proto);
