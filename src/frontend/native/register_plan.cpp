#include "native/register_plan.h"

#include <algorithm>

namespace oskel::native {

RegisterPlan computeRegisterPlan(const Bytecode& proto) {
  return computeRegisterPlan(proto, computeLiveness(proto));
}

RegisterPlan computeRegisterPlan(const Bytecode& proto, const Liveness& live) {
  RegisterPlan plan;
  plan.registers = live.registers;
  plan.intervals.resize(live.registers);
  for (std::size_t r = 0; r < live.registers; ++r) {
    plan.intervals[r].reg = static_cast<int>(r);
  }
  if (proto.code.empty()) return plan;

  std::vector<int> reads;
  std::vector<int> writes;
  for (std::size_t k = 0; k < proto.code.size(); ++k) {
    const Instruction& in = proto.code[k];
    instrUsesWrites(in, reads, writes);
    const auto touch = [&plan, k](int reg, bool read) {
      if (reg < 0 || static_cast<std::size_t>(reg) >= plan.registers) return;
      RegisterInterval& iv = plan.intervals[static_cast<std::size_t>(reg)];
      if (iv.reads + iv.writes == 0) iv.first = k;
      iv.last = k;
      if (read) {
        ++iv.reads;
      } else {
        ++iv.writes;
      }
    };
    for (int reg : reads) touch(reg, true);
    for (int reg : writes) touch(reg, false);
    if (in.op != OpCode::CALL) continue;
    ++plan.calls;
    // The callee's slot is rewritten by the call, so it is not a value that
    // has to survive it; every other register live on both sides does.
    for (std::size_t r = 0; r < plan.registers; ++r) {
      if (r == static_cast<std::size_t>(in.a)) continue;
      if (live.liveIn[k].test(static_cast<int>(r)) && live.liveOut[k].test(static_cast<int>(r))) {
        plan.intervals[r].crossesCall = true;
      }
    }
  }

  // Hand `rbx`/`r12` to the values that cross a call, in order of first use. A
  // value that fits in a scratch register needs no assignment: the emitters
  // already keep it there between calls, which is why only these two are
  // allocated and why a proto with no `CALL` allocates nothing.
  std::vector<std::size_t> candidates;
  for (std::size_t r = 0; r < plan.registers; ++r) {
    const RegisterInterval& iv = plan.intervals[r];
    // A register written more than once holds several values over its range
    // (the compiler reuses `R0`, `R1`, ... as temporaries across a chunk), so
    // its range is the union of disjoint short lives and no single physical
    // register describes it. Only a register defined exactly once owns one
    // value for its whole range.
    if (!iv.crossesCall || iv.writes != 1) continue;
    candidates.push_back(r);
  }
  std::sort(candidates.begin(), candidates.end(), [&plan](std::size_t lhs, std::size_t rhs) {
    const RegisterInterval& l = plan.intervals[lhs];
    const RegisterInterval& r = plan.intervals[rhs];
    if (l.first != r.first) return l.first < r.first;
    return l.reg < r.reg;
  });

  std::vector<std::size_t> freeFrom(static_cast<std::size_t>(kCalleeSavedRegisters), 0);
  for (std::size_t reg : candidates) {
    RegisterInterval& iv = plan.intervals[reg];
    for (int slot = 0; slot < kCalleeSavedRegisters; ++slot) {
      if (freeFrom[static_cast<std::size_t>(slot)] > iv.first) continue;
      iv.calleeSaved = slot;
      freeFrom[static_cast<std::size_t>(slot)] = iv.last + 1;
      ++plan.allocated;
      break;
    }
  }
  return plan;
}

}  // namespace oskel::native
