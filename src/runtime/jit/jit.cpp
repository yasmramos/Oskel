#include "jit/jit.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

#include "native/codegen.h"
#include "native/target.h"

#if defined(_WIN32)
// Executable memory is not mapped on Windows in this slice; the JIT reports
// "no backend" and the VM keeps interpreting.
#else
#include <sys/mman.h>
#include <unistd.h>
#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif

// The JIT emits x86-64 for the System V ABI only, like the AOT backend. Linux
// and macOS on x86-64 both use that ABI. On any other host (Windows, or arm64
// such as Apple Silicon) there is nothing to run, so `jitCompile` bails out
// immediately instead of producing bytes the process cannot execute.
bool jitHostSupported() {
#if (defined(__linux__) || defined(__APPLE__)) && (defined(__x86_64__) || defined(__amd64__))
  return true;
#else
  return false;
#endif
}

// Why `jitHostSupported()` is false, in the words the CLI reports. The JIT is on
// by default, so a user on a host without a backend would otherwise get an
// interpreter with no hint that `--no-jit` changes nothing and that the backend
// simply does not exist there.
std::string jitUnsupportedReason() {
#if !(defined(__linux__) || defined(__APPLE__))
  return "the JIT backend is built for Linux and x86-64 macOS only";
#elif !(defined(__x86_64__) || defined(__amd64__))
  return "the JIT backend emits x86-64 only";
#else
  return "";
#endif
}

