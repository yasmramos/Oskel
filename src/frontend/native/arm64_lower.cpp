#include "native/arm64_lower.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "native/arm64.h"
#include "native/lower.h"
#include "native/value.h"

namespace arm64 {
namespace {

constexpr int kRegFileBase = 19;  // x19 holds the register-file base
constexpr int kGlobalsBase = 22;  // x22 holds the globals-table base
constexpr int kMaxFileRegisters = 2047;  // kSlotSize * (n - 1) + kSlotPayload fits a scaled uoff

// The boxed value layout (see `native/value.h`): a slot is a tag word then a
// payload word, and every stride and payload offset below names these instead
// of repeating the number.
constexpr std::int64_t kSlotSize = static_cast<std::int64_t>(kAotValueSize);
constexpr std::int64_t kSlotPayload = static_cast<std::int64_t>(kAotValuePayloadOffset);

constexpr std::uint64_t kTagNil = static_cast<std::uint64_t>(AotTag::Nil);
constexpr std::uint64_t kTagBool = static_cast<std::uint64_t>(AotTag::Bool);
constexpr std::uint64_t kTagInt = static_cast<std::uint64_t>(AotTag::Int);
constexpr std::uint64_t kTagFloat = static_cast<std::uint64_t>(AotTag::Float);
constexpr std::uint64_t kTagDouble = static_cast<std::uint64_t>(AotTag::Double);
constexpr std::uint64_t kTagStr = static_cast<std::uint64_t>(AotTag::Str);
constexpr std::uint64_t kTagArray = static_cast<std::uint64_t>(AotTag::Array);
constexpr std::uint64_t kTagMap = static_cast<std::uint64_t>(AotTag::Map);
constexpr std::uint64_t kTagFunc = static_cast<std::uint64_t>(AotTag::Func);
constexpr std::uint64_t kTagUnset = static_cast<std::uint64_t>(AotTag::Unset);

// `add`/`sub` on sp by an arbitrary amount, split when the 12-bit immediate is
// too small.
void adjustStack(Encoder& e, std::uint32_t amount, bool add) {
  const std::uint32_t high = amount >> 12;
  const std::uint32_t low = amount & 0xFFFu;
  if (add) {
    if (high != 0) e.addImm(31, 31, high, true);
    if (low != 0) e.addImm(31, 31, low);
  } else {
    if (high != 0) e.subImm(31, 31, high, true);
    if (low != 0) e.subImm(31, 31, low);
  }
}

// `rd = rn + value` for any 32-bit value, split across the shifted immediate.
void addConstant(Encoder& e, int rd, int rn, std::uint32_t value) {
  const std::uint32_t high = value >> 12;
  const std::uint32_t low = value & 0xFFFu;
  if (high != 0) e.addImm(rd, rn, high, true);
  if (low != 0) e.addImm(rd, high != 0 ? rd : rn, low);
  if (high == 0 && low == 0) e.addImm(rd, rn, 0);
}

// A blob of bytes emitted after the code: a string constant (with its
// `AotString` header) or a message.
struct Blob {
  Encoder::Label label;
  std::string bytes;
};

struct Message {
  Encoder::Label label;
  std::string text;
};

// The runtime helpers a lowered program calls. Every label is bound by
// `lowerArm64Program`; `lowerArm64Chunk` leaves `Plan::rt` null and rejects the
// opcodes that need one.
struct Runtime {
  Encoder::Label write;
  Encoder::Label exit;
  Encoder::Label fail;
  Encoder::Label arityFail;
  Encoder::Label call;
  Encoder::Label closure;  // AotClosure* oskel_closure(void* code, long arity, long upvalueCount)
  Encoder::Label cellNew;  // AotValue* oskel_cell_new(AotValue v)
  Encoder::Label add;
  Encoder::Label sub;
  Encoder::Label mul;
  Encoder::Label div;
  Encoder::Label mod;
  Encoder::Label eq;
  Encoder::Label neq;
  Encoder::Label lt;
  Encoder::Label lte;
  Encoder::Label gt;
  Encoder::Label gte;
  Encoder::Label neg;
  Encoder::Label notOp;
  Encoder::Label bnot;
  Encoder::Label printBody;
  Encoder::Label formatDouble;
  Encoder::Label packRest;
  Encoder::Label arrayNew;   // AotArray* oskel_array_new(long capacity)
  Encoder::Label arrayGrow;  // void oskel_array_grow(AotArray* header, long needed)
  Encoder::Label arraySet;   // void oskel_array_set(AotArray*, long index, long tag, long payload)
  Encoder::Label arrayGet;   // (AotArray*, long index) -> x0 tag, x1 payload
  Encoder::Label mapNew;     // AotMap* oskel_map_new(long capacity)
  Encoder::Label mapGrow;    // void oskel_map_grow(AotMap* map, long needed)
  Encoder::Label mapGet;     // (AotMap*, AotString* key) -> x0 tag, x1 payload
  Encoder::Label mapSet;     // void oskel_map_set(AotMap*, AotString*, long tag, long payload)
  Encoder::Label strEq;      // long oskel_string_equal(AotString* a, AotString* b)
  Message notCallable;
  Message badArith;
  Message divZero;
  Message undefinedVar;
  Message printBad;
  Message indexFail;
  Message memberFail;
  Message boundsFail;
  Message lenMember;
  Message indexTypeFail;
  Message iterFail;
  Message mapKeyTypeFail;
};

struct Plan {
  const Runtime* rt = nullptr;
  const std::unordered_map<std::string, int>* globals = nullptr;
  std::vector<Encoder::Label>* stringLabels = nullptr;
  std::vector<Blob>* blobs = nullptr;
};

// The stack frame a proto runs in: the register file at x19, the locals at x20
// and, for a function, the `AotClosure*` it was entered with (the `self` slot)
// after the locals. A local a direct child captures holds a cell pointer
// instead of an inline `AotValue`, shared with every closure that captured it.
struct Frame {
  bool isRoot = true;
  int registers = 0;
  int localCount = 0;
  std::uint32_t fileBytes = 0;
  std::uint32_t localsBytes = 0;
  std::uint32_t selfOffset = 0;
  std::uint32_t frameBytes = 0;
  std::unordered_set<int> capturedSlots;
  const std::vector<Encoder::Label>* childLabels = nullptr;
  const std::vector<const Bytecode*>* children = nullptr;
  const std::vector<Encoder::Label>* displayLabels = nullptr;
  const Message* arity = nullptr;
};

Frame frameFor(const Bytecode& proto, bool isRoot, const std::vector<Encoder::Label>* childLabels,
               const std::vector<const Bytecode*>* children,
               const std::vector<Encoder::Label>* displayLabels, const Message* arity) {
  Frame frame;
  frame.isRoot = isRoot;
  frame.registers = proto.frameRegisters();
  if (frame.registers > kMaxFileRegisters) {
    throw LoweringError("arm64: " + std::to_string(frame.registers) +
                        " registers exceed the register-file addressing range");
  }
  frame.localCount = proto.frameLocals();
  for (const Instruction& ins : proto.code) {
    if (ins.op == OpCode::DECLLOCAL || ins.op == OpCode::SETLOCAL || ins.op == OpCode::GETLOCAL) {
      if (ins.b < 0) throw LoweringError("arm64: negative local index");
      if (ins.b + 1 > frame.localCount) frame.localCount = ins.b + 1;
    }
  }
  if (frame.localCount > kMaxFileRegisters + 1) {
    throw LoweringError("arm64: too many locals for the frame");
  }
  if (children != nullptr) {
    for (const Bytecode* child : *children) {
      for (const UpvalDesc& up : child->upvalues) {
        if (up.boxed) {
          throw LoweringError("arm64: boxed upvalues are not lowered yet");
        }
        if (up.inParentLocal) frame.capturedSlots.insert(up.index);
      }
    }
  }
  frame.fileBytes = static_cast<std::uint32_t>(kSlotSize * frame.registers);
  frame.localsBytes = static_cast<std::uint32_t>(kSlotSize * frame.localCount);
  frame.selfOffset = frame.fileBytes + frame.localsBytes;
  frame.frameBytes = frame.fileBytes + frame.localsBytes +
                       (isRoot ? 0u : static_cast<std::uint32_t>(kSlotSize));
  frame.childLabels = childLabels;
  frame.children = children;
  frame.displayLabels = displayLabels;
  frame.arity = arity;
  return frame;
}

struct GlobalPlan {
  std::unordered_map<std::string, int> slot;
  int count = 0;
  int printSlot = -1;
};

const std::string& nameOf(const Bytecode& proto, int index) {
  const Value& name = proto.constants.at(static_cast<std::size_t>(index));
  if (!name.isStr()) {
    throw LoweringError("arm64: global name is not a string constant");
  }
  return name.asStr();
}

Message addMessage(Encoder& e, std::vector<Blob>& blobs, std::string text) {
  Message message;
  message.label = e.newLabel();
  message.text = std::move(text);
  blobs.push_back(Blob{message.label, message.text});
  return message;
}

Encoder::Label addString(Encoder& e, std::vector<Blob>& blobs, const std::string& text) {
  Blob blob;
  blob.label = e.newLabel();
  blob.bytes.assign(8, '\0');
  const std::uint64_t length = text.size();
  for (int i = 0; i < 8; ++i) {
    blob.bytes[static_cast<std::size_t>(i)] = static_cast<char>((length >> (8 * i)) & 0xFFu);
  }
  blob.bytes += text;
  blobs.push_back(std::move(blob));
  return blobs.back().label;
}

void emitBlobs(Encoder& e, const std::vector<Blob>& blobs) {
  for (const Blob& blob : blobs) {
    e.align(8);
    e.bind(blob.label);
    e.rawBytes(blob.bytes);
  }
}

void emitStore(Encoder& e, int reg, int tagReg, int payloadReg) {
  e.strUoff(tagReg, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * reg));
  e.strUoff(payloadReg, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * reg + kSlotPayload));
}

// `adr x0, message; mov x1, len; b fail` -- a tail call, so the helper never
// returns and the stack is left for `exit` to discard.
void emitFailCall(Encoder& e, Encoder::Label fail, const Message& message) {
  e.adr(0, message.label);
  e.movImm64(1, message.text.size());
  e.b(fail);
}

// The arity guard keeps the caller's count in x1; move it out of the way before
// the message pointer and length take x0/x1, then tail-call the helper that
// appends `, got N`.
void emitArityFailCall(Encoder& e, Encoder::Label arityFail, const Message& message) {
  e.movReg(2, 1);
  e.adr(0, message.label);
  e.movImm64(1, message.text.size());
  e.b(arityFail);
}

void addOp(Encoder& e) { e.addReg(1, 1, 3); }
void subOp(Encoder& e) { e.subReg(1, 1, 3); }
void mulOp(Encoder& e) { e.mul(1, 1, 3); }

// Converts a validated numeric value in (tagReg, payloadReg) to d<fp>. An Int
// widens with `scvtf`; a Float/Double already carries the binary64 payload.
void emitNumberToDouble(Encoder& e, int fp, int tagReg, int payloadReg) {
  Encoder::Label asInt = e.newLabel();
  Encoder::Label done = e.newLabel();
  e.cmpImm(tagReg, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Eq, asInt);
  e.fmovToFp(fp, payloadReg);
  e.b(done);
  e.bind(asInt);
  e.scvtf(fp, payloadReg);
  e.bind(done);
}

// Branches to `bad` unless `tagReg` holds Int, Float or Double.
void emitRequireNumber(Encoder& e, int tagReg, Encoder::Label bad) {
  Encoder::Label ok = e.newLabel();
  e.cmpImm(tagReg, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Eq, ok);
  e.cmpImm(tagReg, static_cast<std::uint32_t>(kTagFloat));
  e.bCond(Encoder::Eq, ok);
  e.cmpImm(tagReg, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, ok);
  e.b(bad);
  e.bind(ok);
}

// ADD/SUB/MUL: the int/int fast path keeps the wrapping integer arithmetic;
// any Float/Double operand promotes to binary64, and a result that stays in
// binary32 is rounded back (`fcvtToSingle`/`fcvtToDouble`), matching the VM's
// `makeNumeric`.
void emitNumericBinary(Encoder& e, Encoder::Label label, const Runtime& rt, const Message& message,
                       void (*intOp)(Encoder&), void (*fpOp)(Encoder&)) {
  Encoder::Label bad = e.newLabel();
  Encoder::Label numeric = e.newLabel();
  Encoder::Label doubleResult = e.newLabel();
  e.bind(label);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  intOp(e);
  e.movz(0, static_cast<std::uint16_t>(kTagInt));
  e.ret();
  e.bind(numeric);
  emitRequireNumber(e, 0, bad);
  emitRequireNumber(e, 2, bad);
  emitNumberToDouble(e, 0, 0, 1);
  emitNumberToDouble(e, 1, 2, 3);
  fpOp(e);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, doubleResult);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, doubleResult);
  e.fcvtToSingle(0, 0);
  e.fcvtToDouble(0, 0);
  e.fmovFromFp(1, 0);
  e.movz(0, static_cast<std::uint16_t>(kTagFloat));
  e.ret();
  e.bind(doubleResult);
  e.fmovFromFp(1, 0);
  e.movz(0, static_cast<std::uint16_t>(kTagDouble));
  e.ret();
  e.bind(bad);
  emitFailCall(e, rt.fail, message);
}

void emitDiv(Encoder& e, const Runtime& rt) {
  Encoder::Label bad = e.newLabel();
  Encoder::Label numeric = e.newLabel();
  Encoder::Label zero = e.newLabel();
  Encoder::Label doubleResult = e.newLabel();
  e.bind(rt.div);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  e.cbz(3, zero);
  e.sdiv(1, 1, 3);
  e.movz(0, static_cast<std::uint16_t>(kTagInt));
  e.ret();
  e.bind(numeric);
  emitRequireNumber(e, 0, bad);
  emitRequireNumber(e, 2, bad);
  emitNumberToDouble(e, 0, 0, 1);
  emitNumberToDouble(e, 1, 2, 3);
  e.fcmpZero(1);
  e.bCond(Encoder::Eq, zero);
  e.fdiv(0, 0, 1);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, doubleResult);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, doubleResult);
  e.fcvtToSingle(0, 0);
  e.fcvtToDouble(0, 0);
  e.fmovFromFp(1, 0);
  e.movz(0, static_cast<std::uint16_t>(kTagFloat));
  e.ret();
  e.bind(doubleResult);
  e.fmovFromFp(1, 0);
  e.movz(0, static_cast<std::uint16_t>(kTagDouble));
  e.ret();
  e.bind(bad);
  emitFailCall(e, rt.fail, rt.badArith);
  e.bind(zero);
  emitFailCall(e, rt.fail, rt.divZero);
}

