#pragma once

#include <cstdint>
#include <vector>

// The first piece of the arm64 lowering (PHASE 10.3f.3a): the minimal `main`
// for a program with no statements. It fixes the entry convention -- a frame
// record, a zero return value and `ret` -- before any opcode is ported. The
// caller wraps the bytes with `buildRelocatableObject(Target::macArm64(), ...)`
// and exports `main` at offset 0. `oskel build` still rejects the target until
// the lowering covers a real program.
namespace arm64 {

std::vector<std::uint8_t> lowerEmptyMain();

}  // namespace arm64