namespace {

// Physical registers a register-resident slot can live in: all caller-saved,
// and a supported proto is a leaf (no `CALL`), so the body makes no call that
// could clobber them. r10/r11 stay scratch and rbp is the frame pointer.
constexpr int kJitRegPoolCount = 7;
constexpr X64Reg kJitRegPool[kJitRegPoolCount] = {
    X64Reg::Rax, X64Reg::Rcx, X64Reg::Rdx, X64Reg::Rsi,
    X64Reg::Rdi, X64Reg::R8, X64Reg::R9};

// A slot in the frame is one `Value` (see `core/value.h`): a tag word then a
// payload word. The emitted body addresses them as memory, so both offsets are
// named here rather than written into every load and store.
constexpr std::int64_t kSlotBytes = static_cast<std::int64_t>(kValueSize);
constexpr std::int64_t kSlotPayload = static_cast<std::int64_t>(kValuePayloadOffset);

// Scratch XMM registers for scalar floating-point arithmetic. A supported proto
// is a leaf, so no call can clobber them, and the allocator never places a slot
// in an XMM register.
constexpr int kJitXmm0 = kXmmBase + 0;
constexpr int kJitXmm1 = kXmmBase + 1;

// -------------------------------------------------------------- value analysis
//
// The JIT only compiles a proto whose body provably manipulates `nil`, `bool`,
// `int`, `float` and `double` alone. Those value kinds carry no reference count
// and own no memory, so the generated code never has to touch the heap or the
// cycle collector: it reads and writes a self-contained register file and
// returns a value. Everything else (strings, containers, functions, globals) is
// left to the interpreter.
//
// `Ty` is the per-register lattice element. `Undef` means "not yet known" and
// is only meaningful while the fixpoint runs; once it settles, a read of an
// `Undef` or `Top` register means the proto is outside the subset.
enum class Ty : std::uint8_t { Undef, Nil, Bool, Int, Float, Double, Top };

Ty mergeTy(Ty a, Ty b) {
  if (a == Ty::Undef) return b;
  if (b == Ty::Undef) return a;
  if (a == b) return a;
  return Ty::Top;
}

bool isScalar(Ty t) {
  return t == Ty::Nil || t == Ty::Bool || t == Ty::Int || t == Ty::Float || t == Ty::Double;
}

bool isNumericTy(Ty t) { return t == Ty::Int || t == Ty::Float || t == Ty::Double; }
bool isFloatTy(Ty t) { return t == Ty::Float || t == Ty::Double; }

// Java-style numeric promotion: int -> float -> double. The result of an
// operation is the widest operand's type.
Ty numericTy(Ty a, Ty b) {
  if (!isNumericTy(a) || !isNumericTy(b)) return Ty::Top;
  if (a == Ty::Double || b == Ty::Double) return Ty::Double;
  if (a == Ty::Float || b == Ty::Float) return Ty::Float;
  return Ty::Int;
}

std::uint64_t bitsOfDouble(double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

double doubleOfBits(std::int64_t bits) {
  double value = 0;
  const std::uint64_t raw = static_cast<std::uint64_t>(bits);
  std::memcpy(&value, &raw, sizeof(value));
  return value;
}

// The raw payload a Value contributes to a JIT slot. Floats store their
// binary64 bit pattern, including a binary32 value widened to double.
std::int64_t valuePayload(const Value& value, Ty kind) {
  switch (kind) {
    case Ty::Bool:
      return value.asBool() ? 1 : 0;
    case Ty::Int:
      return value.asInt();
    case Ty::Float:
    case Ty::Double:
      return static_cast<std::int64_t>(bitsOfDouble(value.asDouble()));
    default:
      return 0;
  }
}

// The parameter type the JIT may assume from the proto's annotation. `float`
// and `double` are exact; every other name, including an unannotated one,
// keeps the old integer-only entry contract.
Ty paramTy(const Bytecode& proto, int index) {
  if (index < 0) return Ty::Top;
  if (index < static_cast<int>(proto.paramTypes.size())) {
    const std::string& name = proto.paramTypes[static_cast<std::size_t>(index)].name;
    if (name == "float") return Ty::Float;
    if (name == "double") return Ty::Double;
    // `int`, an unannotated parameter and every other annotation keep the
    // pre-float integer entry contract; `jitAcceptsArguments` then rejects a
    // call whose value is not an int, so a string/bool/any parameter simply
    // stays interpreted.
    return Ty::Int;
  }
  return Ty::Int;
}

VType paramVType(Ty kind) {
  switch (kind) {
    case Ty::Float:
      return VType::Float;
    case Ty::Double:
      return VType::Double;
    default:
      return VType::Int;
  }
}

const char* vtypeName(VType type) {
  switch (type) {
    case VType::Nil:
      return "nil";
    case VType::Bool:
      return "bool";
    case VType::Int:
      return "int";
    case VType::Float:
      return "float";
    case VType::Double:
      return "double";
    case VType::Str:
      return "string";
    case VType::Error:
      return "error";
    case VType::Array:
      return "array";
    case VType::Map:
      return "map";
    case VType::Func:
      return "function";
    case VType::Range:
      return "range";
    case VType::Ptr:
      return "ptr";
  }
  return "unknown";
}

// The lattice element a constant maps to, or `Top` when the constant is a kind
// the JIT does not handle.
Ty constTy(const Value& value) {
  switch (value.type()) {
    case VType::Nil:
      return Ty::Nil;
    case VType::Bool:
      return Ty::Bool;
    case VType::Int:
      return Ty::Int;
    case VType::Float:
      return Ty::Float;
    case VType::Double:
      return Ty::Double;
    default:
      return Ty::Top;
  }
}

// ------------------------------------------------------ module-level globals
//
// A proto that reads a module-level global used to be outside the subset, which
// left the whole function interpreted: `const LIMIT = 20000000;` plus
// `while (i < LIMIT)` inside a function is the shape of a hot loop whose bound
// lives at module level, and losing the JIT there costs two orders of
// magnitude. The chunk's own writes say what kind a global holds, so a global
// that is only ever written with scalar constants of one kind may be read by a
// compiled body, which stages the value into its frame on entry. The VM checks
// the value's tag on every call -- a later REPL chunk can redefine the name --
// so a compiled body only runs while the assumption still holds.
using GlobalKinds = std::unordered_map<std::string, Ty>;

// `b` of a `GETGLOBAL`/`SETGLOBAL` indexes the proto's own constant pool (the
// VM resolves it with `nameAt`), so the name is recovered here the same way.
std::string globalNameOf(const Bytecode& proto, int index) {
  if (index < 0 || static_cast<std::size_t>(index) >= proto.constants.size()) return {};
  const Value& value = proto.constants[static_cast<std::size_t>(index)];
  return value.isStr() ? value.asStr() : std::string();
}

void mergeGlobalKind(GlobalKinds& kinds, const std::string& name, Ty kind) {
  if (name.empty()) return;
  const auto it = kinds.find(name);
  if (it == kinds.end()) {
    kinds.emplace(name, kind);
  } else if (it->second != kind) {
    it->second = Ty::Top;
  }
}

// Records the kind of every global the chunk writes with a scalar constant. A
// write of any other shape marks the name `Top`, so no compiled body reads it.
// The write must be a `LOADK` of a scalar constant immediately before the
// `SETGLOBAL` and must not be a jump target (which would let control arrive
// with the register holding something else).
void collectGlobalKinds(const Bytecode& proto, GlobalKinds& kinds) {
  std::vector<bool> jumpTarget(proto.code.size(), false);
  for (const Instruction& in : proto.code) {
    if ((in.op == OpCode::JMP || in.op == OpCode::JMP_IF_FALSE || in.op == OpCode::JMP_IF_TRUE) &&
        in.jump >= 0 && static_cast<std::size_t>(in.jump) < jumpTarget.size()) {
      jumpTarget[static_cast<std::size_t>(in.jump)] = true;
    }
  }
  for (std::size_t i = 0; i < proto.code.size(); ++i) {
    const Instruction& in = proto.code[i];
    if (in.op != OpCode::SETGLOBAL) continue;
    const std::string name = globalNameOf(proto, in.b);
    if (name.empty()) continue;
    Ty kind = Ty::Top;
    if (i > 0 && !jumpTarget[i]) {
      const Instruction& prev = proto.code[i - 1];
      if (prev.op == OpCode::LOADK && prev.a == in.a && prev.b >= 0 &&
          static_cast<std::size_t>(prev.b) < proto.constants.size()) {
        kind = constTy(proto.constants[static_cast<std::size_t>(prev.b)]);
      }
    }
    mergeGlobalKind(kinds, name, kind);
  }
  for (const auto& child : proto.children) {
    if (child) collectGlobalKinds(*child, kinds);
  }
}

// The `VType` a scalar slot holds, for the tag contract a staged global is
// checked against.
VType vtypeOf(Ty t) {
  switch (t) {
    case Ty::Nil:
      return VType::Nil;
    case Ty::Bool:
      return VType::Bool;
    case Ty::Float:
      return VType::Float;
    case Ty::Double:
      return VType::Double;
    default:
      return VType::Int;
  }
}

std::uint8_t tagOf(Ty t) {
  switch (t) {
    case Ty::Nil:
      return static_cast<std::uint8_t>(VType::Nil);
    case Ty::Bool:
      return static_cast<std::uint8_t>(VType::Bool);
    case Ty::Float:
      return static_cast<std::uint8_t>(VType::Float);
    case Ty::Double:
      return static_cast<std::uint8_t>(VType::Double);
    default:
      return static_cast<std::uint8_t>(VType::Int);
  }
}

// True when `value` fits in the 32-bit immediate the emitter's `imm32` forms
// take (sign-extended to 64 bits). A value outside this range must go through a
// register, so the caller materializes it first.
bool fitsImm32(std::int64_t value) {
  return value >= -2147483648LL && value <= 2147483647LL;
}

// `n > 0` and a power of two; `log2Pow2` then holds its exponent. Used to turn a
// multiply into a shift.
bool isPow2(std::int64_t n, int& log2Pow2) {
  if (n <= 0) return false;
  const std::uint64_t u = static_cast<std::uint64_t>(n);
  if (u & (u - 1)) return false;
  log2Pow2 = 0;
  while ((u >> log2Pow2) > 1) ++log2Pow2;
  return true;
}

// The interpreter's `intPow` (`ops.cpp`): exponentiation by squaring over
// unsigned 64-bit values, so the result wraps identically. A negative exponent
// is not this path (the interpreter answers a double through `std::pow`).
std::int64_t intPowJit(std::int64_t base, std::int64_t exponent) {
  std::uint64_t result = 1;
  std::uint64_t factor = static_cast<std::uint64_t>(base);
  std::uint64_t exp = static_cast<std::uint64_t>(exponent);
  while (exp > 0) {
    if (exp & 1U) result *= factor;
    factor *= factor;
    exp >>= 1U;
  }
  return static_cast<std::int64_t>(result);
}

// Folds `a OP b` for two int64 operands, wrapping exactly like the interpreter
// (`ops.cpp::binary`). Only the operators the JIT subset accepts reach here.
bool foldBinaryInt(OpCode op, std::int64_t a, std::int64_t b, std::int64_t& out) {
  const std::uint64_t ua = static_cast<std::uint64_t>(a);
  const std::uint64_t ub = static_cast<std::uint64_t>(b);
  switch (op) {
    case OpCode::ADD: out = static_cast<std::int64_t>(ua + ub); return true;
    case OpCode::SUB: out = static_cast<std::int64_t>(ua - ub); return true;
    case OpCode::MUL: out = static_cast<std::int64_t>(ua * ub); return true;
    case OpCode::DIV:
      if (b == 0) return false;
      if (a == std::numeric_limits<std::int64_t>::min() && b == -1) {
        out = a;
      } else {
        out = a / b;
      }
      return true;
    case OpCode::MOD:
      // The interpreter raises on a zero divisor and answers 0 for
      // `INT64_MIN % -1`; the first cannot be folded, the second must not trap.
      if (b == 0) return false;
      if (a == std::numeric_limits<std::int64_t>::min() && b == -1) {
        out = 0;
      } else {
        out = a % b;
      }
      return true;
    case OpCode::POW:
      // A negative exponent leaves the integer path (`std::pow` answers a
      // double), so it is not foldable here.
      if (b < 0) return false;
      out = intPowJit(a, b);
      return true;
    case OpCode::BAND: out = a & b; return true;
    case OpCode::BOR: out = a | b; return true;
    case OpCode::BXOR: out = a ^ b; return true;
    default: return false;
  }
}

// Folds an integer comparison. The interpreter compares signed int64 for
// `LT`/`LTE`/`GT`/`GTE` and value equality for `EQ`/`NEQ`; both agree with the
// signed machine compare for the int/bool operands the subset admits.
bool foldCompareInt(OpCode op, std::int64_t a, std::int64_t b, bool& out) {
  switch (op) {
    case OpCode::EQ: out = a == b; return true;
    case OpCode::NEQ: out = a != b; return true;
    case OpCode::LT: out = a < b; return true;
    case OpCode::LTE: out = a <= b; return true;
    case OpCode::GT: out = a > b; return true;
    case OpCode::GTE: out = a >= b; return true;
    default: return false;
  }
}

// Folds `-x` and `~x` (both preserve `Int`). `!x` is handled with the truthiness
// rule, not here.
bool foldUnaryInt(UnaryOp op, std::int64_t a, std::int64_t& out) {
  switch (op) {
    case UnaryOp::Negate:
      out = static_cast<std::int64_t>(0ULL - static_cast<std::uint64_t>(a));
      return true;
    case UnaryOp::BitNot: out = ~a; return true;
    default: return false;
  }
}

// Folds `a OP b` for a numeric pair, following the interpreter's Java-style
// promotion. Integer operands keep the wrapping integer path; a float/double
// operand widens the result and a binary32 result is rounded back.
bool foldBinaryNumeric(OpCode op, Ty ak, std::int64_t av, Ty bk, std::int64_t bv, Ty& outKind,
                       std::int64_t& out) {
  if (!isNumericTy(ak) || !isNumericTy(bk)) return false;
  if (ak == Ty::Int && bk == Ty::Int) {
    if (!foldBinaryInt(op, av, bv, out)) return false;
    outKind = Ty::Int;
    return true;
  }
  const double a = (ak == Ty::Int) ? static_cast<double>(av) : doubleOfBits(av);
  const double b = (bk == Ty::Int) ? static_cast<double>(bv) : doubleOfBits(bv);
  double result = 0;
  switch (op) {
    case OpCode::ADD:
      result = a + b;
      break;
    case OpCode::SUB:
      result = a - b;
      break;
    case OpCode::MUL:
      result = a * b;
      break;
    case OpCode::DIV:
      if (b == 0.0) return false;
      result = a / b;
      break;
    default:
      return false;
  }
  outKind = numericTy(ak, bk);
  if (outKind == Ty::Float) result = static_cast<float>(result);
  out = static_cast<std::int64_t>(bitsOfDouble(result));
  return true;
}

// Folds a numeric comparison exactly like `ops::binary`: `<`/`>` are ordered,
// `<=`/`>=` are their negations (so an unordered NaN compares true), and
// equality is IEEE equality (so NaN is not equal to itself).
bool foldCompareNumeric(OpCode op, Ty ak, std::int64_t av, Ty bk, std::int64_t bv, bool& out) {
  if (!isNumericTy(ak) || !isNumericTy(bk)) return false;
  if (ak == Ty::Int && bk == Ty::Int) return foldCompareInt(op, av, bv, out);
  const double a = (ak == Ty::Int) ? static_cast<double>(av) : doubleOfBits(av);
  const double b = (bk == Ty::Int) ? static_cast<double>(bv) : doubleOfBits(bv);
  switch (op) {
    case OpCode::LT:
      out = a < b;
      return true;
    case OpCode::LTE:
      out = !(b < a);
      return true;
    case OpCode::GT:
      out = b < a;
      return true;
    case OpCode::GTE:
      out = !(a < b);
      return true;
    case OpCode::EQ:
      out = a == b;
      return true;
    case OpCode::NEQ:
      out = a != b;
      return true;
    default:
      return false;
  }
}

bool numericZero(Ty kind, std::int64_t bits) {
  if (kind == Ty::Int) return bits == 0;
  if (kind == Ty::Float || kind == Ty::Double) return doubleOfBits(bits) == 0.0;
  return false;
}

// Oskel truthiness for a scalar constant: only `nil` and `false` are falsy.
bool truthyConst(Ty kind, std::int64_t value) {
  if (kind == Ty::Nil) return false;
  if (kind == Ty::Bool) return value != 0;
  return true;
}

// The condition code a comparison opcode tests for, and its mirror (`LT` becomes
// `GT`, and so on) so a constant left operand can be compared from the right.
Jcc compareCc(OpCode op) {
  switch (op) {
    case OpCode::EQ: return Jcc::Eq;
    case OpCode::NEQ: return Jcc::Ne;
    case OpCode::LT: return Jcc::Lt;
    case OpCode::LTE: return Jcc::Le;
    case OpCode::GT: return Jcc::Gt;
    default: return Jcc::Ge;
  }
}

Jcc mirrorCc(Jcc cc) {
  switch (cc) {
    case Jcc::Lt: return Jcc::Gt;
    case Jcc::Le: return Jcc::Ge;
    case Jcc::Gt: return Jcc::Lt;
    case Jcc::Ge: return Jcc::Le;
    default: return cc;  // Eq / Ne are symmetric
  }
}

// The complementary condition code, so a branch on a comparison's negation
// still tests the flags the comparison left (`JMP_IF_FALSE` jumps when the
// comparison is false, i.e. on `negateCc` of the comparison's own code).
Jcc negateCc(Jcc cc) {
  switch (cc) {
    case Jcc::Eq: return Jcc::Ne;
    case Jcc::Ne: return Jcc::Eq;
    case Jcc::Lt: return Jcc::Ge;
    case Jcc::Le: return Jcc::Gt;
    case Jcc::Gt: return Jcc::Le;
    case Jcc::Ge: return Jcc::Lt;
    default: return cc;
  }
}

// True for the operators where `a OP b == b OP a`, so a constant on the left can
// be applied as an immediate on the right.
bool isCommutative(OpCode op) {
  switch (op) {
    case OpCode::ADD:
    case OpCode::MUL:
    case OpCode::BAND:
    case OpCode::BOR:
    case OpCode::BXOR:
      return true;
    default:
      return false;
  }
}

struct Analysis {
  bool supported = false;
  int numRegs = 0;
  int numLocals = 0;
  std::vector<bool> reachable;
  // Type of every register and local on entry to each instruction. Index
  // `numRegs + l` is local `l`.
  std::vector<std::vector<Ty>> stateIn;
  // Per slot (registers then locals), true when the slot can live in a
  // physical CPU register instead of its 16-byte stack slot: every reachable
  // read observes a concrete scalar (`nil`/`bool`/`int`/`float`/`double`) and
  // every write stores one. In a supported proto that is *every* slot, because
  // the verifier already rejects any read of a non-scalar; the flag stays
  // explicit so a future opcode that produces a reference type cannot silently
  // break the invariant. The register holds the raw payload (int64, the
  // binary64 bits of a float/double, 0/1 for a bool, 0 for nil); the exact kind
  // at each use is recovered from the dataflow state, so a slot may legitimately
  // change scalar kind across the body.
  std::vector<bool> regResident;

  // Compile-time constant of a slot at the entry of each instruction, or a
  // sentinel `hasConst == false` when the slot is not a known constant there.
  // A slot is constant when every reachable path into the instruction assigns
  // it the same `LOADK` value and nothing else writes it in between; the
  // emitter uses this to fold an operation whose operands are both constant,
  // and to pick an immediate form for one that is. `constVal` holds the
  // payload (int64, the binary64 bits of a float/double, 0/1 for a bool, 0 for
  // nil) and `constKind` its scalar kind, so a folded result keeps the same tag
  // the interpreter would produce.
  std::vector<std::vector<bool>> hasConst;
  std::vector<std::vector<std::int64_t>> constVal;
  std::vector<std::vector<Ty>> constKind;

  // Per instruction, whether the *result* it defines in `a` is a known constant
  // (a pure definition whose value the propagation pinned down). When set, the
  // emitter writes the constant directly and skips the opcode entirely: a
  // `2 * 3` folds to `6`, and a chain folds as far as the constants reach.
  std::vector<bool> defConst;
  std::vector<std::int64_t> defVal;
  std::vector<Ty> defKind;

  // Compare-branch fusion. For a comparison whose boolean result is dead right
  // after a conditional branch on it, the emitter skips materializing the bool
  // and turns the pair into `cmp; jcc`. `fusedBranch[i]` is the branch index a
  // comparison at `i` jumps for, or -1 when the comparison emits normally; a
  // branch listed here emits nothing (the comparison already jumped).
  std::vector<int> fusedBranch;

  // Register allocation. `readReg[i][slot]` is the physical register (an index
  // into `kJitRegPool`, or -1 for a stack slot) holding a slot's value when
  // instruction `i` *reads* it; `writeReg[i][slot]` is the register it lands in
  // when `i` *defines* it. The two differ because one instruction can read and
  // write the same slot through different registers. `entryReg[slot]` is the
  // register a parameter's incoming value is lifted into.
  std::vector<std::vector<int>> readReg;
  std::vector<std::vector<int>> writeReg;
  std::vector<int> entryReg;

  // Per instruction, true when it is a pure definition whose value no reachable
  // read observes (a dead web). The emitter skips it: it is the last residue a
  // folded expression leaves behind, e.g. a `LOADK` whose constant the emitter
  // already used as an immediate.
  std::vector<bool> deadDef;

  // Module-level globals the body reads, one entry per distinct constant index
  // (`b` of a `GETGLOBAL`), sorted by that index. The value of entry `i` is
  // staged into frame slot `numRegs + numLocals + i` on entry, so a `GETGLOBAL`
  // is a slot copy. `globalKinds` holds the scalar kind the chunk's writes
  // prove; the VM re-checks the tag of the live value on every call.
  std::vector<int> globalIndices;
  std::vector<Ty> globalKinds;
};

// The slots an instruction reads. Shared by the liveness pass, the fusion pass
// and the allocator, so they all agree with the VM's operand use.
void instrReads(const Instruction& in, int numRegs, int total, std::vector<int>& out) {
  auto ok = [&](int s) { return s >= 0 && s < total; };
  switch (in.op) {
    case OpCode::MOVE:
      if (ok(in.b)) out.push_back(in.b);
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
    case OpCode::EQ:
    case OpCode::NEQ:
    case OpCode::LT:
    case OpCode::LTE:
    case OpCode::GT:
    case OpCode::GTE:
      if (ok(in.b)) out.push_back(in.b);
      if (ok(in.c)) out.push_back(in.c);
      break;
    case OpCode::UNOP:
      if (ok(in.b)) out.push_back(in.b);
      break;
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE:
      if (ok(in.a)) out.push_back(in.a);
      break;
    case OpCode::DECLLOCAL:
    case OpCode::SETLOCAL:
      if (ok(in.a)) out.push_back(in.a);
      break;
    case OpCode::ARENA_RELEASE:
      // The mark is read back; nothing else happens here (the interpreter has
      // no arena, so the release is a no-op).
      if (ok(in.a)) out.push_back(in.a);
      break;
    case OpCode::GETLOCAL:
      if (ok(numRegs + in.b)) out.push_back(numRegs + in.b);
      break;
    case OpCode::RETURN:
      if (ok(in.a)) out.push_back(in.a);
      break;
    default:
      break;
  }
}

// The slots an instruction defines. Every supported instruction defines at most
// one slot.
void instrWrites(const Instruction& in, int numRegs, int total, std::vector<int>& out) {
  auto ok = [&](int s) { return s >= 0 && s < total; };
  switch (in.op) {
    case OpCode::LOADK:
    case OpCode::MOVE:
    case OpCode::ADD:
    case OpCode::SUB:
    case OpCode::MUL:
    case OpCode::DIV:
    case OpCode::MOD:
    case OpCode::POW:
    case OpCode::BAND:
    case OpCode::BOR:
    case OpCode::BXOR:
    case OpCode::UNOP:
    case OpCode::EQ:
    case OpCode::NEQ:
    case OpCode::LT:
    case OpCode::LTE:
    case OpCode::GT:
    case OpCode::GTE:
    case OpCode::GETLOCAL:
    case OpCode::GETGLOBAL:
    case OpCode::ARENA_MARK:
      if (ok(in.a)) out.push_back(in.a);
      break;
    case OpCode::DECLLOCAL:
    case OpCode::SETLOCAL:
      if (ok(numRegs + in.b)) out.push_back(numRegs + in.b);
      break;
    default:
      break;
  }
}

// The successor instruction indices of `i` (its fall-through and/or its jump
// target). A `RETURN`/`HALT` has none.
void instrSuccessors(const Instruction& in, int i, std::vector<int>& out) {
  switch (in.op) {
    case OpCode::JMP:
      out.push_back(in.jump);
      break;
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE:
      out.push_back(in.jump);
      out.push_back(i + 1);
      break;
    case OpCode::RETURN:
    case OpCode::HALT:
      break;
    default:
      out.push_back(i + 1);
      break;
  }
}

// Web-based register allocation with copy coalescing (PHASE 8.4).
//
// The older scheme tied every slot to a fixed register by index (`R0` to the
// first pool register, `R1` to the second, ...), so a temporary reused for two
// different values forced a copy at each reuse and every `GETLOCAL`/`SETLOCAL`
// copied between the temporary's register and the local's. This pass instead
// gives each *web* -- a maximal set of definitions a single use can observe --
// its own register. Two temporaries whose live ranges do not overlap then share
// a register, and a copy whose two webs do not interfere disappears. It runs
// after the verifier, so every slot is a scalar; a web the 7-register pool
// cannot color keeps its 16-byte stack slot (a `-1` register), exactly like the
// old overflow path.
void allocateRegisters(const Bytecode& proto, Analysis& result) {
  const int n = static_cast<int>(proto.code.size());
  const int numRegs = result.numRegs;
  const int total = numRegs + result.numLocals;
  const int K = kJitRegPoolCount;

  result.readReg.assign(static_cast<std::size_t>(n), std::vector<int>(total, -1));
  result.writeReg.assign(static_cast<std::size_t>(n), std::vector<int>(total, -1));
  result.entryReg.assign(static_cast<std::size_t>(total), -1);
  result.deadDef.assign(static_cast<std::size_t>(n), false);
  if (n == 0 || total == 0) return;

  auto indexOk = [&](int s) { return s >= 0 && s < total; };

  // The slots an instruction actually reads at run time, mirroring the emitter's
  // fold decisions: an operand the emitter replaces by an immediate (a
  // `constIn` hit) is not read, and neither is a branch on a constant or on a
  // `nil`/`int` condition (decided by the type). Liveness over these reads makes
  // a definition nothing observes -- the constant a folded expression leaves
  // behind -- dead, so the emitter can skip it.
  auto constAt = [&](int i, int slot, std::int64_t& v) -> bool {
    if (!indexOk(slot)) return false;
    const std::size_t ii = static_cast<std::size_t>(i);
    if (ii >= result.hasConst.size() ||
        static_cast<std::size_t>(slot) >= result.hasConst[ii].size()) {
      return false;
    }
    if (!result.hasConst[ii][static_cast<std::size_t>(slot)]) return false;
    v = result.constVal[ii][static_cast<std::size_t>(slot)];
    return true;
  };
  auto tyAt = [&](int i, int slot) -> Ty {
    const std::size_t ii = static_cast<std::size_t>(i);
    if (ii >= result.stateIn.size() || !indexOk(slot) ||
        static_cast<std::size_t>(slot) >= result.stateIn[ii].size()) {
      return Ty::Top;
    }
    return result.stateIn[ii][static_cast<std::size_t>(slot)];
  };
  auto runtimeReads = [&](int i, const Instruction& in, std::vector<int>& out) {
    std::int64_t v = 0;
    switch (in.op) {
      case OpCode::MOVE:
        if (indexOk(in.b)) out.push_back(in.b);
        break;
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL:
      case OpCode::DIV:
      case OpCode::MOD:
      case OpCode::POW:
      case OpCode::BAND:
      case OpCode::BOR:
      case OpCode::BXOR: {
        if (result.defConst[static_cast<std::size_t>(i)]) break;
        const bool bc = constAt(i, in.b, v);
        const bool cc = constAt(i, in.c, v);
        if (bc && !cc) { if (indexOk(in.c)) out.push_back(in.c); }
        else if (cc && !bc) { if (indexOk(in.b)) out.push_back(in.b); }
        else { if (indexOk(in.b)) out.push_back(in.b); if (indexOk(in.c)) out.push_back(in.c); }
        break;
      }
      case OpCode::EQ:
      case OpCode::NEQ:
      case OpCode::LT:
      case OpCode::LTE:
      case OpCode::GT:
      case OpCode::GTE: {
        if (result.defConst[static_cast<std::size_t>(i)]) break;
        const bool bc = constAt(i, in.b, v) && fitsImm32(v);
        const bool cc = constAt(i, in.c, v) && fitsImm32(v);
        if (bc && !cc) { if (indexOk(in.c)) out.push_back(in.c); }
        else if (cc && !bc) { if (indexOk(in.b)) out.push_back(in.b); }
        else { if (indexOk(in.b)) out.push_back(in.b); if (indexOk(in.c)) out.push_back(in.c); }
        break;
      }
      case OpCode::UNOP: {
        if (result.defConst[static_cast<std::size_t>(i)]) break;
        if (static_cast<UnaryOp>(in.c) == UnaryOp::Not) {
          const Ty t = tyAt(i, in.b);
          if (t == Ty::Nil || t == Ty::Int) break;  // result decided by the type
        }
        if (indexOk(in.b)) out.push_back(in.b);
        break;
      }
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE: {
        if (constAt(i, in.a, v)) break;  // branch decided at compile time
        const Ty t = tyAt(i, in.a);
        if (t == Ty::Nil || t == Ty::Int) break;  // decided by the type
        if (indexOk(in.a)) out.push_back(in.a);
        break;
      }
      case OpCode::DECLLOCAL:
      case OpCode::SETLOCAL:
        if (constAt(i, in.a, v)) break;
        if (indexOk(in.a)) out.push_back(in.a);
        break;
      case OpCode::GETLOCAL:
        if (constAt(i, numRegs + in.b, v)) break;
        if (indexOk(numRegs + in.b)) out.push_back(numRegs + in.b);
        break;
      case OpCode::RETURN:
        if (indexOk(in.a)) out.push_back(in.a);
        break;
      default:
        break;
    }
  };

  // Fallback: the pre-8.4 fixed by-index mapping, used when a live slot has no
  // reaching definition (which the verifier should already have ruled out).
  auto identityMapping = [&]() {
    result.readReg.assign(static_cast<std::size_t>(n), std::vector<int>(total, -1));
    result.writeReg.assign(static_cast<std::size_t>(n), std::vector<int>(total, -1));
    result.entryReg.assign(static_cast<std::size_t>(total), -1);
    result.deadDef.assign(static_cast<std::size_t>(n), false);
    for (int s = 0; s < total; ++s) {
      if (s < K && static_cast<std::size_t>(s) < result.regResident.size() &&
          result.regResident[static_cast<std::size_t>(s)]) {
        result.entryReg[static_cast<std::size_t>(s)] = s;
        for (int i = 0; i < n; ++i) {
          result.readReg[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] = s;
          result.writeReg[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] = s;
        }
      }
    }
  };

  // Definitions: one per writing instruction, plus a synthetic entry definition
  // per parameter (its incoming value).
  std::vector<int> genDef(static_cast<std::size_t>(n), -1);
  std::vector<int> defSlot;
  std::vector<int> defInstr;
  std::vector<int> entryDef(static_cast<std::size_t>(total), -1);
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    std::vector<int> wr;
    instrWrites(proto.code[static_cast<std::size_t>(i)], numRegs, total, wr);
    if (!wr.empty()) {
      genDef[static_cast<std::size_t>(i)] = static_cast<int>(defSlot.size());
      defSlot.push_back(wr[0]);
      defInstr.push_back(i);
    }
  }
  for (int p = 0; p < proto.numParams && p < numRegs; ++p) {
    entryDef[static_cast<std::size_t>(p)] = static_cast<int>(defSlot.size());
    defSlot.push_back(p);
    defInstr.push_back(-1);
  }
  const int numDefs = static_cast<int>(defSlot.size());
  if (numDefs == 0) return;

  // Liveness per slot (backward fixpoint).
  std::vector<std::vector<bool>> liveIn(static_cast<std::size_t>(n), std::vector<bool>(total, false));
  std::vector<std::vector<bool>> liveOut(static_cast<std::size_t>(n), std::vector<bool>(total, false));
  {
    bool changed = true;
    int guard = 0;
    while (changed && guard++ < 100000) {
      changed = false;
      for (int i = n - 1; i >= 0; --i) {
        if (!result.reachable[static_cast<std::size_t>(i)]) continue;
        std::vector<bool> out(total, false);
        std::vector<int> succ;
        instrSuccessors(proto.code[static_cast<std::size_t>(i)], i, succ);
        for (int s : succ) {
          if (s < 0 || s >= n || !result.reachable[static_cast<std::size_t>(s)]) continue;
          for (int k = 0; k < total; ++k) {
            if (liveIn[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)]) {
              out[static_cast<std::size_t>(k)] = true;
            }
          }
        }
        std::vector<bool> in = out;
        std::vector<int> wr;
        instrWrites(proto.code[static_cast<std::size_t>(i)], numRegs, total, wr);
        for (int w : wr) in[static_cast<std::size_t>(w)] = false;
        std::vector<int> rd;
        runtimeReads(i, proto.code[static_cast<std::size_t>(i)], rd);
        for (int r : rd) in[static_cast<std::size_t>(r)] = true;
        if (out != liveOut[static_cast<std::size_t>(i)] || in != liveIn[static_cast<std::size_t>(i)]) {
          liveOut[static_cast<std::size_t>(i)] = out;
          liveIn[static_cast<std::size_t>(i)] = in;
          changed = true;
        }
      }
    }
  }

