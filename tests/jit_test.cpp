// Tests for the development-engine JIT (slice 1: integer leaf protos).
//
// The JIT must be *observationally identical* to the interpreter for every
// proto it accepts, so every test here is differential: the same function is
// run through the bytecode VM and through the compiled native code, and the two
// results must match. The bytecode contract is untouched by the JIT (no new
// opcode, no superinstruction), so a mismatch is a JIT bug, never a language
// change.

#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "bytecode.h"
#include "compiler.h"
#include "core/value.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "jit/jit.h"
#include "vm.h"

// The JIT emits x86-64 for the System V ABI and maps it with `mmap`, so it only
// runs on x86-64 Linux and macOS (`jitHostSupported` in `src/runtime/jit/jit.cpp`). On any other
// host `jitCompile` returns nullptr and the VM keeps interpreting, so the
// differential checks have nothing to compare against. Like `codegen_test`,
// `lower_test` and `freestanding_test`, the suite is skipped there.
#if !((defined(__linux__) || defined(__APPLE__)) && defined(__x86_64__))
int main() {
  std::printf("skipped: the JIT requires x86-64 Linux or macOS\n");
  return 0;
}
#else

static int g_failures = 0;

static void check(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_failures;
  } else {
    std::printf("ok: %s\n", what.c_str());
  }
}

static Bytecode compileSource(const std::string& source) {
  Parser parser(lex(source), "<jit-test>");
  // The snippets predate the strict signature rule (BACKLOG item 43); the rule
  // itself is covered by `compiler_test` and `oskelc.strict_types`.
  Compiler compiler;
  compiler.setStrictTypes(false);
  return compiler.compile(parser.parseProgram());
}

// Runs `source` on the VM and returns the value of the global `r`.
static Value runOnVm(const std::string& source) {
  Bytecode bytecode = compileSource(source);
  VM vm;
  vm.run(bytecode);
  const Value* result = vm.findGlobal("r");
  return result ? *result : Value();
}

// Finds the child proto named `name` in `bc` (the functions a program defines).
static std::shared_ptr<const Bytecode> findProto(const Bytecode& bc, const std::string& name) {
  for (const std::shared_ptr<Bytecode>& child : bc.children) {
    if (child && child->name == name) return child;
  }
  return nullptr;
}

// Compiles the function `name` defined by `source` and runs it on the JIT with
// `args`. Returns false when the JIT did not accept the proto.
static bool runOnJit(const std::string& source, const std::string& name,
                     const std::vector<Value>& args, Value& out) {
  Bytecode bc = compileSource(source);
  std::shared_ptr<const Bytecode> proto = findProto(bc, name);
  if (!proto) return false;
  std::unique_ptr<JitFunction> fn = jitCompile(*proto);
  if (!fn) return false;
  try {
    out = fn->call(args);
  } catch (const std::logic_error&) {
    return false;
  }
  return true;
}

// NaN is not equal to itself under `Value::equals`, but a differential test
// must still accept two NaNs of the same numeric kind.
static bool sameValue(const Value& expected, const Value& actual) {
  if (expected.type() != actual.type()) return false;
  if (expected.isDouble() && std::isnan(expected.asDouble()) && std::isnan(actual.asDouble())) {
    return true;
  }
  if (expected.isFloat() && std::isnan(expected.asFloat()) && std::isnan(actual.asFloat())) {
    return true;
  }
  return expected.equals(actual);
}

// The heart of the suite: run `fnName(args)` on the VM and on the JIT and
// require the same value. The call site is built from `argList` so a float,
// NaN or infinity can be spelled as source instead of as an integer.
static void differentialCall(const std::string& source, const std::string& fnName,
                             const std::string& argList, const std::vector<Value>& args,
                             const char* what) {
  const std::string call = fnName + "(" + argList + ")";
  Value expected = runOnVm("var r = " + call + ";\n" + source);
  Value actual;
  const bool compiled = runOnJit(source, fnName, args, actual);
  const bool ok = compiled && sameValue(expected, actual);
  check(ok, what);
  if (!ok) {
    std::printf("      compiled=%d expected=%s actual=%s\n", compiled ? 1 : 0,
                expected.toString().c_str(), actual.toString().c_str());
  }
}

static void differential(const std::string& source, const std::string& fnName,
                         const std::vector<Value>& args, const char* what) {
  std::string argList;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (i) argList += ", ";
    argList += std::to_string(args[i].asInt());
  }
  differentialCall(source, fnName, argList, args, what);
}

// Compiles `name` with `source`'s whole program as the chunk -- the chunk's
// writes decide what kind a module-level global holds -- and runs it with the
// globals staged the way the VM stages them.
static bool runOnJitWithGlobals(const std::string& source, const std::string& name,
                                const std::vector<Value>& args,
                                const std::map<std::string, Value>& globals, Value& out) {
  Bytecode bc = compileSource(source);
  std::shared_ptr<const Bytecode> proto = findProto(bc, name);
  if (!proto) return false;
  std::unique_ptr<JitFunction> fn = jitCompile(*proto, &bc);
  if (!fn) return false;
  std::vector<Value> staged;
  for (const std::string& globalName : fn->globalNames()) {
    const auto it = globals.find(globalName);
    if (it == globals.end()) return false;
    staged.push_back(it->second);
  }
  try {
    out = fn->call(args, staged.empty() ? nullptr : staged.data());
  } catch (const std::logic_error&) {
    return false;
  }
  return true;
}

// A proto the JIT must reject: it returns nullptr so the VM keeps interpreting.
static void expectRejected(const std::string& source, const std::string& fnName, const char* what) {
  Bytecode bc = compileSource(source);
  std::shared_ptr<const Bytecode> proto = findProto(bc, fnName);
  if (!proto) {
    check(false, std::string(what) + " (proto not found)");
    return;
  }
  check(jitCompile(*proto) == nullptr, what);
}

// A tiny deterministic PRNG so the fuzz corpus is reproducible.
struct Rng {
  std::uint64_t state = 0x9E3779B97F4A7C15ULL;
  std::uint64_t next() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  }
  int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
};

// Builds a random integer-only expression. Every operator here yields an int,
// so the expression never leaves the JIT's subset. `depth` bounds the size.
static std::string randomExpr(Rng& rng, int depth) {
  if (depth <= 0) {
    switch (rng.below(4)) {
      case 0: return "a";
      case 1: return "b";
      case 2: return "c";
      default: return std::to_string(rng.below(21) - 10);
    }
  }
  const int choice = rng.below(10);
  // The space keeps a generated `-(-10)` from spelling the `--` token.
  if (choice == 0) return "(- " + randomExpr(rng, depth - 1) + ")";
  if (choice == 1) return "(~" + randomExpr(rng, depth - 1) + ")";
  if (choice == 2) {
    // Only a constant divisor is compiled, and never 0 or -1.
    static const char* divisors[] = {"2", "3", "8", "-3", "7", "-8"};
    return "(" + randomExpr(rng, depth - 1) + " % " + divisors[rng.below(6)] + ")";
  }
  static const char* ops[] = {"+", "-", "*", "&", "|", "^"};
  const char* op = ops[rng.below(6)];
  return "(" + randomExpr(rng, depth - 1) + " " + op + " " + randomExpr(rng, depth - 1) + ")";
}