// `%` on a float/double calls libSystem's `fmod`, which is `std::fmod` (the
// truncated remainder, sign of the dividend). The rank has to survive the call,
// so it is parked in x19 and the helper keeps a frame.
std::size_t emitMod(Encoder& e, const Runtime& rt) {
  Encoder::Label bad = e.newLabel();
  Encoder::Label numeric = e.newLabel();
  Encoder::Label zero = e.newLabel();
  Encoder::Label doubleResult = e.newLabel();
  Encoder::Label callFmod = e.newLabel();
  Encoder::Label setDouble = e.newLabel();
  e.bind(rt.mod);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  e.cbz(3, zero);
  e.sdiv(4, 1, 3);
  e.msub(1, 4, 3, 1);
  e.movz(0, static_cast<std::uint16_t>(kTagInt));
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  e.bind(numeric);
  emitRequireNumber(e, 0, bad);
  emitRequireNumber(e, 2, bad);
  emitNumberToDouble(e, 0, 0, 1);
  emitNumberToDouble(e, 1, 2, 3);
  e.fcmpZero(1);
  e.bCond(Encoder::Eq, zero);
  e.movz(19, 0);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, setDouble);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Ne, callFmod);
  e.bind(setDouble);
  e.movz(19, 1);
  e.bind(callFmod);
  const std::size_t fmodCall = e.blExternal();
  e.cbnz(19, doubleResult);
  e.fcvtToSingle(0, 0);
  e.fcvtToDouble(0, 0);
  e.fmovFromFp(1, 0);
  e.movz(0, static_cast<std::uint16_t>(kTagFloat));
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  e.bind(doubleResult);
  e.fmovFromFp(1, 0);
  e.movz(0, static_cast<std::uint16_t>(kTagDouble));
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  e.bind(bad);
  emitFailCall(e, rt.fail, rt.badArith);
  e.bind(zero);
  emitFailCall(e, rt.fail, rt.divZero);
  return fmodCall;
}

// The VM lowers `<=` to `!lessThan(b, a)` and `>=` to `!lessThan(a, b)`, so an
// unordered pair answers true for those two (the same quirk the x86-64 backend
// reproduces with `setae`). `MI` is the ordered less-than and `PL` its negation.
void emitCompare(Encoder& e, Encoder::Label label, const Runtime& rt, const Message& message,
                 Encoder::Cond cond) {
  Encoder::Label bad = e.newLabel();
  Encoder::Label numeric = e.newLabel();
  e.bind(label);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  e.cmpReg(1, 3);
  e.cset(1, cond);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();
  e.bind(numeric);
  emitRequireNumber(e, 0, bad);
  emitRequireNumber(e, 2, bad);
  emitNumberToDouble(e, 0, 0, 1);
  emitNumberToDouble(e, 1, 2, 3);
  if (cond == Encoder::Lt) {
    e.fcmp(0, 1);
    e.cset(1, Encoder::Mi);
  } else if (cond == Encoder::Gt) {
    e.fcmp(1, 0);
    e.cset(1, Encoder::Mi);
  } else if (cond == Encoder::Le) {
    e.fcmp(1, 0);
    e.cset(1, Encoder::Pl);
  } else {
    e.fcmp(0, 1);
    e.cset(1, Encoder::Pl);
  }
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();
  e.bind(bad);
  emitFailCall(e, rt.fail, message);
}

// R[a] == R[b] (or !=): ints, bools and functions compare by value, nil equals
// nil, strings byte for byte, and a pair of different scalar types answers
// false (true for `!=`) exactly like the VM's structural `==`. A float, a
// double or a container is not comparable yet and fails at run time rather than
// answering a wrong `false`.
void emitEquality(Encoder& e, Encoder::Label label, const Runtime& rt, Encoder::Cond cond,
                  std::uint64_t nilResult) {
  Encoder::Label valueCase = e.newLabel();
  Encoder::Label nilCase = e.newLabel();
  Encoder::Label strCase = e.newLabel();
  Encoder::Label different = e.newLabel();
  Encoder::Label scalarPair = e.newLabel();
  Encoder::Label byteLoop = e.newLabel();
  Encoder::Label strEqual = e.newLabel();
  Encoder::Label notEqual = e.newLabel();
  Encoder::Label numericCase = e.newLabel();
  Encoder::Label leftNumber = e.newLabel();
  Encoder::Label unsupported = e.newLabel();
  e.bind(label);
  e.cmpReg(0, 2);
  e.bCond(Encoder::Ne, different);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Eq, valueCase);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagBool));
  e.bCond(Encoder::Eq, valueCase);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFunc));
  e.bCond(Encoder::Eq, valueCase);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagNil));
  e.bCond(Encoder::Eq, nilCase);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagStr));
  e.bCond(Encoder::Eq, strCase);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFloat));
  e.bCond(Encoder::Eq, numericCase);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, numericCase);
  e.b(unsupported);

  e.bind(valueCase);
  e.cmpReg(1, 3);
  e.cset(1, cond);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();

  e.bind(nilCase);
  e.movImm64(1, nilResult);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();

  // Both operands are `AotString`: an 8-byte length followed by the bytes.
  e.bind(strCase);
  e.ldrUoff(9, 1, 0);   // x9 = len(a)
  e.ldrUoff(10, 3, 0);  // x10 = len(b)
  e.cmpReg(9, 10);
  e.bCond(Encoder::Ne, notEqual);
  e.movz(11, 0);  // index
  e.bind(byteLoop);
  e.cmpReg(11, 9);
  e.bCond(Encoder::Eq, strEqual);
  e.addReg(14, 1, 11);
  e.addReg(15, 3, 11);
  e.ldrb(12, 14, 8);
  e.ldrb(13, 15, 8);
  e.cmpReg(12, 13);
  e.bCond(Encoder::Ne, notEqual);
  e.addImm(11, 11, 1);
  e.b(byteLoop);

  e.bind(strEqual);
  e.movz(1, cond == Encoder::Eq ? 1 : 0);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();

  e.bind(notEqual);
  e.movz(1, cond == Encoder::Eq ? 0 : 1);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();

  // Different tags: a number compares numerically with another number, while a
  // Float/Double against a non-number is simply unequal (the VM's `equals`
  // answers false for two different types). Containers stay unsupported.
  e.bind(different);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Eq, leftNumber);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFloat));
  e.bCond(Encoder::Eq, leftNumber);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, leftNumber);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagBool));
  e.bCond(Encoder::Eq, scalarPair);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFunc));
  e.bCond(Encoder::Eq, scalarPair);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagNil));
  e.bCond(Encoder::Eq, scalarPair);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagStr));
  e.bCond(Encoder::Eq, scalarPair);
  e.b(unsupported);
  e.bind(leftNumber);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Eq, numericCase);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagFloat));
  e.bCond(Encoder::Eq, numericCase);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, numericCase);
  e.b(scalarPair);
  e.bind(scalarPair);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Eq, notEqual);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagBool));
  e.bCond(Encoder::Eq, notEqual);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagFunc));
  e.bCond(Encoder::Eq, notEqual);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagNil));
  e.bCond(Encoder::Eq, notEqual);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagStr));
  e.bCond(Encoder::Eq, notEqual);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagFloat));
  e.bCond(Encoder::Eq, notEqual);
  e.cmpImm(2, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, notEqual);
  e.b(unsupported);

  e.bind(numericCase);
  emitRequireNumber(e, 0, unsupported);
  emitRequireNumber(e, 2, unsupported);
  emitNumberToDouble(e, 0, 0, 1);
  emitNumberToDouble(e, 1, 2, 3);
  e.fcmp(0, 1);
  e.cset(1, cond);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();

  e.bind(unsupported);
  emitFailCall(e, rt.fail, rt.badArith);
}

void emitNeg(Encoder& e, const Runtime& rt) {
  Encoder::Label bad = e.newLabel();
  Encoder::Label numeric = e.newLabel();
  Encoder::Label fp = e.newLabel();
  e.bind(rt.neg);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, numeric);
  e.neg(1, 1);
  e.movz(0, static_cast<std::uint16_t>(kTagInt));
  e.ret();
  e.bind(numeric);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFloat));
  e.bCond(Encoder::Eq, fp);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, fp);
  e.b(bad);
  e.bind(fp);
  e.fmovToFp(0, 1);
  e.fneg(0, 0);
  e.fmovFromFp(1, 0);
  e.ret();
  e.bind(bad);
  emitFailCall(e, rt.fail, rt.badArith);
}

void emitNot(Encoder& e, const Runtime& rt) {
  Encoder::Label notBool = e.newLabel();
  Encoder::Label falseCase = e.newLabel();
  e.bind(rt.notOp);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagBool));
  e.bCond(Encoder::Ne, notBool);
  e.cmpImm(1, 0);
  e.cset(1, Encoder::Eq);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();
  e.bind(notBool);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagNil));
  e.bCond(Encoder::Ne, falseCase);
  e.movz(1, 1);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();
  e.bind(falseCase);
  e.movz(1, 0);
  e.movz(0, static_cast<std::uint16_t>(kTagBool));
  e.ret();
}

void emitBnot(Encoder& e, const Runtime& rt) {
  Encoder::Label bad = e.newLabel();
  e.bind(rt.bnot);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Ne, bad);
  e.mvn(1, 1);
  e.movz(0, static_cast<std::uint16_t>(kTagInt));
  e.ret();
  e.bind(bad);
  emitFailCall(e, rt.fail, rt.badArith);
}

// `AotValue oskel_call(AotValue callee, long argc, AotValue* args)` with the
// tag in x0, the closure in x1, the count in x2 and the window in x3. A
// function is entered with the lowering's own convention `(args, argc, self)`.
void emitCall(Encoder& e, const Runtime& rt) {
  Encoder::Label bad = e.newLabel();
  e.bind(rt.call);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFunc));
  e.bCond(Encoder::Ne, bad);
  e.movReg(9, 1);       // closure
  e.ldrUoff(10, 9, 0);  // code
  e.movReg(0, 3);       // args
  e.movReg(1, 2);       // argc
  e.movReg(2, 9);       // self
  e.blr(10);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  e.bind(bad);
  e.ldpPost(29, 30, 31, 2);
  emitFailCall(e, rt.fail, rt.notCallable);
}

// `print` over the scalar values the lowering supports: `str`, `int`, `bool`
// and `nil`. Arguments are separated by a space and the line ends with `\n`,
// exactly like the VM's builtin.
void emitPrint(Encoder& e, const Runtime& rt, const Message& space, const Message& newline,
               const Message& trueText, const Message& falseText, const Message& nilText,
               const Message& fnText) {
  Encoder::Label loop = e.newLabel();
  Encoder::Label done = e.newLabel();
  Encoder::Label noSpace = e.newLabel();
  Encoder::Label printStr = e.newLabel();
  Encoder::Label printInt = e.newLabel();
  Encoder::Label printBool = e.newLabel();
  Encoder::Label printNil = e.newLabel();
  Encoder::Label printFunc = e.newLabel();
  Encoder::Label printFuncPlain = e.newLabel();
  Encoder::Label printNumber = e.newLabel();
  Encoder::Label printFalse = e.newLabel();
  Encoder::Label printLiteral = e.newLabel();
  Encoder::Label printBad = e.newLabel();
  Encoder::Label next = e.newLabel();
  Encoder::Label positive = e.newLabel();
  Encoder::Label digits = e.newLabel();
  Encoder::Label digitLoop = e.newLabel();
  Encoder::Label noSign = e.newLabel();

  e.bind(rt.printBody);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.subImm(31, 31, 64);  // the decimal buffer
  e.movReg(19, 0);       // args
  e.movReg(20, 1);       // argc
  e.movz(21, 0);         // index

  e.bind(loop);
  e.cmpReg(21, 20);
  e.bCond(Encoder::Ge, done);
  e.cbz(21, noSpace);
  e.movz(0, 1);
  e.adr(1, space.label);
  e.movImm64(2, space.text.size());
  e.bl(rt.write);
  e.bind(noSpace);
  e.lslImm(9, 21, 4);
  e.addReg(9, 19, 9);
  e.ldrUoff(0, 9, 0);
  e.ldrUoff(1, 9, 8);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagStr));
  e.bCond(Encoder::Eq, printStr);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagInt));
  e.bCond(Encoder::Eq, printInt);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagBool));
  e.bCond(Encoder::Eq, printBool);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagNil));
  e.bCond(Encoder::Eq, printNil);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFunc));
  e.bCond(Encoder::Eq, printFunc);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFloat));
  e.bCond(Encoder::Eq, printNumber);
  e.cmpImm(0, static_cast<std::uint32_t>(kTagDouble));
  e.bCond(Encoder::Eq, printNumber);
  e.b(printBad);
  e.bind(next);
  e.addImm(21, 21, 1);
  e.b(loop);

  e.bind(done);
  e.movz(0, 1);
  e.adr(1, newline.label);
  e.movImm64(2, newline.text.size());
  e.bl(rt.write);
  e.movz(0, 0);
  e.movz(1, 0);
  e.addImm(31, 31, 64);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();

  e.bind(printStr);
  e.movReg(9, 1);
  e.ldrUoff(2, 9, 0);  // length
  e.addImm(1, 9, 8);   // bytes
  e.movz(0, 1);
  e.bl(rt.write);
  e.b(next);

  e.bind(printInt);
  e.addImm(10, 31, 64);  // end of the buffer
  e.movReg(11, 10);      // cursor
  e.movReg(12, 1);       // value
  e.cmpImm(12, 0);
  e.bCond(Encoder::Ge, positive);
  e.movz(13, 1);
  e.neg(12, 12);
  e.b(digits);
  e.bind(positive);
  e.movz(13, 0);
  e.bind(digits);
  e.movz(14, 10);
  e.bind(digitLoop);
  e.udiv(15, 12, 14);
  e.msub(16, 15, 14, 12);
  e.addImm(16, 16, 48);
  e.subImm(11, 11, 1);
  e.strb(16, 11, 0);
  e.movReg(12, 15);
  e.cbnz(12, digitLoop);
  e.cbz(13, noSign);
  e.subImm(11, 11, 1);
  e.movz(16, 45);  // '-'
  e.strb(16, 11, 0);
  e.bind(noSign);
  e.movReg(1, 11);
  e.subReg(2, 10, 11);
  e.movz(0, 1);
  e.bl(rt.write);
  e.b(next);

  e.bind(printBool);
  e.cbz(1, printFalse);
  e.adr(1, trueText.label);
  e.movImm64(2, trueText.text.size());
  e.b(printLiteral);
  e.bind(printFalse);
  e.adr(1, falseText.label);
  e.movImm64(2, falseText.text.size());
  e.bind(printLiteral);
  e.movz(0, 1);
  e.bl(rt.write);
  e.b(next);

  e.bind(printNil);
  e.adr(1, nilText.label);
  e.movImm64(2, nilText.text.size());
  e.movz(0, 1);
  e.bl(rt.write);
  e.b(next);

  // A function renders the `AotString` display the closure carries (`<fn name>`);
  // a closure built without one (the seeded `print`) falls back to `<fn>`.
  e.bind(printFunc);
  e.ldrUoff(9, 1, 24);
  e.cbz(9, printFuncPlain);
  e.ldrUoff(2, 9, 0);
  e.addImm(1, 9, 8);
  e.movz(0, 1);
  e.bl(rt.write);
  e.b(next);

  e.bind(printFuncPlain);
  e.adr(1, fnText.label);
  e.movImm64(2, fnText.text.size());
  e.movz(0, 1);
  e.bl(rt.write);
  e.b(next);

  // A Float/Double renders through the shortest round-trip formatter into the
  // frame's 64-byte scratch buffer.
  e.bind(printNumber);
  e.addImm(2, 31, 0);
  e.bl(rt.formatDouble);
  e.movReg(2, 0);
  e.addImm(1, 31, 0);
  e.movz(0, 1);
  e.bl(rt.write);
  e.b(next);

  e.bind(printBad);
  emitFailCall(e, rt.fail, rt.printBad);
}

