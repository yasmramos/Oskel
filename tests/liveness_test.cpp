// Tests for the AOT liveness analysis (src/frontend/native/liveness.cpp).
//
// The analysis decides whether a value can leave its 16-byte frame slot, so a
// wrong answer does not fail a build: it silently drops a value that is still
// needed. The operand table is therefore pinned one opcode at a time, and the
// dataflow is checked against hand-computed live sets on the three shapes that
// matter (straight line, branch, loop).

#ifdef NDEBUG
#undef NDEBUG
#endif

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <vector>

#include "native/liveness.h"

namespace {

Instruction ins(OpCode op, int a = 0, int b = 0, int c = 0) {
  Instruction in;
  in.op = op;
  in.a = a;
  in.b = b;
  in.c = c;
  return in;
}

std::vector<int> readsOf(const Instruction& in) {
  std::vector<int> reads;
  std::vector<int> writes;
  oskel::native::instrUsesWrites(in, reads, writes);
  return reads;
}

std::vector<int> writesOf(const Instruction& in) {
  std::vector<int> reads;
  std::vector<int> writes;
  oskel::native::instrUsesWrites(in, reads, writes);
  return writes;
}

bool sameSet(std::vector<int> actual, std::initializer_list<int> expected) {
  std::vector<int> want(expected);
  std::sort(actual.begin(), actual.end());
  std::sort(want.begin(), want.end());
  return actual == want;
}

Bytecode proto(std::initializer_list<Instruction> code) {
  Bytecode out;
  out.code.assign(code.begin(), code.end());
  return out;
}

std::vector<int> liveInAt(const oskel::native::Liveness& live, std::size_t index) {
  return live.liveIn.at(index).values();
}

std::vector<int> liveOutAt(const oskel::native::Liveness& live, std::size_t index) {
  return live.liveOut.at(index).values();
}

// One line per opcode: the operands it reads and the ones it writes. A new
// opcode cannot reach the compiler without landing here, because
// `instrUsesWrites` has no `default` branch and stops building.
void testOperandTable() {
  assert(sameSet(readsOf(ins(OpCode::LOADK, 3, 7)), {}));
  assert(sameSet(writesOf(ins(OpCode::LOADK, 3, 7)), {3}));

  assert(sameSet(readsOf(ins(OpCode::MOVE, 3, 4)), {4}));
  assert(sameSet(writesOf(ins(OpCode::MOVE, 3, 4)), {3}));

  const OpCode binary[] = {OpCode::ADD, OpCode::SUB,  OpCode::MUL, OpCode::DIV,  OpCode::MOD,
                           OpCode::POW, OpCode::BAND, OpCode::BOR, OpCode::BXOR, OpCode::SHL,
                           OpCode::SHR, OpCode::EQ,   OpCode::NEQ, OpCode::LT,   OpCode::LTE,
                           OpCode::GT,  OpCode::GTE,  OpCode::IN};
  for (OpCode op : binary) {
    assert(sameSet(readsOf(ins(op, 1, 2, 3)), {2, 3}));
    assert(sameSet(writesOf(ins(op, 1, 2, 3)), {1}));
  }

  assert(sameSet(readsOf(ins(OpCode::UNOP, 1, 2, 0)), {2}));
  assert(sameSet(writesOf(ins(OpCode::UNOP, 1, 2, 0)), {1}));

  assert(sameSet(readsOf(ins(OpCode::JMP)), {}));
  assert(sameSet(writesOf(ins(OpCode::JMP)), {}));

  for (OpCode op : {OpCode::JMP_IF_FALSE, OpCode::JMP_IF_TRUE}) {
    assert(sameSet(readsOf(ins(op, 5)), {5}));
    assert(sameSet(writesOf(ins(op, 5)), {}));
  }

  for (OpCode op : {OpCode::SETGLOBAL, OpCode::DECLLOCAL, OpCode::SETLOCAL, OpCode::SETUPVAL,
                    OpCode::RETURN, OpCode::ARENA_RELEASE}) {
    assert(sameSet(readsOf(ins(op, 6)), {6}));
    assert(sameSet(writesOf(ins(op, 6)), {}));
  }

  for (OpCode op : {OpCode::GETGLOBAL, OpCode::GETLOCAL, OpCode::CLOSURE, OpCode::GETUPVAL,
                    OpCode::NEWTABLE, OpCode::ARENA_MARK}) {
    assert(sameSet(readsOf(ins(op, 2)), {}));
    assert(sameSet(writesOf(ins(op, 2)), {2}));
  }

  // A call reads its callee and its whole argument window, and writes the
  // callee's slot back.
  assert(sameSet(readsOf(ins(OpCode::CALL, 2, 3)), {2, 3, 4, 5}));
  assert(sameSet(writesOf(ins(OpCode::CALL, 2, 3)), {2}));

  // A constant key (`c < 0`) is not a register, so it must not be read.
  assert(sameSet(readsOf(ins(OpCode::GETTABLE, 1, 2, 3)), {2, 3}));
  assert(sameSet(readsOf(ins(OpCode::GETTABLE, 1, 2, -1)), {2}));
  assert(sameSet(writesOf(ins(OpCode::GETTABLE, 1, 2, -1)), {1}));
  assert(sameSet(readsOf(ins(OpCode::SETTABLE, 1, 2, 3)), {1, 2, 3}));
  assert(sameSet(readsOf(ins(OpCode::SETTABLE, 1, 2, -2)), {1, 2}));

  // `ITER` reads the iterable and its cursor, and writes the item, the paired
  // value and the done flag.
  Instruction iter = ins(OpCode::ITER, 1, 2, 3);
  iter.d = 4;
  iter.e = 5;
  assert(sameSet(readsOf(iter), {2, 3}));
  assert(sameSet(writesOf(iter), {1, 4, 5}));
  Instruction noPair = ins(OpCode::ITER, 1, 2, 3);
  noPair.d = -1;
  noPair.e = 4;
  assert(sameSet(writesOf(noPair), {1, 4}));

  assert(sameSet(readsOf(ins(OpCode::HALT)), {}));
  assert(sameSet(writesOf(ins(OpCode::HALT)), {}));
}

void testStraightLine() {
  // R1 = 1; R2 = R1; R3 = R1 + R2; return R3
  Bytecode code = proto({
      ins(OpCode::LOADK, 1),
      ins(OpCode::MOVE, 2, 1),
      ins(OpCode::ADD, 3, 1, 2),
      ins(OpCode::RETURN, 3),
  });
  const oskel::native::Liveness live = oskel::native::computeLiveness(code);
  assert(live.registers >= 4);
  // Nothing is live on entry; the return value is live only into the RETURN.
  assert(liveInAt(live, 0).empty());
  assert(sameSet(liveOutAt(live, 2), {3}));
  assert(sameSet(liveInAt(live, 3), {3}));
  // R1 is dead after the ADD, so it is not live out of it.
  assert(!live.liveOut.at(2).test(1));
}

void testBranch() {
  // if R1 then R2 = R1 else R2 = 2; return R2
  Bytecode code = proto({
      ins(OpCode::JMP_IF_FALSE, 1),  // 0 -> 3
      ins(OpCode::MOVE, 2, 1),       // 1
      ins(OpCode::JMP),              // 2 -> 4
      ins(OpCode::LOADK, 2),         // 3
      ins(OpCode::RETURN, 2),        // 4
  });
  code.code[0].jump = 3;
  code.code[2].jump = 4;
  const oskel::native::Liveness live = oskel::native::computeLiveness(code);
  // R1 is read by the branch and by the true arm.
  assert(sameSet(liveInAt(live, 0), {1}));
  assert(sameSet(liveOutAt(live, 0), {1}));
  // Both arms leave R2 live into the return.
  assert(sameSet(liveOutAt(live, 1), {2}));
  assert(sameSet(liveOutAt(live, 3), {2}));
}

void testLoop() {
  // R1 = 0; loop: R1 = R1 + R2; if R1 < R3 then loop; return R1
  Bytecode code = proto({
      ins(OpCode::LOADK, 1),        // 0
      ins(OpCode::ADD, 1, 1, 2),    // 1  (R1 carries across the back edge)
      ins(OpCode::LT, 4, 1, 3),     // 2
      ins(OpCode::JMP_IF_TRUE, 4),  // 3 -> 1
      ins(OpCode::RETURN, 1),       // 4
  });
  code.code[3].jump = 1;
  const oskel::native::Liveness live = oskel::native::computeLiveness(code);
  // The accumulator and both loop operands are live across the back edge.
  assert(sameSet(liveInAt(live, 1), {1, 2, 3}));
  assert(sameSet(liveOutAt(live, 1), {1, 2, 3}));
  // The comparison result is not live past the branch.
  assert(!live.liveOut.at(3).test(4));
}

void testEmptyProto() {
  Bytecode code;
  const oskel::native::Liveness live = oskel::native::computeLiveness(code);
  assert(live.registers == 0);
  assert(live.liveIn.empty());
  assert(live.liveOut.empty());
}

}  // namespace

int main() {
  testOperandTable();
  testStraightLine();
  testBranch();
  testLoop();
  testEmptyProto();
  std::printf("liveness_test: ok\n");
  return 0;
}