// A random comparison, used only as a branch condition.
static std::string randomCond(Rng& rng, int depth) {
  static const char* cmps[] = {"<", "<=", ">", ">=", "==", "!="};
  const char* cmp = cmps[rng.below(6)];
  return randomExpr(rng, depth) + " " + cmp + " " + randomExpr(rng, depth);
}

// Generates a whole leaf function that is guaranteed to terminate and to stay
// inside the integer subset, then checks the JIT against the VM over several
// argument tuples. This is the differential fuzz: a mismatch is a JIT bug.
static void fuzzDifferential(Rng& rng, int rounds) {
  int mismatches = 0;
  int compiled = 0;
  for (int r = 0; r < rounds; ++r) {
    std::string body =
        "fn f(a, b, c) {\n"
        "  var t = " + randomExpr(rng, 3) + ";\n"
        "  if (" + randomCond(rng, 2) + ") { t = t + (" + randomExpr(rng, 2) + "); }\n"
        "  else { t = t - (" + randomExpr(rng, 2) + "); }\n"
        "  var i = 0;\n"
        "  while (i < " + std::to_string(rng.below(6)) + ") { t = t + (i * " +
        std::to_string(rng.below(5) - 2) + "); i = i + 1; }\n"
        "  if (" + randomCond(rng, 1) + ") { return -t; }\n"
        "  return t;\n"
        "}\n";
    const std::vector<Value> args = {
        Value(static_cast<int64_t>(rng.below(41) - 20)),
        Value(static_cast<int64_t>(rng.below(41) - 20)),
        Value(static_cast<int64_t>(rng.below(41) - 20))};
    Value expected = runOnVm("var r = f(" + std::to_string(args[0].asInt()) + ", " +
                             std::to_string(args[1].asInt()) + ", " +
                             std::to_string(args[2].asInt()) + ");\n" + body);
    Value actual;
    const bool ok = runOnJit(body, "f", args, actual);
    if (ok) ++compiled;
    if (!ok || !actual.equals(expected)) {
      ++mismatches;
      if (mismatches <= 3) {
        std::printf("      fuzz mismatch\n%s      expected=%s actual=%s\n", body.c_str(),
                    expected.toString().c_str(), actual.toString().c_str());
      }
    }
  }
  check(mismatches == 0, "random integer leaf functions match the VM");
  check(compiled == rounds, "every random integer leaf function was compiled");
}

// Builds a random float/double expression. Every literal is a `double`, so the
// expression stays in one numeric kind; a division always uses a non-zero
// literal divisor, the only shape the JIT accepts.
static std::string randomFloatExpr(Rng& rng, int depth) {
  if (depth <= 0) {
    switch (rng.below(8)) {
      case 0:
        return "a";
      case 1:
        return "b";
      case 2:
        return "c";
      case 3:
        return "1.5";
      case 4:
        return "-2.25";
      case 5:
        return "0.5";
      case 6:
        return "3.0";
      default:
        return "-0.75";
    }
  }
  const int choice = rng.below(10);
  if (choice == 0) return "(- " + randomFloatExpr(rng, depth - 1) + ")";
  if (choice == 1) {
    static const char* divisors[] = {"2.0", "-3.0", "0.5", "4.0"};
    return "(" + randomFloatExpr(rng, depth - 1) + " / " + divisors[rng.below(4)] + ")";
  }
  static const char* ops[] = {"+", "-", "*"};
  const char* op = ops[rng.below(3)];
  return "(" + randomFloatExpr(rng, depth - 1) + " " + op + " " + randomFloatExpr(rng, depth - 1) +
         ")";
}

static std::string randomFloatCond(Rng& rng, int depth) {
  static const char* cmps[] = {"<", "<=", ">", ">=", "==", "!="};
  const char* cmp = cmps[rng.below(6)];
  return randomFloatExpr(rng, depth) + " " + cmp + " " + randomFloatExpr(rng, depth);
}

// The float counterpart of `fuzzDifferential`: a generated leaf function stays
// inside the scalar subset, and the JIT must agree with the VM on every input.
static void fuzzFloatDifferential(Rng& rng, int rounds) {
  int mismatches = 0;
  int compiled = 0;
  const double pool[] = {1.5, -2.25, 0.5, 3.0, -0.75, 0.0};
  for (int r = 0; r < rounds; ++r) {
    const std::string body =
        "fn f(a: double, b: double, c: double) {\n"
        "  var t = " +
        randomFloatExpr(rng, 3) +
        ";\n"
        "  if (" +
        randomFloatCond(rng, 2) + ") { t = t + (" + randomFloatExpr(rng, 2) +
        "); }\n"
        "  else { t = t - (" +
        randomFloatExpr(rng, 2) +
        "); }\n"
        "  return t;\n"
        "}\n";
    const double a = pool[rng.below(6)];
    const double b = pool[rng.below(6)];
    const double c = pool[rng.below(6)];
    const std::string argList =
        std::to_string(a) + ", " + std::to_string(b) + ", " + std::to_string(c);
    const std::vector<Value> args = {Value(a), Value(b), Value(c)};
    const Value expected = runOnVm("var r = f(" + argList + ");\n" + body);
    Value actual;
    const bool ok = runOnJit(body, "f", args, actual);
    if (ok) ++compiled;
    if (!ok || !sameValue(expected, actual)) {
      ++mismatches;
      if (mismatches <= 3) {
        std::printf("      float fuzz mismatch\n%s      expected=%s actual=%s\n", body.c_str(),
                    expected.toString().c_str(), actual.toString().c_str());
      }
    }
  }
  check(mismatches == 0, "random float leaf functions match the VM");
  check(compiled == rounds, "every random float leaf function was compiled");
}

static void testFrameOverflowIsRejected() {
  // `emitProto` reserves 16*(regs+locals+1) bytes with `sub rsp, imm32`. A proto
  // whose frame does not fit the signed 32-bit immediate must be rejected so the
  // interpreter runs it, never a body with a wrapped displacement.
  Bytecode proto;
  proto.numRegisters = 1 << 28;  // 16 * 2^28 == 2^32, past INT32_MAX
  proto.code.push_back(Instruction{OpCode::HALT});
  check(jitCompile(proto) == nullptr,
        "a proto whose frame overflows int32 is rejected");
}

