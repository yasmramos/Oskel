#pragma once

#include <cstddef>
#include <vector>

#include "bytecode.h"
#include "native/liveness.h"

namespace oskel::native {

// Where a value can live once it stops living in its 16-byte frame slot.
//
// The AOT frame pushes `rbx` and `r12` and nothing else, and `r13`/`r14`/`r15`
// are the arena cursor, its end and the global table, so a value that has to
// survive a `CALL` can only be in one of those two. Every other register is
// scratch: the emitters already use `rax:rdx`, `rdi:rsi`, `rdx:rcx` and `r8`
// around a call, so a value assigned one of them is only valid between calls.
enum class PhysRegKind { CalleeSaved, Scratch };

// One value's live range and the decision made for it. `calleeSaved` is an
// index into `kCalleeSavedRegisters` (0 is `rbx`, 1 is `r12`), or -1 when the
// value stays in its slot -- which is every register today: the emission does
// not consume the plan yet, so `computeRegisterPlan` only decides.
struct RegisterInterval {
  int reg = -1;
  std::size_t first = 0;      // first instruction that names it
  std::size_t last = 0;       // last instruction that names it
  std::size_t reads = 0;      // operand uses, the slot loads of the emission
  std::size_t writes = 0;     // definitions, the slot stores
  bool crossesCall = false;   // live on both sides of a `CALL`
  int calleeSaved = -1;
};

struct RegisterPlan {
  std::size_t registers = 0;
  std::size_t calls = 0;
  std::size_t allocated = 0;  // intervals that were given a callee-saved register
  // One entry per register, indexed by the register number.
  std::vector<RegisterInterval> intervals;
};

// The callee-saved registers the AOT frame preserves across a call, in the
// order the plan hands them out.
inline constexpr int kCalleeSavedRegisters = 2;

// What the census shows today, and what the next commit has to consume: the
// compiler reuses `R0`, `R1`, ... as temporaries across a whole chunk, so a
// virtual register is written many times and its range is the union of
// disjoint short lives (the root chunk of `tests/native_build_concat_chain.oskl`
// writes `r0` 84 times over instructions 0..275). A physical register per
// virtual register therefore describes nothing, and `computeRegisterPlan`
// allocates only a register defined exactly once -- in practice none. The
// allocation has to be per **value** (a definition and its uses), which is what
// `liveIn`/`liveOut` already answer instruction by instruction.
//
// Linear scan over the live ranges of a proto. A value is a candidate when it
// is live across a `CALL` (a value that is not crosses no call, so the scratch
// registers the emitters already use are enough and it needs no assignment);
// the candidates are handed `rbx`/`r12` in order of their first use, and the
// ones that no longer fit keep their slot.
RegisterPlan computeRegisterPlan(const Bytecode& proto);
RegisterPlan computeRegisterPlan(const Bytecode& proto, const Liveness& live);

}  // namespace oskel::native