  // Reaching definitions (forward fixpoint).
  std::vector<std::vector<char>> reach(static_cast<std::size_t>(n), std::vector<char>(numDefs, 0));
  std::vector<std::vector<char>> reachOut(static_cast<std::size_t>(n), std::vector<char>(numDefs, 0));
  std::vector<std::vector<int>> preds(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    std::vector<int> succ;
    instrSuccessors(proto.code[static_cast<std::size_t>(i)], i, succ);
    for (int s : succ) {
      if (s >= 0 && s < n && result.reachable[static_cast<std::size_t>(s)]) {
        preds[static_cast<std::size_t>(s)].push_back(i);
      }
    }
  }
  {
    bool changed = true;
    int guard = 0;
    while (changed && guard++ < 100000) {
      changed = false;
      for (int i = 0; i < n; ++i) {
        if (!result.reachable[static_cast<std::size_t>(i)]) continue;
        std::vector<char> in(numDefs, 0);
        if (i == 0) {
          for (int p = 0; p < proto.numParams && p < numRegs; ++p) {
            if (entryDef[static_cast<std::size_t>(p)] >= 0) in[static_cast<std::size_t>(entryDef[static_cast<std::size_t>(p)])] = 1;
          }
        }
        for (int p : preds[static_cast<std::size_t>(i)]) {
          for (int d = 0; d < numDefs; ++d) {
            if (reachOut[static_cast<std::size_t>(p)][static_cast<std::size_t>(d)]) in[static_cast<std::size_t>(d)] = 1;
          }
        }
        std::vector<char> out = in;
        std::vector<int> wr;
        instrWrites(proto.code[static_cast<std::size_t>(i)], numRegs, total, wr);
        for (int s : wr) {
          for (int d = 0; d < numDefs; ++d) {
            if (defSlot[static_cast<std::size_t>(d)] == s) out[static_cast<std::size_t>(d)] = 0;
          }
        }
        if (genDef[static_cast<std::size_t>(i)] >= 0) out[static_cast<std::size_t>(genDef[static_cast<std::size_t>(i)])] = 1;
        if (in != reach[static_cast<std::size_t>(i)] || out != reachOut[static_cast<std::size_t>(i)]) {
          reach[static_cast<std::size_t>(i)] = in;
          reachOut[static_cast<std::size_t>(i)] = out;
          changed = true;
        }
      }
    }
  }

  // Web construction: definitions a single live use can observe share a web, so
  // at any point where a slot is live all its reaching definitions are one web
  // and a read can name a single register.
  std::vector<int> uf(static_cast<std::size_t>(numDefs));
  for (int d = 0; d < numDefs; ++d) uf[static_cast<std::size_t>(d)] = d;
  auto find = [&](int x) {
    while (uf[static_cast<std::size_t>(x)] != x) {
      uf[static_cast<std::size_t>(x)] = uf[static_cast<std::size_t>(uf[static_cast<std::size_t>(x)])];
      x = uf[static_cast<std::size_t>(x)];
    }
    return x;
  };
  auto unite = [&](int a, int b) {
    a = find(a);
    b = find(b);
    if (a != b) uf[static_cast<std::size_t>(a)] = b;
  };
  bool consistent = true;
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    for (int s = 0; s < total; ++s) {
      const bool lin = liveIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)];
      const bool lout = liveOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)];
      if (!lin && !lout) continue;
      const std::vector<char>& set = lin ? reach[static_cast<std::size_t>(i)] : reachOut[static_cast<std::size_t>(i)];
      int first = -1;
      for (int d = 0; d < numDefs; ++d) {
        if (set[static_cast<std::size_t>(d)] && defSlot[static_cast<std::size_t>(d)] == s) {
          if (first < 0) first = d;
          else unite(first, d);
        }
      }
      if (first < 0 && s < proto.numParams && entryDef[static_cast<std::size_t>(s)] >= 0) first = entryDef[static_cast<std::size_t>(s)];
      if (first < 0) consistent = false;
    }
  }
  if (!consistent) {
    identityMapping();
    return;
  }

  std::vector<int> webOf(static_cast<std::size_t>(numDefs), -1);
  std::vector<int> rootToWeb(static_cast<std::size_t>(numDefs), -1);
  int numWebs = 0;
  for (int d = 0; d < numDefs; ++d) {
    const int r = find(d);
    if (rootToWeb[static_cast<std::size_t>(r)] < 0) rootToWeb[static_cast<std::size_t>(r)] = numWebs++;
    webOf[static_cast<std::size_t>(d)] = rootToWeb[static_cast<std::size_t>(r)];
  }

  // Per instruction and slot, the web of the reaching definition.
  std::vector<std::vector<int>> webIn(static_cast<std::size_t>(n), std::vector<int>(total, -1));
  std::vector<std::vector<int>> webOut(static_cast<std::size_t>(n), std::vector<int>(total, -1));
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    for (int d = 0; d < numDefs; ++d) {
      if (reach[static_cast<std::size_t>(i)][static_cast<std::size_t>(d)]) {
        webIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(defSlot[static_cast<std::size_t>(d)])] = webOf[static_cast<std::size_t>(d)];
      }
      if (reachOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(d)]) {
        webOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(defSlot[static_cast<std::size_t>(d)])] = webOf[static_cast<std::size_t>(d)];
      }
    }
  }

  // Interference: two webs that are live at the same point need different
  // registers. A *pure copy* web (a `MOVE`/`GETLOCAL`/`DECLLOCAL`/`SETLOCAL`
  // whose destination web has no other definition) holds its source's value
  // wherever both are live, so the edge between the pair is spurious: dropping
  // it lets the copy coalesce away.
  auto webAt = [&](int i, int s) -> int {
    if (!indexOk(s)) return -1;
    return webIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)];
  };
  std::vector<std::vector<char>> adj(static_cast<std::size_t>(numWebs), std::vector<char>(numWebs, 0));
  std::vector<std::vector<char>> moveRel(static_cast<std::size_t>(numWebs), std::vector<char>(numWebs, 0));
  {
    std::vector<int> webDefCount(static_cast<std::size_t>(numWebs), 0);
    for (int d = 0; d < numDefs; ++d) webDefCount[static_cast<std::size_t>(webOf[static_cast<std::size_t>(d)])]++;
    for (int i = 0; i < n; ++i) {
      if (!result.reachable[static_cast<std::size_t>(i)]) continue;
      if (genDef[static_cast<std::size_t>(i)] < 0) continue;
      const Instruction& in = proto.code[static_cast<std::size_t>(i)];
      const int dw = webOf[static_cast<std::size_t>(genDef[static_cast<std::size_t>(i)])];
      int sw = -1;
      switch (in.op) {
        case OpCode::MOVE: sw = webAt(i, in.b); break;
        case OpCode::GETLOCAL: sw = webAt(i, numRegs + in.b); break;
        case OpCode::DECLLOCAL:
        case OpCode::SETLOCAL: sw = webAt(i, in.a); break;
        default: break;
      }
      if (sw >= 0 && sw != dw && webDefCount[static_cast<std::size_t>(dw)] == 1) {
        moveRel[static_cast<std::size_t>(sw)][static_cast<std::size_t>(dw)] = 1;
        moveRel[static_cast<std::size_t>(dw)][static_cast<std::size_t>(sw)] = 1;
      }
    }
  }
  auto addEdge = [&](int a, int b) {
    if (a >= 0 && b >= 0 && a != b && !moveRel[static_cast<std::size_t>(a)][static_cast<std::size_t>(b)]) {
      adj[static_cast<std::size_t>(a)][static_cast<std::size_t>(b)] = 1;
      adj[static_cast<std::size_t>(b)][static_cast<std::size_t>(a)] = 1;
    }
  };
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    std::vector<int> inw;
    std::vector<int> outw;
    for (int s = 0; s < total; ++s) {
      if (liveIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] && webIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] >= 0) {
        inw.push_back(webIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)]);
      }
      if (liveOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] && webOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] >= 0) {
        outw.push_back(webOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)]);
      }
    }
    for (std::size_t x = 0; x < inw.size(); ++x) {
      for (std::size_t y = x + 1; y < inw.size(); ++y) addEdge(inw[x], inw[y]);
    }
    for (std::size_t x = 0; x < outw.size(); ++x) {
      for (std::size_t y = x + 1; y < outw.size(); ++y) addEdge(outw[x], outw[y]);
    }
  }

  // Copy coalescing: a copy `dst = src` whose two webs do not interfere can
  // share a register, which removes the move. The candidates are the copies
  // themselves and an arithmetic definition that overwrites one of its operands
  // (`s = s + x`), which becomes an in-place update.
  std::vector<std::pair<int, int>> copies;
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    if (genDef[static_cast<std::size_t>(i)] < 0) continue;
    const Instruction& in = proto.code[static_cast<std::size_t>(i)];
    const int dw = webOf[static_cast<std::size_t>(genDef[static_cast<std::size_t>(i)])];
    auto note = [&](int srcWeb) { if (srcWeb >= 0 && srcWeb != dw) copies.emplace_back(srcWeb, dw); };
    switch (in.op) {
      case OpCode::MOVE:
        note(webAt(i, in.b));
        break;
      case OpCode::GETLOCAL:
        note(webAt(i, numRegs + in.b));
        break;
      case OpCode::DECLLOCAL:
      case OpCode::SETLOCAL:
        note(webAt(i, in.a));
        break;
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL:
      case OpCode::BAND:
      case OpCode::BOR:
      case OpCode::BXOR:
        if (in.a == in.b) note(webAt(i, in.b));
        if (in.a == in.c) note(webAt(i, in.c));
        break;
      default:
        break;
    }
  }

  std::vector<int> wuf(static_cast<std::size_t>(numWebs));
  for (int w = 0; w < numWebs; ++w) wuf[static_cast<std::size_t>(w)] = w;
  auto wfind = [&](int x) {
    while (wuf[static_cast<std::size_t>(x)] != x) {
      wuf[static_cast<std::size_t>(x)] = wuf[static_cast<std::size_t>(wuf[static_cast<std::size_t>(x)])];
      x = wuf[static_cast<std::size_t>(x)];
    }
    return x;
  };
  std::vector<std::vector<int>> members(static_cast<std::size_t>(numWebs));
  for (int w = 0; w < numWebs; ++w) members[static_cast<std::size_t>(w)].push_back(w);
  for (const auto& c : copies) {
    const int ra = wfind(c.first);
    const int rb = wfind(c.second);
    if (ra == rb) continue;
    bool clash = false;
    for (int x : members[static_cast<std::size_t>(ra)]) {
      for (int y = 0; y < numWebs && !clash; ++y) {
        if (adj[static_cast<std::size_t>(x)][static_cast<std::size_t>(y)] && wfind(y) == rb) clash = true;
      }
      if (clash) break;
    }
    for (int y : members[static_cast<std::size_t>(rb)]) {
      for (int x = 0; x < numWebs && !clash; ++x) {
        if (adj[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] && wfind(x) == ra) clash = true;
      }
      if (clash) break;
    }
    if (clash) continue;
    // Keep the merged web colorable: its distinct neighbour roots must be fewer
    // than the pool, or the merge only creates a spill.
    std::vector<int> nbrs;
    auto addNbr = [&](int root) {
      for (int z : nbrs) {
        if (z == root) return;
      }
      nbrs.push_back(root);
    };
    for (int x : members[static_cast<std::size_t>(ra)]) {
      for (int y = 0; y < numWebs; ++y) {
        if (adj[static_cast<std::size_t>(x)][static_cast<std::size_t>(y)]) addNbr(wfind(y));
      }
    }
    for (int y : members[static_cast<std::size_t>(rb)]) {
      for (int x = 0; x < numWebs; ++x) {
        if (adj[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)]) addNbr(wfind(x));
      }
    }
    if (static_cast<int>(nbrs.size()) >= K) continue;
    wuf[static_cast<std::size_t>(rb)] = ra;
    for (int y : members[static_cast<std::size_t>(rb)]) members[static_cast<std::size_t>(ra)].push_back(y);
    members[static_cast<std::size_t>(rb)].clear();
  }

  // Greedy colouring on the merged interference graph; a web with no free colour
  // keeps its stack slot.
  std::vector<int> color(static_cast<std::size_t>(numWebs), -1);
  {
    std::vector<int> roots;
    for (int w = 0; w < numWebs; ++w) {
      if (wfind(w) == w) roots.push_back(w);
    }
    std::vector<std::vector<int>> fadj(static_cast<std::size_t>(numWebs));
    for (int w = 0; w < numWebs; ++w) {
      for (int y = 0; y < numWebs; ++y) {
        if (!adj[static_cast<std::size_t>(w)][static_cast<std::size_t>(y)]) continue;
        const int a = wfind(w);
        const int b = wfind(y);
        if (a == b) continue;
        bool seen = false;
        for (int z : fadj[static_cast<std::size_t>(a)]) {
          if (z == b) { seen = true; break; }
        }
        if (!seen) {
          fadj[static_cast<std::size_t>(a)].push_back(b);
          fadj[static_cast<std::size_t>(b)].push_back(a);
        }
      }
    }
    std::sort(roots.begin(), roots.end(), [&](int a, int b) {
      return fadj[static_cast<std::size_t>(a)].size() > fadj[static_cast<std::size_t>(b)].size();
    });
    for (int r : roots) {
      std::vector<char> used(K, 0);
      for (int nb : fadj[static_cast<std::size_t>(r)]) {
        if (color[static_cast<std::size_t>(nb)] >= 0) used[static_cast<std::size_t>(color[static_cast<std::size_t>(nb)])] = 1;
      }
      int c = -1;
      for (int k = 0; k < K; ++k) {
        if (!used[static_cast<std::size_t>(k)]) { c = k; break; }
      }
      color[static_cast<std::size_t>(r)] = c;
    }
  }
  std::vector<int> regOf(static_cast<std::size_t>(numWebs), -1);
  for (int w = 0; w < numWebs; ++w) regOf[static_cast<std::size_t>(w)] = color[static_cast<std::size_t>(wfind(w))];

  // A web that never appears in a live set is dead: its definition writes a value
  // nothing reads, so the emitter skips it.
  std::vector<char> webLive(static_cast<std::size_t>(numWebs), 0);
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    for (int s = 0; s < total; ++s) {
      if (liveIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] && webIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] >= 0) {
        webLive[static_cast<std::size_t>(webIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)])] = 1;
      }
      if (liveOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] && webOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] >= 0) {
        webLive[static_cast<std::size_t>(webOut[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)])] = 1;
      }
    }
  }
  for (int d = 0; d < numDefs; ++d) {
    if (defInstr[static_cast<std::size_t>(d)] >= 0 && !webLive[static_cast<std::size_t>(webOf[static_cast<std::size_t>(d)])]) {
      result.deadDef[static_cast<std::size_t>(defInstr[static_cast<std::size_t>(d)])] = true;
    }
  }
  // A fused comparison is not dead: it emits the `cmp; jcc` for its branch.
  for (int i = 0; i < n; ++i) {
    if (result.fusedBranch[static_cast<std::size_t>(i)] >= 0) result.deadDef[static_cast<std::size_t>(i)] = false;
  }

  // Publish the allocation.
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    for (int s = 0; s < total; ++s) {
      if (liveIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] && webIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] >= 0) {
        result.readReg[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] = regOf[static_cast<std::size_t>(webIn[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)])];
      }
    }
    if (genDef[static_cast<std::size_t>(i)] >= 0 && !result.deadDef[static_cast<std::size_t>(i)]) {
      const int s = defSlot[static_cast<std::size_t>(genDef[static_cast<std::size_t>(i)])];
      result.writeReg[static_cast<std::size_t>(i)][static_cast<std::size_t>(s)] =
          regOf[static_cast<std::size_t>(webOf[static_cast<std::size_t>(genDef[static_cast<std::size_t>(i)])])];
    }
  }
  for (int p = 0; p < proto.numParams && p < numRegs; ++p) {
    if (entryDef[static_cast<std::size_t>(p)] >= 0) {
      result.entryReg[static_cast<std::size_t>(p)] = regOf[static_cast<std::size_t>(webOf[static_cast<std::size_t>(entryDef[static_cast<std::size_t>(p)])])];
    }
  }
}

