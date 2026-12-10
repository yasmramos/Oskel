#pragma once

#include <cstddef>
#include <vector>

#include "bytecode.h"
#include "native/liveness.h"

namespace oskel::native {

// One value: a definition and the instructions its live range covers.
//
// A virtual register is **not** a value. The compiler reuses `R0`, `R1`, ... as
// temporaries across a whole chunk, so the root chunk of
// `tests/native_build_concat_chain.oskl` writes `r0` 84 times over instructions
// 0..275 and its register range is the union of 84 disjoint short lives. An
// allocation keyed by register therefore describes nothing; it is keyed by the
// definition that produced the value.
struct ValueInterval {
  int reg = -1;          // the virtual register that carries it
  std::size_t def = 0;   // the instruction that writes it
  std::size_t last = 0;  // the last instruction at which it is still live
  bool crossesCall = false;
  // The range `[def, last]` is straight line: no branch inside it and no jump
  // target entered from outside. Only then does one register hold this value
  // at every point of the range; a range that spans a join may hold a different
  // value on the other path, so it keeps its slot.
  bool straightLine = false;
  // Index into the callee-saved pair (0 is `rbx`, 1 is `r12`), or -1 when the
  // value keeps its slot. Only a value that crosses a call competes for one:
  // the emitters already hold everything else in a scratch register between
  // the definition and the use.
  int calleeSaved = -1;
};

// Where a value can live. The AOT frame pushes `rbx` and `r12` and nothing
// else, and `r13`/`r14`/`r15` are the arena cursor, its end and the global
// table, so a value that has to survive a `CALL` can only be in one of those
// two. Everything else is scratch: a value that crosses no call needs no
// assignment at all, because the emitters already hold it in a scratch register
// between its definition and its use.
inline constexpr int kCalleeSavedRegisters = 2;

struct RegisterPlan {
  std::size_t registers = 0;
  std::size_t calls = 0;
  std::size_t crossing = 0;   // values live across a `CALL`
  std::size_t allocated = 0;  // crossing values that got a callee-saved register
  // Every definition in the proto, in instruction order.
  std::vector<ValueInterval> values;
};

// The values of a proto with their live ranges, from `liveIn`/`liveOut`.
RegisterPlan computeRegisterPlan(const Bytecode& proto);
RegisterPlan computeRegisterPlan(const Bytecode& proto, const Liveness& live);

}  // namespace oskel::native
