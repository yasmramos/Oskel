#pragma once

#include <cstdint>
#include <vector>

#include "bytecode.h"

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

// Lowers the root proto's `LOADK` (nil/bool/int), `MOVE`, `RETURN` and `HALT`
// to arm64. The register file is `numRegisters` 16-byte `AotValue` slots on the
// stack, based at x19. Any other opcode, and a non-scalar `LOADK`, throws
// `LoweringError` rather than emitting a wrong binary.
std::vector<std::uint8_t> lowerArm64Chunk(const Bytecode& proto);

}  // namespace arm64