// Forward dataflow to a fixpoint, then a verification pass. The fixpoint is a
// sound over-approximation: a register the fixpoint cannot pin down to a
// concrete scalar fails the verification pass, so an unsupported proto is
// rejected rather than miscompiled.
Analysis analyze(const Bytecode& proto, const GlobalKinds* globals) {
  Analysis result;
  // Both windows come from the proto's single derivation: `frameRegisters`
  // keeps every parameter in a slot even when a hand-built proto
  // under-reports `numRegisters`, so the entry-state loop below and the
  // emitter's argument copy always find one.
  result.numRegs = proto.frameRegisters();
  result.numLocals = proto.frameLocals();
  const int total = result.numRegs + result.numLocals;
  // `emitProto` reserves 16*(total+1) bytes with `sub rsp, imm32`; a frame past
  // the signed 32-bit immediate would wrap the displacement. Reject the proto so
  // the interpreter runs it instead of a miscompiled body.
  if (static_cast<std::int64_t>(total) + 1 >
      std::numeric_limits<std::int32_t>::max() / 16) {
    return result;
  }
  const int n = static_cast<int>(proto.code.size());

  // A proto with children, captures or externs could instantiate a closure or
  // call out at run time; none of that is expressible in the subset.
  if (!proto.children.empty() || !proto.upvalues.empty() || !proto.externs.empty() ||
      proto.variadic) {
    return result;
  }

  result.reachable.assign(n, false);
  result.stateIn.assign(n, std::vector<Ty>(total, Ty::Undef));
  if (n == 0) {
    result.supported = true;
    return result;
  }

  // Entry state: a parameter starts at the type its annotation declares. An
  // unannotated parameter keeps the old integer-only contract, which
  // `jitAcceptsArguments` enforces at the call site. Locals start undeclared.
  result.reachable[0] = true;
  for (int i = 0; i < proto.numParams && i < result.numRegs; ++i) {
    const Ty declared = paramTy(proto, i);
    if (declared == Ty::Top) return result;
    result.stateIn[0][i] = declared;
  }

  auto indexOk = [&](int r) { return r >= 0 && r < total; };

  // Transfer function: writes the out-state of one instruction in place. A
  // violated requirement by a *concrete* input is not fatal here; the
  // verification pass below catches it once the fixpoint has settled.
  auto transfer = [&](const Instruction& in, std::vector<Ty>& st) {
    auto reg = [&](int r) -> Ty { return indexOk(r) ? st[r] : Ty::Top; };
    auto local = [&](int l) -> Ty { return indexOk(result.numRegs + l) ? st[result.numRegs + l] : Ty::Top; };
    auto setLocal = [&](int l, Ty t) { if (indexOk(result.numRegs + l)) st[result.numRegs + l] = t; };

    switch (in.op) {
      case OpCode::LOADK:
        if (indexOk(in.a) && in.b >= 0 && static_cast<std::size_t>(in.b) < proto.constants.size()) {
          st[in.a] = constTy(proto.constants[static_cast<std::size_t>(in.b)]);
        }
        break;
      case OpCode::MOVE:
        if (indexOk(in.a)) st[in.a] = reg(in.b);
        break;
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL:
      case OpCode::DIV:
      case OpCode::MOD:
      case OpCode::POW: {
        const Ty x = reg(in.b), y = reg(in.c);
        if (indexOk(in.a)) {
          if (x == Ty::Undef || y == Ty::Undef)
            st[in.a] = Ty::Undef;
          else
            st[in.a] = numericTy(x, y);
        }
        break;
      }
      case OpCode::BAND:
      case OpCode::BOR:
      case OpCode::BXOR: {
        const Ty x = reg(in.b), y = reg(in.c);
        if (indexOk(in.a)) {
          if (x == Ty::Int && y == Ty::Int) st[in.a] = Ty::Int;
          else if (x == Ty::Undef || y == Ty::Undef) st[in.a] = Ty::Undef;
          else st[in.a] = Ty::Top;
        }
        break;
      }
      case OpCode::UNOP: {
        const Ty x = reg(in.b);
        if (!indexOk(in.a)) break;
        if (static_cast<UnaryOp>(in.c) == UnaryOp::Not) {
          st[in.a] = Ty::Bool;  // `!x` is a bool whatever `x` is
        } else if (isNumericTy(x)) {
          st[in.a] = x;  // unary `-` keeps the numeric kind; `~` is int-only
        } else {
          st[in.a] = x == Ty::Undef ? Ty::Undef : Ty::Top;
        }
        break;
      }
      case OpCode::EQ:
      case OpCode::NEQ:
      case OpCode::LT:
      case OpCode::LTE:
      case OpCode::GT:
      case OpCode::GTE:
        if (indexOk(in.a)) st[in.a] = Ty::Bool;
        break;
      case OpCode::DECLLOCAL:
      case OpCode::SETLOCAL:
        setLocal(in.b, reg(in.a));
        break;
      case OpCode::ARENA_MARK:
        // The interpreter's mark is the integer 0, so the JIT may treat it as
        // that constant: it is only ever handed back to `ARENA_RELEASE`.
        if (indexOk(in.a)) st[in.a] = Ty::Int;
        break;
      case OpCode::ARENA_RELEASE:
        break;
      case OpCode::GETLOCAL:
        if (indexOk(in.a)) st[in.a] = local(in.b);
        break;
      case OpCode::GETGLOBAL: {
        // A global carries the kind the chunk's writes prove; a name the scan
        // did not pin down stays `Top` and the verifier rejects the proto.
        Ty kind = Ty::Top;
        if (globals != nullptr) {
          const std::string name = globalNameOf(proto, in.b);
          if (!name.empty()) {
            const auto it = globals->find(name);
            if (it != globals->end()) kind = it->second;
          }
        }
        if (indexOk(in.a)) st[in.a] = kind;
        break;
      }
      case OpCode::JMP:
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE:
      case OpCode::RETURN:
      case OpCode::HALT:
        break;
      default:
        break;
    }
  };

  auto successors = [&](int i, std::vector<int>& out) {
    const Instruction& in = proto.code[static_cast<std::size_t>(i)];
    switch (in.op) {
      case OpCode::JMP:
        out.push_back(in.jump);
        break;
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE:
        out.push_back(in.jump);
        out.push_back(i + 1);
        break;
      case OpCode::RETURN:
      case OpCode::HALT:
        break;
      default:
        out.push_back(i + 1);
        break;
    }
  };

  bool changed = true;
  int guard = 0;
  while (changed && guard++ < 100000) {
    changed = false;
    for (int i = 0; i < n; ++i) {
      if (!result.reachable[static_cast<std::size_t>(i)]) continue;
      std::vector<Ty> out = result.stateIn[static_cast<std::size_t>(i)];
      transfer(proto.code[static_cast<std::size_t>(i)], out);
      std::vector<int> succ;
      successors(i, succ);
      for (int s : succ) {
        if (s < 0 || s > n) continue;  // validated in the verification pass
        if (s == n) continue;          // falling off the end returns nil
        if (!result.reachable[static_cast<std::size_t>(s)]) {
          result.reachable[static_cast<std::size_t>(s)] = true;
          changed = true;
        }
        std::vector<Ty>& dst = result.stateIn[static_cast<std::size_t>(s)];
        for (int k = 0; k < total; ++k) {
          const Ty merged = mergeTy(dst[static_cast<std::size_t>(k)], out[static_cast<std::size_t>(k)]);
          if (merged != dst[static_cast<std::size_t>(k)]) {
            dst[static_cast<std::size_t>(k)] = merged;
            changed = true;
          }
        }
      }
    }
  }

  // Constant propagation (see `Analysis::hasConst`). A slot is constant on entry
  // to an instruction when *every* reachable predecessor agrees on the same
  // `LOADK` value and no other instruction wrote the slot on the way in. The
  // lattice is `Undef` (no path yet), `Const(kind, value)`, and `Top` (not
  // constant): two paths with different values meet at `Top`. Only `LOADK` seeds
  // a constant; a write of anything else makes the slot `Top`. The emitter then
  // folds an operation whose operands are both constant and picks an immediate
  // form when one of them is.
  result.hasConst.assign(n, std::vector<bool>(total, false));
  result.constVal.assign(n, std::vector<std::int64_t>(total, 0));
  result.constKind.assign(n, std::vector<Ty>(total, Ty::Undef));
  {
    // -1 = Undef (unseen), 0 = Top (not constant), 1 = constant.
    std::vector<std::vector<std::int8_t>> state(n, std::vector<std::int8_t>(total, -1));
    std::vector<std::vector<std::int64_t>> value(n, std::vector<std::int64_t>(total, 0));
    std::vector<std::vector<Ty>> kind(n, std::vector<Ty>(total, Ty::Undef));
    // Out-state of each instruction (its result), kept for the final pass so a
    // definition's own value can be read back once the fixpoint has settled.
    std::vector<std::vector<std::int8_t>> outStateArr(n, std::vector<std::int8_t>(total, -1));
    std::vector<std::vector<std::int64_t>> outValArr(n, std::vector<std::int64_t>(total, 0));
    std::vector<std::vector<Ty>> outKindArr(n, std::vector<Ty>(total, Ty::Undef));
    // Entry: the parameters are not constants.
    for (int i = 0; i < proto.numParams && i < result.numRegs; ++i) state[0][i] = 0;

    bool changed = true;
    int guard = 0;
    while (changed && guard++ < 100000) {
      changed = false;
      for (int i = 0; i < n; ++i) {
        if (!result.reachable[static_cast<std::size_t>(i)]) continue;
        const Instruction& in = proto.code[static_cast<std::size_t>(i)];
        std::vector<std::int8_t> outState = state[i];
        std::vector<std::int64_t> outValue = value[i];
        std::vector<Ty> outKind = kind[i];
        // Apply the instruction's effect to the out-state (in place). A write
        // overwrites whatever the slot held on entry: a constant write makes it
        // `Const`, any other write makes it `Top`.
        auto writeConst = [&](int slot, bool isConst, std::int64_t v, Ty k) {
          if (!indexOk(slot)) return;
          if (isConst) {
            outState[slot] = 1;
            outValue[slot] = v;
            outKind[slot] = k;
          } else {
            outState[slot] = 0;
          }
        };
        // Read a slot as a constant, or `false` when it is not.
        auto readConst = [&](int slot, std::int64_t& v, Ty& k) {
          if (!indexOk(slot) || outState[slot] != 1) return false;
          v = outValue[slot];
          k = outKind[slot];
          return true;
        };
        // An arithmetic/comparison result is constant only when both operands
        // are; fold it exactly like the interpreter, else mark it Top.
        auto foldInto = [&](int dst, bool isCompare) {
          std::int64_t av = 0, bv = 0;
          Ty ak = Ty::Undef, bk = Ty::Undef;
          const bool aConst = readConst(in.b, av, ak);
          const bool bConst = readConst(in.c, bv, bk);
          if (!aConst || !bConst) {
            writeConst(dst, false, 0, Ty::Undef);
            return;
          }
          std::int64_t res = 0;
          Ty resultKind = Ty::Undef;
          bool ok = false;
          if (isCompare) {
            bool compared = false;
            if (isNumericTy(ak) && isNumericTy(bk)) {
              ok = foldCompareNumeric(in.op, ak, av, bk, bv, compared);
            } else if (ak == Ty::Bool && bk == Ty::Bool &&
                       (in.op == OpCode::EQ || in.op == OpCode::NEQ)) {
              compared = (av == bv) == (in.op == OpCode::EQ);
              ok = true;
            }
            res = compared ? 1 : 0;
            resultKind = Ty::Bool;
          } else if (in.op == OpCode::BAND || in.op == OpCode::BOR || in.op == OpCode::BXOR) {
            if (ak == Ty::Int && bk == Ty::Int) {
              ok = foldBinaryInt(in.op, av, bv, res);
              resultKind = Ty::Int;
            }
          } else {
            ok = foldBinaryNumeric(in.op, ak, av, bk, bv, resultKind, res);
          }
          if (ok) {
            writeConst(dst, true, res, resultKind);
          } else {
            writeConst(dst, false, 0, Ty::Undef);
          }
        };
        switch (in.op) {
          case OpCode::LOADK: {
            const Value& k = proto.constants[static_cast<std::size_t>(in.b)];
            const Ty t = constTy(k);
            writeConst(in.a, t != Ty::Top, valuePayload(k, t), t);
            break;
          }
          case OpCode::MOVE:
            if (outState[in.b] == 1) writeConst(in.a, true, outValue[in.b], outKind[in.b]);
            else writeConst(in.a, false, 0, Ty::Undef);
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
            foldInto(in.a, false);
            break;
          case OpCode::EQ:
          case OpCode::NEQ:
          case OpCode::LT:
          case OpCode::LTE:
          case OpCode::GT:
          case OpCode::GTE:
            foldInto(in.a, false);
            break;
          case OpCode::UNOP: {
            const UnaryOp op = static_cast<UnaryOp>(in.c);
            std::int64_t bv = 0;
            Ty bk = Ty::Undef;
            if (op == UnaryOp::Not) {
              if (readConst(in.b, bv, bk)) writeConst(in.a, true, truthyConst(bk, bv) ? 0 : 1, Ty::Bool);
              else writeConst(in.a, false, 0, Ty::Undef);
            } else if (op == UnaryOp::Negate) {
              if (!readConst(in.b, bv, bk) || !isNumericTy(bk)) {
                writeConst(in.a, false, 0, Ty::Undef);
                break;
              }
              if (bk == Ty::Int) {
                std::int64_t res = 0;
                if (foldUnaryInt(op, bv, res))
                  writeConst(in.a, true, res, Ty::Int);
                else
                  writeConst(in.a, false, 0, Ty::Undef);
              } else {
                const std::int64_t res = static_cast<std::int64_t>(bitsOfDouble(-doubleOfBits(bv)));
                writeConst(in.a, true, res, bk);
              }
            } else {
              std::int64_t res = 0;
              if (readConst(in.b, bv, bk) && foldUnaryInt(op, bv, res)) {
                writeConst(in.a, true, res, Ty::Int);
              } else {
                writeConst(in.a, false, 0, Ty::Undef);
              }
            }
            break;
          }
          case OpCode::DECLLOCAL:
          case OpCode::SETLOCAL:
            if (outState[in.a] == 1) {
              writeConst(result.numRegs + in.b, true, outValue[in.a], outKind[in.a]);
            } else {
              writeConst(result.numRegs + in.b, false, 0, Ty::Undef);
            }
            break;
          case OpCode::ARENA_MARK:
            writeConst(in.a, true, 0, Ty::Int);
            break;
          case OpCode::ARENA_RELEASE:
            break;
          case OpCode::GETGLOBAL:
            // The staged value is not known until the call runs.
            writeConst(in.a, false, 0, Ty::Undef);
            break;
          case OpCode::GETLOCAL: {
            const int slot = result.numRegs + in.b;
            if (indexOk(slot) && outState[slot] == 1) {
              writeConst(in.a, true, outValue[slot], outKind[slot]);
            } else {
              writeConst(in.a, false, 0, Ty::Undef);
            }
            break;
          }
          default:
            break;
        }
        // Remember this instruction's out-state; the final (no-change) sweep
        // leaves the settled values here for the definition check below.
        outStateArr[i] = outState;
        outValArr[i] = outValue;
        outKindArr[i] = outKind;
        // Propagate to the successors, meeting each slot.
        std::vector<int> succ;
        successors(i, succ);
        for (int s : succ) {
          if (s < 0 || s >= n) continue;
          for (int k = 0; k < total; ++k) {
            const std::int8_t cur = state[s][k];
            const std::int8_t inc = outState[k];
            if (inc == -1) continue;  // nothing known from this path
            if (cur == -1) {
              state[s][k] = inc;
              value[s][k] = outValue[k];
              kind[s][k] = outKind[k];
              changed = true;
            } else if (cur == 1) {
              if (inc == 0 || value[s][k] != outValue[k] || kind[s][k] != outKind[k]) {
                state[s][k] = 0;
                changed = true;
              }
            }
            // cur == 0 stays Top.
          }
        }
      }
    }
    for (int i = 0; i < n; ++i) {
      for (int s = 0; s < total; ++s) {
        if (state[i][s] == 1) {
          result.hasConst[i][s] = true;
          result.constVal[i][s] = value[i][s];
          result.constKind[i][s] = kind[i][s];
        }
      }
    }
    // A definition whose *result* is a pinned constant can skip its opcode. Only
    // a pure opcode qualifies; a `MOVE`/`GETLOCAL` still needs the copy because
    // the destination may not be constant elsewhere, and a `LOADK` already just
    // materializes a constant.
    result.defConst.assign(n, false);
    result.defVal.assign(n, 0);
    result.defKind.assign(n, Ty::Undef);
    for (int i = 0; i < n; ++i) {
      if (!result.reachable[static_cast<std::size_t>(i)]) continue;
      const Instruction& in = proto.code[static_cast<std::size_t>(i)];
      bool pure = false;
      switch (in.op) {
        case OpCode::ADD:
        case OpCode::SUB:
        case OpCode::MUL:
        case OpCode::DIV:
        case OpCode::MOD:
        case OpCode::POW:
        case OpCode::BAND:
        case OpCode::BOR:
        case OpCode::BXOR:
        case OpCode::EQ:
        case OpCode::NEQ:
        case OpCode::LT:
        case OpCode::LTE:
        case OpCode::GT:
        case OpCode::GTE:
        case OpCode::UNOP:
          pure = true;
          break;
        default:
          break;
      }
      if (pure && indexOk(in.a) && outStateArr[i][in.a] == 1) {
        result.defConst[i] = true;
        result.defVal[i] = outValArr[i][in.a];
        result.defKind[i] = outKindArr[i][in.a];
      }
    }
  }

  // Verification pass against the settled state. Every register read must be a
  // concrete scalar and every opcode must be one the JIT can lower.
  for (int i = 0; i < n; ++i) {
    if (!result.reachable[static_cast<std::size_t>(i)]) continue;
    const Instruction& in = proto.code[static_cast<std::size_t>(i)];
    const std::vector<Ty>& st = result.stateIn[static_cast<std::size_t>(i)];
    auto reg = [&](int r) -> Ty { return indexOk(r) ? st[static_cast<std::size_t>(r)] : Ty::Top; };
    auto local = [&](int l) -> Ty {
      return indexOk(result.numRegs + l) ? st[static_cast<std::size_t>(result.numRegs + l)]
                                         : Ty::Top;
    };
    auto scalarReg = [&](int r) { return isScalar(reg(r)); };
    auto intReg = [&](int r) { return reg(r) == Ty::Int; };
    auto numericReg = [&](int r) { return isNumericTy(reg(r)); };
    auto constAt = [&](int slot, std::int64_t& value, Ty& kind) {
      if (!indexOk(slot)) return false;
      const std::size_t ii = static_cast<std::size_t>(i);
      if (ii >= result.hasConst.size() ||
          static_cast<std::size_t>(slot) >= result.hasConst[ii].size() ||
          !result.hasConst[ii][static_cast<std::size_t>(slot)]) {
        return false;
      }
      value = result.constVal[ii][static_cast<std::size_t>(slot)];
      kind = result.constKind[ii][static_cast<std::size_t>(slot)];
      return true;
    };

    switch (in.op) {
      case OpCode::LOADK:
        if (!indexOk(in.a) || in.b < 0 ||
            static_cast<std::size_t>(in.b) >= proto.constants.size() ||
            constTy(proto.constants[static_cast<std::size_t>(in.b)]) == Ty::Top) {
          return result;
        }
        break;
      case OpCode::MOVE:
        if (!indexOk(in.a) || !scalarReg(in.b)) return result;
        break;
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL:
        if (!indexOk(in.a) || !numericReg(in.b) || !numericReg(in.c)) return result;
        break;
      case OpCode::DIV: {
        if (!indexOk(in.a) || !numericReg(in.b) || !numericReg(in.c)) return result;
        // The interpreter raises on a zero divisor, and the JIT body has no
        // error path. Only a known non-zero constant divisor is safe; a folded
        // constant expression may also take the integer path.
        std::int64_t divisor = 0;
        Ty divisorKind = Ty::Undef;
        if (!constAt(in.c, divisor, divisorKind) || !isNumericTy(divisorKind) ||
            numericZero(divisorKind, divisor)) {
          return result;
        }
        if (result.defConst[static_cast<std::size_t>(i)]) break;
        const Ty resultKind = numericTy(reg(in.b), reg(in.c));
        if (resultKind != Ty::Float && resultKind != Ty::Double) return result;
        break;
      }
      case OpCode::MOD: {
        // An integer remainder needs a divisor the body can prove: a zero
        // divisor raises in the interpreter and the body has no error path,
        // and `INT64_MIN % -1` is the one case `idiv` traps on while the
        // interpreter answers 0. Everything else is a plain `idiv`.
        if (!indexOk(in.a) || !intReg(in.b) || !intReg(in.c)) return result;
        std::int64_t divisor = 0;
        Ty divisorKind = Ty::Undef;
        if (!constAt(in.c, divisor, divisorKind) || divisorKind != Ty::Int || divisor == 0 ||
            divisor == -1) {
          return result;
        }
        break;
      }
      case OpCode::POW: {
        // The integer path is exponentiation by squaring over unsigned
        // arithmetic, so it wraps like `intPow`. The exponent must be a
        // constant: a variable one needs a loop the leaf body does not have,
        // and a negative one answers a double through `std::pow`.
        if (!indexOk(in.a) || !intReg(in.b) || !intReg(in.c)) return result;
        std::int64_t exponent = 0;
        Ty exponentKind = Ty::Undef;
        if (!constAt(in.c, exponent, exponentKind) || exponentKind != Ty::Int || exponent < 0) {
          return result;
        }
        break;
      }
      case OpCode::BAND:
      case OpCode::BOR:
      case OpCode::BXOR:
        if (!indexOk(in.a) || !intReg(in.b) || !intReg(in.c)) return result;
        break;
      case OpCode::UNOP:
        if (!indexOk(in.a) || !indexOk(in.b)) return result;
        if (static_cast<UnaryOp>(in.c) == UnaryOp::Not) {
          if (!scalarReg(in.b)) return result;
        } else if (static_cast<UnaryOp>(in.c) == UnaryOp::Negate) {
          if (!numericReg(in.b)) return result;
        } else if (static_cast<UnaryOp>(in.c) == UnaryOp::BitNot) {
          if (!intReg(in.b)) return result;
        } else {
          return result;  // unknown selector
        }
        break;
      case OpCode::EQ:
      case OpCode::NEQ:
        if (!indexOk(in.a)) return result;
        if (!((numericReg(in.b) && numericReg(in.c)) ||
              (reg(in.b) == Ty::Bool && reg(in.c) == Ty::Bool))) {
          return result;
        }
        break;
      case OpCode::LT:
      case OpCode::LTE:
      case OpCode::GT:
      case OpCode::GTE:
        if (!indexOk(in.a) || !numericReg(in.b) || !numericReg(in.c)) return result;
        break;
      case OpCode::JMP:
        if (in.jump < 0 || in.jump > n) return result;
        break;
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE:
        if (!indexOk(in.a) || !scalarReg(in.a) || in.jump < 0 || in.jump > n) return result;
        break;
      case OpCode::DECLLOCAL:
        // The local is being declared here, so only the source must be scalar;
        // the slot itself is Undef until this instruction defines it.
        if (!scalarReg(in.a) || !indexOk(result.numRegs + in.b)) return result;
        break;
      case OpCode::SETLOCAL:
        if (!scalarReg(in.a) || !indexOk(result.numRegs + in.b) || !isScalar(local(in.b)))
          return result;
        break;
      case OpCode::ARENA_MARK:
        if (!indexOk(in.a)) return result;
        break;
      case OpCode::ARENA_RELEASE:
        // A release reads the mark and writes nothing; the interpreter does not
        // even validate it (only the compiler emits the pair), so the JIT only
        // needs a home for the operand.
        if (!indexOk(in.a)) return result;
        break;
      case OpCode::GETLOCAL:
        if (!indexOk(in.a) || !indexOk(result.numRegs + in.b) || !isScalar(local(in.b)))
          return result;
        break;
      case OpCode::GETGLOBAL: {
        if (!indexOk(in.a)) return result;
        Ty kind = Ty::Top;
        if (globals != nullptr) {
          const std::string name = globalNameOf(proto, in.b);
          if (!name.empty()) {
            const auto it = globals->find(name);
            if (it != globals->end()) kind = it->second;
          }
        }
        if (!isScalar(kind)) return result;
        if (std::find(result.globalIndices.begin(), result.globalIndices.end(), in.b) ==
            result.globalIndices.end()) {
          result.globalIndices.push_back(in.b);
          result.globalKinds.push_back(kind);
        }
        break;
      }
      case OpCode::RETURN:
        if (!indexOk(in.a) || !scalarReg(in.a)) return result;
        break;
      case OpCode::HALT:
        break;
      default:
        return result;  // globals, calls, closures, collections, iteration
    }
  }

  // Register-resident-slot discovery (see `Analysis::regResident`). Runs after
  // verification, so every reachable instruction is already known valid and
  // every operand read is a concrete scalar. A slot is register-resident when
  // every reachable read observes a scalar and every write stores one; the
  // verifier already guarantees reads, so only the writes need a pass. The
  // scalar kind at each use is read back from `stateIn` when the body is
  // emitted, so a slot may change kind (`bool` result feeding an `int` slot,
  // and back) without leaving its register.
  result.regResident.assign(static_cast<std::size_t>(total), false);
  {
    std::vector<bool> everRead(static_cast<std::size_t>(total), false);
    std::vector<bool> scalarWrite(static_cast<std::size_t>(total), true);
    auto noteRead = [&](int slot) {
      if (indexOk(slot)) everRead[static_cast<std::size_t>(slot)] = true;
    };
    auto noteWrite = [&](int slot, Ty t) {
      if (!indexOk(slot)) return;
      if (!isScalar(t)) scalarWrite[static_cast<std::size_t>(slot)] = false;
    };
    // A parameter enters at its declared type, a write with no instruction
    // behind it.
    for (int i = 0; i < proto.numParams && i < result.numRegs; ++i) {
      noteWrite(i, paramTy(proto, i));
    }
    for (int i = 0; i < n; ++i) {
      if (!result.reachable[static_cast<std::size_t>(i)]) continue;
      const Instruction& in = proto.code[static_cast<std::size_t>(i)];
      const std::vector<Ty>& st = result.stateIn[static_cast<std::size_t>(i)];
      auto ty = [&](int r) { return indexOk(r) ? st[static_cast<std::size_t>(r)] : Ty::Top; };
      auto lty = [&](int l) {
        const int slot = result.numRegs + l;
        return indexOk(slot) ? st[static_cast<std::size_t>(slot)] : Ty::Top;
      };
      switch (in.op) {
        case OpCode::LOADK:
          noteWrite(in.a, constTy(proto.constants[static_cast<std::size_t>(in.b)]));
          break;
        case OpCode::MOVE:
          noteRead(in.b);
          noteWrite(in.a, ty(in.b));
          break;
        case OpCode::ADD:
        case OpCode::SUB:
        case OpCode::MUL:
        case OpCode::DIV:
        case OpCode::MOD:
        case OpCode::POW:
          noteRead(in.b);
          noteRead(in.c);
          noteWrite(in.a, numericTy(ty(in.b), ty(in.c)));
          break;
        case OpCode::BAND:
        case OpCode::BOR:
        case OpCode::BXOR:
          noteRead(in.b);
          noteRead(in.c);
          noteWrite(in.a, Ty::Int);
          break;
        case OpCode::UNOP: {
          noteRead(in.b);
          const UnaryOp op = static_cast<UnaryOp>(in.c);
          noteWrite(in.a,
                    op == UnaryOp::Not ? Ty::Bool : (op == UnaryOp::Negate ? ty(in.b) : Ty::Int));
          break;
        }
        case OpCode::EQ:
        case OpCode::NEQ:
        case OpCode::LT:
        case OpCode::LTE:
        case OpCode::GT:
        case OpCode::GTE:
          noteRead(in.b);
          noteRead(in.c);
          noteWrite(in.a, Ty::Bool);
          break;
        case OpCode::JMP_IF_FALSE:
        case OpCode::JMP_IF_TRUE:
          noteRead(in.a);
          break;
        case OpCode::DECLLOCAL:
        case OpCode::SETLOCAL:
          noteRead(in.a);
          noteWrite(result.numRegs + in.b, ty(in.a));
          break;
        case OpCode::ARENA_MARK:
          noteWrite(in.a, Ty::Int);
          break;
        case OpCode::ARENA_RELEASE:
          noteRead(in.a);
          break;
        case OpCode::GETLOCAL:
          noteRead(result.numRegs + in.b);
          noteWrite(in.a, lty(in.b));
          break;
        case OpCode::GETGLOBAL: {
          Ty kind = Ty::Top;
          if (globals != nullptr) {
            const std::string name = globalNameOf(proto, in.b);
            if (!name.empty()) {
              const auto it = globals->find(name);
              if (it != globals->end()) kind = it->second;
            }
          }
          noteWrite(in.a, kind);
          break;
        }
        case OpCode::RETURN:
          noteRead(in.a);
          break;
        default:
          break;
      }
    }
    for (int s = 0; s < total; ++s) {
      const std::size_t slot = static_cast<std::size_t>(s);
      result.regResident[slot] = everRead[slot] && scalarWrite[slot];
    }
  }

  // Dead-constant analysis now lives in `allocateRegisters`: a definition whose
  // web no live read observes is a `deadDef` the emitter skips, which covers the
  // constant a folded expression leaves behind. See `Analysis::deadDef`.

  // Compare-branch fusion (see `Analysis::fusedBranch`). Backward liveness over
  // the reachable instructions; a comparison's boolean result may be dropped
  // only when it is dead once the branch that consumes it has run, and only when
  // that branch is reached by fall-through alone (never a jump target), so
  // skipping it cannot lose a re-test of the condition.
  result.fusedBranch.assign(n, -1);
  {
    auto reads = [&](const Instruction& in, std::vector<int>& out) {
      instrReads(in, result.numRegs, total, out);
    };
    auto writes = [&](const Instruction& in, std::vector<int>& out) {
      instrWrites(in, result.numRegs, total, out);
    };

    std::vector<std::vector<bool>> liveIn(n, std::vector<bool>(total, false));
    std::vector<std::vector<bool>> liveOut(n, std::vector<bool>(total, false));
    bool lchanged = true;
    int lguard = 0;
    while (lchanged && lguard++ < 100000) {
      lchanged = false;
      for (int i = n - 1; i >= 0; --i) {
        if (!result.reachable[static_cast<std::size_t>(i)]) continue;
        std::vector<bool> out(total, false);
        std::vector<int> succ;
        successors(i, succ);
        for (int s : succ) {
          if (s < 0 || s >= n || !result.reachable[static_cast<std::size_t>(s)]) continue;
          for (int k = 0; k < total; ++k) {
            if (liveIn[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)]) {
              out[static_cast<std::size_t>(k)] = true;
            }
          }
        }
        std::vector<bool> in = out;
        std::vector<int> wr;
        writes(proto.code[static_cast<std::size_t>(i)], wr);
        for (int w : wr) in[static_cast<std::size_t>(w)] = false;
        std::vector<int> rd;
        reads(proto.code[static_cast<std::size_t>(i)], rd);
        for (int r : rd) in[static_cast<std::size_t>(r)] = true;
        const std::size_t ii = static_cast<std::size_t>(i);
        if (out != liveOut[ii] || in != liveIn[ii]) {
          liveOut[ii] = out;
          liveIn[ii] = in;
          lchanged = true;
        }
      }
    }

    std::vector<bool> isJumpTarget(n, false);
    for (int i = 0; i < n; ++i) {
      if (!result.reachable[static_cast<std::size_t>(i)]) continue;
      const Instruction& in = proto.code[static_cast<std::size_t>(i)];
      if ((in.op == OpCode::JMP || in.op == OpCode::JMP_IF_FALSE ||
           in.op == OpCode::JMP_IF_TRUE) &&
          in.jump >= 0 && in.jump < n) {
        isJumpTarget[static_cast<std::size_t>(in.jump)] = true;
      }
    }

    for (int i = 0; i + 1 < n; ++i) {
      if (!result.reachable[static_cast<std::size_t>(i)]) continue;
      const Instruction& in = proto.code[static_cast<std::size_t>(i)];
      switch (in.op) {
        case OpCode::EQ:
        case OpCode::NEQ:
        case OpCode::LT:
        case OpCode::LTE:
        case OpCode::GT:
        case OpCode::GTE:
          break;
        default:
          continue;
      }
      if (result.defConst[static_cast<std::size_t>(i)]) continue;  // the branch sees a constant
      // A float comparison needs more than one condition code (orderedness plus
      // the predicate), so it materializes a bool and lets the branch test it.
      const std::vector<Ty>& state = result.stateIn[static_cast<std::size_t>(i)];
      if (in.b >= 0 && in.b < total && in.c >= 0 && in.c < total &&
          (isFloatTy(state[static_cast<std::size_t>(in.b)]) ||
           isFloatTy(state[static_cast<std::size_t>(in.c)]))) {
        continue;
      }
      const int j = i + 1;
      if (!result.reachable[static_cast<std::size_t>(j)]) continue;
      const Instruction& br = proto.code[static_cast<std::size_t>(j)];
      if (br.op != OpCode::JMP_IF_FALSE && br.op != OpCode::JMP_IF_TRUE) continue;
      if (br.a != in.a || !indexOk(in.a)) continue;
      if (isJumpTarget[static_cast<std::size_t>(j)]) continue;
      if (liveOut[static_cast<std::size_t>(j)][static_cast<std::size_t>(in.a)]) continue;
      result.fusedBranch[static_cast<std::size_t>(i)] = j;
    }
  }

  // Register allocation (see `Analysis::readReg`/`writeReg`/`entryReg` and
  // `allocateRegisters`). Runs last: it needs the fusion result to know which
  // definitions the emitter still emits.
  allocateRegisters(proto, result);

  result.supported = true;
  return result;
}