struct FormatCalls {
  std::size_t snprintfCall = 0;
  std::size_t strtodCall = 0;
  std::size_t strtofCall = 0;
};

// long oskel_format_double(long tag, long payload, char* out)
//
// Writes the shortest round-trip text for a Float/Double and returns its length.
// The significant digits come from libSystem's correctly rounded `%.*g`, tried
// at increasing precision until the text parses back to the same bits (`strtof`
// for a Float, `strtod` for a Double); the fixed and scientific forms are then
// rebuilt here so the presentation follows `std::to_chars` (the shorter of the
// two, fixed on a tie) instead of `%g`'s rule.
FormatCalls emitFormatDouble(Encoder& e, Encoder::Label label, const Message& fmt) {
  FormatCalls calls;
  Encoder::Label special = e.newLabel();
  Encoder::Label finite = e.newLabel();
  Encoder::Label zero = e.newLabel();
  Encoder::Label zeroBody = e.newLabel();
  Encoder::Label infBody = e.newLabel();
  Encoder::Label nanPath = e.newLabel();
  Encoder::Label limitSet = e.newLabel();
  Encoder::Label loop = e.newLabel();
  Encoder::Label parseDouble = e.newLabel();
  Encoder::Label nextP = e.newLabel();
  Encoder::Label found = e.newLabel();
  Encoder::Label parseLoop = e.newLabel();
  Encoder::Label parseDone = e.newLabel();
  Encoder::Label expStart = e.newLabel();
  Encoder::Label expPlus = e.newLabel();
  Encoder::Label expLoop = e.newLabel();
  Encoder::Label dot = e.newLabel();
  Encoder::Label noFrac = e.newLabel();
  Encoder::Label stripLead = e.newLabel();
  Encoder::Label leadDone = e.newLabel();
  Encoder::Label shiftLoop = e.newLabel();
  Encoder::Label shiftDone = e.newLabel();
  Encoder::Label stripTrail = e.newLabel();
  Encoder::Label trailDone = e.newLabel();
  Encoder::Label fixedKGe = e.newLabel();
  Encoder::Label fixedKPos = e.newLabel();
  Encoder::Label fixedKNeg = e.newLabel();
  Encoder::Label fixDigitsLoop = e.newLabel();
  Encoder::Label fixDigitsDone = e.newLabel();
  Encoder::Label fixZeroLoop = e.newLabel();
  Encoder::Label fixIntLoop = e.newLabel();
  Encoder::Label fixDot = e.newLabel();
  Encoder::Label fixFracLoop = e.newLabel();
  Encoder::Label fixNegZeros = e.newLabel();
  Encoder::Label fixNegDigits = e.newLabel();
  Encoder::Label fixNegLoop = e.newLabel();
  Encoder::Label fixedEnd = e.newLabel();
  Encoder::Label sciEnd = e.newLabel();
  Encoder::Label sciFrac = e.newLabel();
  Encoder::Label sciExp = e.newLabel();
  Encoder::Label sciPos = e.newLabel();
  Encoder::Label sciAbs = e.newLabel();
  Encoder::Label sciWidth = e.newLabel();
  Encoder::Label sciPow = e.newLabel();
  Encoder::Label sciPowDone = e.newLabel();
  Encoder::Label sciEmit = e.newLabel();
  Encoder::Label useSci = e.newLabel();
  Encoder::Label copy = e.newLabel();
  Encoder::Label copyBody = e.newLabel();
  Encoder::Label copyLoop = e.newLabel();
  Encoder::Label finish = e.newLabel();

  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.stpPre(23, 24, 31, -2);
  e.stpPre(25, 26, 31, -2);
  e.stpPre(27, 28, 31, -2);
  e.subImm(31, 31, 928);
  e.movReg(19, 2);  // out
  e.movReg(20, 1);  // bits
  e.cmpImm(0, static_cast<std::uint32_t>(kTagFloat));
  e.cset(21, Encoder::Eq);  // isFloat
  e.lsrImm(28, 20, 63);     // sign
  e.addImm(22, 31, 0);      // snprintf buffer (sp)
  e.addImm(23, 31, 64);     // digits
  e.addImm(24, 31, 128);    // fixed text
  e.addImm(25, 31, 528);    // scientific text

  // Exponent and fraction of the binary64 payload.
  e.lsrImm(9, 20, 52);
  e.movz(10, 0x7FF);
  e.andReg(9, 9, 10);
  e.lslImm(10, 20, 12);
  e.lsrImm(10, 10, 12);
  e.cmpImm(9, 0x7FF);
  e.bCond(Encoder::Eq, special);
  e.cbnz(9, finite);
  e.cbnz(10, finite);
  e.b(zero);

  e.bind(finite);
  // The binary32 bits a Float payload widens from, for the strtof round trip.
  e.fmovToFp(0, 20);
  e.fcvtToSingle(0, 0);
  e.fmovFromFp32(27, 0);

  e.movz(26, 1);  // precision
  e.bind(loop);
  e.movReg(0, 22);
  e.movz(1, 64);
  e.adr(2, fmt.label);
  e.movReg(3, 26);
  e.fmovToFp(0, 20);
  calls.snprintfCall = e.blExternal();
  e.movReg(0, 22);
  e.movz(1, 0);
  e.cbz(21, parseDouble);
  calls.strtofCall = e.blExternal();
  e.fmovFromFp32(9, 0);
  e.cmpReg(9, 27);
  e.bCond(Encoder::Eq, found);
  e.b(nextP);
  e.bind(parseDouble);
  calls.strtodCall = e.blExternal();
  e.fmovFromFp(9, 0);
  e.cmpReg(9, 20);
  e.bCond(Encoder::Eq, found);
  e.bind(nextP);
  e.addImm(26, 26, 1);
  e.movz(12, 9);
  e.cbnz(21, limitSet);
  e.movz(12, 17);
  e.bind(limitSet);
  e.cmpReg(26, 12);
  e.bCond(Encoder::Le, loop);
  e.b(found);

  // Parse the `%g` text into raw digits, their count and the decimal exponent
  // k (value = 0.d0d1... * 10^k). The sign is taken from the bits, not the text.
  e.bind(found);
  e.movz(8, 0);   // cursor
  e.movz(10, 0);  // digit count
  e.movz(11, 0);  // fraction digits
  e.movz(12, 0);  // exponent
  e.movz(13, 1);  // exponent sign
  e.movz(14, 0);  // seen dot
  e.addReg(16, 22, 8);
  e.ldrb(9, 16, 0);
  e.cmpImm(9, '-');
  e.bCond(Encoder::Ne, parseLoop);
  e.movz(8, 1);
  e.bind(parseLoop);
  e.addReg(16, 22, 8);
  e.ldrb(9, 16, 0);
  e.cbz(9, parseDone);
  e.cmpImm(9, 'e');
  e.bCond(Encoder::Eq, expStart);
  e.cmpImm(9, 'E');
  e.bCond(Encoder::Eq, expStart);
  e.cmpImm(9, '.');
  e.bCond(Encoder::Eq, dot);
  e.subImm(9, 9, '0');
  e.addReg(16, 23, 10);
  e.strb(9, 16, 0);
  e.addImm(10, 10, 1);
  e.cbz(14, noFrac);
  e.addImm(11, 11, 1);
  e.bind(noFrac);
  e.addImm(8, 8, 1);
  e.b(parseLoop);
  e.bind(dot);
  e.movz(14, 1);
  e.addImm(8, 8, 1);
  e.b(parseLoop);
  e.bind(expStart);
  e.addImm(8, 8, 1);
  e.addReg(16, 22, 8);
  e.ldrb(9, 16, 0);
  e.cmpImm(9, '-');
  e.bCond(Encoder::Ne, expPlus);
  e.movn(13, 0);
  e.addImm(8, 8, 1);
  e.b(expLoop);
  e.bind(expPlus);
  e.cmpImm(9, '+');
  e.bCond(Encoder::Ne, expLoop);
  e.addImm(8, 8, 1);
  e.bind(expLoop);
  e.addReg(16, 22, 8);
  e.ldrb(9, 16, 0);
  e.cbz(9, parseDone);
  e.subImm(9, 9, '0');
  e.movz(16, 10);
  e.mul(12, 12, 16);
  e.addReg(12, 12, 9);
  e.addImm(8, 8, 1);
  e.b(expLoop);

  e.bind(parseDone);
  // Strip leading zeros, then move the significant digits to digits[0..].
  e.movz(8, 0);
  e.bind(stripLead);
  e.subImm(16, 10, 1);
  e.cmpReg(8, 16);
  e.bCond(Encoder::Ge, leadDone);
  e.addReg(16, 23, 8);
  e.ldrb(9, 16, 0);
  e.cbnz(9, leadDone);
  e.addImm(8, 8, 1);
  e.b(stripLead);
  e.bind(leadDone);
  e.movz(16, 0);
  e.bind(shiftLoop);
  e.cmpReg(16, 10);
  e.bCond(Encoder::Ge, shiftDone);
  e.addReg(17, 8, 16);
  e.addReg(17, 23, 17);
  e.ldrb(9, 17, 0);
  e.addReg(17, 23, 16);
  e.strb(9, 17, 0);
  e.addImm(16, 16, 1);
  e.b(shiftLoop);
  e.bind(shiftDone);
  e.subReg(10, 10, 8);
  e.bind(stripTrail);
  e.cmpImm(10, 1);
  e.bCond(Encoder::Le, trailDone);
  e.subImm(16, 10, 1);
  e.addReg(16, 23, 16);
  e.ldrb(9, 16, 0);
  e.cbnz(9, trailDone);
  e.subImm(10, 10, 1);
  e.b(stripTrail);
  e.bind(trailDone);
  e.mul(12, 12, 13);
  e.addReg(9, 10, 12);
  e.subReg(9, 9, 11);  // k

  // Fixed form into text.
  e.movz(12, 0);
  e.cmpReg(9, 10);
  e.bCond(Encoder::Ge, fixedKGe);
  e.cmpImm(9, 0);
  e.bCond(Encoder::Le, fixedKNeg);
  e.b(fixedKPos);

  e.bind(fixedKGe);
  e.movz(16, 0);
  e.bind(fixDigitsLoop);
  e.cmpReg(16, 10);
  e.bCond(Encoder::Ge, fixDigitsDone);
  e.addReg(17, 23, 16);
  e.ldrb(13, 17, 0);
  e.addImm(13, 13, '0');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.addImm(16, 16, 1);
  e.b(fixDigitsLoop);
  e.bind(fixDigitsDone);
  e.subReg(16, 9, 10);
  e.bind(fixZeroLoop);
  e.cbz(16, fixedEnd);
  e.movz(13, '0');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.subImm(16, 16, 1);
  e.b(fixZeroLoop);

  e.bind(fixedKPos);
  e.movz(16, 0);
  e.bind(fixIntLoop);
  e.cmpReg(16, 9);
  e.bCond(Encoder::Ge, fixDot);
  e.addReg(17, 23, 16);
  e.ldrb(13, 17, 0);
  e.addImm(13, 13, '0');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.addImm(16, 16, 1);
  e.b(fixIntLoop);
  e.bind(fixDot);
  e.movz(13, '.');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.bind(fixFracLoop);
  e.cmpReg(16, 10);
  e.bCond(Encoder::Ge, fixedEnd);
  e.addReg(17, 23, 16);
  e.ldrb(13, 17, 0);
  e.addImm(13, 13, '0');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.addImm(16, 16, 1);
  e.b(fixFracLoop);

  e.bind(fixedKNeg);
  e.movz(13, '0');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.movz(13, '.');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.neg(16, 9);
  e.bind(fixNegZeros);
  e.cbz(16, fixNegDigits);
  e.movz(13, '0');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.subImm(16, 16, 1);
  e.b(fixNegZeros);
  e.bind(fixNegDigits);
  e.movz(16, 0);
  e.bind(fixNegLoop);
  e.cmpReg(16, 10);
  e.bCond(Encoder::Ge, fixedEnd);
  e.addReg(17, 23, 16);
  e.ldrb(13, 17, 0);
  e.addImm(13, 13, '0');
  e.addReg(17, 24, 12);
  e.strb(13, 17, 0);
  e.addImm(12, 12, 1);
  e.addImm(16, 16, 1);
  e.b(fixNegLoop);

  // Scientific form into text2.
  e.bind(fixedEnd);
  e.movz(13, 0);
  e.ldrb(14, 23, 0);
  e.addImm(14, 14, '0');
  e.addReg(17, 25, 13);
  e.strb(14, 17, 0);
  e.addImm(13, 13, 1);
  e.cmpImm(10, 1);
  e.bCond(Encoder::Le, sciExp);
  e.movz(14, '.');
  e.addReg(17, 25, 13);
  e.strb(14, 17, 0);
  e.addImm(13, 13, 1);
  e.movz(16, 1);
  e.bind(sciFrac);
  e.cmpReg(16, 10);
  e.bCond(Encoder::Ge, sciExp);
  e.addReg(17, 23, 16);
  e.ldrb(14, 17, 0);
  e.addImm(14, 14, '0');
  e.addReg(17, 25, 13);
  e.strb(14, 17, 0);
  e.addImm(13, 13, 1);
  e.addImm(16, 16, 1);
  e.b(sciFrac);
  e.bind(sciExp);
  e.movz(14, 'e');
  e.addReg(17, 25, 13);
  e.strb(14, 17, 0);
  e.addImm(13, 13, 1);
  e.subImm(9, 9, 1);
  e.cmpImm(9, 0);
  e.bCond(Encoder::Ge, sciPos);
  e.movz(14, '-');
  e.addReg(17, 25, 13);
  e.strb(14, 17, 0);
  e.addImm(13, 13, 1);
  e.neg(9, 9);
  e.b(sciAbs);
  e.bind(sciPos);
  e.movz(14, '+');
  e.addReg(17, 25, 13);
  e.strb(14, 17, 0);
  e.addImm(13, 13, 1);
  e.bind(sciAbs);
  e.movz(15, 2);
  e.cmpImm(9, 100);
  e.bCond(Encoder::Lt, sciWidth);
  e.movz(15, 3);
  e.bind(sciWidth);
  e.movz(16, 1);
  e.movz(17, 10);
  e.subImm(18, 15, 1);
  e.bind(sciPow);
  e.cbz(18, sciPowDone);
  e.mul(16, 16, 17);
  e.subImm(18, 18, 1);
  e.b(sciPow);
  e.bind(sciPowDone);
  e.bind(sciEmit);
  e.cbz(15, sciEnd);
  e.udiv(0, 9, 16);
  e.msub(9, 0, 16, 9);
  e.addImm(0, 0, '0');
  e.addReg(1, 25, 13);
  e.strb(0, 1, 0);
  e.addImm(13, 13, 1);
  e.udiv(16, 16, 17);
  e.subImm(15, 15, 1);
  e.b(sciEmit);

  e.bind(sciEnd);
  e.cmpReg(12, 13);
  e.bCond(Encoder::Gt, useSci);
  e.movReg(1, 24);
  e.movReg(2, 12);
  e.b(copy);
  e.bind(useSci);
  e.movReg(1, 25);
  e.movReg(2, 13);
  e.bind(copy);
  e.movReg(0, 19);
  e.movz(3, 0);
  e.cbz(28, copyBody);
  e.movz(4, '-');
  e.strb(4, 0, 0);
  e.addImm(3, 3, 1);
  e.bind(copyBody);
  e.movz(4, 0);
  e.bind(copyLoop);
  e.cmpReg(4, 2);
  e.bCond(Encoder::Ge, finish);
  e.addReg(5, 1, 4);
  e.ldrb(6, 5, 0);
  e.addReg(5, 0, 3);
  e.strb(6, 5, 0);
  e.addImm(4, 4, 1);
  e.addImm(3, 3, 1);
  e.b(copyLoop);

  e.bind(special);
  e.cbnz(10, nanPath);
  e.movReg(0, 19);
  e.movz(3, 0);
  e.cbz(28, infBody);
  e.movz(4, '-');
  e.strb(4, 0, 0);
  e.addImm(3, 3, 1);
  e.bind(infBody);
  e.addReg(5, 0, 3);
  e.movz(4, 'i');
  e.strb(4, 5, 0);
  e.movz(4, 'n');
  e.strb(4, 5, 1);
  e.movz(4, 'f');
  e.strb(4, 5, 2);
  e.addImm(3, 3, 3);
  e.b(finish);
  e.bind(nanPath);
  e.movReg(0, 19);
  e.movz(3, 0);
  e.addReg(5, 0, 3);
  e.movz(4, 'n');
  e.strb(4, 5, 0);
  e.movz(4, 'a');
  e.strb(4, 5, 1);
  e.movz(4, 'n');
  e.strb(4, 5, 2);
  e.movz(3, 3);
  e.b(finish);

  e.bind(zero);
  e.movReg(0, 19);
  e.movz(3, 0);
  e.cbz(28, zeroBody);
  e.movz(4, '-');
  e.strb(4, 0, 0);
  e.addImm(3, 3, 1);
  e.bind(zeroBody);
  e.movz(4, '0');
  e.addReg(5, 0, 3);
  e.strb(4, 5, 0);
  e.addImm(3, 3, 1);

  e.bind(finish);
  e.movReg(0, 3);
  e.addImm(31, 31, 928);
  e.ldpPost(27, 28, 31, 2);
  e.ldpPost(25, 26, 31, 2);
  e.ldpPost(23, 24, 31, 2);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return calls;
}

