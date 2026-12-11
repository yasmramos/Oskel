#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "bytecode.h"
#include "native/codegen.h"

// The arm64 lowering (PHASE 10.3f.3). It is a parallel emitter, not a
// re-parameterised `CodeGen`: the x86-64 interface is x86-specific, and the
// arm64 path starts with the register file and the scalar opcodes.
//
// The caller wraps the bytes with `buildRelocatableObject(Target::macArm64(),
// ...)` and exports `main` at offset 0. `oskel build` still rejects the target
// until the lowering covers a real program.
namespace arm64 {

// The minimal `main` for a program with no statements: a frame record, a zero
// return value and `ret`.
std::vector<std::uint8_t> lowerEmptyMain();

// Lowers the root proto's scalar surface to arm64: `LOADK` (nil/bool/int/
// float/double/string), `MOVE`, the integer arithmetic and comparison opcodes,
// `UNOP`, the branches, `GETGLOBAL`/`SETGLOBAL`, `CALL`, `RETURN` and `HALT`.
// The register file is `frameRegisters()` 16-byte `AotValue` slots on the
// stack, based at x19, and the locals follow it at x20. Any other opcode throws
// `LoweringError` rather than emitting a wrong binary. Without a runtime (this
// entry point) the opcodes that need a helper -- arithmetic, calls, globals --
// are rejected; `lowerArm64Program` supplies the helpers. `CLOSURE` needs the
// runtime and the child labels that entry point owns, so it is rejected here
// too.
std::vector<std::uint8_t> lowerArm64Chunk(const Bytecode& proto);

// The arm64 runtime prelude (PHASE 10.3f.3b): `oskel_write` and `oskel_exit`
// over libSystem, plus a `main` that writes `message` to standard output. It is
// the entry convention the scalar lowering will call into; the image is closed
// by `linkMachOExecutable` (or the host linker) and the two libSystem calls
// travel as `BRANCH26` relocations to `write` and `exit`.
struct RuntimePrelude {
  std::vector<std::uint8_t> text;
  std::vector<ExternalRef> externals;
  std::vector<ExportedSymbol> exports;
};

RuntimePrelude emitRuntimePrelude(const std::string& message = "hello\n");

// A complete arm64 program image: the lowered chunk, its top-level functions,
// the runtime helpers it calls (`oskel_write`/`oskel_exit` over libSystem,
// `oskel_fail`, the integer arithmetic and comparison helpers, `oskel_call` and
// `print`) and a `main` that builds the globals table, seeds `print` and runs
// the chunk.
//
// A function is a `CLOSURE`: its closure is the 32-byte `AotClosure` header
// plus one cell pointer per captured local, allocated on the heap (`malloc`) so
// it can outlive the frame that built it. A captured local lives in a shared
// 16-byte cell; `GETUPVAL`/`SETUPVAL` read and write it through the closure,
// and a nested function is lowered recursively. A variadic function, a boxed
// upvalue (async) and every collection opcode are rejected with
// `LoweringError` rather than mis-compiled. `==`/`!=` are total over int, bool,
// nil, string and function identity; a numeric promotion across int/double is
// not lowered yet.
//
// The image is not wired into `oskel build` yet: the target is still rejected
// until the lowering covers collections, float/double and the rest of the
// runtime.
struct Arm64Image {
  std::vector<std::uint8_t> text;
  std::vector<ExternalRef> externals;
  std::vector<ExportedSymbol> exports;
  std::uint64_t mainOffset = 0;
};

Arm64Image lowerArm64Program(const Bytecode& proto);

}  // namespace arm64