// ------------------------------------------------------------------ lowering

// Emits the native body of a supported proto. The convention matches
// `JitFunction::Entry`: args in rdi, argc in rsi, out pointer in rdx.
std::vector<std::uint8_t> emitProto(const Bytecode& proto, const Analysis& analysis) {
  CodeGen cg(Target::linuxX64());

  const int numRegs = analysis.numRegs;
  const int numLocals = analysis.numLocals;
  const int n = static_cast<int>(proto.code.size());
  const int total = numRegs + numLocals;
  // Frame slots: registers, then locals, then one per staged global, then the
  // out pointer.
  const int numGlobals = static_cast<int>(analysis.globalIndices.size());
  // The globals pointer gets a frame slot of its own: `rcx` carries it on
  // entry and is also one of the allocator's registers, so it cannot survive
  // in the register file.
  const int globalsSlot = numGlobals > 0 ? total + numGlobals + 1 : -1;
  const std::int64_t frameSize =
      kSlotBytes * (static_cast<std::int64_t>(total) + numGlobals + 1 + (numGlobals > 0 ? 1 : 0));

  // A slot is numbered 0..numRegs-1 for registers, numRegs..total-1 for locals
  // and total..total+numGlobals-1 for the staged globals, so one formula places
  // every slot in the frame.
  auto slotDisp = [](int s) { return -kSlotBytes * (static_cast<std::int64_t>(s) + 1); };
  auto outDisp = [&]() { return slotDisp(total + numGlobals); };

  // Register allocation lookup. `curI` is the instruction being emitted, set at
  // the top of the loop below; these helpers resolve a slot's register through
  // the allocation tables. A slot is read through `analysis.readReg` and defined
  // through `analysis.writeReg` (or `entryReg` for a parameter's incoming
  // value), so one instruction can read and write the same slot through
  // different registers. An entry is an index into `kJitRegPool`, or -1 for a
  // slot that keeps its 16-byte stack slot.
  int curI = -1;
  auto readRegOf = [&](int i, int slot) -> int {
    if (slot < 0 || slot >= total) return -1;
    const std::size_t ii = static_cast<std::size_t>(i);
    if (ii >= analysis.readReg.size()) return -1;
    return analysis.readReg[ii][static_cast<std::size_t>(slot)];
  };
  auto writeRegOf = [&](int i, int slot) -> int {
    if (slot < 0 || slot >= total) return -1;
    const std::size_t ii = static_cast<std::size_t>(i);
    if (ii >= analysis.writeReg.size()) return -1;
    return analysis.writeReg[ii][static_cast<std::size_t>(slot)];
  };
  auto poolReg = [&](int idx) { return kJitRegPool[idx]; };
  auto entryRegOf = [&](int slot) -> int {
    if (slot < 0 || slot >= total) return -1;
    return analysis.entryReg[static_cast<std::size_t>(slot)];
  };

  // One label per instruction plus one for the implicit end.
  std::vector<CodeGen::Label> labels(static_cast<std::size_t>(n) + 1);
  for (auto& label : labels) label = cg.newLabel();
  const CodeGen::Label endLabel = labels[static_cast<std::size_t>(n)];

  // Writes a full tagged stack slot (payload qword + tag byte).
  auto storeSlot = [&](std::int64_t disp, std::uint8_t tag, std::int64_t payload) {
    cg.movImm(X64Reg::R11, payload);
    cg.movToMem(X64Reg::Rbp, disp + kSlotPayload, X64Reg::R11);
    cg.movImmByteToMem(X64Reg::Rbp, disp, tag);
  };
  // Copies a tagged stack slot (payload qword + tag byte) without touching
  // refcounts: only scalars reach here, and none of them owns a reference.
  auto copySlot = [&](std::int64_t dstDisp, std::int64_t srcDisp) {
    cg.movFromMem(X64Reg::R10, X64Reg::Rbp, srcDisp + kSlotPayload);
    cg.movToMem(X64Reg::Rbp, dstDisp + kSlotPayload, X64Reg::R10);
    cg.movzxFromMem(X64Reg::R11, X64Reg::Rbp, srcDisp);
    cg.movByteToMem(X64Reg::Rbp, dstDisp, X64Reg::R11);
  };
  // Loads the raw scalar payload of a slot into `dst`, reading the slot at
  // instruction `i`: from its allocated register when it has one, else from the
  // stack payload word. The tag is not read; the caller knows the slot's scalar
  // kind from the dataflow state.
  auto loadScalarAt = [&](int i, X64Reg dst, int slot) {
    const int r = readRegOf(i, slot);
    if (r >= 0) {
      if (poolReg(r) != dst) cg.movReg(dst, poolReg(r));
    } else {
      cg.movFromMem(dst, X64Reg::Rbp, slotDisp(slot) + kSlotPayload);
    }
  };
  // Writes a canonical scalar payload (`src`: a full int64, or 0/1 for a bool)
  // of kind `kind` to a slot's register allocated at instruction `i`, else to
  // the stack slot plus the kind's tag.
  auto storeScalarAt = [&](int i, int slot, Ty kind, X64Reg src) {
    const int r = writeRegOf(i, slot);
    if (r >= 0) {
      if (poolReg(r) != src) cg.movReg(poolReg(r), src);
    } else {
      cg.movToMem(X64Reg::Rbp, slotDisp(slot) + kSlotPayload, src);
      cg.movImmByteToMem(X64Reg::Rbp, slotDisp(slot), tagOf(kind));
    }
  };
  // Copies a whole slot between the two representations at instruction `i`.
  // `kind` is the scalar kind of the source at this point, needed when the
  // destination is a stack slot (to pick its tag).
  auto copySlotValueAt = [&](int i, int dstSlot, Ty kind, int srcSlot) {
    // `copySlot` copies the payload word and the tag byte only; it never touches
    // a refcount. That is correct because the JIT subset is scalar, so a
    // refcounted value never reaches a slot copy. Pin the invariant here.
    assert(isScalar(kind) &&
           "copySlotValueAt is scalar-only; a refcounted value needs RC handling");
    const int sr = readRegOf(i, srcSlot);
    const int dr = writeRegOf(i, dstSlot);
    if (sr >= 0 && dr >= 0) {
      if (poolReg(dr) != poolReg(sr)) cg.movReg(poolReg(dr), poolReg(sr));
    } else if (sr >= 0) {
      storeScalarAt(i, dstSlot, kind, poolReg(sr));
    } else if (dr >= 0) {
      loadScalarAt(i, poolReg(dr), srcSlot);
    } else {
      copySlot(slotDisp(dstSlot), slotDisp(srcSlot));
    }
  };
  // `dst = base ** exponent` for a constant, non-negative integer exponent.
  // Exponentiation by squaring, unrolled at compile time over the exponent's
  // bits: the low 64 bits are the interpreter's `intPow`, so overflow wraps
  // identically and the body still makes no call.
  auto emitIntPow = [&](int dst, int baseSlot, std::int64_t exponent) {
    if (exponent == 0) {
      cg.movImm(X64Reg::R10, 1);
      storeScalarAt(curI, dst, Ty::Int, X64Reg::R10);
      return;
    }
    if (exponent == 1) {
      loadScalarAt(curI, X64Reg::R10, baseSlot);
      storeScalarAt(curI, dst, Ty::Int, X64Reg::R10);
      return;
    }
    loadScalarAt(curI, X64Reg::R11, baseSlot);
    cg.movImm(X64Reg::R10, 1);
    std::uint64_t e = static_cast<std::uint64_t>(exponent);
    while (e != 0) {
      if ((e & 1U) != 0) cg.imulReg(X64Reg::R10, X64Reg::R11);
      e >>= 1U;
      if (e != 0) cg.imulReg(X64Reg::R11, X64Reg::R11);
    }
    storeScalarAt(curI, dst, Ty::Int, X64Reg::R10);
  };
  auto epilogue = [&]() {
    cg.movReg(X64Reg::Rsp, X64Reg::Rbp);
    cg.pop(X64Reg::Rbp);
    cg.retInsn();
  };
  auto returnValue = [&](int i, int slot, Ty kind) {
    cg.movFromMem(X64Reg::R11, X64Reg::Rbp, outDisp());  // out pointer
    const int r = readRegOf(i, slot);
    if (r >= 0) {
      cg.movToMem(X64Reg::R11, 8, poolReg(r));
      cg.movImmByteToMem(X64Reg::R11, 0, tagOf(kind));
    } else {
      cg.movFromMem(X64Reg::R10, X64Reg::Rbp, slotDisp(slot) + kSlotPayload);  // payload
      cg.movToMem(X64Reg::R11, 8, X64Reg::R10);
      cg.movzxFromMem(X64Reg::R10, X64Reg::Rbp, slotDisp(slot));  // tag
      cg.movByteToMem(X64Reg::R11, 0, X64Reg::R10);
    }
    epilogue();
  };
  auto returnNil = [&]() {
    cg.movFromMem(X64Reg::R11, X64Reg::Rbp, outDisp());
    cg.movImm(X64Reg::R10, 0);
    cg.movToMem(X64Reg::R11, 8, X64Reg::R10);
    cg.movByteToMem(X64Reg::R11, 0, X64Reg::R10);
    epilogue();
  };

  // Prologue: frame, save the out pointer, copy the incoming arguments to their
  // stack slots, then lift the ones with an entry register. The lift runs after
  // the whole copy loop, so it may freely use rdi/rsi (the argument pointer and
  // count) as destinations.
  cg.push(X64Reg::Rbp);
  cg.movReg(X64Reg::Rbp, X64Reg::Rsp);
  cg.subRegImm32(X64Reg::Rsp, static_cast<std::int32_t>(frameSize));
  cg.movToMem(X64Reg::Rbp, outDisp(), X64Reg::Rdx);
  if (numGlobals > 0) cg.movToMem(X64Reg::Rbp, slotDisp(globalsSlot), X64Reg::Rcx);
  for (int i = 0; i < proto.numParams && i < numRegs; ++i) {
    cg.movFromMem(X64Reg::R10, X64Reg::Rdi, kSlotBytes * i + kSlotPayload);
    cg.movToMem(X64Reg::Rbp, slotDisp(i) + kSlotPayload, X64Reg::R10);
    cg.movzxFromMem(X64Reg::R10, X64Reg::Rdi, kSlotBytes * i);
    cg.movByteToMem(X64Reg::Rbp, slotDisp(i), X64Reg::R10);
  }
  for (int i = 0; i < proto.numParams && i < numRegs; ++i) {
    if (entryRegOf(i) >= 0)
      cg.movFromMem(poolReg(entryRegOf(i)), X64Reg::Rbp, slotDisp(i) + kSlotPayload);
  }
  // Stage the module-level globals the body reads (see `JitFunction::Entry`).
  // The pointer comes from the frame slot the prologue saved it in: `rcx` is
  // an allocator register, so the lift loop above may already have overwritten
  // it. The VM has checked each value's tag against the kind the body was
  // compiled for.
  if (numGlobals > 0) {
    cg.movFromMem(X64Reg::R11, X64Reg::Rbp, slotDisp(globalsSlot));
    for (int g = 0; g < numGlobals; ++g) {
      const int slot = total + g;
      cg.movFromMem(X64Reg::R10, X64Reg::R11, kSlotBytes * g + kSlotPayload);
      cg.movToMem(X64Reg::Rbp, slotDisp(slot) + kSlotPayload, X64Reg::R10);
      cg.movzxFromMem(X64Reg::R10, X64Reg::R11, kSlotBytes * g);
      cg.movByteToMem(X64Reg::Rbp, slotDisp(slot), X64Reg::R10);
    }
  }

  // The compile-time constant of `slot` on entry to instruction `i`, if the
  // propagation pinned one down. Operands are read before the instruction
  // writes, so the entry state is exactly the value an operand holds.
  auto constIn = [&](int i, int slot, std::int64_t& value, Ty& kind) {
    if (slot < 0 || slot >= total) return false;
    const std::size_t ii = static_cast<std::size_t>(i);
    if (ii >= analysis.hasConst.size() ||
        static_cast<std::size_t>(slot) >= analysis.hasConst[ii].size()) {
      return false;
    }
    if (!analysis.hasConst[ii][static_cast<std::size_t>(slot)]) return false;
    value = analysis.constVal[ii][static_cast<std::size_t>(slot)];
    kind = analysis.constKind[ii][static_cast<std::size_t>(slot)];
    return true;
  };
  // Writes a scalar constant to a slot at the current instruction: its
  // allocated register, or its stack slot with the kind's tag.
  auto emitConst = [&](int slot, Ty kind, std::int64_t value) {
    const int r = writeRegOf(curI, slot);
    if (r >= 0) {
      cg.movImm(poolReg(r), value);
    } else {
      storeSlot(slotDisp(slot), tagOf(kind), value);
    }
  };
  // Loads a numeric slot into an XMM register as a binary64 value. An integer
  // operand widens with `cvtsi2sd`; a float/double slot already stores the
  // binary64 bit pattern, so `movq` is enough.
  auto loadNumberAt = [&](int i, int xmm, int slot, Ty kind) {
    std::int64_t cv = 0;
    Ty ck = Ty::Undef;
    if (constIn(i, slot, cv, ck)) {
      cg.movImm(X64Reg::R11, cv);
      if (ck == Ty::Int)
        cg.cvtsi2sd(xmm, X64Reg::R11);
      else
        cg.movqToXmm(xmm, X64Reg::R11);
      return;
    }
    loadScalarAt(i, X64Reg::R11, slot);
    if (kind == Ty::Int)
      cg.cvtsi2sd(xmm, X64Reg::R11);
    else
      cg.movqToXmm(xmm, X64Reg::R11);
  };

  // `dst = lhs OP rhs` for a float/double result. Integer operands widen to
  // binary64; a binary32 result is rounded back before its bits are stored.
  auto emitFloatBin = [&](OpCode op, int dst, int lhs, int rhs, Ty lhsKind, Ty rhsKind,
                          Ty resultKind) {
    loadNumberAt(curI, kJitXmm0, lhs, lhsKind);
    loadNumberAt(curI, kJitXmm1, rhs, rhsKind);
    switch (op) {
      case OpCode::ADD:
        cg.addsd(kJitXmm0, kJitXmm1);
        break;
      case OpCode::SUB:
        cg.subsd(kJitXmm0, kJitXmm1);
        break;
      case OpCode::MUL:
        cg.mulsd(kJitXmm0, kJitXmm1);
        break;
      case OpCode::DIV:
        cg.divsd(kJitXmm0, kJitXmm1);
        break;
      default:
        assert(false && "emitFloatBin received a non-arithmetic opcode");
        break;
    }
    if (resultKind == Ty::Float) {
      cg.cvtsd2ss(kJitXmm0, kJitXmm0);
      cg.cvtss2sd(kJitXmm0, kJitXmm0);
    }
    cg.movqFromXmm(X64Reg::R10, kJitXmm0);
    storeScalarAt(curI, dst, resultKind, X64Reg::R10);
  };

  // Materializes a float/double comparison as a bool. The interpreter's
  // `<=`/`>=` are the negations of `<`/`>`, so an unordered NaN makes them
  // true, while `==` stays false and `!=` true; combining the predicate with
  // the parity flag reproduces that exactly.
  auto emitFloatCompare = [&](OpCode op, int dst, int lhs, int rhs, int i, Ty lhsKind, Ty rhsKind) {
    loadNumberAt(i, kJitXmm0, lhs, lhsKind);
    loadNumberAt(i, kJitXmm1, rhs, rhsKind);
    cg.ucomisd(kJitXmm0, kJitXmm1);
    Jcc primary = Jcc::Eq;
    Jcc parity = Jcc::Np;
    bool combineWithAnd = true;
    switch (op) {
      case OpCode::LT:
        primary = Jcc::B;
        parity = Jcc::Np;
        combineWithAnd = true;
        break;
      case OpCode::LTE:
        primary = Jcc::Be;
        parity = Jcc::P;
        combineWithAnd = false;
        break;
      case OpCode::GT:
        primary = Jcc::A;
        parity = Jcc::Np;
        combineWithAnd = true;
        break;
      case OpCode::GTE:
        primary = Jcc::Ae;
        parity = Jcc::P;
        combineWithAnd = false;
        break;
      case OpCode::EQ:
        primary = Jcc::Eq;
        parity = Jcc::Np;
        combineWithAnd = true;
        break;
      default:
        primary = Jcc::Ne;
        parity = Jcc::P;
        combineWithAnd = false;
        break;
    }
    cg.setcc(primary, X64Reg::R10);
    cg.movzx(X64Reg::R10, X64Reg::R10);
    cg.setcc(parity, X64Reg::R11);
    cg.movzx(X64Reg::R11, X64Reg::R11);
    if (combineWithAnd)
      cg.andReg(X64Reg::R10, X64Reg::R11);
    else
      cg.orReg(X64Reg::R10, X64Reg::R11);
    storeScalarAt(i, dst, Ty::Bool, X64Reg::R10);
  };

  auto applyReg = [&](OpCode op, X64Reg dst, X64Reg src) {
    switch (op) {
      case OpCode::ADD: cg.addReg(dst, src); break;
      case OpCode::SUB: cg.subReg(dst, src); break;
      case OpCode::MUL: cg.imulReg(dst, src); break;
      case OpCode::BAND: cg.andReg(dst, src); break;
      case OpCode::BOR: cg.orReg(dst, src); break;
      default: cg.xorReg(dst, src); break;  // BXOR
    }
  };
  // `dst = lhs OP rhs` with both operands in slots, at the current instruction.
  // The destination's register is spent in place when it already holds an
  // operand; otherwise the result is computed in scratch and stored. A register
  // operand is used directly, so no copy stands between the operands and the
  // ALU. All three registers are resolved at the current instruction, so the
  // same slot may be read and written through different registers.
  auto emitBinReg = [&](OpCode op, int dst, int lhs, int rhs) {
    const int dr = writeRegOf(curI, dst);
    const int lr = readRegOf(curI, lhs);
    const int rr = readRegOf(curI, rhs);
    if (dr >= 0) {
      const X64Reg d = poolReg(dr);
      if (dr == lr) {
        // `d` already holds the left operand (the right one too, when it is the
        // same register, so `d OP d` is still right).
        if (rr >= 0) applyReg(op, d, poolReg(rr));
        else { loadScalarAt(curI, X64Reg::R10, rhs); applyReg(op, d, X64Reg::R10); }
        return;
      }
      if (dr == rr && isCommutative(op)) {
        if (lr >= 0) applyReg(op, d, poolReg(lr));
        else { loadScalarAt(curI, X64Reg::R10, lhs); applyReg(op, d, X64Reg::R10); }
        return;
      }
      if (dr != rr) {
        // `d` is a distinct register, free until here: compute into it
        // directly, without a scratch copy.
        loadScalarAt(curI, d, lhs);
        if (rr >= 0) applyReg(op, d, poolReg(rr));
        else { loadScalarAt(curI, X64Reg::R10, rhs); applyReg(op, d, X64Reg::R10); }
        return;
      }
      // `dr == rr` with a non-commutative op (only `SUB`): the old right operand
      // lives in `dst`, so the scratch path below reads it before the
      // destination is overwritten.
    }
    loadScalarAt(curI, X64Reg::R10, lhs);
    loadScalarAt(curI, X64Reg::R11, rhs);
    applyReg(op, X64Reg::R10, X64Reg::R11);
    storeScalarAt(curI, dst, Ty::Int, X64Reg::R10);
  };
  // `dst = var OP imm` for an integer immediate: identity and absorbing cases
  // first (no instruction), then the immediate form, a shift for a power of two,
  // or a materialized register when the constant is out of imm32 range. The
  // arithmetic runs in the destination's register when it has one, so `i * 2`
  // becomes a single `shl`.
  auto emitBinImm = [&](OpCode op, int dst, int varSlot, std::int64_t imm) {
    if ((op == OpCode::ADD || op == OpCode::SUB || op == OpCode::BOR ||
         op == OpCode::BXOR) && imm == 0) {
      copySlotValueAt(curI, dst, Ty::Int, varSlot);
      return;
    }
    if (op == OpCode::MUL && imm == 1) {
      copySlotValueAt(curI, dst, Ty::Int, varSlot);
      return;
    }
    if ((op == OpCode::MUL || op == OpCode::BAND) && imm == 0) {
      emitConst(dst, Ty::Int, 0);
      return;
    }
    if (op == OpCode::BAND && imm == -1) {
      copySlotValueAt(curI, dst, Ty::Int, varSlot);
      return;
    }
    // Compute in the destination register when it has one: `dst` is dead until
    // this instruction, so it is free scratch, and the final store becomes a
    // no-op. Otherwise fall back to r10.
    const int dr = writeRegOf(curI, dst);
    const X64Reg work = dr >= 0 ? poolReg(dr) : X64Reg::R10;
    loadScalarAt(curI, work, varSlot);
    const bool immOk = fitsImm32(imm);
    switch (op) {
      case OpCode::ADD:
        if (immOk) cg.addImm32(work, static_cast<std::int32_t>(imm));
        else { cg.movImm(X64Reg::R11, imm); cg.addReg(work, X64Reg::R11); }
        break;
      case OpCode::SUB:
        if (immOk) cg.subRegImm32(work, static_cast<std::int32_t>(imm));
        else { cg.movImm(X64Reg::R11, imm); cg.subReg(work, X64Reg::R11); }
        break;
      case OpCode::MUL: {
        int log2 = 0;
        if (isPow2(imm, log2) && log2 >= 1 && log2 <= 63) {
          cg.shlImm8(work, static_cast<std::uint8_t>(log2));
        } else if (immOk) {
          cg.imulImm32(work, work, static_cast<std::int32_t>(imm));
        } else {
          cg.movImm(X64Reg::R11, imm);
          cg.imulReg(work, X64Reg::R11);
        }
        break;
      }
      case OpCode::BAND:
        if (immOk) cg.andImm32(work, static_cast<std::int32_t>(imm));
        else { cg.movImm(X64Reg::R11, imm); cg.andReg(work, X64Reg::R11); }
        break;
      case OpCode::BOR:
        cg.movImm(X64Reg::R11, imm);
        cg.orReg(work, X64Reg::R11);
        break;
      default:
        cg.movImm(X64Reg::R11, imm);
        cg.xorReg(work, X64Reg::R11);
        break;
    }
    storeScalarAt(curI, dst, Ty::Int, work);
  };

  // Emits the `cmp` (or `test`) that leaves the flags for a comparison at `i`,
  // and returns the condition code those flags encode. The caller either
  // materializes a bool (`setcc`) or, when the comparison is fused with the
  // branch that follows, jumps on the code directly. A constant operand becomes
  // an immediate, and a `const OP var` mirrors the condition.
  auto emitCompareFlags = [&](OpCode op, int b, int c, int i) -> Jcc {
    std::int64_t cv = 0;
    Ty ck = Ty::Undef;
    const bool bConst = constIn(i, b, cv, ck);
    std::int64_t dv = 0;
    Ty dk = Ty::Undef;
    const bool cConst = constIn(i, c, dv, dk);
    Jcc cc = compareCc(op);
    if (bConst && !cConst && fitsImm32(cv)) {
      // const OP var  ==  var OP' const (mirror the condition).
      loadScalarAt(i, X64Reg::R10, c);
      cg.cmpImm32(X64Reg::R10, static_cast<std::int32_t>(cv));
      cc = mirrorCc(cc);
    } else if (cConst && !bConst && fitsImm32(dv)) {
      loadScalarAt(i, X64Reg::R10, b);
      cg.cmpImm32(X64Reg::R10, static_cast<std::int32_t>(dv));
    } else if (readRegOf(i, b) >= 0 && readRegOf(i, c) >= 0) {
      // Both operands live in registers: compare them directly, so no scratch
      // copy stands before the compare.
      cg.cmpReg(poolReg(readRegOf(i, b)), poolReg(readRegOf(i, c)));
    } else {
      loadScalarAt(i, X64Reg::R10, b);
      loadScalarAt(i, X64Reg::R11, c);
      cg.cmpReg(X64Reg::R10, X64Reg::R11);
    }
    return cc;
  };

  for (int i = 0; i < n; ++i) {
    if (!analysis.reachable[static_cast<std::size_t>(i)]) continue;
    cg.bind(labels[static_cast<std::size_t>(i)]);
    curI = i;
    // A dead definition has no observable effect: skip it.
    if (analysis.deadDef[static_cast<std::size_t>(i)]) continue;
    const Instruction& in = proto.code[static_cast<std::size_t>(i)];
    const std::vector<Ty>& st = analysis.stateIn[static_cast<std::size_t>(i)];
    auto tyOf = [&](int r) { return st[static_cast<std::size_t>(r)]; };
    auto ltyOf = [&](int l) { return st[static_cast<std::size_t>(numRegs + l)]; };

    switch (in.op) {
      case OpCode::LOADK: {
        const Value& k = proto.constants[static_cast<std::size_t>(in.b)];
        const Ty t = constTy(k);
        // The verifier rejects a proto that loads an unsupported constant, so
        // `t` is never `Ty::Top` here; `tagOf` would otherwise box it as Int.
        assert(t != Ty::Top && "LOADK reached emitProto with an unsupported constant type");
        emitConst(in.a, t, valuePayload(k, t));
        break;
      }
      case OpCode::MOVE:
        copySlotValueAt(i, in.a, tyOf(in.b), in.b);
        break;
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL:
      case OpCode::DIV:
      case OpCode::MOD:
      case OpCode::POW: {
        // A definition the propagation pinned to a constant skips its opcode:
        // `2 * 3` is just `6`, and the emitter writes the folded value.
        if (analysis.defConst[static_cast<std::size_t>(i)]) {
          emitConst(in.a, analysis.defKind[static_cast<std::size_t>(i)],
                    analysis.defVal[static_cast<std::size_t>(i)]);
          break;
        }
        if (in.op == OpCode::POW) {
          std::int64_t exponent = 0;
          Ty exponentKind = Ty::Undef;
          // Not inside an `assert`: a release build strips the call with it.
          const bool haveExponent = constIn(i, in.c, exponent, exponentKind);
          assert(haveExponent && exponentKind == Ty::Int && exponent >= 0 &&
                 "the verifier only lets a constant non-negative exponent through");
          if (!haveExponent || exponentKind != Ty::Int || exponent < 0) break;
          emitIntPow(in.a, in.b, exponent);
          break;
        }
        if (in.op == OpCode::MOD) {
          // Verified: both operands are `int` and the divisor is a non-zero
          // constant other than -1, so neither error path is reachable.
          std::int64_t divisor = 0;
          Ty divisorKind = Ty::Undef;
          // Not inside an `assert`: a release build strips the call with it and
          // would emit `idiv` by whatever value the variable happened to hold.
          const bool haveDivisor = constIn(i, in.c, divisor, divisorKind);
          assert(haveDivisor && divisorKind == Ty::Int &&
                 "the verifier only lets a constant integer divisor through");
          if (!haveDivisor) break;
          const int dr = writeRegOf(i, in.a);
          int log2Pow2 = 0;
          if (divisor > 0 && isPow2(divisor, log2Pow2) && log2Pow2 <= 31) {
            // `x % 2^k` needs no divide: mask the magnitude, then re-apply the
            // dividend's sign, which is what a truncating remainder means.
            const X64Reg work = dr >= 0 ? poolReg(dr) : X64Reg::R10;
            loadScalarAt(i, work, in.b);
            cg.movReg(X64Reg::R11, work);
            cg.sarImm8(X64Reg::R11, 63);
            cg.xorReg(work, X64Reg::R11);
            cg.subReg(work, X64Reg::R11);
            cg.andImm32(work, static_cast<std::int32_t>(divisor - 1));
            cg.xorReg(work, X64Reg::R11);
            cg.subReg(work, X64Reg::R11);
            storeScalarAt(i, in.a, Ty::Int, work);
            break;
          }
          // `idiv` divides `rdx:rax`, and the pool may hold a live value in
          // either, so both are saved around the divide.
          cg.push(X64Reg::Rax);
          cg.push(X64Reg::Rdx);
          loadScalarAt(i, X64Reg::Rax, in.b);
          cg.movImm(X64Reg::R11, divisor);
          cg.divReg(X64Reg::R11);
          cg.movReg(X64Reg::R10, X64Reg::Rdx);
          cg.pop(X64Reg::Rdx);
          cg.pop(X64Reg::Rax);
          storeScalarAt(i, in.a, Ty::Int, X64Reg::R10);
          break;
        }
        const Ty lhsKind = tyOf(in.b);
        const Ty rhsKind = tyOf(in.c);
        const Ty resultKind = numericTy(lhsKind, rhsKind);
        if (resultKind == Ty::Float || resultKind == Ty::Double) {
          emitFloatBin(in.op, in.a, in.b, in.c, lhsKind, rhsKind, resultKind);
          break;
        }
        // The verifier only lets an integer DIV through when both operands are
        // constants, so it was folded above.
        if (in.op == OpCode::DIV) {
          assert(false && "integer division reached emitProto without folding");
          break;
        }
        std::int64_t cv = 0;
        Ty ck = Ty::Undef;
        const bool bConst = constIn(i, in.b, cv, ck);
        std::int64_t dv = 0;
        Ty dk = Ty::Undef;
        const bool cConst = constIn(i, in.c, dv, dk);
        if (bConst && !cConst) {
          if (isCommutative(in.op)) {
            emitBinImm(in.op, in.a, in.c, cv);
          } else {
            // `const - var`: compute `const` in scratch, load `var`, subtract.
            cg.movImm(X64Reg::R11, cv);
            loadScalarAt(i, X64Reg::R10, in.c);
            cg.subReg(X64Reg::R11, X64Reg::R10);
            storeScalarAt(i, in.a, Ty::Int, X64Reg::R11);
          }
        } else if (cConst && !bConst) {
          emitBinImm(in.op, in.a, in.b, dv);
        } else {
          emitBinReg(in.op, in.a, in.b, in.c);
        }
        break;
      }
      case OpCode::BAND:
      case OpCode::BOR:
      case OpCode::BXOR: {
        if (analysis.defConst[static_cast<std::size_t>(i)]) {
          emitConst(in.a, analysis.defKind[static_cast<std::size_t>(i)],
                    analysis.defVal[static_cast<std::size_t>(i)]);
          break;
        }
        std::int64_t cv = 0;
        Ty ck = Ty::Undef;
        const bool bConst = constIn(i, in.b, cv, ck);
        std::int64_t dv = 0;
        Ty dk = Ty::Undef;
        const bool cConst = constIn(i, in.c, dv, dk);
        if (bConst && !cConst) {
          emitBinImm(in.op, in.a, in.c, cv);
        } else if (cConst && !bConst) {
          emitBinImm(in.op, in.a, in.b, dv);
        } else {
          emitBinReg(in.op, in.a, in.b, in.c);
        }
        break;
      }
      case OpCode::UNOP: {
        if (analysis.defConst[static_cast<std::size_t>(i)]) {
          emitConst(in.a, analysis.defKind[static_cast<std::size_t>(i)],
                    analysis.defVal[static_cast<std::size_t>(i)]);
          break;
        }
        const UnaryOp op = static_cast<UnaryOp>(in.c);
        if (op == UnaryOp::Not) {
          // Oskel truthiness: only `nil` and `false` are falsy, so `!int` and
          // `!float` are always false and `!nil` always true; only a bool
          // operand needs a real test.
          const Ty operand = tyOf(in.b);
          if (operand == Ty::Nil) {
            cg.movImm(X64Reg::R10, 1);
          } else if (operand == Ty::Int || operand == Ty::Float || operand == Ty::Double) {
            cg.movImm(X64Reg::R10, 0);
          } else {
            loadScalarAt(i, X64Reg::R10, in.b);
            cg.testReg(X64Reg::R10);
            cg.setcc(Jcc::Eq, X64Reg::R10);
            cg.movzx(X64Reg::R10, X64Reg::R10);
          }
          storeScalarAt(i, in.a, Ty::Bool, X64Reg::R10);
          break;
        }
        const Ty operand = tyOf(in.b);
        loadScalarAt(i, X64Reg::R10, in.b);
        if (op == UnaryOp::Negate && isFloatTy(operand)) {
          // Both float kinds store binary64 bits, so flipping the sign bit is
          // exact (including -0.0 and NaN).
          cg.movImm(X64Reg::R11, std::numeric_limits<std::int64_t>::min());
          cg.xorReg(X64Reg::R10, X64Reg::R11);
          storeScalarAt(i, in.a, operand, X64Reg::R10);
          break;
        }
        if (op == UnaryOp::Negate) cg.negReg(X64Reg::R10);
        else cg.notReg(X64Reg::R10);
        storeScalarAt(i, in.a, Ty::Int, X64Reg::R10);
        break;
      }
      case OpCode::EQ:
      case OpCode::NEQ:
      case OpCode::LT:
      case OpCode::LTE:
      case OpCode::GT:
      case OpCode::GTE: {
        if (analysis.defConst[static_cast<std::size_t>(i)]) {
          emitConst(in.a, Ty::Bool, analysis.defVal[static_cast<std::size_t>(i)]);
          break;
        }
        // A float comparison cannot use the single-condition-code fusion; it
        // materializes a bool and the branch tests that.
        if (isFloatTy(tyOf(in.b)) || isFloatTy(tyOf(in.c))) {
          emitFloatCompare(in.op, in.a, in.b, in.c, i, tyOf(in.b), tyOf(in.c));
          break;
        }
        // A fused comparison leaves its condition in the flags for the branch
        // that follows (see below), so it emits only the `cmp` and no bool.
        const int fused = analysis.fusedBranch[static_cast<std::size_t>(i)];
        const Jcc cc = emitCompareFlags(in.op, in.b, in.c, i);
        if (fused >= 0) {
          const Instruction& br = proto.code[static_cast<std::size_t>(fused)];
          const bool jumpWhenTrue = br.op == OpCode::JMP_IF_TRUE;
          cg.jcc(jumpWhenTrue ? cc : negateCc(cc),
                 labels[static_cast<std::size_t>(br.jump)]);
          break;
        }
        cg.setcc(cc, X64Reg::R10);
        cg.movzx(X64Reg::R10, X64Reg::R10);
        storeScalarAt(i, in.a, Ty::Bool, X64Reg::R10);
        break;
      }
      case OpCode::JMP:
        cg.jmp(labels[static_cast<std::size_t>(in.jump)]);
        break;
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE: {
        // A branch fused into the comparison before it already jumped.
        if (i > 0 && analysis.fusedBranch[static_cast<std::size_t>(i - 1)] == i) {
          break;
        }
        const bool jumpWhenTrue = in.op == OpCode::JMP_IF_TRUE;
        std::int64_t cv = 0;
        Ty ck = Ty::Undef;
        if (constIn(i, in.a, cv, ck)) {
          // The condition is a compile-time constant: the branch is decided
          // here, so a taken edge becomes an unconditional jump and a
          // not-taken edge emits nothing.
          const bool taken = truthyConst(ck, cv) == jumpWhenTrue;
          if (taken) cg.jmp(labels[static_cast<std::size_t>(in.jump)]);
          break;
        }
        // `nil` is always falsy, a non-nil number is always truthy, and only a
        // bool needs the payload test.
        if (tyOf(in.a) == Ty::Nil) {
          if (!jumpWhenTrue) cg.jmp(labels[static_cast<std::size_t>(in.jump)]);
        } else if (tyOf(in.a) == Ty::Int || tyOf(in.a) == Ty::Float || tyOf(in.a) == Ty::Double) {
          if (jumpWhenTrue) cg.jmp(labels[static_cast<std::size_t>(in.jump)]);
        } else if (tyOf(in.a) == Ty::Bool) {
          const int ar = readRegOf(i, in.a);
          if (ar >= 0) {
            cg.testReg(poolReg(ar));
          } else {
            cg.movFromMem(X64Reg::R10, X64Reg::Rbp, slotDisp(in.a) + kSlotPayload);
            cg.testReg(X64Reg::R10);
          }
          cg.jcc(jumpWhenTrue ? Jcc::Ne : Jcc::Eq, labels[static_cast<std::size_t>(in.jump)]);
        }
        break;
      }
      case OpCode::DECLLOCAL:
      case OpCode::SETLOCAL: {
        const int dst = numRegs + in.b;
        std::int64_t cv = 0;
        Ty ck = Ty::Undef;
        if (constIn(i, in.a, cv, ck)) emitConst(dst, ck, cv);
        else copySlotValueAt(i, dst, tyOf(in.a), in.a);
        break;
      }
      case OpCode::GETLOCAL: {
        std::int64_t cv = 0;
        Ty ck = Ty::Undef;
        if (constIn(i, numRegs + in.b, cv, ck)) emitConst(in.a, ck, cv);
        else copySlotValueAt(i, in.a, ltyOf(in.b), numRegs + in.b);
        break;
      }
      case OpCode::GETGLOBAL: {
        const auto it =
            std::find(analysis.globalIndices.begin(), analysis.globalIndices.end(), in.b);
        assert(it != analysis.globalIndices.end() && "the verifier recorded every GETGLOBAL");
        const std::size_t g = static_cast<std::size_t>(it - analysis.globalIndices.begin());
        copySlotValueAt(i, in.a, analysis.globalKinds[g], total + static_cast<int>(g));
        break;
      }
      case OpCode::ARENA_MARK:
        // The interpreter's arena cursor is 0 by definition, so the mark is a
        // constant and the release is a no-op: a loop keeps compiling.
        emitConst(in.a, Ty::Int, 0);
        break;
      case OpCode::ARENA_RELEASE:
        break;
      case OpCode::RETURN:
        returnValue(i, in.a, tyOf(in.a));
        break;
      case OpCode::HALT:
        returnNil();
        break;
      default:
        break;  // unreachable: the analysis rejected every other opcode
    }
  }

  // Falling off the end is an implicit `return nil`, exactly like the VM.
  cg.bind(endLabel);
  returnNil();
  cg.finalize();
  return cg.code();
}