// AotValue oskel_pack_rest(AotValue* first, long count): a fixed array whose
// items are the extra arguments, copied out of the caller's window. The arm64
// register file grows up, so the first extra is `first` and item i sits at
// `first + 16*i`.
// Returns the value in x0/x1 (tag, payload).

// AotArray* oskel_array_new(long capacity): one allocation holding the 24-byte
// header followed by max(capacity, 4) 16-byte slots, with a zero length. The
// items pointer is the header plus the header size, so a literal needs no
// separate block and the first append never grows.
std::size_t emitArrayNew(Encoder& e, Encoder::Label label) {
  Encoder::Label hasCapacity = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.movReg(19, 0);
  e.cmpImm(19, 4);
  e.bCond(Encoder::Ge, hasCapacity);
  e.movz(19, 4);
  e.bind(hasCapacity);
  e.lslImm(0, 19, 4);
  e.addImm(0, 0, static_cast<std::uint32_t>(kAotArrayHeaderSize));
  const std::size_t mallocCall = e.blExternal();
  e.movz(9, 0);
  e.strUoff(9, 0, static_cast<std::uint32_t>(kAotArrayLengthOffset));
  e.strUoff(19, 0, static_cast<std::uint32_t>(kAotArrayCapacityOffset));
  e.addImm(9, 0, static_cast<std::uint32_t>(kAotArrayHeaderSize));
  e.strUoff(9, 0, static_cast<std::uint32_t>(kAotArrayItemsOffset));
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return mallocCall;
}

// void oskel_array_grow(AotArray* header, long needed): reallocate the items
// block to max(needed, max(4, 2 * capacity)) and copy the live entries. The old
// block is abandoned, as the arena is.
std::size_t emitArrayGrow(Encoder& e, Encoder::Label label) {
  Encoder::Label done = e.newLabel();
  Encoder::Label doubleCap = e.newLabel();
  Encoder::Label haveCap = e.newLabel();
  Encoder::Label copyLoop = e.newLabel();
  Encoder::Label copyDone = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.stpPre(23, 24, 31, -2);
  e.movReg(19, 0);
  e.movReg(20, 1);
  e.ldrUoff(21, 19, static_cast<std::uint32_t>(kAotArrayCapacityOffset));
  e.cmpReg(21, 20);
  e.bCond(Encoder::Ge, done);
  e.lslImm(22, 21, 1);
  e.cmpImm(22, 4);
  e.bCond(Encoder::Ge, doubleCap);
  e.movz(22, 4);
  e.bind(doubleCap);
  e.cmpReg(22, 20);
  e.bCond(Encoder::Ge, haveCap);
  e.movReg(22, 20);
  e.bind(haveCap);
  e.lslImm(0, 22, 4);
  const std::size_t mallocCall = e.blExternal();
  e.movReg(23, 0);
  e.ldrUoff(9, 19, static_cast<std::uint32_t>(kAotArrayLengthOffset));
  e.ldrUoff(10, 19, static_cast<std::uint32_t>(kAotArrayItemsOffset));
  e.movz(11, 0);
  e.bind(copyLoop);
  e.cmpReg(11, 9);
  e.bCond(Encoder::Ge, copyDone);
  e.lslImm(12, 11, 4);
  e.addReg(13, 10, 12);
  e.ldrUoff(14, 13, 0);
  e.ldrUoff(15, 13, 8);
  e.addReg(13, 23, 12);
  e.strUoff(14, 13, 0);
  e.strUoff(15, 13, 8);
  e.addImm(11, 11, 1);
  e.b(copyLoop);
  e.bind(copyDone);
  e.strUoff(23, 19, static_cast<std::uint32_t>(kAotArrayItemsOffset));
  e.strUoff(22, 19, static_cast<std::uint32_t>(kAotArrayCapacityOffset));
  e.bind(done);
  e.ldpPost(23, 24, 31, 2);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return mallocCall;
}

// void oskel_array_set(AotArray* header, long index, long tag, long payload):
// a negative index counts back, `index == length` appends (growing first when
// full), anything else is a bounds failure.
void emitArraySet(Encoder& e, Encoder::Label label, const Runtime& rt) {
  Encoder::Label nonNegative = e.newLabel();
  Encoder::Label store = e.newLabel();
  Encoder::Label done = e.newLabel();
  Encoder::Label outOfRange = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.stpPre(23, 24, 31, -2);
  e.movReg(19, 0);
  e.movReg(20, 1);
  e.movReg(21, 2);
  e.movReg(22, 3);
  e.ldrUoff(23, 19, static_cast<std::uint32_t>(kAotArrayLengthOffset));
  e.cmpImm(20, 0);
  e.bCond(Encoder::Ge, nonNegative);
  e.addReg(20, 20, 23);
  e.bind(nonNegative);
  e.cmpImm(20, 0);
  e.bCond(Encoder::Lt, outOfRange);
  e.cmpReg(20, 23);
  e.bCond(Encoder::Gt, outOfRange);
  e.bCond(Encoder::Ne, store);
  e.ldrUoff(24, 19, static_cast<std::uint32_t>(kAotArrayCapacityOffset));
  e.cmpReg(23, 24);
  e.bCond(Encoder::Lt, store);
  e.movReg(0, 19);
  e.addImm(1, 23, 1);
  e.bl(rt.arrayGrow);
  e.bind(store);
  e.ldrUoff(9, 19, static_cast<std::uint32_t>(kAotArrayItemsOffset));
  e.lslImm(10, 20, 4);
  e.addReg(9, 9, 10);
  e.strUoff(21, 9, 0);
  e.strUoff(22, 9, 8);
  e.cmpReg(20, 23);
  e.bCond(Encoder::Ne, done);
  e.addImm(23, 23, 1);
  e.strUoff(23, 19, static_cast<std::uint32_t>(kAotArrayLengthOffset));
  e.bind(done);
  e.ldpPost(23, 24, 31, 2);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  e.bind(outOfRange);
  emitFailCall(e, rt.fail, rt.boundsFail);
}

// (tag, payload) oskel_array_get(AotArray* header, long index): a negative
// index counts back; out of range is a bounds failure.
void emitArrayGet(Encoder& e, Encoder::Label label, const Runtime& rt) {
  Encoder::Label nonNegative = e.newLabel();
  Encoder::Label outOfRange = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.movReg(19, 0);
  e.movReg(20, 1);
  e.ldrUoff(9, 19, static_cast<std::uint32_t>(kAotArrayLengthOffset));
  e.cmpImm(20, 0);
  e.bCond(Encoder::Ge, nonNegative);
  e.addReg(20, 20, 9);
  e.bind(nonNegative);
  e.cmpImm(20, 0);
  e.bCond(Encoder::Lt, outOfRange);
  e.cmpReg(20, 9);
  e.bCond(Encoder::Ge, outOfRange);
  e.ldrUoff(10, 19, static_cast<std::uint32_t>(kAotArrayItemsOffset));
  e.lslImm(11, 20, 4);
  e.addReg(10, 10, 11);
  e.ldrUoff(0, 10, 0);
  e.ldrUoff(1, 10, 8);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  e.bind(outOfRange);
  emitFailCall(e, rt.fail, rt.boundsFail);
}

// long oskel_string_equal(AotString* a, AotString* b): 1 when the lengths and
// bytes match, else 0.
void emitStringEqual(Encoder& e, Encoder::Label label) {
  Encoder::Label loop = e.newLabel();
  Encoder::Label equal = e.newLabel();
  Encoder::Label notEqual = e.newLabel();
  Encoder::Label done = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.movReg(19, 0);
  e.movReg(20, 1);
  e.ldrUoff(9, 19, static_cast<std::uint32_t>(kAotStringLengthOffset));
  e.ldrUoff(10, 20, static_cast<std::uint32_t>(kAotStringLengthOffset));
  e.cmpReg(9, 10);
  e.bCond(Encoder::Ne, notEqual);
  e.movz(11, 0);
  e.cmpReg(11, 9);
  e.bCond(Encoder::Ge, equal);
  e.bind(loop);
  e.addReg(13, 19, 11);
  e.ldrb(12, 13, static_cast<std::uint32_t>(kAotStringDataOffset));
  e.addReg(14, 20, 11);
  e.ldrb(15, 14, static_cast<std::uint32_t>(kAotStringDataOffset));
  e.cmpReg(12, 15);
  e.bCond(Encoder::Ne, notEqual);
  e.addImm(11, 11, 1);
  e.cmpReg(11, 9);
  e.bCond(Encoder::Lt, loop);
  e.bind(equal);
  e.movz(0, 1);
  e.b(done);
  e.bind(notEqual);
  e.movz(0, 0);
  e.bind(done);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
}

// AotMap* oskel_map_new(long capacity): one allocation holding the 56-byte
// header followed by max(capacity, 4) 24-byte entries, all counters zero.
std::size_t emitMapNew(Encoder& e, Encoder::Label label) {
  Encoder::Label capOk = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.cmpImm(0, 4);
  e.bCond(Encoder::Ge, capOk);
  e.movz(0, 4);
  e.bind(capOk);
  e.movReg(19, 0);
  e.movz(9, static_cast<std::uint16_t>(kAotMapEntrySize));
  e.mul(0, 19, 9);
  e.addImm(0, 0, static_cast<std::uint32_t>(kAotMapHeaderSize));
  const std::size_t mallocCall = e.blExternal();
  e.movReg(20, 0);
  e.movz(9, 0);
  e.strUoff(9, 20, static_cast<std::uint32_t>(kAotMapLengthOffset));
  e.strUoff(19, 20, static_cast<std::uint32_t>(kAotMapCapacityOffset));
  e.addImm(10, 20, static_cast<std::uint32_t>(kAotMapHeaderSize));
  e.strUoff(10, 20, static_cast<std::uint32_t>(kAotMapEntriesOffset));
  e.strUoff(9, 20, static_cast<std::uint32_t>(kAotMapHashCapacityOffset));
  e.strUoff(9, 20, static_cast<std::uint32_t>(kAotMapHashTableOffset));
  e.strUoff(9, 20, static_cast<std::uint32_t>(kAotMapClassNameOffset));
  e.strUoff(9, 20, static_cast<std::uint32_t>(kAotMapMethodsOffset));
  e.movReg(0, 20);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return mallocCall;
}

// void oskel_map_grow(AotMap* map, long needed): reallocate the entry block to
// max(needed, max(4, 2 * capacity)) and copy the live entries.
std::size_t emitMapGrow(Encoder& e, Encoder::Label label) {
  Encoder::Label done = e.newLabel();
  Encoder::Label doubleCap = e.newLabel();
  Encoder::Label haveCap = e.newLabel();
  Encoder::Label copyLoop = e.newLabel();
  Encoder::Label copyDone = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.stpPre(23, 24, 31, -2);
  e.movReg(19, 0);
  e.movReg(20, 1);
  e.ldrUoff(21, 19, static_cast<std::uint32_t>(kAotMapCapacityOffset));
  e.cmpReg(21, 20);
  e.bCond(Encoder::Ge, done);
  e.lslImm(22, 21, 1);
  e.cmpImm(22, 4);
  e.bCond(Encoder::Ge, doubleCap);
  e.movz(22, 4);
  e.bind(doubleCap);
  e.cmpReg(22, 20);
  e.bCond(Encoder::Ge, haveCap);
  e.movReg(22, 20);
  e.bind(haveCap);
  e.movz(9, static_cast<std::uint16_t>(kAotMapEntrySize));
  e.mul(0, 22, 9);
  const std::size_t mallocCall = e.blExternal();
  e.movReg(23, 0);
  e.ldrUoff(9, 19, static_cast<std::uint32_t>(kAotMapLengthOffset));
  e.ldrUoff(10, 19, static_cast<std::uint32_t>(kAotMapEntriesOffset));
  e.movz(11, 0);
  e.bind(copyLoop);
  e.cmpReg(11, 9);
  e.bCond(Encoder::Ge, copyDone);
  e.movz(12, static_cast<std::uint16_t>(kAotMapEntrySize));
  e.mul(13, 11, 12);
  e.addReg(14, 10, 13);
  e.addReg(15, 23, 13);
  e.ldrUoff(16, 14, 0);
  e.ldrUoff(17, 14, 8);
  e.strUoff(16, 15, 0);
  e.strUoff(17, 15, 8);
  e.ldrUoff(16, 14, 16);
  e.strUoff(16, 15, 16);
  e.addImm(11, 11, 1);
  e.b(copyLoop);
  e.bind(copyDone);
  e.strUoff(23, 19, static_cast<std::uint32_t>(kAotMapEntriesOffset));
  e.strUoff(22, 19, static_cast<std::uint32_t>(kAotMapCapacityOffset));
  e.bind(done);
  e.ldpPost(23, 24, 31, 2);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return mallocCall;
}