int main() {
  testFrameOverflowIsRejected();
  // --- Arithmetic and locals -------------------------------------------------
  const char* arith =
      "fn add(a, b) { return a + b; }\n"
      "fn sub(a, b) { return a - b; }\n"
      "fn mul(a, b) { return a * b; }\n"
      "fn mix(a, b, c) { return a * b - c; }\n"
      "fn negate(a) { return -a; }\n"
      "fn bits(a, b) { return (a & b) | (a ^ b); }\n";

  differential(arith, "add", {Value(2), Value(3)}, "add(2,3) matches the VM");
  differential(arith, "sub", {Value(10), Value(40)}, "sub(10,40) matches the VM");
  differential(arith, "mul", {Value(7), Value(6)}, "mul(7,6) matches the VM");
  differential(arith, "mix", {Value(4), Value(5), Value(3)}, "mix(4,5,3) matches the VM");
  differential(arith, "negate", {Value(9)}, "negate(9) matches the VM");
  differential(arith, "bits", {Value(12), Value(10)}, "bits(12,10) matches the VM");

  // --- Comparisons, booleans and truthiness ---------------------------------
  const char* cmp =
      "fn lt(a, b) { return a < b; }\n"
      "fn le(a, b) { return a <= b; }\n"
      "fn gt(a, b) { return a > b; }\n"
      "fn ge(a, b) { return a >= b; }\n"
      "fn eq(a, b) { return a == b; }\n"
      "fn ne(a, b) { return a != b; }\n"
      "fn notx(a) { return !a; }\n"
      "fn notBool(a) { if (a) { return !true; } return !false; }\n";

  differential(cmp, "lt", {Value(3), Value(5)}, "a < b matches the VM");
  differential(cmp, "lt", {Value(5), Value(3)}, "a < b (false) matches the VM");
  differential(cmp, "le", {Value(5), Value(5)}, "a <= b matches the VM");
  differential(cmp, "gt", {Value(5), Value(3)}, "a > b matches the VM");
  differential(cmp, "ge", {Value(3), Value(5)}, "a >= b (false) matches the VM");
  differential(cmp, "eq", {Value(4), Value(4)}, "a == b matches the VM");
  differential(cmp, "ne", {Value(4), Value(5)}, "a != b matches the VM");
  differential(cmp, "notx", {Value(0)}, "!0 is false (0 is truthy) like the VM");
  differential(cmp, "notx", {Value(7)}, "!7 is false like the VM");
  differential(cmp, "notBool", {Value(1)}, "!true through a branch matches the VM");

  // --- Control flow and loops ------------------------------------------------
  const char* loops =
      "fn sumTo(n) { var s = 0; var i = 1; while (i <= n) { s = s + i; i = i + 1; } return s; }\n"
      "fn fib(n) { if (n < 2) { return n; } return fib(n - 1) + fib(n - 2); }\n";

  differential(loops, "sumTo", {Value(10)}, "sumTo(10) loop matches the VM");
  differential(loops, "sumTo", {Value(0)}, "sumTo(0) loop matches the VM");
  differential(loops, "sumTo", {Value(1000)}, "sumTo(1000) loop matches the VM");
  // `fib` recurses, so its proto has a CALL and must be rejected; the VM runs it.
  expectRejected(loops, "fib", "a proto with a recursive CALL is rejected");

  // --- Nested branches and mixed nil/bool/int --------------------------------
  const char* branches =
      "fn classify(a) { if (a < 0) { return 0 - 1; } if (a == 0) { return 0; } return 1; }\n"
      "fn abs(a) { if (a < 0) { return -a; } return a; }\n";

  differential(branches, "classify", {Value(-5)}, "classify(-5) matches the VM");
  differential(branches, "classify", {Value(0)}, "classify(0) matches the VM");
  differential(branches, "classify", {Value(9)}, "classify(9) matches the VM");
  differential(branches, "abs", {Value(-42)}, "abs(-42) matches the VM");
  differential(branches, "abs", {Value(42)}, "abs(42) matches the VM");

  // --- Wide/edge integer payloads -------------------------------------------
  differential(arith, "add",
               {Value(static_cast<int64_t>(900000000000LL)), Value(static_cast<int64_t>(700000000000LL))},
               "large ints add like the VM");
  differential(arith, "negate", {Value(-1)}, "negate(-1) matches the VM");

  // --- Integer remainder -----------------------------------------------------
  // `MOD` is compiled only with a constant non-zero divisor: a power-of-two
  // divisor takes the mask path, every other one the `idiv` path, and both must
  // keep the *truncating* remainder (the dividend's sign), not Python's floored
  // one. `INT64_MIN` is the value that breaks a naive implementation: `idiv`
  // traps on `% -1` (refused, see the rejections) and the mask path has to
  // negate it without overflowing.
  const char* mods =
      "fn mod2(n: int): int { return n % 2; }\n"
      "fn mod8(n: int): int { return n % 8; }\n"
      "fn mod3(n: int): int { return n % 3; }\n"
      "fn modNeg(n: int): int { return n % -3; }\n"
      "fn modOne(n: int): int { return n % 1; }\n"
      "fn modLoop(n: int): int {\n"
      "  var acc = 0;\n"
      "  var i = 0;\n"
      "  while (i < n) { if (i % 2 == 0) { acc = acc + i; } i = i + 1; }\n"
      "  return acc;\n"
      "}\n";
  for (const int64_t v : {int64_t{0}, int64_t{1}, int64_t{-1}, int64_t{7}, int64_t{-7},
                          int64_t{255}, int64_t{-255}}) {
    const std::string shown = std::to_string(v);
    for (const char* fn : {"mod2", "mod8", "mod3", "modNeg", "modOne"}) {
      const std::string what = std::string(fn) + "(" + shown + ") matches the VM";
      differential(mods, fn, {Value(v)}, what.c_str());
    }
  }
  // The two payload extremes, spelled as source so the literal itself is legal.
  differentialCall(mods, "mod3", "-9223372036854775807 - 1", {Value(INT64_MIN)},
                   "INT64_MIN % 3 matches the VM");
  differentialCall(mods, "mod2", "-9223372036854775807 - 1", {Value(INT64_MIN)},
                   "INT64_MIN % 2 matches the VM");
  differentialCall(mods, "mod3", "9223372036854775807", {Value(INT64_MAX)},
                   "INT64_MAX % 3 matches the VM");
  differential(mods, "modLoop", {Value(10)}, "a remainder in a loop matches the VM");

  // --- Integer power: constant, non-negative exponent -----------------------
  // `intPow` is exponentiation by squaring over unsigned arithmetic, so the
  // low 64 bits wrap. The JIT unrolls the same sequence; a negative exponent
  // answers a double through `std::pow` and stays interpreted.
  const char* powers =
      "fn pow0(x: int): int { return x ** 0; }\n"
      "fn pow1(x: int): int { return x ** 1; }\n"
      "fn pow2(x: int): int { return x ** 2; }\n"
      "fn pow5(x: int): int { return x ** 5; }\n"
      "fn powLoop(n: int): int {\n"
      "  var acc = 0;\n"
      "  var i = 0;\n"
      "  while (i < n) { acc = acc + i ** 2; i = i + 1; }\n"
      "  return acc;\n"
      "}\n";
  for (const int64_t v : {int64_t{0}, int64_t{1}, int64_t{-1}, int64_t{2}, int64_t{-2}, int64_t{7},
                          int64_t{-7}, int64_t{1000000}}) {
    const std::string shown = std::to_string(v);
    for (const char* fn : {"pow0", "pow1", "pow2", "pow5"}) {
      const std::string what = std::string(fn) + "(" + shown + ") matches the VM";
      differential(powers, fn, {Value(v)}, what.c_str());
    }
  }
  differentialCall(powers, "pow2", "9223372036854775807", {Value(INT64_MAX)},
                   "INT64_MAX ** 2 wraps like the VM");
  differentialCall(powers, "pow5", "-9223372036854775807 - 1", {Value(INT64_MIN)},
                   "INT64_MIN ** 5 wraps like the VM");
  differential(powers, "powLoop", {Value(10)}, "a power in a loop matches the VM");
  differentialCall("fn powConst(): int { return 2 ** 10; }\n", "powConst", "", {},
                   "a constant power folds like the VM");

  // --- Register allocation: pool overflow and mixed scalar kinds -------------
  // `wide` has ten live parameters, more than the physical-register pool, so
  // the extra slots stay on the stack; the two representations must agree.
  const char* wide =
      "fn wide(a, b, c, d, e, f, g, h, i, j) {\n"
      "  var s = a + b + c + d + e + f + g + h + i + j;\n"
      "  var t = s;\n"
      "  while (t > 100) { t = t - 3; }\n"
      "  return t;\n"
      "}\n";
  differential(wide, "wide", {Value(1), Value(2), Value(3), Value(4), Value(5), Value(6),
                              Value(7), Value(8), Value(9), Value(10)},
               "ten-parameter function (register pool overflow) matches the VM");

  // `mixed` reuses one register for both a `bool` (the `==`) and an `int` (the
  // `!` of that bool and the loop counter), which a single-kind-per-slot rule
  // would have kept on the stack; the register path must still be exact.
  const char* mixed =
      "fn mixed(n) {\n"
      "  var acc = 0;\n"
      "  var i = 0;\n"
      "  while (i < n) { acc = acc + i; i = i + 1; }\n"
      "  var odd = (acc & 1) == 1;\n"
      "  return odd;\n"
      "}\n";
  differential(mixed, "mixed", {Value(0)}, "mixed(0) matches the VM");
  differential(mixed, "mixed", {Value(7)}, "mixed(7) matches the VM");
  differential(mixed, "mixed", {Value(8)}, "mixed(8) matches the VM");

  // --- Coalescing: a copy that should share a register -----------------------
  // `copies` builds a value in one temporary, copies it into a local, copies the
  // local into a second temporary and returns that. With web coalescing the
  // three names share a register (no `mov` between them); the result must equal
  // the VM's either way, which is what this pins down.
  const char* coalesce =
      "fn copies(a, b) {\n"
      "  var t = a * b + 3;\n"
      "  var u = t;\n"
      "  var v = u;\n"
      "  return v;\n"
      "}\n";
  differential(coalesce, "copies", {Value(4), Value(5)}, "copies(4,5) matches the VM");
  differential(coalesce, "copies", {Value(-3), Value(7)}, "copies(-3,7) matches the VM");

  // --- Constant folding and strength reduction -------------------------------
  // Every one of these exercises a slice-2 rewrite: an all-constant subtree
  // that folds away, a constant operand applied as an immediate, a `const - var`
  // that must not be commuted, a power-of-two multiply turned into a shift, an
  // algebraic identity (`x + 0`, `x * 1`, `x & -1`), and a constant branch. The
  // differential check proves each rewrite keeps the interpreter's result.
  const char* folds =
      "fn folds(a, b) {\n"
      "  var c = (2 * 3) + (10 - 4);\n"        // all-constant subtree
      "  var d = a + 7 - 3;\n"                 // immediate add/sub
      "  var e = 100 - b;\n"                   // const - var (non-commutative)
      "  var f = b * 8;\n"                     // power-of-two -> shift
      "  var g = b * 3;\n"                     // small immediate multiply
      "  var h = (a & 255) | (b ^ 5);\n"       // immediate and/or/xor
      "  var i = a + 0 + b * 1 + (a & -1);\n"  // identities
      "  if (2 < 3) { i = i + 1; } else { i = i - 100; }\n"  // constant branch
      "  while (false) { i = i + 999; }\n"     // never-taken loop
      "  return c + d + e + f + g + h + i - -a - ~b;\n"
      "}\n";
  differential(folds, "folds", {Value(0), Value(0)}, "folds(0,0) matches the VM");
  differential(folds, "folds", {Value(12), Value(5)}, "folds(12,5) matches the VM");
  differential(folds, "folds", {Value(-7), Value(100)}, "folds(-7,100) matches the VM");

  // A big immediate (outside imm32) and a constant that must be materialized.
  const char* bigImm =
      "fn big(n) {\n"
      "  var x = n + 5000000000;\n"    // > 2^32, forces a register
      "  var y = n * 1000000007;\n"
      "  var z = n - 4294967296;\n"
      "  return x + y + z;\n"
      "}\n";
  differential(bigImm, "big", {Value(3)}, "large immediates match the VM");
  differential(bigImm, "big", {Value(-9)}, "large immediates with a negative arg match the VM");

  // Comparisons with a constant operand on either side.
  const char* cmpConst =
      "fn cmp(n) {\n"
      "  var r = 0;\n"
      "  if (n < 10) { r = r + 1; }\n"
      "  if (10 <= n) { r = r + 2; }\n"
      "  if (n == 5) { r = r + 4; }\n"
      "  if (5 != n) { r = r + 8; }\n"
      "  if (n > -3) { r = r + 16; }\n"
      "  return r;\n"
      "}\n";
  differential(cmpConst, "cmp", {Value(5)}, "const comparisons (n == 5) match the VM");
  differential(cmpConst, "cmp", {Value(20)}, "const comparisons (n == 20) match the VM");
  differential(cmpConst, "cmp", {Value(-9)}, "const comparisons (n == -9) match the VM");

  // A constant unary operand must fold too (`-` and `~`), not just a binary one.
  const char* unaryConst =
      "fn unary(n) {\n"
      "  var a = -5 + n;\n"
      "  var b = ~(2 + 3) + n;\n"
      "  var c = -(-n);\n"
      "  var d = !(1 + 1);\n"
      "  var e = n + (1 < 2 ? 1 : 1);\n"
      "  return a + b + c + (d ? 100 : 0) + e;\n"
      "}\n";
  differential(unaryConst, "unary", {Value(3)}, "constant unary operands match the VM");
  differential(unaryConst, "unary", {Value(-8)}, "constant unary operands (negative) match the VM");

  // --- Compare-branch fusion ------------------------------------------------
  // A condition whose boolean result only feeds the branch right after it must
  // compile to `cmp; jcc`, and the result must be identical to the VM. The
  // shapes below cover a `while`, an `if`/`else`, a `JMP_IF_TRUE` (an `||`),
  // and a comparison whose result *is* reused afterwards (the last one must
  // stay unfused, and still be correct).
  const char* branchFusion =
      "fn loops(n) {\n"
      "  var s = 0;\n"
      "  var i = 0;\n"
      "  while (i <= n) { s = s + i; i = i + 1; }\n"
      "  if (s > 100) { s = s - 1; } else { s = s + 1; }\n"
      "  return s;\n"
      "}\n"
      "fn orTest(a, b) { if (a > 0 || b > 0) { return a + b; } return a - b; }\n"
      "fn reuse(a, b) { var t = a < b; if (t) { return a; } return b + (t ? 1 : 0); }\n";
  differential(branchFusion, "loops", {Value(0)}, "while + if/else fusion matches the VM (n=0)");
  differential(branchFusion, "loops", {Value(10)}, "while + if/else fusion matches the VM (n=10)");
  differential(branchFusion, "loops", {Value(30)}, "while + if/else fusion matches the VM (n=30)");
  differential(branchFusion, "orTest", {Value(3), Value(-1)}, "JMP_IF_TRUE fusion matches the VM (a)");
  differential(branchFusion, "orTest", {Value(-3), Value(-1)}, "JMP_IF_TRUE fusion matches the VM (b)");
  differential(branchFusion, "reuse", {Value(1), Value(9)}, "a reused comparison result stays correct");
  differential(branchFusion, "reuse", {Value(9), Value(1)}, "a reused comparison result stays correct (b)");

  // --- Floats and doubles ----------------------------------------------------
  const char* floats =
      "fn fadd(a: double, b: double) { return a + b; }\n"
      "fn fsub(a: double, b: double) { return a - b; }\n"
      "fn fmul(a: double, b: double) { return a * b; }\n"
      "fn fdiv(a: double) { return a / 2.0; }\n"
      "fn fdivi(a: double) { return a / 2; }\n"
      "fn fneg(a: double) { return -a; }\n"
      "fn faddf(a: float, b: float) { return a + b; }\n"
      "fn mixed(a: double, b: int) { return a * b + 1.5; }\n"
      "fn fconst() { return 1.5 + 2.5; }\n"
      "fn fsum(n: int) { var s = 0.0; var i = 0; while (i < n) { s = s + 0.5; i = i + 1; } return "
      "s; }\n"
      "fn ftruth(a: double) { if (a) { return 1; } return 0; }\n"
      "fn fnot(a: double) { return !a; }\n"
      "fn fbranch(a: double) { if (a < 0.0) { return -1; } return 1; }\n"
      "fn fmixkind(a: float, b: double) { return a + b; }\n"
      "fn fnegf(a: float) { return -a; }\n";

  differentialCall(floats, "fadd", "1.5, 2.25", {Value(1.5), Value(2.25)},
                   "double addition matches the VM");
  differentialCall(floats, "fsub", "1.5, 2.25", {Value(1.5), Value(2.25)},
                   "double subtraction matches the VM");
  differentialCall(floats, "fmul", "1.5, -2.25", {Value(1.5), Value(-2.25)},
                   "double multiplication matches the VM");
  differentialCall(floats, "fdiv", "7.5", {Value(7.5)},
                   "double division by a constant matches the VM");
  differentialCall(floats, "fdivi", "7.5", {Value(7.5)},
                   "double division by an integer constant matches the VM");
  differentialCall(floats, "fneg", "-3.5", {Value(-3.5)}, "double negation matches the VM");
  differentialCall(floats, "faddf", "0.1f, 0.2f", {Value::fromFloat(0.1f), Value::fromFloat(0.2f)},
                   "binary32 addition rounds like the VM");
  differentialCall(floats, "mixed", "1.5, 3", {Value(1.5), Value(3)},
                   "mixed int/double arithmetic matches the VM");
  differentialCall(floats, "fconst", "", {}, "constant float arithmetic folds like the VM");
  differentialCall(floats, "fsum", "10", {Value(10)}, "a float loop local matches the VM");
  differentialCall(floats, "ftruth", "0.0", {Value(0.0)}, "a zero double is truthy like the VM");
  differentialCall(floats, "ftruth", "double(\"nan\")",
                   {Value(std::numeric_limits<double>::quiet_NaN())},
                   "a NaN double is truthy like the VM");
  differentialCall(floats, "fnot", "1.5", {Value(1.5)}, "!double is false like the VM");
  differentialCall(floats, "fbranch", "-2.5", {Value(-2.5)},
                   "a float comparison feeding an if matches the VM");
  differentialCall(floats, "fbranch", "2.5", {Value(2.5)},
                   "a float comparison feeding an if (false) matches the VM");
  differentialCall(floats, "fmixkind", "1.5f, 2.25", {Value::fromFloat(1.5f), Value(2.25)},
                   "float plus double widens like the VM");
  differentialCall(floats, "fnegf", "-1.5f", {Value::fromFloat(-1.5f)},
                   "float negation matches the VM");

  const char* floatCmp =
      "fn flt(a: double, b: double) { return a < b; }\n"
      "fn fle(a: double, b: double) { return a <= b; }\n"
      "fn fgt(a: double, b: double) { return a > b; }\n"
      "fn fge(a: double, b: double) { return a >= b; }\n"
      "fn feq(a: double, b: double) { return a == b; }\n"
      "fn fne(a: double, b: double) { return a != b; }\n"
      "fn fmix(a: int, b: double) { return a < b; }\n";
  differentialCall(floatCmp, "flt", "1.5, 2.5", {Value(1.5), Value(2.5)},
                   "double < matches the VM");
  differentialCall(floatCmp, "fle", "2.5, 2.5", {Value(2.5), Value(2.5)},
                   "double <= matches the VM");
  differentialCall(floatCmp, "fgt", "3.5, 2.5", {Value(3.5), Value(2.5)},
                   "double > matches the VM");
  differentialCall(floatCmp, "fge", "2.5, 3.5", {Value(2.5), Value(3.5)},
                   "double >= (false) matches the VM");
  differentialCall(floatCmp, "feq", "2.5, 2.5", {Value(2.5), Value(2.5)},
                   "double == matches the VM");
  differentialCall(floatCmp, "fne", "2.5, 3.5", {Value(2.5), Value(3.5)},
                   "double != matches the VM");
  differentialCall(floatCmp, "fmix", "2, 2.5", {Value(2), Value(2.5)},
                   "mixed int/double comparison matches the VM");

  // NaN is unordered: the interpreter's `<=`/`>=` are negations of the ordered
  // comparisons, so they are true while `<`, `>`, `==` are false and `!=` true.
  const Value nan = Value(std::numeric_limits<double>::quiet_NaN());
  differentialCall(floatCmp, "flt", "double(\"nan\"), 1.0", {nan, Value(1.0)},
                   "NaN < matches the VM");
  differentialCall(floatCmp, "fle", "double(\"nan\"), 1.0", {nan, Value(1.0)},
                   "NaN <= matches the VM");
  differentialCall(floatCmp, "fgt", "double(\"nan\"), 1.0", {nan, Value(1.0)},
                   "NaN > matches the VM");
  differentialCall(floatCmp, "fge", "double(\"nan\"), 1.0", {nan, Value(1.0)},
                   "NaN >= matches the VM");
  differentialCall(floatCmp, "feq", "double(\"nan\"), 1.0", {nan, Value(1.0)},
                   "NaN == matches the VM");
  differentialCall(floatCmp, "fne", "double(\"nan\"), 1.0", {nan, Value(1.0)},
                   "NaN != matches the VM");
  differentialCall(floatCmp, "feq", "double(\"nan\"), double(\"nan\")", {nan, nan},
                   "NaN == NaN matches the VM");

  // A widening call is not a JIT call: the proto is compiled for `double`, but
  // an `int` argument keeps the interpreter (and must not be misread as bits).
  {
    Value out;
    check(!runOnJit("fn id(a: double) { return a; }\n", "id", {Value(2)}, out),
          "an int argument to a double parameter is not compiled");
  }

  // --- Rejections: everything outside the scalar-leaf subset -----------------
  expectRejected("fn greet(n) { return \"hi\"; }\n", "greet", "a string return is rejected");
  expectRejected("fn fdiv(a: double, b: double) { return a / b; }\n", "fdiv",
                 "a variable divisor is rejected");
  expectRejected("fn fdiv(a: double) { return a / 0.0; }\n", "fdiv",
                 "a zero constant divisor is rejected");
  expectRejected("fn fmod(a: double) { return a % 2.0; }\n", "fmod", "float modulo is rejected");
  expectRejected("fn mvar(a: int, b: int): int { return a % b; }\n", "mvar",
                 "a variable modulo divisor is rejected");
  expectRejected("fn mzero(a: int): int { return a % 0; }\n", "mzero",
                 "a zero modulo divisor is rejected");
  expectRejected("fn mneg(a: int): int { return a % -1; }\n", "mneg",
                 "a -1 modulo divisor is rejected (idiv traps on INT64_MIN)");
  expectRejected("fn powf(x: double): double { return x ** 2; }\n", "powf",
                 "a float power is rejected");
  expectRejected("fn powv(x: int, e: int): int { return x ** e; }\n", "powv",
                 "a variable exponent is rejected");
  expectRejected("fn pown(x: int): int { return x ** -1; }\n", "pown",
                 "a negative exponent is rejected");
  expectRejected("fn callIt(n) { return n; }\nfn g(n) { return callIt(n); }\n", "g",
                 "a proto that CALLs is rejected");
  expectRejected("fn mk(n) { return (x) => x; }\n", "mk",
                 "a proto with a child closure is rejected");

  // --- Host support is reported, not silently false --------------------------
  {
    // `JitCode::assign` fails without a word on a host with no backend, so the
    // CLI now asks these two and prints the reason. A supported host must
    // report no reason and an unsupported one must report something; the two
    // cannot disagree (BACKLOG §5 item 6).
    const bool supported = jitHostSupported();
    const std::string reason = jitUnsupportedReason();
    check(supported == reason.empty(),
          "jitUnsupportedReason is empty exactly when the backend exists");
    // The same condition `jitHostSupported` compiles in: x86-64 Linux and
    // x86-64 macOS have a backend (BACKLOG §5 item 5), everything else does
    // not. An `#if` that names only Linux fails on the Intel macOS runner.
#if (defined(__linux__) || defined(__APPLE__)) && (defined(__x86_64__) || defined(__amd64__))
    check(supported, "the JIT backend is available on x86-64 Linux and macOS");
#else
    check(!supported, "no JIT backend outside x86-64 Linux and macOS");
#endif
  }

  // --- The cache compiles each proto once and stays correct ------------------
  {
    Bytecode bc = compileSource(arith);
    std::shared_ptr<const Bytecode> proto = findProto(bc, "add");
    Jit jit;
    JitFunction* first = jit.get(proto);
    JitFunction* second = jit.get(proto);
    check(first != nullptr && first == second, "Jit::get caches the compiled proto");
    check(jit.compiledCount() == 1, "the cache holds one entry after two gets");
    if (first) {
      Value out = first->call({Value(20), Value(22)});
      check(out.isInt() && out.asInt() == 42, "the cached function still computes");
    }
  }

  // --- An edited proto is a different function ------------------------------
  {
    // The cache keys on the proto object, so it must also notice when the
    // proto's executable content changes: an embedder that edits a chunk and
    // runs it again would otherwise be served the body compiled from the old
    // code (BACKLOG §1 item 7).
    Bytecode bc = compileSource(arith);
    std::shared_ptr<Bytecode> proto = bc.children.front();
    check(proto->name == "add", "the fixture picks the add proto");
    Jit jit;
    JitFunction* first = jit.get(proto);
    check(first != nullptr, "the add proto compiles");
    if (first) {
      check(first->call({Value(20), Value(22)}).asInt() == 42, "the compiled add computes");
    }
    // `add(a, b) { return a + b; }` has no constant to edit, so rewrite the
    // body: SUB where ADD was. `touch()` is the hook that says the compiled
    // body is stale.
    for (Instruction& in : proto->code) {
      if (in.op == OpCode::ADD) in.op = OpCode::SUB;
    }
    proto->touch();
    JitFunction* second = jit.get(proto);
    check(second != nullptr, "the edited proto compiles again");
    if (second) {
      check(second->call({Value(20), Value(22)}).asInt() == -2,
            "the recompiled body runs the edited code");
    }
    check(jit.compiledCount() == 1, "the revision replaces the entry instead of adding one");

    // The tiered entry notices too: an edit after the proto was compiled
    // starts the call count over, so the old body cannot answer the new code.
    Bytecode hotBc = compileSource(arith);
    std::shared_ptr<Bytecode> hotProto = hotBc.children.front();
    Jit hot;
    for (std::uint32_t i = 1; i < Jit::kHotThreshold; ++i) {
      check(hot.getHot(hotProto) == nullptr, "the hot fixture starts cold");
    }
    check(hot.getHot(hotProto) != nullptr, "the hot fixture compiles at the threshold");
    for (Instruction& in : hotProto->code) {
      if (in.op == OpCode::ADD) in.op = OpCode::SUB;
    }
    hotProto->touch();
    check(hot.getHot(hotProto) == nullptr, "an edited proto is cold again");
    JitFunction* recompiled = nullptr;
    for (std::uint32_t i = 0; i < Jit::kHotThreshold && recompiled == nullptr; ++i) {
      recompiled = hot.getHot(hotProto);
    }
    check(recompiled != nullptr, "the edited hot proto compiles after the threshold");
    if (recompiled) {
      check(recompiled->call({Value(20), Value(22)}).asInt() == -2,
            "the recompiled hot body runs the edited code");
    }
  }

  // --- Tiered entry: cold calls stay interpreted, then compile once ----------
  {
    Bytecode bc = compileSource(arith);
    std::shared_ptr<const Bytecode> proto = findProto(bc, "add");
    Jit jit;
    for (std::uint32_t i = 1; i < Jit::kHotThreshold; ++i) {
      check(jit.getHot(proto) == nullptr, "a cold proto stays interpreted");
    }
    JitFunction* hot = jit.getHot(proto);
    check(hot != nullptr, "a hot proto compiles at the threshold");
    check(jit.compiledCount() == 1, "tiering compiles the proto once");
    check(jit.getHot(proto) == hot, "a hot proto reuses its compiled entry");
    if (hot) {
      check(hot->call({Value(20), Value(22)}).asInt() == 42,
            "the tiered function computes the same result");
    }

    // A proto outside the subset is analyzed once and then reported as a miss,
    // not recompiled on every call.
    Bytecode rejected =
        compileSource("fn callIt(n) { return n; }\nfn g(n) { return callIt(n); }\n");
    std::shared_ptr<const Bytecode> bad = findProto(rejected, "g");
    Jit miss;
    for (std::uint32_t i = 0; i < Jit::kHotThreshold; ++i) {
      check(miss.getHot(bad) == nullptr, "a rejected proto never compiles");
    }
    check(miss.size() == 1, "a rejected proto keeps one cache entry");
    check(miss.compiledCount() == 0, "a rejected proto is not counted as compiled");

    // The direct API compiles a pending tiered entry immediately, and the
    // tiered API then reuses that compiled function.
    Jit direct;
    check(direct.getHot(proto) == nullptr, "a direct compile starts from a cold entry");
    JitFunction* forced = direct.get(proto);
    check(forced != nullptr, "Jit::get compiles a pending entry immediately");
    check(direct.getHot(proto) == forced, "getHot reuses a directly compiled entry");
  }

  // --- A proto with a loop compiles on its first call ------------------------
  {
    // A call counter never fires for a function that is called once and loops
    // for millions of iterations, so a loop proto is compiled immediately; the
    // loop repays the compilation. `arith` in the benchmark suite is the shape.
    Bytecode bc = compileSource(
        "fn work(n) { var s = 0; var i = 0; while (i < n) { s = s + i; i = i + 1; } return s; }\n");
    std::shared_ptr<const Bytecode> proto = findProto(bc, "work");
    Jit jit;
    JitFunction* first = jit.getHot(proto);
    check(first != nullptr, "a loop proto compiles on its first call");
    check(jit.compiledCount() == 1, "the loop proto is counted as compiled");
    if (first) {
      check(first->call({Value(10)}).asInt() == 45, "the compiled loop sums like the interpreter");
    }
  }

  // --- The cache is bounded and evicts the oldest entry ----------------------
  {
    Jit jit;
    // Fill past the cap with distinct protos. A REPL entry creates a fresh
    // `Bytecode`, so distinct protos are the real workload; the cache must not
    // grow with the session (BACKLOG §5 item 2).
    std::vector<std::shared_ptr<const Bytecode> > protos;
    for (std::size_t i = 0; i < Jit::kMaxEntries + 10; ++i) {
      const std::string source =
          "fn f" + std::to_string(i) + "(a) { return a + " + std::to_string(i) + "; }\n";
      Bytecode bc = compileSource(source);
      protos.push_back(findProto(bc, "f" + std::to_string(i)));
      jit.get(protos.back());
    }
    check(jit.size() <= Jit::kMaxEntries, "the cache never exceeds its cap");
    check(jit.size() == Jit::kMaxEntries, "the cache fills up to the cap");

    // The oldest protos were dropped and the newest are still cached. A dropped
    // proto is recompiled on demand, so the second `get` must compile again.
    std::shared_ptr<const Bytecode> oldest = protos.front();
    std::shared_ptr<const Bytecode> newest = protos.back();
    const std::size_t before = jit.size();
    JitFunction* newestAgain = jit.get(newest);
    check(jit.size() == before, "a cached proto is a hit, not a new entry");
    check(newestAgain != nullptr, "the newest proto is still cached");
    JitFunction* oldestAgain = jit.get(oldest);
    check(oldestAgain != nullptr, "an evicted proto recompiles on demand");
    check(jit.size() <= Jit::kMaxEntries, "recompiling an evicted proto keeps the cap");

    // The cache keys on the proto address, so it must own each proto it
    // compiled: otherwise a freed proto could leave a stale key behind and a
    // different `Bytecode` allocated at the same address would resolve to the
    // old compiled code (BACKLOG §5 item 4). The entry's `shared_ptr` is what
    // makes that impossible, so assert the reference count actually rises.
    {
      Jit jit;
      std::shared_ptr<const Bytecode> owned = protos.front();
      const long before = owned.use_count();
      jit.get(owned);
      check(owned.use_count() == before + 1,
            "the cache holds its own reference to a compiled proto");
      owned.reset();
      check(jit.size() == 1, "the entry outlives the caller's reference");
    }

    // `clear` empties both the map and the insertion order.
    jit.clear();
    check(jit.size() == 0, "clear drops every entry");
    check(jit.compiledCount() == 0, "no compiled function survives clear");
  }

  // --- The VM with the JIT enabled must agree with the VM without it ---------
  {
    const std::string program =
        "fn add(a, b) { return a + b; }\n"
        "fn work(n) { var s = 0; var i = 0; while (i < n) { s = s + (i * 2); i = i + 1; } return "
        "s; }\n"
        "var r = 0;\n"
        "for (var k = 0; k < " +
        std::to_string(Jit::kHotThreshold) +
        "; k = k + 1) {\n"
        "  r = work(100) + add(2, 3);\n"
        "}\n";

    auto runWith = [&](bool jit, const std::string& source) {
      Bytecode bc = compileSource(source);
      VM vm;
      vm.setJitEnabled(jit);
      vm.run(bc);
      const Value* result = vm.findGlobal("r");
      return std::pair<Value, std::size_t>(result ? *result : Value(), vm.jitCompiledCount());
    };

    auto plain = runWith(false, program);
    auto jitted = runWith(true, program);
    check(plain.first.equals(jitted.first), "VM result is identical with the JIT on");
    check(plain.second == 0, "the JIT compiles nothing while disabled");
    check(jitted.second >= 2, "the JIT compiles accepted protos once they are hot");
    check(runWith(true, "fn add(a, b) { return a + b; }\nvar r = add(1, 2);\n").second == 0,
          "a cold proto stays on the interpreter");
  }

  // --- The VM with the JIT enabled must agree for float protos too -----------
  {
    const std::string program =
        "fn fadd(a: double, b: double) { return a + b; }\n"
        "fn fcmp(a: double) { return a < 2.0; }\n"
        "var r = 0.0;\n"
        "for (var k = 0; k < " +
        std::to_string(Jit::kHotThreshold) +
        "; k = k + 1) {\n"
        "  r = fadd(1.5, 2.25) + (fcmp(1.0) ? 1.0 : 0.0);\n"
        "}\n";

    auto runWith = [&](bool jit) {
      Bytecode bc = compileSource(program);
      VM vm;
      vm.setJitEnabled(jit);
      vm.run(bc);
      const Value* result = vm.findGlobal("r");
      return std::pair<Value, std::size_t>(result ? *result : Value(), vm.jitCompiledCount());
    };

    auto plain = runWith(false);
    auto jitted = runWith(true);
    check(sameValue(plain.first, jitted.first), "float VM result is identical with the JIT on");
    check(plain.second == 0, "the JIT compiles no float proto while disabled");
    check(jitted.second >= 2, "the JIT compiles float protos once they are hot");
  }

  // --- A direct call with the wrong argument count is rejected --------------
  {
    Bytecode bc = compileSource("fn add(a, b) { return a + b; }\n");
    std::shared_ptr<const Bytecode> proto = findProto(bc, "add");
    std::unique_ptr<JitFunction> fn = proto ? jitCompile(*proto) : nullptr;
    check(fn != nullptr, "arity guard: the two-parameter proto compiles");
    if (fn) {
      auto throwsOnCount = [&](const std::vector<Value>& args) {
        try {
          fn->call(args);
        } catch (const std::logic_error&) {
          return true;
        }
        return false;
      };
      check(throwsOnCount({}), "call with no arguments throws");
      check(throwsOnCount({Value(static_cast<int64_t>(1))}), "call with too few arguments throws");
      check(throwsOnCount({Value(static_cast<int64_t>(1)), Value(static_cast<int64_t>(2)),
                           Value(static_cast<int64_t>(3))}),
            "call with too many arguments throws");
      check(fn->call({Value(static_cast<int64_t>(2)), Value(static_cast<int64_t>(3))})
                .equals(Value(static_cast<int64_t>(5))),
            "call with the exact argument count still returns the result");
    }
  }

  // --- Module-level globals --------------------------------------------------
  {
    // A hot loop whose bound lives at module level used to keep the whole
    // function interpreted; the chunk's writes prove the kind, so it compiles.
    const std::string limitSource =
        "const LIMIT = 10;\n"
        "fn sum(): int {\n"
        "  var i = 0;\n"
        "  var s = 0;\n"
        "  while (i < LIMIT) { s = s + i; i = i + 1; }\n"
        "  return s;\n"
        "}\n";
    const Value expected = runOnVm(limitSource + "var r = sum();\n");
    Value actual;
    const bool compiled = runOnJitWithGlobals(
        limitSource, "sum", {}, {{"LIMIT", Value(static_cast<std::int64_t>(10))}}, actual);
    check(compiled && sameValue(expected, actual),
          "a loop bounded by a module-level int compiles and matches the VM");
    if (compiled && !sameValue(expected, actual)) {
      std::printf("      expected=%s actual=%s\n", expected.toString().c_str(),
                  actual.toString().c_str());
    }
    // The staged value is the live one, not a copy taken when the body was
    // compiled.
    Value rebound;
    const bool recompiled = runOnJitWithGlobals(
        limitSource, "sum", {}, {{"LIMIT", Value(static_cast<std::int64_t>(4))}}, rebound);
    check(recompiled && rebound.equals(Value(static_cast<std::int64_t>(6))),
          "a staged global carries the value of this call, not the compiled one");

    const std::string flagSource =
        "const FLAG = true;\n"
        "fn pick(): int { if (FLAG) { return 1; } return 0; }\n";
    const Value flagExpected = runOnVm(flagSource + "var r = pick();\n");
    Value flagActual;
    const bool flagCompiled = runOnJitWithGlobals(
        flagSource, "pick", {}, {{"FLAG", Value(true)}}, flagActual);
    check(flagCompiled && sameValue(flagExpected, flagActual),
          "a module-level bool compiles and matches the VM");

    const std::string scaleSource =
        "const SCALE = 2.5;\n"
        "fn scale(x: double): double { return x * SCALE; }\n";
    const Value scaleExpected = runOnVm(scaleSource + "var r = scale(2.0);\n");
    Value scaleActual;
    const bool scaleCompiled =
        runOnJitWithGlobals(scaleSource, "scale", {Value(2.0)},
                            {{"SCALE", Value(2.5)}}, scaleActual);
    check(scaleCompiled && sameValue(scaleExpected, scaleActual),
          "a module-level double compiles and matches the VM");

    // A global the chunk writes with anything but a scalar constant is not
    // staged, so the proto keeps running on the interpreter.
    const std::string counterSource =
        "var counter = 0;\n"
        "fn bump(): int { counter = counter + 1; return counter; }\n";
    Bytecode counterChunk = compileSource(counterSource);
    std::shared_ptr<const Bytecode> bump = findProto(counterChunk, "bump");
    check(bump != nullptr && jitCompile(*bump, &counterChunk) == nullptr,
          "a global assigned a computed value keeps the proto interpreted");

    // Same for a global that holds a string.
    const std::string nameSource =
        "const NAME = \"x\";\n"
        "fn same(): bool { return NAME == \"x\"; }\n";
    Bytecode nameChunk = compileSource(nameSource);
    std::shared_ptr<const Bytecode> same = findProto(nameChunk, "same");
    check(same != nullptr && jitCompile(*same, &nameChunk) == nullptr,
          "a module-level string keeps the proto interpreted");
  }

  // --- Differential fuzz over random integer and float leaf functions --------
  {
    Rng rng;
    fuzzDifferential(rng, 200);
    fuzzFloatDifferential(rng, 150);
  }

  if (g_failures != 0) {
    std::printf("\n%d JIT test(s) failed\n", g_failures);
    return 1;
  }
  std::printf("\nall JIT tests passed\n");
  return 0;
}

#endif  // x86-64 Linux or macOS