// A proto whose body contains a backward branch has a loop, so one call can run
// it for a long time. The tiered entry compiles such a proto on its first call:
// a call-count threshold never fires for a function called once, and the loop
// repays the compilation immediately. A leaf without a loop (a getter, an
// arithmetic helper) is cheap to interpret and waits for `kHotThreshold`.
bool protoHasLoop(const Bytecode& proto) {
  for (std::size_t i = 0; i < proto.code.size(); ++i) {
    const Instruction& instruction = proto.code[i];
    if (instruction.op != OpCode::JMP && instruction.op != OpCode::JMP_IF_FALSE &&
        instruction.op != OpCode::JMP_IF_TRUE) {
      continue;
    }
    if (instruction.jump >= 0 && static_cast<std::size_t>(instruction.jump) <= i) return true;
  }
  return false;
}

}  // namespace

// --------------------------------------------------------------- executable memory

JitCode::~JitCode() { release(); }

JitCode::JitCode(JitCode&& other) noexcept
    : mapping_(other.mapping_), mappingSize_(other.mappingSize_), entry_(other.entry_) {
  other.mapping_ = nullptr;
  other.mappingSize_ = 0;
  other.entry_ = nullptr;
}

JitCode& JitCode::operator=(JitCode&& other) noexcept {
  if (this != &other) {
    release();
    mapping_ = other.mapping_;
    mappingSize_ = other.mappingSize_;
    entry_ = other.entry_;
    other.mapping_ = nullptr;
    other.mappingSize_ = 0;
    other.entry_ = nullptr;
  }
  return *this;
}