// (tag, payload) oskel_map_get(AotMap* map, AotString* key): the value of the
// first entry whose key matches, or nil.
void emitMapGet(Encoder& e, Encoder::Label label, Encoder::Label strEq) {
  Encoder::Label loop = e.newLabel();
  Encoder::Label found = e.newLabel();
  Encoder::Label notFound = e.newLabel();
  Encoder::Label done = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.stpPre(23, 24, 31, -2);
  e.movReg(19, 0);
  e.movReg(20, 1);
  e.ldrUoff(21, 19, static_cast<std::uint32_t>(kAotMapLengthOffset));
  e.ldrUoff(22, 19, static_cast<std::uint32_t>(kAotMapEntriesOffset));
  e.movz(23, 0);
  e.bind(loop);
  e.cmpReg(23, 21);
  e.bCond(Encoder::Ge, notFound);
  e.movz(9, static_cast<std::uint16_t>(kAotMapEntrySize));
  e.mul(10, 23, 9);
  e.addReg(10, 22, 10);
  e.ldrUoff(11, 10, static_cast<std::uint32_t>(kAotMapEntryKeyOffset));
  e.movReg(0, 11);
  e.movReg(1, 20);
  e.bl(strEq);
  e.cbnz(0, found);
  e.addImm(23, 23, 1);
  e.b(loop);
  e.bind(found);
  e.movz(9, static_cast<std::uint16_t>(kAotMapEntrySize));
  e.mul(10, 23, 9);
  e.addReg(10, 22, 10);
  e.ldrUoff(0, 10, static_cast<std::uint32_t>(kAotMapEntryValueOffset));
  e.ldrUoff(1, 10, static_cast<std::uint32_t>(kAotMapEntryValueOffset + 8));
  e.b(done);
  e.bind(notFound);
  e.movz(0, static_cast<std::uint16_t>(kTagNil));
  e.movz(1, 0);
  e.bind(done);
  e.ldpPost(23, 24, 31, 2);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
}

// void oskel_map_set(AotMap* map, AotString* key, long tag, long payload):
// update the matching entry or append a new one (growing first when full).
void emitMapSet(Encoder& e, Encoder::Label label, Encoder::Label strEq, Encoder::Label mapGrow) {
  Encoder::Label loop = e.newLabel();
  Encoder::Label update = e.newLabel();
  Encoder::Label append = e.newLabel();
  Encoder::Label haveCap = e.newLabel();
  Encoder::Label done = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.stpPre(23, 24, 31, -2);
  e.stpPre(25, 26, 31, -2);
  e.movReg(19, 0);
  e.movReg(20, 1);
  e.movReg(21, 2);
  e.movReg(22, 3);
  e.ldrUoff(23, 19, static_cast<std::uint32_t>(kAotMapLengthOffset));
  e.ldrUoff(24, 19, static_cast<std::uint32_t>(kAotMapEntriesOffset));
  e.movz(25, 0);
  e.bind(loop);
  e.cmpReg(25, 23);
  e.bCond(Encoder::Ge, append);
  e.movz(9, static_cast<std::uint16_t>(kAotMapEntrySize));
  e.mul(10, 25, 9);
  e.addReg(10, 24, 10);
  e.ldrUoff(11, 10, static_cast<std::uint32_t>(kAotMapEntryKeyOffset));
  e.movReg(0, 11);
  e.movReg(1, 20);
  e.bl(strEq);
  e.cbnz(0, update);
  e.addImm(25, 25, 1);
  e.b(loop);
  e.bind(update);
  e.movz(9, static_cast<std::uint16_t>(kAotMapEntrySize));
  e.mul(10, 25, 9);
  e.addReg(10, 24, 10);
  e.strUoff(21, 10, static_cast<std::uint32_t>(kAotMapEntryValueOffset));
  e.strUoff(22, 10, static_cast<std::uint32_t>(kAotMapEntryValueOffset + 8));
  e.b(done);
  e.bind(append);
  e.ldrUoff(9, 19, static_cast<std::uint32_t>(kAotMapCapacityOffset));
  e.cmpReg(23, 9);
  e.bCond(Encoder::Lt, haveCap);
  e.movReg(0, 19);
  e.addImm(1, 23, 1);
  e.bl(mapGrow);
  e.ldrUoff(23, 19, static_cast<std::uint32_t>(kAotMapLengthOffset));
  e.ldrUoff(24, 19, static_cast<std::uint32_t>(kAotMapEntriesOffset));
  e.bind(haveCap);
  e.movz(9, static_cast<std::uint16_t>(kAotMapEntrySize));
  e.mul(10, 23, 9);
  e.addReg(10, 24, 10);
  e.strUoff(20, 10, static_cast<std::uint32_t>(kAotMapEntryKeyOffset));
  e.strUoff(21, 10, static_cast<std::uint32_t>(kAotMapEntryValueOffset));
  e.strUoff(22, 10, static_cast<std::uint32_t>(kAotMapEntryValueOffset + 8));
  e.addImm(23, 23, 1);
  e.strUoff(23, 19, static_cast<std::uint32_t>(kAotMapLengthOffset));
  e.bind(done);
  e.ldpPost(25, 26, 31, 2);
  e.ldpPost(23, 24, 31, 2);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
}
std::size_t emitPackRest(Encoder& e, Encoder::Label label) {
  Encoder::Label copyLoop = e.newLabel();
  Encoder::Label copyDone = e.newLabel();
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.movReg(19, 0);  // first extra
  e.movReg(20, 1);  // count
  e.lslImm(0, 20, 4);
  e.addImm(0, 0, static_cast<std::uint32_t>(kAotArrayHeaderSize));
  const std::size_t mallocCall = e.blExternal();
  e.movReg(21, 0);  // header
  e.strUoff(20, 21, static_cast<std::uint32_t>(kAotArrayLengthOffset));
  e.strUoff(20, 21, static_cast<std::uint32_t>(kAotArrayCapacityOffset));
  e.addImm(9, 21, static_cast<std::uint32_t>(kAotArrayHeaderSize));
  e.strUoff(9, 21, static_cast<std::uint32_t>(kAotArrayItemsOffset));
  e.movz(22, 0);
  e.bind(copyLoop);
  e.cmpReg(22, 20);
  e.bCond(Encoder::Ge, copyDone);
  e.lslImm(9, 22, 4);
  e.addReg(10, 19, 9);  // src = first + 16*i (the arm64 register file grows up)
  e.addImm(11, 21, static_cast<std::uint32_t>(kAotArrayHeaderSize));
  e.addReg(11, 11, 9);  // dst = items + 16*i
  e.ldrUoff(12, 10, 0);
  e.strUoff(12, 11, 0);
  e.ldrUoff(12, 10, 8);
  e.strUoff(12, 11, 8);
  e.addImm(22, 22, 1);
  e.b(copyLoop);
  e.bind(copyDone);
  e.movz(0, static_cast<std::uint16_t>(kTagArray));
  e.movReg(1, 21);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return mallocCall;
}

std::size_t emitWrite(Encoder& e, Encoder::Label label) {
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  const std::size_t call = e.blExternal();
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return call;
}

std::size_t emitExit(Encoder& e, Encoder::Label label) {
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  const std::size_t call = e.blExternal();
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return call;
}

void emitFail(Encoder& e, const Runtime& rt) {
  e.bind(rt.fail);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.movReg(2, 1);
  e.movReg(1, 0);
  e.movz(0, 2);  // stderr
  e.bl(rt.write);
  e.movz(0, 70);
  e.bl(rt.exit);
  e.ret();
}

// `void oskel_arity_fail(const char* msg, long len, long argc)`: writes the
// fixed prefix, then `, got ` and the count in decimal, and exits 70 -- the
// wording the x86-64 backend and the VM share.
void emitArityFail(Encoder& e, const Runtime& rt, const Message& got) {
  e.bind(rt.arityFail);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.subImm(31, 31, 32);  // the decimal buffer
  e.movReg(19, 0);       // msg
  e.movReg(20, 1);       // len
  e.movReg(21, 2);       // argc
  e.movz(0, 2);
  e.movReg(1, 19);
  e.movReg(2, 20);
  e.bl(rt.write);
  e.movz(0, 2);
  e.adr(1, got.label);
  e.movImm64(2, got.text.size());
  e.bl(rt.write);
  // The count, right to left, into [sp, sp + 16).
  e.addImm(9, 31, 0);
  e.addImm(10, 9, 16);
  e.movReg(11, 10);
  e.movReg(12, 21);
  Encoder::Label digits = e.newLabel();
  Encoder::Label loop = e.newLabel();
  Encoder::Label done = e.newLabel();
  e.cbnz(12, digits);
  e.subImm(11, 11, 1);
  e.movz(13, '0');
  e.strb(13, 11, 0);
  e.b(done);
  e.bind(digits);
  e.movz(14, 10);
  e.bind(loop);
  e.udiv(15, 12, 14);
  e.msub(16, 15, 14, 12);
  e.addImm(16, 16, '0');
  e.subImm(11, 11, 1);
  e.strb(16, 11, 0);
  e.movReg(12, 15);
  e.cbnz(12, loop);
  e.bind(done);
  e.subReg(2, 10, 11);
  e.movz(0, 2);
  e.movReg(1, 11);
  e.bl(rt.write);
  e.movz(0, 70);
  e.bl(rt.exit);
  e.ret();
}

