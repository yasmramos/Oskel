#include "native/register_plan.h"

#include <algorithm>
#include <cstddef>

namespace oskel::native {
namespace {

bool writesRegister(const Instruction& in, int reg) {
  std::vector<int> reads;
  std::vector<int> writes;
  instrUsesWrites(in, reads, writes);
  for (int written : writes) {
    if (written == reg) return true;
  }
  return false;
}

}  // namespace

RegisterPlan computeRegisterPlan(const Bytecode& proto) {
  return computeRegisterPlan(proto, computeLiveness(proto));
}

RegisterPlan computeRegisterPlan(const Bytecode& proto, const Liveness& live) {
  RegisterPlan plan;
  plan.registers = live.registers;
  const std::size_t count = proto.code.size();
  if (count == 0) return plan;

  std::vector<int> reads;
  std::vector<int> writes;
  for (std::size_t k = 0; k < count; ++k) {
    const Instruction& in = proto.code[k];
    if (in.op == OpCode::CALL) ++plan.calls;
    instrUsesWrites(in, reads, writes);
    for (int reg : writes) {
      if (reg < 0 || static_cast<std::size_t>(reg) >= plan.registers) continue;
      ValueInterval value;
      value.reg = reg;
      value.def = k;
      // The value lives until the register stops being live out, or until the
      // register is overwritten: the next write puts a different value there,
      // with its own range.
      value.last = k;
      for (std::size_t j = k; j < count; ++j) {
        if (j != k && writesRegister(proto.code[j], reg)) break;
        if (live.liveIn[j].test(reg)) value.last = j;
      }
      for (std::size_t j = k; j <= value.last; ++j) {
        const Instruction& step = proto.code[j];
        if (step.op != OpCode::CALL) continue;
        if (j == k && step.a == reg) continue;
        if (live.liveIn[j].test(reg) && live.liveOut[j].test(reg)) value.crossesCall = true;
      }
      if (value.crossesCall) ++plan.crossing;
      plan.values.push_back(value);
    }
  }
  // Hand `rbx`/`r12` to the values that cross a call, in order of definition. A
  // value is a range `[def, last]`, so two values may share a register when
  // their ranges do not overlap -- the reuse a per-register map could not see.
  std::vector<std::size_t> candidates;
  for (std::size_t i = 0; i < plan.values.size(); ++i) {
    if (plan.values[i].crossesCall) candidates.push_back(i);
  }
  std::sort(candidates.begin(), candidates.end(), [&plan](std::size_t lhs, std::size_t rhs) {
    const ValueInterval& l = plan.values[lhs];
    const ValueInterval& r = plan.values[rhs];
    if (l.def != r.def) return l.def < r.def;
    return l.reg < r.reg;
  });
  std::vector<std::size_t> freeFrom(static_cast<std::size_t>(kCalleeSavedRegisters), 0);
  for (std::size_t index : candidates) {
    ValueInterval& value = plan.values[index];
    for (int slot = 0; slot < kCalleeSavedRegisters; ++slot) {
      if (freeFrom[static_cast<std::size_t>(slot)] > value.def) continue;
      value.calleeSaved = slot;
      freeFrom[static_cast<std::size_t>(slot)] = value.last + 1;
      ++plan.allocated;
      break;
    }
  }
  return plan;
}

}  // namespace oskel::native