void JitCode::release() {
#if !defined(_WIN32)
  if (mapping_ != nullptr) {
    munmap(mapping_, mappingSize_);
  }
#endif
  mapping_ = nullptr;
  mappingSize_ = 0;
  entry_ = nullptr;
}

bool JitCode::assign(const std::vector<std::uint8_t>& bytes) {
  release();
  if (!jitHostSupported() || bytes.empty()) return false;
#if defined(_WIN32)
  return false;
#else
  const long pageSize = sysconf(_SC_PAGESIZE);
  if (pageSize <= 0) return false;
  std::size_t span = static_cast<std::size_t>(pageSize);
  while (span < bytes.size()) span += static_cast<std::size_t>(pageSize);
  void* mem = mmap(nullptr, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem == MAP_FAILED) return false;
  std::memcpy(mem, bytes.data(), bytes.size());
  // The mapping is never writable and executable at the same time.
  if (mprotect(mem, span, PROT_READ | PROT_EXEC) != 0) {
    munmap(mem, span);
    return false;
  }
  mapping_ = mem;
  mappingSize_ = span;
  entry_ = mem;
  return true;
#endif
}

// --------------------------------------------------------------- public API

Value JitFunction::call(const std::vector<Value>& args, const Value* globals) const {
  return call(args.data(), args.size(), globals);
}