void lowerBody(Encoder& e, const Bytecode& proto, const Plan& plan, const Frame& frame) {
  const std::uint32_t frameBytes = frame.frameBytes;
  const bool needsFrame = frameBytes > 0;
  const auto requireRuntime = [&]() -> const Runtime& {
    if (plan.rt == nullptr) {
      throw LoweringError("arm64: this opcode needs the program runtime");
    }
    return *plan.rt;
  };

  e.stpPre(29, 30, 31, -2);  // stp x29, x30, [sp, #-16]!
  e.addImm(29, 31, 0);       // mov x29, sp
  if (needsFrame) {
    e.stpPre(19, 20, 31, -2);           // stp x19, x20, [sp, #-16]!
    adjustStack(e, frameBytes, false);  // sub sp, sp, #frameBytes
    e.addImm(kRegFileBase, 31, 0);      // mov x19, sp
    if (frame.localsBytes > 0) {
      addConstant(e, 20, kRegFileBase, frame.fileBytes);  // x20 = x19 + fileBytes
      for (int i = 0; i < frame.localCount; ++i) {
        e.movImm64(10, kTagUnset);
        e.strUoff(10, 20, static_cast<std::uint32_t>(kSlotSize * i));
        e.movz(10, 0);
        e.strUoff(10, 20, static_cast<std::uint32_t>(kSlotSize * i + kSlotPayload));
      }
    }
    if (!frame.isRoot) {
      // The callee was entered with its `AotClosure*` in x2; `GETUPVAL`,
      // `SETUPVAL` and a nested `CLOSURE` read the captured cells through it.
      e.strUoff(2, kRegFileBase, frame.selfOffset);
    }
  }

  // A function receives its arguments in R0..R(n-1), exactly the layout the
  // compiler's prologue boxes into locals. `args` is in x0 and `argc` in x1;
  // the arity check runs before the copy, and only its failure path clobbers
  // x0, so the success path still holds the argument window.
  if (!frame.isRoot) {
    const Runtime& rt = requireRuntime();
    if (frame.arity == nullptr) {
      throw LoweringError("arm64: a function needs an arity message");
    }
    Encoder::Label arityOk = e.newLabel();
    const int fixedParams = proto.numParams - (proto.variadic ? 1 : 0);
    if (proto.variadic) {
      e.cmpImm(1, static_cast<std::uint32_t>(fixedParams));
      e.bCond(Encoder::Ge, arityOk);
    } else {
      e.cmpImm(1, static_cast<std::uint32_t>(proto.numParams));
      e.bCond(Encoder::Eq, arityOk);
    }
    emitArityFailCall(e, rt.arityFail, *frame.arity);
    e.bind(arityOk);
    for (int i = 0; i < fixedParams; ++i) {
      e.ldrUoff(9, 0, static_cast<std::uint32_t>(kSlotSize * i));
      e.ldrUoff(10, 0, static_cast<std::uint32_t>(kSlotSize * i + kSlotPayload));
      e.strUoff(9, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * i));
      e.strUoff(10, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * i + kSlotPayload));
    }
    if (proto.variadic) {
      // Pack the extras into a fixed array bound to the last slot; the window
      // grows up, so the first extra sits above the fixed arguments.
      e.addImm(0, 0, static_cast<std::uint32_t>(kSlotSize * fixedParams));
      e.subImm(1, 1, static_cast<std::uint32_t>(fixedParams));
      e.bl(rt.packRest);
      e.strUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * fixedParams));
      e.strUoff(1, kRegFileBase,
                static_cast<std::uint32_t>(kSlotSize * fixedParams + kSlotPayload));
    }
  }

  const auto emitEpilogue = [&]() {
    if (needsFrame) {
      adjustStack(e, frameBytes, true);  // add sp, sp, #frameBytes
      e.ldpPost(19, 20, 31, 2);          // ldp x19, x20, [sp], #16
    }
    e.ldpPost(29, 30, 31, 2);  // ldp x29, x30, [sp], #16
    e.ret();
  };

  std::vector<Encoder::Label> labels(proto.code.size());
  for (const std::size_t index : jumpTargetIndices(proto)) {
    if (index < labels.size()) labels[index] = e.newLabel();
  }

  const auto targetOf = [&](int index) -> Encoder::Label {
    if (index < 0 || static_cast<std::size_t>(index) >= labels.size() ||
        labels[static_cast<std::size_t>(index)].id < 0) {
      throw LoweringError("arm64: jump target is not a lowered instruction");
    }
    return labels[static_cast<std::size_t>(index)];
  };

  for (std::size_t i = 0; i < proto.code.size(); ++i) {
    if (labels[i].id >= 0) e.bind(labels[i]);
    const Instruction& ins = proto.code[i];
    switch (ins.op) {
      case OpCode::LOADK: {
        const Value& value = proto.constants.at(static_cast<std::size_t>(ins.b));
        if (value.isStr()) {
          if (plan.stringLabels == nullptr || plan.blobs == nullptr) {
            throw LoweringError("arm64: string constants need a data section");
          }
          Encoder::Label& label = (*plan.stringLabels)[static_cast<std::size_t>(ins.b)];
          if (label.id < 0) label = addString(e, *plan.blobs, value.asStr());
          e.adr(0, label);
          e.movz(1, static_cast<std::uint16_t>(kTagStr));
          emitStore(e, ins.a, 1, 0);
          break;
        }
        std::uint64_t payload = 0;
        std::uint64_t tag = kTagNil;
        if (value.isNil()) {
          tag = kTagNil;
        } else if (value.isBool()) {
          tag = kTagBool;
          payload = value.asBool() ? 1 : 0;
        } else if (value.isInt()) {
          tag = kTagInt;
          payload = static_cast<std::uint64_t>(value.asInt());
        } else if (value.isDouble()) {
          tag = kTagDouble;
          const double number = value.asDouble();
          std::memcpy(&payload, &number, sizeof(payload));
        } else if (value.isFloat()) {
          tag = kTagFloat;
          const double number = static_cast<double>(value.asFloat());
          std::memcpy(&payload, &number, sizeof(payload));
        } else {
          throw LoweringError(
              "arm64: LOADK of a non-scalar constant is not supported yet");
        }
        e.movImm64(0, payload);
        e.movz(1, static_cast<std::uint16_t>(tag));
        emitStore(e, ins.a, 1, 0);
        break;
      }
      case OpCode::MOVE:
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.b));
        e.strUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.b + kSlotPayload));
        e.strUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
        break;
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL:
      case OpCode::DIV:
      case OpCode::MOD:
      case OpCode::EQ:
      case OpCode::NEQ:
      case OpCode::LT:
      case OpCode::LTE:
      case OpCode::GT:
      case OpCode::GTE: {
        const Runtime& rt = requireRuntime();
        Encoder::Label helper = rt.add;
        switch (ins.op) {
          case OpCode::ADD:
            helper = rt.add;
            break;
          case OpCode::SUB:
            helper = rt.sub;
            break;
          case OpCode::MUL:
            helper = rt.mul;
            break;
          case OpCode::DIV:
            helper = rt.div;
            break;
          case OpCode::MOD:
            helper = rt.mod;
            break;
          case OpCode::EQ:
            helper = rt.eq;
            break;
          case OpCode::NEQ:
            helper = rt.neq;
            break;
          case OpCode::LT:
            helper = rt.lt;
            break;
          case OpCode::LTE:
            helper = rt.lte;
            break;
          case OpCode::GT:
            helper = rt.gt;
            break;
          default:
            helper = rt.gte;
            break;
        }
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.b));
        e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.b + kSlotPayload));
        e.ldrUoff(2, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c));
        e.ldrUoff(3, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c + kSlotPayload));
        e.bl(helper);
        emitStore(e, ins.a, 0, 1);
        break;
      }
      case OpCode::UNOP: {
        const Runtime& rt = requireRuntime();
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.b));
        e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.b + kSlotPayload));
        switch (static_cast<UnaryOp>(ins.c)) {
          case UnaryOp::Negate:
            e.bl(rt.neg);
            break;
          case UnaryOp::Not:
            e.bl(rt.notOp);
            break;
          case UnaryOp::BitNot:
            e.bl(rt.bnot);
            break;
          default:
            throw LoweringError("arm64: unknown unary operator");
        }
        emitStore(e, ins.a, 0, 1);
        break;
      }
      case OpCode::JMP:
        e.b(targetOf(ins.jump));
        break;
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE: {
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
        e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
        Encoder::Label notBool = e.newLabel();
        Encoder::Label after = e.newLabel();
        const Encoder::Label target = targetOf(ins.jump);
        e.cmpImm(0, static_cast<std::uint32_t>(kTagBool));
        e.bCond(Encoder::Ne, notBool);
        if (ins.op == OpCode::JMP_IF_FALSE) {
          e.cbz(1, target);
        } else {
          e.cbnz(1, target);
        }
        e.b(after);
        e.bind(notBool);
        e.cmpImm(0, static_cast<std::uint32_t>(kTagNil));
        e.bCond(ins.op == OpCode::JMP_IF_FALSE ? Encoder::Eq : Encoder::Ne, target);
        e.bind(after);
        break;
      }
      case OpCode::GETGLOBAL: {
        const Runtime& rt = requireRuntime();
        if (plan.globals == nullptr) {
          throw LoweringError("arm64: GETGLOBAL needs the globals table");
        }
        const std::string& name = nameOf(proto, ins.b);
        const auto it = plan.globals->find(name);
        if (it == plan.globals->end()) {
          throw LoweringError("arm64: undefined variable '" + name + "'");
        }
        const int slot = it->second;
        e.ldrUoff(0, kGlobalsBase, static_cast<std::uint32_t>(kSlotSize * slot));
        Encoder::Label ok = e.newLabel();
        e.cmpImm(0, static_cast<std::uint32_t>(kTagUnset));
        e.bCond(Encoder::Ne, ok);
        emitFailCall(e, rt.fail, rt.undefinedVar);
        e.bind(ok);
        e.ldrUoff(1, kGlobalsBase, static_cast<std::uint32_t>(kSlotSize * slot + kSlotPayload));
        emitStore(e, ins.a, 0, 1);
        break;
      }
      case OpCode::SETGLOBAL: {
        requireRuntime();
        if (plan.globals == nullptr) {
          throw LoweringError("arm64: SETGLOBAL needs the globals table");
        }
        const std::string& name = nameOf(proto, ins.b);
        const auto it = plan.globals->find(name);
        if (it == plan.globals->end()) {
          throw LoweringError("arm64: undefined variable '" + name + "'");
        }
        const int slot = it->second;
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
        e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
        e.strUoff(0, kGlobalsBase, static_cast<std::uint32_t>(kSlotSize * slot));
        e.strUoff(1, kGlobalsBase, static_cast<std::uint32_t>(kSlotSize * slot + kSlotPayload));
        break;
      }
      case OpCode::DECLLOCAL:
      case OpCode::SETLOCAL: {
        const bool captured = frame.capturedSlots.count(ins.b) != 0;
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
        e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
        if (captured) {
          if (ins.op == OpCode::DECLLOCAL) {
            // A captured local lives in a 16-byte cell shared with its
            // closures; the slot holds the cell pointer.
            const Runtime& rt = requireRuntime();
            e.bl(rt.cellNew);
            e.strUoff(0, 20, static_cast<std::uint32_t>(kSlotSize * ins.b));
          } else {
            e.ldrUoff(9, 20, static_cast<std::uint32_t>(kSlotSize * ins.b));
            e.strUoff(0, 9, 0);
            e.strUoff(1, 9, 8);
          }
        } else {
          e.strUoff(0, 20, static_cast<std::uint32_t>(kSlotSize * ins.b));
          e.strUoff(1, 20, static_cast<std::uint32_t>(kSlotSize * ins.b + kSlotPayload));
        }
        break;
      }
      case OpCode::GETLOCAL: {
        const bool captured = frame.capturedSlots.count(ins.b) != 0;
        if (captured) {
          e.ldrUoff(9, 20, static_cast<std::uint32_t>(kSlotSize * ins.b));
          e.ldrUoff(0, 9, 0);
          e.ldrUoff(1, 9, 8);
        } else {
          e.ldrUoff(0, 20, static_cast<std::uint32_t>(kSlotSize * ins.b));
          e.ldrUoff(1, 20, static_cast<std::uint32_t>(kSlotSize * ins.b + kSlotPayload));
        }
        emitStore(e, ins.a, 0, 1);
        break;
      }
      case OpCode::CALL: {
        const Runtime& rt = requireRuntime();
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
        e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
        e.movImm64(2, static_cast<std::uint64_t>(ins.b));
        e.movImm64(3, static_cast<std::uint64_t>(kSlotSize * (ins.a + 1)));
        e.addReg(3, kRegFileBase, 3);
        e.bl(rt.call);
        emitStore(e, ins.a, 0, 1);
        break;
      }
      case OpCode::ARENA_MARK:
        e.movz(0, 0);
        e.movz(1, static_cast<std::uint16_t>(kTagInt));
        emitStore(e, ins.a, 1, 0);
        break;
      case OpCode::ARENA_RELEASE:
        break;
      case OpCode::CLOSURE: {
        const Runtime& rt = requireRuntime();
        if (frame.childLabels == nullptr || frame.children == nullptr) {
          throw LoweringError("arm64: CLOSURE has no child labels");
        }
        if (ins.b < 0 || static_cast<std::size_t>(ins.b) >= frame.childLabels->size()) {
          throw LoweringError("arm64: CLOSURE child index " + std::to_string(ins.b) +
                              " is out of range");
        }
        if (frame.displayLabels == nullptr) {
          throw LoweringError("arm64: CLOSURE has no display labels");
        }
        const Bytecode& child = *(*frame.children)[static_cast<std::size_t>(ins.b)];
        e.adr(0, (*frame.childLabels)[static_cast<std::size_t>(ins.b)]);
        e.movImm64(1, static_cast<std::uint64_t>(child.numParams));
        e.movImm64(2, static_cast<std::uint64_t>(child.upvalues.size()));
        e.adr(3, (*frame.displayLabels)[static_cast<std::size_t>(ins.b)]);
        e.bl(rt.closure);
        e.movReg(11, 0);  // the closure object; it survives the cell loads
        for (std::size_t u = 0; u < child.upvalues.size(); ++u) {
          const UpvalDesc& up = child.upvalues[u];
          if (up.inParentLocal) {
            e.ldrUoff(9, 20, static_cast<std::uint32_t>(kSlotSize * up.index));
          } else {
            if (frame.isRoot) {
              throw LoweringError("arm64: the root chunk cannot re-export an upvalue");
            }
            e.ldrUoff(9, kRegFileBase, frame.selfOffset);
            e.ldrUoff(9, 9, static_cast<std::uint32_t>(32 + 8 * up.index));
          }
          e.strUoff(9, 11, static_cast<std::uint32_t>(32 + 8 * u));
        }
        e.movz(1, static_cast<std::uint16_t>(kTagFunc));
        e.movReg(0, 11);
        emitStore(e, ins.a, 1, 0);
        break;
      }
      case OpCode::GETUPVAL: {
        if (frame.isRoot) throw LoweringError("arm64: the root chunk has no upvalues");
        e.ldrUoff(9, kRegFileBase, frame.selfOffset);
        e.ldrUoff(9, 9, static_cast<std::uint32_t>(32 + 8 * ins.b));
        e.ldrUoff(0, 9, 0);
        e.ldrUoff(1, 9, 8);
        emitStore(e, ins.a, 0, 1);
        break;
      }
      case OpCode::SETUPVAL: {
        if (frame.isRoot) throw LoweringError("arm64: the root chunk has no upvalues");
        e.ldrUoff(9, kRegFileBase, frame.selfOffset);
        e.ldrUoff(9, 9, static_cast<std::uint32_t>(32 + 8 * ins.b));
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
        e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
        e.strUoff(0, 9, 0);
        e.strUoff(1, 9, 8);
        break;
      }
      case OpCode::RETURN:
        if (frame.isRoot) {
          e.movz(0, 0);
        } else {
          e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
          e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
        }
        emitEpilogue();
        // An early `return` ends this path, not the body: the compiler puts the
        // code after it under a jump target (the other arm of an `if`), so the
        // loop keeps lowering. Only the final instruction ends the body.
        if (i + 1 == proto.code.size()) return;
        break;
      case OpCode::HALT:
        e.movz(0, 0);
        if (!frame.isRoot) e.movz(1, 0);
        emitEpilogue();
        if (i + 1 == proto.code.size()) return;
        break;
      case OpCode::NEWTABLE: {
        // R[a] = a fresh empty array (`c == 0`) or map (`c == 1`); `b` is only
        // a capacity hint.
        const Runtime& rt = requireRuntime();
        e.movImm64(0, static_cast<std::uint64_t>(ins.b));
        if (ins.c == 0) {
          e.bl(rt.arrayNew);
          e.movz(9, static_cast<std::uint16_t>(kTagArray));
        } else if (ins.c == 1) {
          e.bl(rt.mapNew);
          e.movz(9, static_cast<std::uint16_t>(kTagMap));
        } else {
          throw LoweringError("arm64: invalid table kind " + std::to_string(ins.c));
        }
        e.strUoff(9, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
        e.strUoff(0, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
        break;
      }
      case OpCode::GETTABLE: {
        // R[a] = R[b][R[c]] or R[b].<name>. An array takes an int index (a
        // negative one counts back) and `length`; a map takes a string key
        // (dynamic, or the constant member name) and `length`.
        const Runtime& rt = requireRuntime();
        const std::uint32_t dest = static_cast<std::uint32_t>(kSlotSize * ins.a);
        const std::uint32_t recv = static_cast<std::uint32_t>(kSlotSize * ins.b);
        Encoder::Label isArray = e.newLabel();
        Encoder::Label isMap = e.newLabel();
        Encoder::Label done = e.newLabel();
        Encoder::Label failIndex = e.newLabel();
        Encoder::Label failArrayType = e.newLabel();
        Encoder::Label failMapType = e.newLabel();
        Encoder::Label failMember = e.newLabel();
        e.ldrUoff(9, kRegFileBase, recv);
        e.cmpImm(9, static_cast<std::uint32_t>(kTagArray));
        e.bCond(Encoder::Eq, isArray);
        e.cmpImm(9, static_cast<std::uint32_t>(kTagMap));
        e.bCond(Encoder::Eq, isMap);
        e.b(failIndex);

        e.bind(isArray);
        if (ins.c < 0) {
          const std::string& name = proto.constants[static_cast<std::size_t>(-ins.c - 1)].asStr();
          if (name != "length") {
            e.b(failMember);
          } else {
            e.ldrUoff(13, kRegFileBase, recv + kSlotPayload);
            e.ldrUoff(13, 13, static_cast<std::uint32_t>(kAotArrayLengthOffset));
            e.movz(16, static_cast<std::uint16_t>(kTagInt));
            e.strUoff(16, kRegFileBase, dest);
            e.strUoff(13, kRegFileBase, dest + kSlotPayload);
            e.b(done);
          }
        } else {
          e.ldrUoff(10, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c));
          e.cmpImm(10, static_cast<std::uint32_t>(kTagInt));
          e.bCond(Encoder::Ne, failArrayType);
          e.ldrUoff(0, kRegFileBase, recv + kSlotPayload);
          e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c + kSlotPayload));
          e.bl(rt.arrayGet);
          e.strUoff(0, kRegFileBase, dest);
          e.strUoff(1, kRegFileBase, dest + kSlotPayload);
          e.b(done);
        }

        e.bind(isMap);
        if (ins.c < 0) {
          const std::string& name = proto.constants[static_cast<std::size_t>(-ins.c - 1)].asStr();
          if (name == "length") {
            e.ldrUoff(13, kRegFileBase, recv + kSlotPayload);
            e.ldrUoff(13, 13, static_cast<std::uint32_t>(kAotMapLengthOffset));
            e.movz(16, static_cast<std::uint16_t>(kTagInt));
            e.strUoff(16, kRegFileBase, dest);
            e.strUoff(13, kRegFileBase, dest + kSlotPayload);
            e.b(done);
          } else {
            const Encoder::Label nameLabel = addString(e, *plan.blobs, name);
            e.ldrUoff(0, kRegFileBase, recv + kSlotPayload);
            e.adr(1, nameLabel);
            e.bl(rt.mapGet);
            e.strUoff(0, kRegFileBase, dest);
            e.strUoff(1, kRegFileBase, dest + kSlotPayload);
            e.b(done);
          }
        } else {
          e.ldrUoff(10, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c));
          e.cmpImm(10, static_cast<std::uint32_t>(kTagStr));
          e.bCond(Encoder::Ne, failMapType);
          e.ldrUoff(0, kRegFileBase, recv + kSlotPayload);
          e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c + kSlotPayload));
          e.bl(rt.mapGet);
          e.strUoff(0, kRegFileBase, dest);
          e.strUoff(1, kRegFileBase, dest + kSlotPayload);
          e.b(done);
        }

        e.bind(failIndex);
        emitFailCall(e, rt.fail, rt.indexFail);
        e.bind(failArrayType);
        emitFailCall(e, rt.fail, rt.indexTypeFail);
        e.bind(failMapType);
        emitFailCall(e, rt.fail, rt.mapKeyTypeFail);
        e.bind(failMember);
        emitFailCall(e, rt.fail, rt.memberFail);
        e.bind(done);
        break;
      }
      case OpCode::SETTABLE: {
        // R[b][R[c]] = R[a] or R[b].<name> = R[a]: an array takes an int index
        // (a negative one counts back, `index == length` appends); a map takes
        // a string key (dynamic, or the constant member name).
        const Runtime& rt = requireRuntime();
        const std::uint32_t recv = static_cast<std::uint32_t>(kSlotSize * ins.b);
        Encoder::Label isArray = e.newLabel();
        Encoder::Label isMap = e.newLabel();
        Encoder::Label done = e.newLabel();
        Encoder::Label failIndex = e.newLabel();
        Encoder::Label failArrayType = e.newLabel();
        Encoder::Label failMapType = e.newLabel();
        Encoder::Label failMember = e.newLabel();
        e.ldrUoff(9, kRegFileBase, recv);
        e.cmpImm(9, static_cast<std::uint32_t>(kTagArray));
        e.bCond(Encoder::Eq, isArray);
        e.cmpImm(9, static_cast<std::uint32_t>(kTagMap));
        e.bCond(Encoder::Eq, isMap);
        e.b(failIndex);

        e.bind(isArray);
        if (ins.c < 0) {
          e.b(failMember);
        } else {
          e.ldrUoff(10, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c));
          e.cmpImm(10, static_cast<std::uint32_t>(kTagInt));
          e.bCond(Encoder::Ne, failArrayType);
          e.ldrUoff(0, kRegFileBase, recv + kSlotPayload);
          e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c + kSlotPayload));
          e.ldrUoff(2, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
          e.ldrUoff(3, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
          e.bl(rt.arraySet);
          e.b(done);
        }

        e.bind(isMap);
        if (ins.c < 0) {
          const std::string& name = proto.constants[static_cast<std::size_t>(-ins.c - 1)].asStr();
          if (name == "length") {
            e.b(failMember);
          } else {
            const Encoder::Label nameLabel = addString(e, *plan.blobs, name);
            e.ldrUoff(0, kRegFileBase, recv + kSlotPayload);
            e.adr(1, nameLabel);
            e.ldrUoff(2, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
            e.ldrUoff(3, kRegFileBase,
                      static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
            e.bl(rt.mapSet);
            e.b(done);
          }
        } else {
          e.ldrUoff(10, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c));
          e.cmpImm(10, static_cast<std::uint32_t>(kTagStr));
          e.bCond(Encoder::Ne, failMapType);
          e.ldrUoff(0, kRegFileBase, recv + kSlotPayload);
          e.ldrUoff(1, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.c + kSlotPayload));
          e.ldrUoff(2, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a));
          e.ldrUoff(3, kRegFileBase, static_cast<std::uint32_t>(kSlotSize * ins.a + kSlotPayload));
          e.bl(rt.mapSet);
          e.b(done);
        }

        e.bind(failIndex);
        emitFailCall(e, rt.fail, rt.indexFail);
        e.bind(failArrayType);
        emitFailCall(e, rt.fail, rt.indexTypeFail);
        e.bind(failMapType);
        emitFailCall(e, rt.fail, rt.mapKeyTypeFail);
        e.bind(failMember);
        emitFailCall(e, rt.fail, rt.memberFail);
        e.bind(done);
        break;
      }
      case OpCode::ITER: {
        // R[a] = the next item (an array's value, a map's key), R[d] = the
        // paired value (a map's value, nil for an array), R[e] = the done flag,
        // R[c] = the cursor (nil on the first turn, an int afterwards).
        const Runtime& rt = requireRuntime();
        Encoder::Label iterArray = e.newLabel();
        Encoder::Label iterMap = e.newLabel();
        Encoder::Label mapFirst = e.newLabel();
        Encoder::Label arrFirst = e.newLabel();
        Encoder::Label arrHaveCursor = e.newLabel();
        Encoder::Label mapHaveCursor = e.newLabel();
        Encoder::Label mapDone = e.newLabel();
        Encoder::Label iterDone = e.newLabel();
        Encoder::Label iterEnd = e.newLabel();
        Encoder::Label failIter = e.newLabel();
        Encoder::Label failCursor = e.newLabel();
        Encoder::Label iterFinal = e.newLabel();
        const std::uint32_t iterable = static_cast<std::uint32_t>(kSlotSize * ins.b);
        const std::uint32_t cursor = static_cast<std::uint32_t>(kSlotSize * ins.c);
        const std::uint32_t item = static_cast<std::uint32_t>(kSlotSize * ins.a);
        const std::uint32_t doneReg = static_cast<std::uint32_t>(kSlotSize * ins.e);
        const std::uint32_t value = static_cast<std::uint32_t>(kSlotSize * ins.d);
        e.ldrUoff(9, kRegFileBase, iterable);
        e.cmpImm(9, static_cast<std::uint32_t>(kTagArray));
        e.bCond(Encoder::Eq, iterArray);
        e.cmpImm(9, static_cast<std::uint32_t>(kTagMap));
        e.bCond(Encoder::Eq, iterMap);
        e.b(failIter);

        e.bind(iterArray);
        e.ldrUoff(10, kRegFileBase, iterable + kSlotPayload);
        e.ldrUoff(11, kRegFileBase, cursor);
        e.cmpImm(11, static_cast<std::uint32_t>(kTagNil));
        e.bCond(Encoder::Eq, arrFirst);
        e.cmpImm(11, static_cast<std::uint32_t>(kTagInt));
        e.bCond(Encoder::Ne, failCursor);
        e.ldrUoff(12, kRegFileBase, cursor + kSlotPayload);
        e.b(arrHaveCursor);
        e.bind(arrFirst);
        e.movz(12, 0);
        e.bind(arrHaveCursor);
        e.ldrUoff(13, 10, static_cast<std::uint32_t>(kAotArrayLengthOffset));
        e.cmpReg(12, 13);
        e.bCond(Encoder::Ge, iterDone);
        e.ldrUoff(14, 10, static_cast<std::uint32_t>(kAotArrayItemsOffset));
        e.lslImm(15, 12, 4);
        e.addReg(14, 14, 15);
        e.ldrUoff(16, 14, 0);
        e.ldrUoff(17, 14, 8);
        e.strUoff(16, kRegFileBase, item);
        e.strUoff(17, kRegFileBase, item + kSlotPayload);
        e.addImm(12, 12, 1);
        e.strUoff(12, kRegFileBase, cursor + kSlotPayload);
        e.movz(11, static_cast<std::uint16_t>(kTagInt));
        e.strUoff(11, kRegFileBase, cursor);
        e.movz(16, static_cast<std::uint16_t>(kTagBool));
        e.strUoff(16, kRegFileBase, doneReg);
        e.movz(16, 0);
        e.strUoff(16, kRegFileBase, doneReg + kSlotPayload);
        if (ins.d >= 0) {
          e.movz(16, static_cast<std::uint16_t>(kTagNil));
          e.strUoff(16, kRegFileBase, value);
          e.movz(16, 0);
          e.strUoff(16, kRegFileBase, value + kSlotPayload);
        }
        e.b(iterEnd);

        e.bind(iterMap);
        e.ldrUoff(10, kRegFileBase, iterable + kSlotPayload);
        e.ldrUoff(11, kRegFileBase, cursor);
        e.cmpImm(11, static_cast<std::uint32_t>(kTagNil));
        e.bCond(Encoder::Eq, mapFirst);
        e.cmpImm(11, static_cast<std::uint32_t>(kTagInt));
        e.bCond(Encoder::Ne, failCursor);
        e.ldrUoff(12, kRegFileBase, cursor + kSlotPayload);
        e.b(mapHaveCursor);
        e.bind(mapFirst);
        e.movz(12, 0);
        e.bind(mapHaveCursor);
        e.ldrUoff(13, 10, static_cast<std::uint32_t>(kAotMapLengthOffset));
        e.cmpReg(12, 13);
        e.bCond(Encoder::Ge, mapDone);
        e.movz(14, static_cast<std::uint16_t>(kAotMapEntrySize));
        e.mul(15, 12, 14);
        e.ldrUoff(16, 10, static_cast<std::uint32_t>(kAotMapEntriesOffset));
        e.addReg(16, 16, 15);
        e.ldrUoff(17, 16, static_cast<std::uint32_t>(kAotMapEntryKeyOffset));
        e.movz(9, static_cast<std::uint16_t>(kTagStr));
        e.strUoff(9, kRegFileBase, item);
        e.strUoff(17, kRegFileBase, item + kSlotPayload);
        if (ins.d >= 0) {
          e.ldrUoff(17, 16, static_cast<std::uint32_t>(kAotMapEntryValueOffset));
          e.strUoff(17, kRegFileBase, value);
          e.ldrUoff(17, 16, static_cast<std::uint32_t>(kAotMapEntryValueOffset + 8));
          e.strUoff(17, kRegFileBase, value + kSlotPayload);
        }
        e.addImm(12, 12, 1);
        e.strUoff(12, kRegFileBase, cursor + kSlotPayload);
        e.movz(9, static_cast<std::uint16_t>(kTagInt));
        e.strUoff(9, kRegFileBase, cursor);
        e.movz(9, static_cast<std::uint16_t>(kTagBool));
        e.strUoff(9, kRegFileBase, doneReg);
        e.movz(9, 0);
        e.strUoff(9, kRegFileBase, doneReg + kSlotPayload);
        e.b(iterEnd);

        e.bind(mapDone);
        e.movz(9, static_cast<std::uint16_t>(kTagNil));
        e.strUoff(9, kRegFileBase, item);
        e.movz(9, 0);
        e.strUoff(9, kRegFileBase, item + kSlotPayload);
        e.movz(9, static_cast<std::uint16_t>(kTagBool));
        e.strUoff(9, kRegFileBase, doneReg);
        e.movz(9, 1);
        e.strUoff(9, kRegFileBase, doneReg + kSlotPayload);
        if (ins.d >= 0) {
          e.movz(9, static_cast<std::uint16_t>(kTagNil));
          e.strUoff(9, kRegFileBase, value);
          e.movz(9, 0);
          e.strUoff(9, kRegFileBase, value + kSlotPayload);
        }
        e.b(iterEnd);

        e.bind(iterDone);
        e.movz(16, static_cast<std::uint16_t>(kTagNil));
        e.strUoff(16, kRegFileBase, item);
        e.movz(16, 0);
        e.strUoff(16, kRegFileBase, item + kSlotPayload);
        e.movz(16, static_cast<std::uint16_t>(kTagBool));
        e.strUoff(16, kRegFileBase, doneReg);
        e.movz(16, 1);
        e.strUoff(16, kRegFileBase, doneReg + kSlotPayload);
        e.b(iterEnd);

        e.bind(iterEnd);
        e.b(iterFinal);
        e.bind(failIter);
        emitFailCall(e, rt.fail, rt.iterFail);
        e.bind(failCursor);
        emitFailCall(e, rt.fail, rt.iterFail);
        e.bind(iterFinal);
        break;
      }
      default:
        throw LoweringError("arm64: opcode " +
                            std::to_string(static_cast<int>(ins.op)) +
                            " is not lowered yet");
    }
  }
  e.movz(0, 0);
  if (!frame.isRoot) e.movz(1, 0);
  emitEpilogue();
}

