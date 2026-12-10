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
  std::vector<bool> jumpTarget(count, false);
  for (std::size_t k = 0; k < count; ++k) {
    const Instruction& in = proto.code[k];
    if (in.op == OpCode::JMP || in.op == OpCode::JMP_IF_FALSE || in.op == OpCode::JMP_IF_TRUE) {
      if (in.jump >= 0 && static_cast<std::size_t>(in.jump) < count) {
        jumpTarget[static_cast<std::size_t>(in.jump)] = true;
      }
    }
  }
  for (std::size_t k = 0; k < count; ++k) {
    const Instruction& in = proto.code[k];
    if (in.op == OpCode::CALL) ++plan.calls;
    instrUsesWrites(in, reads, writes);
    for (int reg : writes) {
      if (reg < 0 || static_cast<std::size_t>(reg) >= plan.registers) continue;
      ValueInterval value;
      value.reg = reg;
      value.def = k;
      // The value lives until the register stops being live in, or until an
      // instruction writes it -- that write defines a different value. The
      // write itself may still read the old one (`CALL` takes its callee from
      // `a` and leaves the result there), so the value is live through it and
      // dies after it.
      value.last = k;
      for (std::size_t j = k + 1; j < count; ++j) {
        if (!live.liveIn[j].test(reg)) break;
        value.last = j;
        if (writesRegister(proto.code[j], reg)) break;
      }
      value.straightLine = true;
      for (std::size_t j = k; j <= value.last && value.straightLine; ++j) {
        const Instruction& step = proto.code[j];
        if (step.op == OpCode::JMP || step.op == OpCode::JMP_IF_FALSE ||
            step.op == OpCode::JMP_IF_TRUE) {
          value.straightLine = false;
        } else if (j > k && jumpTarget[j]) {
          value.straightLine = false;
        }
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
  // Only a straight-line range is eligible: a range that spans a join does not
  // describe one value at every point of it. The lowering drops the rest (a
  // range a helper reads from the register file, a promoted loop, a barrier
  // call), because the copy back to the slot costs what the register saves.
  std::vector<std::size_t> candidates;
  for (std::size_t i = 0; i < plan.values.size(); ++i) {
    if (plan.values[i].crossesCall && plan.values[i].straightLine) candidates.push_back(i);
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