Value JitFunction::call(const Value* args, std::size_t argc, const Value* globals) const {
  // The native body reads `args[0 .. numParams_ - 1]` with no bounds check, so
  // a shorter vector would be an out-of-bounds read. A value of the wrong tag
  // would be read as another type. `VM::jitFor` already guarantees both; this
  // keeps a direct caller from breaking the contract.
  if (argc != static_cast<std::size_t>(numParams_)) {
    throw std::logic_error("jit: JitFunction::call expects " + std::to_string(numParams_) +
                           " argument(s), got " + std::to_string(argc));
  }
  for (std::size_t i = 0; i < argc; ++i) {
    if (args[i].type() != paramTags_[i]) {
      throw std::logic_error("jit: argument " + std::to_string(i) + " must be '" +
                             vtypeName(paramTags_[i]) + "', got '" + args[i].typeName() + "'");
    }
  }
  if (!globalNames_.empty() && globals == nullptr) {
    throw std::logic_error("jit: this body reads " + std::to_string(globalNames_.size()) +
                           " global(s) and needs their values");
  }
  for (std::size_t i = 0; i < globalNames_.size(); ++i) {
    if (globals[i].type() != globalTags_[i]) {
      throw std::logic_error("jit: global '" + globalNames_[i] + "' must be '" +
                             vtypeName(globalTags_[i]) + "', got '" + globals[i].typeName() + "'");
    }
  }
  Value out;
  auto entry = reinterpret_cast<Entry>(code_.entry());
  entry(args, static_cast<std::int64_t>(argc), &out, globals);
  return out;
}

bool jitAcceptsArguments(const Bytecode& proto, const std::vector<Value>& args) {
  return jitAcceptsArguments(proto, args.data(), args.size());
}

bool jitAcceptsArguments(const Bytecode& proto, const Value* args, std::size_t argc) {
  if (proto.variadic || proto.numParams != static_cast<int>(argc)) return false;
  for (int i = 0; i < proto.numParams; ++i) {
    const Ty declared = paramTy(proto, i);
    if (declared == Ty::Top) return false;
    if (args[static_cast<std::size_t>(i)].type() != paramVType(declared)) return false;
  }
  return true;
}

std::unique_ptr<JitFunction> jitCompile(const Bytecode& proto, const Bytecode* chunk) {
  if (!jitHostSupported()) return nullptr;
  GlobalKinds kinds;
  if (chunk != nullptr) collectGlobalKinds(*chunk, kinds);
  const Analysis analysis = analyze(proto, chunk != nullptr ? &kinds : nullptr);
  if (!analysis.supported) return nullptr;
  std::vector<std::uint8_t> bytes = emitProto(proto, analysis);
  if (bytes.empty()) return nullptr;
  JitCode code;
  if (!code.assign(bytes)) return nullptr;
  std::vector<VType> paramTags;
  paramTags.reserve(static_cast<std::size_t>(proto.numParams));
  for (int i = 0; i < proto.numParams; ++i) {
    const Ty declared = paramTy(proto, i);
    if (declared == Ty::Top) return nullptr;
    paramTags.push_back(paramVType(declared));
  }
  std::vector<std::string> globalNames;
  std::vector<VType> globalTags;
  globalNames.reserve(analysis.globalIndices.size());
  globalTags.reserve(analysis.globalIndices.size());
  for (std::size_t i = 0; i < analysis.globalIndices.size(); ++i) {
    globalNames.push_back(globalNameOf(proto, analysis.globalIndices[i]));
    globalTags.push_back(vtypeOf(analysis.globalKinds[i]));
  }
  return std::unique_ptr<JitFunction>(new JitFunction(
      std::move(code), proto.numParams, std::move(paramTags), std::move(globalNames),
      std::move(globalTags)));
}

JitFunction* Jit::get(const std::shared_ptr<const Bytecode>& proto, const Bytecode* chunk) {
  if (!proto) return nullptr;
  const Bytecode* key = proto.get();
  auto it = functions_.find(key);
  if (it != functions_.end()) {
    Entry& entry = it->second;
    if (entry.revision != proto->revision) {
      // The caller edited the proto after this entry was compiled. Replace the
      // body in place: the key keeps its single place in `order_`, so a stale
      // duplicate cannot evict the fresh entry later.
      entry.function = jitCompile(*proto, chunk);
      entry.revision = proto->revision;
      entry.attempted = true;
    }
    if (!entry.attempted) {
      entry.function = jitCompile(*proto, chunk);
      entry.attempted = true;
    }
    return entry.function.get();
  }

  Entry entry;
  entry.proto = proto;
  entry.revision = proto->revision;
  entry.function = jitCompile(*proto, chunk);
  entry.attempted = true;
  JitFunction* result = entry.function.get();
  // Cache even a failed compilation (nullptr function) so a proto outside the
  // subset is analyzed once, not on every call.
  functions_.emplace(key, std::move(entry));
  order_.push_back(key);
  // Bound the cache. A REPL entry leaves its proto unreferenced, so without a
  // cap every entry of a long session keeps one `Bytecode` and one executable
  // mapping alive. The oldest entry goes first; `result` is the one just
  // inserted, so it is never the evicted key.
  while (functions_.size() > kMaxEntries && !order_.empty()) {
    const Bytecode* oldest = order_.front();
    order_.pop_front();
    // A key can repeat in `order_` only if it was evicted and recompiled; the
    // stale entry is already gone, so erasing it again is a no-op.
    functions_.erase(oldest);
  }
  return result;
}

JitFunction* Jit::getHot(const std::shared_ptr<const Bytecode>& proto, const Bytecode* chunk) {
  if (!proto) return nullptr;
  const Bytecode* key = proto.get();
  auto it = functions_.find(key);
  if (it != functions_.end()) {
    Entry& entry = it->second;
    if (entry.revision != proto->revision) {
      // An edit makes the call count meaningless, so the tier starts over and
      // the new body gets the same cold calls a fresh proto would.
      entry = Entry{};
      entry.proto = proto;
      entry.revision = proto->revision;
      entry.calls = 1;
      if (protoHasLoop(*proto)) {
        entry.function = jitCompile(*proto, chunk);
        entry.attempted = true;
      }
      return entry.function.get();
    }
    if (entry.attempted) return entry.function.get();
    if (++entry.calls < kHotThreshold) return nullptr;
    entry.function = jitCompile(*proto, chunk);
    entry.attempted = true;
    return entry.function.get();
  }

  // First eligible call: a proto with a loop is compiled now, everything else
  // is remembered and interpreted until the threshold. Either way the entry is
  // cached, so a proto outside the subset is analyzed once.
  Entry entry;
  entry.proto = proto;
  entry.revision = proto->revision;
  entry.calls = 1;
  if (protoHasLoop(*proto)) {
    entry.function = jitCompile(*proto, chunk);
    entry.attempted = true;
  }
  JitFunction* result = entry.function.get();
  functions_.emplace(key, std::move(entry));
  order_.push_back(key);
  while (functions_.size() > kMaxEntries && !order_.empty()) {
    const Bytecode* oldest = order_.front();
    order_.pop_front();
    functions_.erase(oldest);
  }
  return result;
}