// `AotClosure* oskel_closure(void* code, long arity, long upvalueCount)`: the
// header and the capture slots live in the host heap (`malloc`), because a
// closure may outlive the frame that built it. `display` stays nil until
// `str`/`repr` of a function lands.
std::size_t emitClosure(Encoder& e, Encoder::Label label) {
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.stpPre(21, 22, 31, -2);
  e.stpPre(23, 24, 31, -2);
  e.movReg(19, 0);  // code
  e.movReg(20, 1);  // arity
  e.movReg(21, 2);  // upvalueCount
  e.movReg(23, 3);  // display
  e.lslImm(0, 2, 3);
  e.addImm(0, 0, 32);
  const std::size_t mallocCall = e.blExternal();
  e.movReg(22, 0);
  e.strUoff(19, 22, 0);
  e.strUoff(20, 22, 8);
  e.strUoff(21, 22, 16);
  e.strUoff(23, 22, 24);
  e.movz(9, 32);
  e.movz(10, 0);
  Encoder::Label loop = e.newLabel();
  Encoder::Label done = e.newLabel();
  e.bind(loop);
  e.cmpReg(10, 21);
  e.bCond(Encoder::Ge, done);
  e.addReg(11, 22, 9);
  e.strUoff(31, 11, 0);
  e.addImm(9, 9, 8);
  e.addImm(10, 10, 1);
  e.b(loop);
  e.bind(done);
  e.movReg(0, 22);
  e.ldpPost(23, 24, 31, 2);
  e.ldpPost(21, 22, 31, 2);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return mallocCall;
}

