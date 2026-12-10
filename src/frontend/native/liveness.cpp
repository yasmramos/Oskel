#include "native/liveness.h"

#include <algorithm>

namespace oskel::native {
namespace {

bool inRange(const RegSet& set, int reg) {
  return reg >= 0 && reg < static_cast<int>(set.registers());
}

}  // namespace

void RegSet::add(int reg) {
  if (!inRange(*this, reg)) return;
  words_[static_cast<std::size_t>(reg) / 64] |= std::uint64_t{1} << (reg % 64);
}

void RegSet::remove(int reg) {
  if (!inRange(*this, reg)) return;
  words_[static_cast<std::size_t>(reg) / 64] &= ~(std::uint64_t{1} << (reg % 64));
}

bool RegSet::test(int reg) const {
  if (!inRange(*this, reg)) return false;
  return (words_[static_cast<std::size_t>(reg) / 64] >> (reg % 64)) & 1;
}

bool RegSet::empty() const {
  for (std::uint64_t word : words_) {
    if (word != 0) return false;
  }
  return true;
}

std::size_t RegSet::count() const {
  std::size_t total = 0;
  for (std::uint64_t word : words_) {
    std::uint64_t bits = word;
    while (bits != 0) {
      ++total;
      bits &= bits - 1;
    }
  }
  return total;
}

std::vector<int> RegSet::values() const {
  std::vector<int> out;
  for (std::size_t word = 0; word < words_.size(); ++word) {
    for (int bit = 0; bit < 64; ++bit) {
      if ((words_[word] >> bit) & 1) out.push_back(static_cast<int>(word * 64) + bit);
    }
  }
  return out;
}

void RegSet::unite(const RegSet& other) {
  const std::size_t common = std::min(words_.size(), other.words_.size());
  for (std::size_t k = 0; k < common; ++k) words_[k] |= other.words_[k];
}

void RegSet::subtract(const RegSet& other) {
  const std::size_t common = std::min(words_.size(), other.words_.size());
  for (std::size_t k = 0; k < common; ++k) words_[k] &= ~other.words_[k];
}

void instrUsesWrites(const Instruction& in, std::vector<int>& reads, std::vector<int>& writes) {
  reads.clear();
  writes.clear();
  const auto use = [&reads](int reg) {
    if (reg >= 0) reads.push_back(reg);
  };
  const auto def = [&writes](int reg) {
    if (reg >= 0) writes.push_back(reg);
  };
  switch (in.op) {
    case OpCode::LOADK:
    case OpCode::GETGLOBAL:
    case OpCode::GETLOCAL:
    case OpCode::CLOSURE:
    case OpCode::GETUPVAL:
    case OpCode::NEWTABLE:
    case OpCode::ARENA_MARK:
      def(in.a);
      break;
    case OpCode::MOVE:
      use(in.b);
      def(in.a);
      break;
    case OpCode::ADD:
    case OpCode::SUB:
    case OpCode::MUL:
    case OpCode::DIV:
    case OpCode::MOD:
    case OpCode::POW:
    case OpCode::BAND:
    case OpCode::BOR:
    case OpCode::BXOR:
    case OpCode::SHL:
    case OpCode::SHR:
    case OpCode::EQ:
    case OpCode::NEQ:
    case OpCode::LT:
    case OpCode::LTE:
    case OpCode::GT:
    case OpCode::GTE:
    case OpCode::IN:
      use(in.b);
      use(in.c);
      def(in.a);
      break;
    case OpCode::UNOP:
      use(in.b);
      def(in.a);
      break;
    case OpCode::JMP:
    case OpCode::HALT:
      break;
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE:
    case OpCode::SETGLOBAL:
    case OpCode::DECLLOCAL:
    case OpCode::SETLOCAL:
    case OpCode::SETUPVAL:
    case OpCode::RETURN:
    case OpCode::ARENA_RELEASE:
      use(in.a);
      break;
    case OpCode::CALL:
      // R[a] is the callee and R[a+1 .. a+b] the arguments; the result lands
      // back in R[a].
      for (int reg = in.a; reg <= in.a + in.b; ++reg) use(reg);
      def(in.a);
      break;
    case OpCode::GETTABLE:
      use(in.b);
      if (in.c >= 0) use(in.c);  // `c < 0` names a constant key
      def(in.a);
      break;
    case OpCode::SETTABLE:
      use(in.a);
      use(in.b);
      if (in.c >= 0) use(in.c);
      break;
    case OpCode::ITER:
      use(in.b);
      use(in.c);
      def(in.a);
      def(in.d);
      def(in.e);
      break;
  }
}

std::size_t registerBound(const Bytecode& proto) {
  int bound = 0;
  const auto cover = [&bound](int reg) {
    if (reg >= 0) bound = std::max(bound, reg + 1);
  };
  for (const Instruction& in : proto.code) {
    cover(in.a);
    cover(in.b);
    if (in.c >= 0) cover(in.c);
    cover(in.d);
    cover(in.e);
    if (in.op == OpCode::CALL) cover(in.a + in.b);
  }
  return static_cast<std::size_t>(bound);
}

Liveness computeLiveness(const Bytecode& proto) {
  Liveness out;
  out.registers = registerBound(proto);
  const std::size_t count = proto.code.size();
  out.liveIn.assign(count, RegSet(out.registers));
  out.liveOut.assign(count, RegSet(out.registers));
  if (count == 0) return out;

  std::vector<RegSet> uses(count, RegSet(out.registers));
  std::vector<RegSet> defs(count, RegSet(out.registers));
  std::vector<int> reads;
  std::vector<int> writes;
  for (std::size_t k = 0; k < count; ++k) {
    instrUsesWrites(proto.code[k], reads, writes);
    for (int reg : reads) uses[k].add(reg);
    for (int reg : writes) defs[k].add(reg);
  }

  const auto successors = [&proto, count](std::size_t k) {
    std::vector<std::size_t> out;
    const Instruction& in = proto.code[k];
    switch (in.op) {
      case OpCode::HALT:
      case OpCode::RETURN:
        break;
      case OpCode::JMP:
        out.push_back(static_cast<std::size_t>(in.jump));
        break;
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE:
        if (k + 1 < count) out.push_back(k + 1);
        out.push_back(static_cast<std::size_t>(in.jump));
        break;
      default:
        if (k + 1 < count) out.push_back(k + 1);
        break;
    }
    return out;
  };

  bool changed = true;
  while (changed) {
    changed = false;
    for (std::size_t k = count; k-- > 0;) {
      RegSet liveOut(out.registers);
      for (std::size_t next : successors(k)) {
        if (next >= count) continue;
        liveOut.unite(out.liveIn[next]);
      }
      RegSet liveIn = uses[k];
      RegSet carried = liveOut;
      carried.subtract(defs[k]);
      liveIn.unite(carried);
      if (liveIn != out.liveIn[k] || liveOut != out.liveOut[k]) {
        out.liveIn[k] = liveIn;
        out.liveOut[k] = liveOut;
        changed = true;
      }
    }
  }
  return out;
}

}  // namespace oskel::native
