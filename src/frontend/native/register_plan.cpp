#include "native/register_plan.h"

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
  return plan;
}

}  // namespace oskel::native