// `AotValue* oskel_cell_new(AotValue v)`: a 16-byte heap cell for a captured
// local, shared with every closure that captures it.
std::size_t emitCellNew(Encoder& e, Encoder::Label label) {
  e.bind(label);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.stpPre(19, 20, 31, -2);
  e.movReg(19, 0);
  e.movReg(20, 1);
  e.movz(0, 16);
  const std::size_t mallocCall = e.blExternal();
  e.strUoff(19, 0, 0);
  e.strUoff(20, 0, 8);
  e.ldpPost(19, 20, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
  return mallocCall;
}

void collectGlobalsWalk(const Bytecode& proto, GlobalPlan& plan) {
  const auto slotFor = [&](const std::string& name) {
    const auto it = plan.slot.find(name);
    if (it != plan.slot.end()) return it->second;
    const int slot = plan.count++;
    plan.slot[name] = slot;
    return slot;
  };
  for (const Instruction& ins : proto.code) {
    if (ins.op == OpCode::SETGLOBAL) slotFor(nameOf(proto, ins.b));
  }
  for (const Instruction& ins : proto.code) {
    if (ins.op == OpCode::GETGLOBAL && nameOf(proto, ins.b) == "print") {
      plan.printSlot = slotFor("print");
    }
  }
  for (const auto& child : proto.children) collectGlobalsWalk(*child, plan);
}

void checkGlobalsWalk(const Bytecode& proto, const GlobalPlan& plan) {
  for (const Instruction& ins : proto.code) {
    if (ins.op != OpCode::GETGLOBAL) continue;
    const std::string& name = nameOf(proto, ins.b);
    if (plan.slot.find(name) == plan.slot.end()) {
      throw LoweringError("arm64: undefined variable '" + name + "'");
    }
  }
  for (const auto& child : proto.children) checkGlobalsWalk(*child, plan);
}

GlobalPlan collectGlobals(const Bytecode& proto) {
  GlobalPlan plan;
  collectGlobalsWalk(proto, plan);
  checkGlobalsWalk(proto, plan);
  if (plan.count > kMaxFileRegisters + 1) {
    throw LoweringError("arm64: too many globals for the table");
  }
  return plan;
}

void emitMain(Encoder& e, const GlobalPlan& globals, Encoder::Label program, const Runtime& rt) {
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  // x22 is callee-saved: a C caller (the libSystem entry point) owns it, so
  // `main` restores it before it returns.
  e.stpPre(22, 23, 31, -2);
  std::uint32_t globalsFrame = 0;
  if (globals.count > 0) {
    const std::uint32_t globalsBytes = static_cast<std::uint32_t>(kSlotSize * globals.count);
    globalsFrame = globalsBytes + 32;
    adjustStack(e, globalsFrame, false);  // the table and the `print` closure
    e.addImm(kGlobalsBase, 31, 0);        // mov x22, sp
    for (int i = 0; i < globals.count; ++i) {
      e.movImm64(10, kTagUnset);
      e.strUoff(10, kGlobalsBase, static_cast<std::uint32_t>(kSlotSize * i));
      e.movz(10, 0);
      e.strUoff(10, kGlobalsBase, static_cast<std::uint32_t>(kSlotSize * i + kSlotPayload));
    }
    if (globals.printSlot >= 0) {
      addConstant(e, 9, kGlobalsBase, globalsBytes);  // the closure
      e.adr(10, rt.printBody);
      e.strUoff(10, 9, 0);
      e.movz(10, 0);
      e.strUoff(10, 9, 8);
      e.strUoff(10, 9, 16);
      e.strUoff(10, 9, 24);
      e.movz(10, static_cast<std::uint16_t>(kTagFunc));
      e.strUoff(10, kGlobalsBase, static_cast<std::uint32_t>(kSlotSize * globals.printSlot));
      e.strUoff(9, kGlobalsBase, static_cast<std::uint32_t>(kSlotSize * globals.printSlot + kSlotPayload));
    }
  }
  e.bl(program);
  e.movz(0, 0);
  if (globalsFrame != 0) adjustStack(e, globalsFrame, true);
  e.ldpPost(22, 23, 31, 2);
  e.ldpPost(29, 30, 31, 2);
  e.ret();
}

// Lowers a proto and, recursively, every function nested in it. A child's
// label is created before the parent body is lowered so a forward `CLOSURE`
// resolves; the child is emitted after the parent, which keeps the root body
// at the `program` label.
void lowerProto(Encoder& e, const Bytecode& proto, const Plan& plan, bool isRoot,
                const Message* arity) {
  std::vector<Encoder::Label> childLabels(proto.children.size());
  std::vector<const Bytecode*> children;
  children.reserve(proto.children.size());
  for (std::size_t i = 0; i < proto.children.size(); ++i) {
    childLabels[i] = e.newLabel();
    children.push_back(proto.children[i].get());
  }
  std::vector<Encoder::Label> displayLabels(proto.children.size());
  for (std::size_t i = 0; i < proto.children.size(); ++i) {
    displayLabels[i] = addString(e, *plan.blobs, "<fn " + proto.children[i]->name + ">");
  }
  const Frame frame = frameFor(proto, isRoot, &childLabels, &children, &displayLabels, arity);
  std::vector<Encoder::Label> stringLabels(proto.constants.size());
  Plan localPlan = plan;
  localPlan.stringLabels = &stringLabels;
  lowerBody(e, proto, localPlan, frame);
  for (std::size_t i = 0; i < proto.children.size(); ++i) {
    const Bytecode& child = *proto.children[i];
    const int childFixed = child.numParams - (child.variadic ? 1 : 0);
    const std::string expected = std::to_string(childFixed) +
                                 (childFixed == 1 ? " argument" : " arguments") +
                                 (child.variadic ? " or more" : "");
    const Message childArity = addMessage(e, *plan.blobs, child.name + "() expects " + expected);
    e.bind(childLabels[i]);
    lowerProto(e, child, plan, false, &childArity);
  }
}

}  // namespace

std::vector<std::uint8_t> lowerArm64Chunk(const Bytecode& proto) {
  Encoder e;
  std::vector<Blob> blobs;
  std::vector<Encoder::Label> stringLabels(proto.constants.size());
  Plan plan;
  plan.stringLabels = &stringLabels;
  plan.blobs = &blobs;
  const Frame frame = frameFor(proto, true, nullptr, nullptr, nullptr, nullptr);
  lowerBody(e, proto, plan, frame);
  emitBlobs(e, blobs);
  e.finalize();
  return e.code();
}

std::vector<std::uint8_t> lowerEmptyMain() {
  Bytecode proto;
  return lowerArm64Chunk(proto);
}

RuntimePrelude emitRuntimePrelude(const std::string& message) {
  Encoder e;
  const Encoder::Label writeHelper = e.newLabel();
  const Encoder::Label exitHelper = e.newLabel();
  const Encoder::Label messageLabel = e.newLabel();

  // long oskel_write(long fd, const void* ptr, unsigned long len)
  e.bind(writeHelper);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  const std::size_t writeCall = e.blExternal();
  e.ldpPost(29, 30, 31, 2);
  e.ret();

  // void oskel_exit(long code)
  e.bind(exitHelper);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  const std::size_t exitCall = e.blExternal();
  e.ldpPost(29, 30, 31, 2);
  e.ret();

  // int main(void)
  const std::size_t mainOffset = e.offset();
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.movz(0, 1);  // stdout
  e.adr(1, messageLabel);
  e.movImm64(2, message.size());
  e.bl(writeHelper);
  e.movz(0, 0);
  e.ldpPost(29, 30, 31, 2);
  e.ret();

  e.bind(messageLabel);
  e.rawBytes(message);
  e.finalize();

  RuntimePrelude prelude;
  prelude.text = e.code();
  prelude.externals = {
      ExternalRef{writeCall, "write", true, RelocKind::Branch26},
      ExternalRef{exitCall, "exit", true, RelocKind::Branch26},
  };
  prelude.exports = {ExportedSymbol{"main", mainOffset}};
  return prelude;
}

Arm64Image lowerArm64Program(const Bytecode& proto) {
  const GlobalPlan globals = collectGlobals(proto);

  Encoder e;
  Runtime rt;
  rt.write = e.newLabel();
  rt.exit = e.newLabel();
  rt.fail = e.newLabel();
  rt.arityFail = e.newLabel();
  rt.call = e.newLabel();
  rt.closure = e.newLabel();
  rt.cellNew = e.newLabel();
  rt.add = e.newLabel();
  rt.sub = e.newLabel();
  rt.mul = e.newLabel();
  rt.div = e.newLabel();
  rt.mod = e.newLabel();
  rt.eq = e.newLabel();
  rt.neq = e.newLabel();
  rt.lt = e.newLabel();
  rt.lte = e.newLabel();
  rt.gt = e.newLabel();
  rt.gte = e.newLabel();
  rt.neg = e.newLabel();
  rt.notOp = e.newLabel();
  rt.bnot = e.newLabel();
  rt.printBody = e.newLabel();

  std::vector<Blob> blobs;
  rt.notCallable = addMessage(e, blobs, "arm64: cannot call a value that is not a function");
  rt.badArith = addMessage(e, blobs, "arm64: unsupported operand types");
  rt.divZero = addMessage(e, blobs, "arm64: division by zero");
  rt.undefinedVar = addMessage(e, blobs, "arm64: undefined variable");
  rt.printBad = addMessage(e, blobs, "arm64: print cannot render this value yet");
  rt.indexFail = addMessage(e, blobs, "arm64: cannot index this value yet");
  rt.memberFail = addMessage(e, blobs, "arm64: this member is not lowered yet");
  rt.boundsFail = addMessage(e, blobs, "arm64: an array index is out of range");
  rt.lenMember = addMessage(e, blobs, "length");
  rt.indexTypeFail = addMessage(e, blobs, "array index must be an integer");
  rt.iterFail = addMessage(e, blobs, "arm64: cannot iterate this value yet");
  rt.mapKeyTypeFail = addMessage(e, blobs, "map keys must be strings");
  rt.formatDouble = e.newLabel();
  rt.packRest = e.newLabel();
  rt.arrayNew = e.newLabel();
  rt.arrayGrow = e.newLabel();
  rt.arraySet = e.newLabel();
  rt.arrayGet = e.newLabel();
  rt.mapNew = e.newLabel();
  rt.mapGrow = e.newLabel();
  rt.mapGet = e.newLabel();
  rt.mapSet = e.newLabel();
  rt.strEq = e.newLabel();
  const Message space = addMessage(e, blobs, " ");
  const Message newline = addMessage(e, blobs, "\n");
  const Message trueText = addMessage(e, blobs, "true");
  const Message falseText = addMessage(e, blobs, "false");
  const Message nilText = addMessage(e, blobs, "nil");
  const Message fnText = addMessage(e, blobs, "<fn>");

  const std::size_t writeCall = emitWrite(e, rt.write);
  const std::size_t exitCall = emitExit(e, rt.exit);
  emitFail(e, rt);
  const Message got = addMessage(e, blobs, ", got ");
  emitArityFail(e, rt, got);
  emitNumericBinary(e, rt.add, rt, rt.badArith, addOp, [](Encoder& e) { e.fadd(0, 0, 1); });
  emitNumericBinary(e, rt.sub, rt, rt.badArith, subOp, [](Encoder& e) { e.fsub(0, 0, 1); });
  emitNumericBinary(e, rt.mul, rt, rt.badArith, mulOp, [](Encoder& e) { e.fmul(0, 0, 1); });
  emitDiv(e, rt);
  const std::size_t fmodCall = emitMod(e, rt);
  emitEquality(e, rt.eq, rt, Encoder::Eq, 1);
  emitEquality(e, rt.neq, rt, Encoder::Ne, 0);
  emitCompare(e, rt.lt, rt, rt.badArith, Encoder::Lt);
  emitCompare(e, rt.lte, rt, rt.badArith, Encoder::Le);
  emitCompare(e, rt.gt, rt, rt.badArith, Encoder::Gt);
  emitCompare(e, rt.gte, rt, rt.badArith, Encoder::Ge);
  emitNeg(e, rt);
  emitNot(e, rt);
  emitBnot(e, rt);
  emitCall(e, rt);
  const Message fmtDouble = addMessage(e, blobs, std::string("%.*g\0", 5));
  const FormatCalls fmtCalls = emitFormatDouble(e, rt.formatDouble, fmtDouble);
  emitPrint(e, rt, space, newline, trueText, falseText, nilText, fnText);
  const std::size_t closureMalloc = emitClosure(e, rt.closure);
  const std::size_t cellMalloc = emitCellNew(e, rt.cellNew);
  const std::size_t packMalloc = emitPackRest(e, rt.packRest);
  const std::size_t arrayNewMalloc = emitArrayNew(e, rt.arrayNew);
  const std::size_t arrayGrowMalloc = emitArrayGrow(e, rt.arrayGrow);
  emitArraySet(e, rt.arraySet, rt);
  emitArrayGet(e, rt.arrayGet, rt);
  emitStringEqual(e, rt.strEq);
  const std::size_t mapNewMalloc = emitMapNew(e, rt.mapNew);
  const std::size_t mapGrowMalloc = emitMapGrow(e, rt.mapGrow);
  emitMapGet(e, rt.mapGet, rt.strEq);
  emitMapSet(e, rt.mapSet, rt.strEq, rt.mapGrow);

  const Encoder::Label program = e.newLabel();
  e.bind(program);
  Plan plan;
  plan.rt = &rt;
  plan.globals = &globals.slot;
  plan.blobs = &blobs;
  lowerProto(e, proto, plan, true, nullptr);

  const std::size_t mainOffset = e.offset();
  emitMain(e, globals, program, rt);

  emitBlobs(e, blobs);
  e.finalize();

  Arm64Image image;
  image.text = e.code();
  image.mainOffset = mainOffset;
  image.exports = {ExportedSymbol{"main", mainOffset}};
  image.externals = {
      ExternalRef{writeCall, "write", true, RelocKind::Branch26},
      ExternalRef{exitCall, "exit", true, RelocKind::Branch26},
      ExternalRef{closureMalloc, "malloc", true, RelocKind::Branch26},
      ExternalRef{cellMalloc, "malloc", true, RelocKind::Branch26},
      ExternalRef{fmodCall, "fmod", true, RelocKind::Branch26},
      ExternalRef{fmtCalls.snprintfCall, "snprintf", true, RelocKind::Branch26},
      ExternalRef{fmtCalls.strtodCall, "strtod", true, RelocKind::Branch26},
      ExternalRef{fmtCalls.strtofCall, "strtof", true, RelocKind::Branch26},
      ExternalRef{packMalloc, "malloc", true, RelocKind::Branch26},
      ExternalRef{arrayNewMalloc, "malloc", true, RelocKind::Branch26},
      ExternalRef{arrayGrowMalloc, "malloc", true, RelocKind::Branch26},
      ExternalRef{mapNewMalloc, "malloc", true, RelocKind::Branch26},
      ExternalRef{mapGrowMalloc, "malloc", true, RelocKind::Branch26},
  };
  return image;
}

}  // namespace arm64
