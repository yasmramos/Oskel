// Tests for the register-based virtual machine (PHASE 3-6).
// Compiles Oskel snippets and runs the resulting bytecode.

// Release builds define NDEBUG, which would compile every assert() out and
// leave the suite green without testing anything.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "compiler.h"
#include "ffi_marshal.h"
#include "platform_posix.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "runtime/builtins.h"
#include "runtime/ops.h"
#include "vm.h"

namespace {

// The snippets in this suite predate the strict signature rule (BACKLOG item
// 43), so they compile loose; the rule itself is covered by `compiler_test`
// (`testStrictIsTheDefault`) and by `oskelc.strict_types`.
Bytecode compileLoose(const StmtPtr& program) {
  Compiler compiler;
  compiler.setStrictTypes(false);
  return compiler.compile(program);
}

Bytecode compileSource(const std::string& source) {
  auto tokens = lex(source);
  Parser parser(std::move(tokens), "<vm-test>");
  auto program = parser.parseProgram();
  // Compile-time errors (e.g. reassigning a `let` binding) are reported as
  // failures, not crashes: abort with a clear message if one occurs here.
  try {
    return compileLoose(program);
  } catch (const CompileError& error) {
    std::fprintf(stderr, "unexpected compile error: %s\n", error.message.c_str());
    std::exit(1);
  }
}

// Compiles `source` expecting a `CompileError`, returning its message. The
// caller asserts on the text; a successful compile aborts the test. Only the
// builds without class-MEMORY marshalling use it, so the others must not warn.
[[maybe_unused]] std::string compileErrorMessage(const std::string& source) {
  auto tokens = lex(source);
  Parser parser(std::move(tokens), "<vm-test>");
  auto program = parser.parseProgram();
  try {
    compileLoose(program);
  } catch (const CompileError& error) {
    return error.message;
  }
  std::fprintf(stderr, "expected a compile error but the source compiled\n");
  std::exit(1);
}

// Redirects std::cout for as long as the object lives.
struct CoutCapture {
  std::ostringstream stream;
  std::streambuf* previous;
  CoutCapture() : previous(std::cout.rdbuf(stream.rdbuf())) {}
  ~CoutCapture() { std::cout.rdbuf(previous); }
};

// Host double used to prove that the engine writes through `Platform` instead
// of touching std::cout/std::cerr directly.
struct StringPlatform final : Platform {
  std::string out;
  std::string err;

  void write(int fd, const char* data, std::size_t length) override {
    if (fd == kStdout) out.append(data, length);
  }
  void writeErr(const char* data, std::size_t length) override { err.append(data, length); }
  void flush(int) override {}
  std::size_t read(int, char*, std::size_t) override { return 0; }
  int open(const char*, OpenMode, unsigned) override { return kInvalidFd; }
  void close(int) override {}
  bool seek(int, std::int64_t, SeekOrigin) override { return false; }
  [[noreturn]] void exit(int) override { std::abort(); }
  void* alloc(std::size_t, std::size_t) override { return nullptr; }
  void dealloc(void*) override {}
  void* lookupSymbol(const char*) override { return nullptr; }
  std::uint64_t physicalMemory() const override { return 0; }
};

std::string runAndCapture(const std::string& source) {
  Bytecode bytecode = compileSource(source);
  VM vm;
  registerBuiltins(vm);
  CoutCapture capture;
  vm.run(bytecode);
  return capture.stream.str();
}

// Runs a program through the VM and aborts with the error message if the
// runtime raises. Keeps the test harness from terminating on an uncaught
// RuntimeError (Phase 6b closure tests rely on this).
// Name of the test currently executing; printed by runOrFail so a runtime
// failure identifies the failing scenario instead of aborting anonymously.
const char* g_currentTest = "<unknown>";

// RAII helper that records the active test name for diagnostics below.
struct TestScope {
  explicit TestScope(const char* name) { g_currentTest = name; }
};

void runOrFail(VM& vm, const Bytecode& bytecode) {
  try {
    vm.run(bytecode);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "runtime failure in %s: %s\n", g_currentTest, error.what());
    std::exit(1);
  }
}

// Records the active test name for the diagnostics above.
#define TEST_SCOPE() TestScope _testScope(__func__)

// `name` is a `const char*`, not a `const std::string&`: a string literal would otherwise
// bind a temporary to a reference parameter of a function that returns a reference, which
// GCC reports as a possibly dangling reference (-Wdangling-reference).
const Value& requireGlobal(const VM& vm, const char* name) {
  const Value* value = vm.findGlobal(name);
  if (!value) {
    std::fprintf(stderr, "missing global: %s\n", name);
    std::exit(1);
  }
  return *value;
}

// Runs and returns the RuntimeError message, or "" if there was no error.
std::string runtimeError(const std::string& source) {
  Bytecode bytecode = compileSource(source);
  VM vm;
  // The VM raises compile-time style errors for some runtime failures, so
  // both exception flavors are treated as "the program failed to run".
  try {
    vm.run(bytecode);
  } catch (const RuntimeError& error) {
    return error.message;
  } catch (const CompileError& error) {
    return error.message;
  }
  return "";
}

void testIntegerArithmetic() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("let x = 2 + 3 * 4;\nlet y = 10 / 4;\n");
  VM vm;
  vm.run(bytecode);

  const Value& x = requireGlobal(vm, "x");
  assert(x.isInt() && x.asInt() == 14);

  // Integer division is integral, same as in the interpreter.
  const Value& y = requireGlobal(vm, "y");
  assert(y.isInt() && y.asInt() == 2);
}

void testFloatArithmetic() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("let x = 10.0 / 4;\nlet y = 1.5 + 2;\n");
  VM vm;
  vm.run(bytecode);

  const Value& x = requireGlobal(vm, "x");
  assert(x.isDouble());
  assert(x.asDouble() == 2.5);

  const Value& y = requireGlobal(vm, "y");
  assert(y.isDouble());
  assert(y.asDouble() == 3.5);
}

void testFloatDoublePromotion() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let a = 1.5f + 1.5f;\n"
      "let b = 1.5f + 1.5;\n"
      "let c = 1 + 1.5f;\n"
      "let d = 1f;\n");
  VM vm;
  vm.run(bytecode);

  // float + float -> float (binary32).
  const Value& a = requireGlobal(vm, "a");
  assert(a.isFloat());
  assert(a.asFloat() == 3.0);

  // float + double -> double.
  const Value& b = requireGlobal(vm, "b");
  assert(b.isDouble());
  assert(b.asDouble() == 3.0);

  // int + float -> float.
  const Value& c = requireGlobal(vm, "c");
  assert(c.isFloat());
  assert(c.asFloat() == 2.5);

  // An integer-looking literal with an `f` suffix is a float.
  const Value& d = requireGlobal(vm, "d");
  assert(d.isFloat());
  assert(d.asFloat() == 1.0);
}

void testSubtractionAndMultiplication() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("let a = 9 - 4;\nlet b = 6 * 7;\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").asInt() == 5);
  assert(requireGlobal(vm, "b").asInt() == 42);
}

void testModulo() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("let a = 5 % 2;\nlet b = 5.5 % 2;\nlet c = -5 % 2;\n");
  VM vm;
  vm.run(bytecode);

  const Value& a = requireGlobal(vm, "a");
  assert(a.isInt() && a.asInt() == 1);

  const Value& b = requireGlobal(vm, "b");
  assert(b.isDouble() && b.asDouble() == 1.5);

  const Value& c = requireGlobal(vm, "c");
  assert(c.isInt() && c.asInt() == -1);
}

void testPower() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let a = 2 ** 8;\n"
      "let b = 2.0 ** 3;\n"
      "let e = -1;\n"
      "let c = 2 ** e;\n");
  VM vm;
  vm.run(bytecode);

  const Value& a = requireGlobal(vm, "a");
  assert(a.isInt() && a.asInt() == 256);

  const Value& b = requireGlobal(vm, "b");
  assert(b.isDouble() && b.asDouble() == 8.0);

  // Negative exponent: falls into the double path, same as the interpreter.
  const Value& c = requireGlobal(vm, "c");
  assert(c.isDouble() && c.asDouble() == 0.5);
}

void testStringConcatenation() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("let s = \"hola\" + \"!\";\n");
  VM vm;
  vm.run(bytecode);

  const Value& s = requireGlobal(vm, "s");
  assert(s.isStr() && s.asStr() == "hola!");
}

void testGlobalAssignmentAndRead() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("var x = 7;\nx = x - 2;\n");
  VM vm;
  vm.run(bytecode);

  const Value& x = requireGlobal(vm, "x");
  assert(x.isInt() && x.asInt() == 5);
}

void testCompoundAssignment() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var x = 1;\n"
      "x += 2;\n"
      "x *= 3;\n"
      "x -= 1;\n"
      "x /= 2;\n"
      "var y = 10;\n"
      "y %= 3;\n"
      "var z = 2;\n"
      "z **= 10;\n");
  VM vm;
  vm.run(bytecode);

  // ((1 + 2) * 3 - 1) / 2 = 4
  const Value& x = requireGlobal(vm, "x");
  assert(x.isInt() && x.asInt() == 4);

  const Value& y = requireGlobal(vm, "y");
  assert(y.isInt() && y.asInt() == 1);

  const Value& z = requireGlobal(vm, "z");
  assert(z.isInt() && z.asInt() == 1024);
}

void testNilAndBoolLiterals() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("let a = nil;\nlet b = true;\nlet c = false;\nvar d;\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").isNil());
  assert(requireGlobal(vm, "b").isBool() && requireGlobal(vm, "b").asBool());
  assert(requireGlobal(vm, "c").isBool() && !requireGlobal(vm, "c").asBool());
  assert(requireGlobal(vm, "d").isNil());
}

void testUnaryOperators() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let a = -5;\n"
      "let b = +5;\n"
      "let c = !true;\n"
      "let d = !nil;\n"
      "let e = !0;\n"
      "let f = -2.5;\n");
  VM vm;
  vm.run(bytecode);

  const Value& a = requireGlobal(vm, "a");
  assert(a.isInt() && a.asInt() == -5);

  const Value& b = requireGlobal(vm, "b");
  assert(b.isInt() && b.asInt() == 5);

  assert(requireGlobal(vm, "c").isBool() && !requireGlobal(vm, "c").asBool());
  assert(requireGlobal(vm, "d").isBool() && requireGlobal(vm, "d").asBool());
  // `0` is truthy in Oskel (only nil and false are falsy).
  assert(requireGlobal(vm, "e").isBool() && !requireGlobal(vm, "e").asBool());

  const Value& f = requireGlobal(vm, "f");
  assert(f.isDouble() && f.asDouble() == -2.5);
}

void testComparisons() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let eq = 1 == 1.0;\n"
      "let neq = 1 != 2;\n"
      "let lt = 1 < 2;\n"
      "let lte = 1 <= 1;\n"
      "let gt = 2 > 1;\n"
      "let gte = 2 >= 3;\n"
      "let mixed = 1 < 1.5;\n"
      "let str = \"a\" < \"b\";\n"
      "let bool = false < true;\n"
      "let nilEq = nil == nil;\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "eq").asBool());
  assert(requireGlobal(vm, "neq").asBool());
  assert(requireGlobal(vm, "lt").asBool());
  assert(requireGlobal(vm, "lte").asBool());
  assert(requireGlobal(vm, "gt").asBool());
  assert(!requireGlobal(vm, "gte").asBool());
  assert(requireGlobal(vm, "mixed").asBool());
  assert(requireGlobal(vm, "str").asBool());
  assert(requireGlobal(vm, "bool").asBool());
  assert(requireGlobal(vm, "nilEq").asBool());
}

void testPrint() {
  TEST_SCOPE();
  std::string output = runAndCapture("print(1 + 2);\nprint(\"hola\");\nprint(true);\n");
  assert(output == "3\nhola\ntrue\n");
}

void testPrintUsesInjectedPlatform() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("print(1 + 2);\n");
  StringPlatform platform;
  VM vm(platform);
  registerBuiltins(vm);
  vm.run(bytecode);

  assert(platform.out == "3\n");
  assert(platform.err.empty());
}

void testBuiltinIoUsesInjectedPlatform() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("print(1, 2);\nwrite(\"a\");\neprint(\"e\");\n");
  StringPlatform platform;
  VM vm(platform);
  registerBuiltins(vm);
  vm.run(bytecode);

  assert(platform.out == "1 2\na");
  assert(platform.err == "e\n");
}

// A Platform that reports a fixed amount of physical memory, so `memSize()`
// can be asserted exactly instead of against whatever the test machine has.
struct MemoryPlatform final : Platform {
  std::uint64_t bytes = 0;
  void write(int, const char*, std::size_t) override {}
  void writeErr(const char*, std::size_t) override {}
  void flush(int) override {}
  std::size_t read(int, char*, std::size_t) override { return 0; }
  int open(const char*, OpenMode, unsigned) override { return kInvalidFd; }
  void close(int) override {}
  bool seek(int, std::int64_t, SeekOrigin) override { return false; }
  [[noreturn]] void exit(int) override { std::abort(); }
  void* alloc(std::size_t, std::size_t) override { return nullptr; }
  void dealloc(void*) override {}
  void* lookupSymbol(const char*) override { return nullptr; }
  std::uint64_t physicalMemory() const override { return bytes; }
};

void testMemSizeReadsThePlatform() {
  TEST_SCOPE();
  // `memSize()` is the machine's RAM in bytes, read from the platform exactly
  // like `time()` reads the clock. A fixed platform makes the value exact.
  Bytecode bytecode = compileSource("let mib = memSize() / 1024 / 1024;\n");
  MemoryPlatform platform;
  platform.bytes = 16ull * 1024 * 1024 * 1024;  // 16 GiB
  VM vm(platform);
  registerBuiltins(vm);
  vm.run(bytecode);

  const Value& mib = requireGlobal(vm, "mib");
  assert(mib.isInt() && mib.asInt() == 16 * 1024);

  // A platform with no view of the machine reports 0, and `memSize()` is 0
  // rather than a wrong number.
  Bytecode zero = compileSource("let size = memSize();\n");
  MemoryPlatform blank;
  VM vm0(blank);
  registerBuiltins(vm0);
  vm0.run(zero);
  const Value& size = requireGlobal(vm0, "size");
  assert(size.isInt() && size.asInt() == 0);
}

void testDivisionByZero() {
  TEST_SCOPE();
  assert(runtimeError("let x = 1 / 0;\n") == "division by zero");
}

void testModuloByZero() {
  TEST_SCOPE();
  assert(runtimeError("let x = 1 % 0;\n") == "division by zero");
}

// The JIT stages a module-level global it reads and assumes the kind the
// chunk's writes prove. A later chunk can replace the value with another kind
// (the REPL path), so the VM re-checks the tag on every call: the compiled body
// must not read a string as an int. Without the check the body would add the
// string's payload as an integer instead of raising.
void testJitGlobalKindChangeFallsBack() {
  TEST_SCOPE();
  VM vm;
  vm.setJitEnabled(true);
  registerBuiltins(vm);
  runOrFail(vm, compileSource("var limit = 3;\n"
                              "fn run(): int {\n"
                              "  var i = 0;\n"
                              "  var s = 0;\n"
                              "  while (i < 3) { s = s + i; i = i + 1; }\n"
                              "  return s + limit;\n"
                              "}\n"
                              "let first = run();\n"));
  assert(requireGlobal(vm, "first").asInt() == 6);

  // The compiled body is still valid for another int: the staged value is the
  // one this call sees, not the one the body was compiled with.
  runOrFail(vm, compileSource("limit = 5;\nlet second = run();\n"));
  assert(requireGlobal(vm, "second").asInt() == 8);

  // Now the same name holds a string: the addition must raise the VM's
  // message instead of treating the payload as an integer.
  runOrFail(vm, compileSource("limit = \"nope\";\n"));
  bool raised = false;
  try {
    vm.run(compileSource("let third = run();\n"));
  } catch (const RuntimeError& error) {
    raised = error.message.find("unsupported operand types for '+'") != std::string::npos;
  }
  assert(raised);
}

void testUndefinedGlobal() {
  TEST_SCOPE();
  assert(runtimeError("let y = missing + 1;\n").find("undefined variable") !=
         std::string::npos);
}

// Runs `source` against a VM whose `std` global is the map
// `{math: {sqrt: 0, hidden: 0}}`, mimicking `import std.math;` (which binds the
// namespace `std.math`, not a bare `math`). Two more tables (`aaa`, `zzz`) share
// a `dup` member to exercise the deterministic tie-break. Returns the
// RuntimeError message.
std::string runtimeErrorWithNamespace(const std::string& source) {
  Bytecode bytecode = compileSource(source);
  VM vm;
  MapPtr math = makeMap();
  math->set("sqrt", Value(int64_t{0}));
  math->set("hidden", Value(int64_t{0}));
  MapPtr std = makeMap();
  std->set("math", Value(math));
  vm.defineGlobal("std", Value(std), false);
  MapPtr aaa = makeMap();
  aaa->set("dup", Value(int64_t{0}));
  vm.defineGlobal("aaa", Value(aaa), false);
  MapPtr zzz = makeMap();
  zzz->set("dup", Value(int64_t{0}));
  vm.defineGlobal("zzz", Value(zzz), false);
  try {
    vm.run(bytecode);
  } catch (const RuntimeError& error) {
    return error.message;
  } catch (const CompileError& error) {
    return error.message;
  }
  return "";
}

void testUndefinedGlobalSuggestsNamespace() {
  TEST_SCOPE();
  // A forgotten namespace root is the common mistake: the hint names the full
  // path so the fix is obvious.
  assert(runtimeErrorWithNamespace("let x = math.sqrt(4);\n") ==
         "undefined variable 'math' (did you mean 'std.math'?)");
  // The hint walks nested maps too, reporting the dotted path. `hidden` exists
  // only inside `std.math`, so it is not shadowed by a builtin of the same name.
  assert(runtimeErrorWithNamespace("let x = hidden;\n") ==
         "undefined variable 'hidden' (did you mean 'std.math.hidden'?)");
  // A name that is nowhere in the tables gets no misleading hint.
  assert(runtimeErrorWithNamespace("let x = nope;\n") == "undefined variable 'nope'");
  // Two tables holding the same member must not make the message depend on the
  // unordered_map's iteration order: the alphabetically first root wins.
  assert(runtimeErrorWithNamespace("let x = dup;\n") ==
         "undefined variable 'dup' (did you mean 'aaa.dup'?)");
}

void testNamespaceHintIsCachedAndInvalidated() {
  TEST_SCOPE();
  Bytecode hidden = compileSource("let x = hidden;\n");
  Bytecode alphaName = compileSource("let y = alpha;\n");
  VM vm;
  MapPtr math = makeMap();
  math->set("hidden", Value(int64_t{0}));
  math->set("alpha", Value(int64_t{0}));
  MapPtr std = makeMap();
  std->set("math", Value(math));
  vm.defineGlobal("std", Value(std), false);

  auto fails = [&](const Bytecode& chunk) {
    try {
      vm.run(chunk);
    } catch (const RuntimeError&) {
      return;
    }
    assert(false && "the undefined global must fail");
  };

  fails(hidden);
  assert(vm.hintWalkCount() == 1);
  // The same name with no globals write in between is served from the cache:
  // a typo repeated in a loop must not walk every namespace on each turn.
  fails(hidden);
  assert(vm.hintWalkCount() == 1);
  // The cache is per name, so a different typo still walks.
  fails(alphaName);
  assert(vm.hintWalkCount() == 2);
  fails(alphaName);
  assert(vm.hintWalkCount() == 2);
  // Any write to the globals table invalidates the cached answers, so a new
  // module or variable is seen by the next hint.
  vm.defineGlobal("extra", Value(makeMap()), false);
  fails(hidden);
  assert(vm.hintWalkCount() == 3);
  // A `SETGLOBAL` from the program invalidates it too, not just `defineGlobal`.
  vm.run(compileSource("var z = 1;\n"));
  fails(hidden);
  assert(vm.hintWalkCount() == 4);
  // The hint itself still names the path after the invalidation.
  bool threw = false;
  try {
    vm.run(hidden);
  } catch (const RuntimeError& error) {
    threw = true;
    assert(error.message == "undefined variable 'hidden' (did you mean 'std.math.hidden'?)");
  }
  assert(threw);
  // A map write is a globals-shape change too: a member added between two
  // failures must be suggested by the second one, through the index, the field
  // and the `map.set` builtin paths.
  auto hintAfterWrite = [&](const std::string& setup, const std::string& member) {
    vm.run(compileSource(setup));
    const std::size_t before = vm.hintWalkCount();
    bool failed = false;
    try {
      vm.run(compileSource("let z = " + member + ";\n"));
    } catch (const RuntimeError& error) {
      failed = true;
      assert(error.message ==
             "undefined variable '" + member + "' (did you mean 'std.math." + member + "'?)");
    }
    assert(failed);
    assert(vm.hintWalkCount() == before + 1);
  };
  hintAfterWrite("std.math[\"gamma\"] = 1;\n", "gamma");
  hintAfterWrite("std.math.delta = 2;\n", "delta");
  hintAfterWrite("std.math.set(\"epsilon\", 3);\n", "epsilon");
}

void testInvalidComparison() {
  TEST_SCOPE();
  assert(runtimeError("let x = 1 < \"a\";\n").find("cannot compare") != std::string::npos);
}

void testGlobalsPersistBetweenRuns() {
  TEST_SCOPE();
  VM vm;
  vm.run(compileSource("var x = 5;\n"));
  vm.run(compileSource("x = x + 1;\n"));

  const Value& x = requireGlobal(vm, "x");
  assert(x.isInt() && x.asInt() == 6);
}

// Runs a hand-built chunk (bypassing the compiler) and returns the message of
// the RuntimeError it raises, or "" when it completes.
std::string runHandBuiltForError(const Bytecode& proto) {
  VM vm;
  try {
    vm.run(proto);
  } catch (const RuntimeError& error) {
    return error.message;
  }
  return "";
}

// `LOADK R0, K0` then `SETGLOBAL R0, K1` with the given write mode.
Bytecode declareOrAssignGlobal(const Value& value, GlobalWrite mode) {
  Bytecode proto;
  proto.name = "<hand>";
  proto.numRegisters = 1;
  proto.constants = {value, Value(std::string("x"))};
  Instruction load;
  load.op = OpCode::LOADK;
  load.a = 0;
  load.b = 0;
  Instruction store;
  store.op = OpCode::SETGLOBAL;
  store.a = 0;
  store.b = 1;
  store.c = static_cast<int>(mode);
  Instruction halt;
  halt.op = OpCode::HALT;
  proto.code = {load, store, halt};
  return proto;
}

void testRuntimeEnforcesGlobalImmutability() {
  TEST_SCOPE();
  // A `let` is declared immutable; a later assignment mode must fail at run
  // time, even though the compiler never emitted this chunk.
  Bytecode proto = declareOrAssignGlobal(Value(int64_t{1}), GlobalWrite::DeclareImmutable);
  Instruction load;
  load.op = OpCode::LOADK;
  load.a = 0;
  load.b = 0;
  Instruction assign;
  assign.op = OpCode::SETGLOBAL;
  assign.a = 0;
  assign.b = 1;
  assign.c = static_cast<int>(GlobalWrite::Assign);
  Instruction halt;
  halt.op = OpCode::HALT;
  proto.code = {proto.code[0], proto.code[1], load, assign, halt};
  assert(runHandBuiltForError(proto) == "cannot assign to immutable variable 'x'");

  // A mutable declaration accepts the assignment.
  Bytecode mutableProto = declareOrAssignGlobal(Value(int64_t{1}), GlobalWrite::DeclareMutable);
  mutableProto.code = {mutableProto.code[0], mutableProto.code[1], load, assign, halt};
  assert(runHandBuiltForError(mutableProto).empty());

  // Re-declaring is a fresh binding (the REPL redefines): a second
  // `DeclareImmutable` is not an assignment and is allowed.
  Bytecode redeclare = declareOrAssignGlobal(Value(int64_t{1}), GlobalWrite::DeclareImmutable);
  Instruction secondDecl;
  secondDecl.op = OpCode::SETGLOBAL;
  secondDecl.a = 0;
  secondDecl.b = 1;
  secondDecl.c = static_cast<int>(GlobalWrite::DeclareImmutable);
  redeclare.code = {redeclare.code[0], redeclare.code[1], load, secondDecl, halt};
  assert(runHandBuiltForError(redeclare).empty());
}

void testDefineGlobalCarriesImmutability() {
  TEST_SCOPE();
  // A host binding declared immutable is protected from a later `Assign`.
  VM vm;
  vm.defineGlobal("x", Value(int64_t{7}), /*isImmutable=*/true);
  Bytecode proto;
  proto.name = "<hand>";
  proto.numRegisters = 1;
  proto.constants = {Value(int64_t{9}), Value(std::string("x"))};
  Instruction load;
  load.op = OpCode::LOADK;
  load.a = 0;
  load.b = 0;
  Instruction assign;
  assign.op = OpCode::SETGLOBAL;
  assign.a = 0;
  assign.b = 1;
  assign.c = static_cast<int>(GlobalWrite::Assign);
  Instruction halt;
  halt.op = OpCode::HALT;
  proto.code = {load, assign, halt};
  std::string message;
  try {
    vm.run(proto);
  } catch (const RuntimeError& error) {
    message = error.message;
  }
  assert(message == "cannot assign to immutable variable 'x'");
  // `clearGlobals` forgets the immutability too.
  vm.clearGlobals();
  assert(runHandBuiltForError(proto).empty());
}

void testRegisterCount() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("let x = 1 + 2 * 3;\n");
  VM vm;
  vm.run(bytecode);
  assert(vm.registerCount() == 3);
}

// `CALL` reads its arguments out of the caller's register window instead of
// copying them into a temporary vector (BACKLOG 1.5). The copy into the
// callee's window must leave the caller's registers intact -- a refcounted
// value is still usable after the call -- and a variadic call still packs its
// extras from the same window.
void testCallReadsArgumentsFromTheWindow() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(R"(
fn join3(a: string, b: string, c: string): string { return a + b + c; }
fn sum(first: int, rest: int...): int {
  var total = first;
  for x in rest {
    total += x;
  }
  return total;
}
let a = "x";
let b = "y";
let c = "z";
let joined = join3(a, b, c);
let after = a + b + c;
let total = sum(1, 2, 3, 4);
)");
  VM vm;
  vm.run(bytecode);
  const auto& globals = vm.globals();
  assert(globals.at("joined").toString() == "xyz");
  assert(globals.at("after").toString() == "xyz");
  assert(globals.at("total").asInt() == 10);
}

// A variadic proto with no declared parameter would underflow
// `numParams - 1`; the frame push must reject it instead.
void testVariadicWithoutParamsIsRejected() {
  TEST_SCOPE();
  auto proto = std::make_shared<Bytecode>();
  proto->name = "v";
  proto->numParams = 0;
  proto->variadic = true;
  proto->code = {Instruction{OpCode::HALT, 0, 0, 0, -1, 0, 0}};

  auto function = makeRef<Function>();
  function->name = "v";
  function->proto = proto;

  VM vm;
  std::string message;
  try {
    vm.call(Value(function), {}, 1, 1);
  } catch (const RuntimeError& error) {
    message = error.message;
  }
  assert(message == "v(): a variadic function needs at least one parameter");
}

// A closure can carry a null upvalue (a hand-built or malformed chunk);
// GETUPVAL/SETUPVAL must raise instead of dereferencing it.
void testNullUpvalueIsRejected() {
  TEST_SCOPE();
  auto proto = std::make_shared<Bytecode>();
  proto->name = "u";
  proto->numRegisters = 1;
  proto->code = {Instruction{OpCode::GETUPVAL, 0, 0, 0, -1, 0, 0},
                 Instruction{OpCode::HALT, 0, 0, 0, -1, 0, 0}};

  auto function = makeRef<Function>();
  function->name = "u";
  function->proto = proto;
  function->upvalues.push_back(CellPtr{});  // null cell

  VM vm;
  std::string message;
  try {
    vm.call(Value(function), {}, 1, 1);
  } catch (const RuntimeError& error) {
    message = error.message;
  }
  assert(message == "undefined upvalue: 0");
}

// SETUPVAL shares the GETUPVAL guard: writing through a null cell must raise
// the same "undefined upvalue" instead of dereferencing it.
void testNullUpvalueWriteIsRejected() {
  TEST_SCOPE();
  auto proto = std::make_shared<Bytecode>();
  proto->name = "u";
  proto->numRegisters = 1;
  proto->constants = {Value(int64_t{5})};
  proto->code = {Instruction{OpCode::LOADK, 0, 0, 0, -1, 0, 0},
                 Instruction{OpCode::SETUPVAL, 0, 0, 0, -1, 0, 0},
                 Instruction{OpCode::HALT, 0, 0, 0, -1, 0, 0}};

  auto function = makeRef<Function>();
  function->name = "u";
  function->proto = proto;
  function->upvalues.push_back(CellPtr{});  // null cell

  VM vm;
  std::string message;
  try {
    vm.call(Value(function), {}, 1, 1);
  } catch (const RuntimeError& error) {
    message = error.message;
  }
  assert(message == "undefined upvalue: 0");
}

// A `RETURN` in the root chunk has no caller: it must behave like `HALT`
// instead of leaving the frame stack inconsistent.
void testRootReturnBehavesLikeHalt() {
  TEST_SCOPE();
  Bytecode proto;
  proto.name = "<root-return>";
  proto.numRegisters = 1;
  proto.constants = {Value(int64_t{7})};
  proto.code = {Instruction{OpCode::LOADK, 0, 0, 0, -1, 0, 0},
                Instruction{OpCode::RETURN, 0, 0, 0, -1, 0, 0}};

  VM vm;
  Value result = vm.run(proto);
  assert(result.isInt() && result.asInt() == 7);
  assert(vm.depth == 0);
  assert(vm.stack.empty());
  // The VM is still usable: a second run starts from a clean state.
  assert(vm.run(proto).asInt() == 7);
}

// A `fail()` outside `call()` (here an undefined global) must leave the frame
// stack, the debug stack and `depth` clean for the next run.
void testFailOutsideCallLeavesVmClean() {
  TEST_SCOPE();
  VM vm;
  std::string message;
  try {
    vm.run(compileSource("print(nope);\n"));
  } catch (const RuntimeError& error) {
    message = error.message;
  }
  assert(message.find("undefined variable 'nope'") != std::string::npos);
  assert(vm.depth == 0);
  assert(vm.stack.empty());
  // A subsequent run succeeds: the dirty state did not leak.
  runOrFail(vm, compileSource("var ok = 1 + 1;\n"));
  assert(requireGlobal(vm, "ok").asInt() == 2);
}

// --------------------------------------------------------- PHASE 5: control

void testIfElseExecution() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var a = 0;\n"
      "if (true) { a = 1; } else { a = 2; }\n"
      "if (false) { a = 3; } else { a = 4; }\n"
      "if (false) { a = 5; }\n");
  VM vm;
  vm.run(bytecode);

  const Value& a = requireGlobal(vm, "a");
  assert(a.isInt() && a.asInt() == 4);
}

void testElseIfChain() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let x = 2;\n"
      "var out = \"\";\n"
      "if (x == 1) { out = \"one\"; }\n"
      "else if (x == 2) { out = \"two\"; }\n"
      "else { out = \"other\"; }\n");
  VM vm;
  vm.run(bytecode);

  const Value& out = requireGlobal(vm, "out");
  assert(out.isStr() && out.asStr() == "two");
}

void testIfBranchIsSkipped() {
  TEST_SCOPE();
  std::string output = runAndCapture(
      "if (false) { print(\"then\"); } else { print(\"else\"); }\n"
      "if (true) { print(\"yes\"); }\n");
  assert(output == "else\nyes\n");
}

void testTruthinessInConditions() {
  TEST_SCOPE();
  // Only nil and false are falsy; 0 and "" are truthy.
  std::string output = runAndCapture(
      "if (0) { print(\"zero\"); }\n"
      "if (\"\") { print(\"empty\"); }\n"
      "if (nil) { print(\"nil\"); }\n"
      "if (false) { print(\"false\"); }\n");
  assert(output == "zero\nempty\n");
}

void testWhileLoop() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var sum = 0;\n"
      "var i = 0;\n"
      "while (i < 5) { sum += i; i += 1; }\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "sum").asInt() == 10);
  assert(requireGlobal(vm, "i").asInt() == 5);
}

void testForLoop() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var sum = 0;\n"
      "for (var i = 1; i <= 4; i += 1) { sum += i; }\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "sum").asInt() == 10);

  // The `for` variable is local: it is not registered as a global.
  assert(vm.findGlobal("i") == nullptr);
}

void testForWithoutCondition() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var n = 0;\n"
      "for (;;) { n += 1; if (n >= 3) { break; } }\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "n").asInt() == 3);
}

void testBreakOutOfWhile() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var n = 0;\n"
      "while (true) { n += 1; if (n == 3) { break; } }\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "n").asInt() == 3);
}

void testContinueInWhile() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var sum = 0;\n"
      "var i = 0;\n"
      "while (i < 5) {\n"
      "  i += 1;\n"
      "  if (i % 2 == 0) { continue; }\n"
      "  sum += i;\n"
      "}\n");
  VM vm;
  vm.run(bytecode);

  // Sum of the odd numbers 1, 3, 5.
  assert(requireGlobal(vm, "sum").asInt() == 9);
  assert(requireGlobal(vm, "i").asInt() == 5);
}

void testContinueInForRunsStep() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var sum = 0;\n"
      "for (var i = 1; i <= 4; i += 1) {\n"
      "  if (i % 2 == 0) { continue; }\n"
      "  sum += i;\n"
      "}\n");
  VM vm;
  vm.run(bytecode);

  // If `continue` did not run the step, the loop would never end.
  assert(requireGlobal(vm, "sum").asInt() == 4);
}

void testNestedLoops() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "var total = 0;\n"
      "for (var i = 0; i < 3; i += 1) {\n"
      "  for (var j = 0; j < 3; j += 1) {\n"
      "    if (j == 1) { continue; }\n"
      "    if (i == 2) { break; }\n"
      "    total += 1;\n"
      "  }\n"
      "}\n");
  VM vm;
  vm.run(bytecode);

  // i = 0: j = 0 and j = 2 add up; i = 1: same; i = 2: break at j = 0.
  assert(requireGlobal(vm, "total").asInt() == 4);
}

void testBlockScopingAndShadowing() {
  TEST_SCOPE();
  std::string output = runAndCapture(
      "let x = 1;\n"
      "{\n"
      "  let x = 2;\n"
      "  print(x);\n"
      "}\n"
      "print(x);\n");
  assert(output == "2\n1\n");
}

void testBlockLocalIsNotGlobal() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("{ let inner = 42; print(inner); }\n");
  VM vm;
  CoutCapture capture;
  vm.run(bytecode);

  assert(capture.stream.str() == "42\n");
  assert(vm.findGlobal("inner") == nullptr);
}

void testLocalCompoundAssignment() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "{\n"
      "  var y = 10;\n"
      "  y += 5;\n"
      "  y *= 2;\n"
      "  print(y);\n"
      "}\n");
  VM vm;
  CoutCapture capture;
  vm.run(bytecode);

  assert(capture.stream.str() == "30\n");
  assert(vm.findGlobal("y") == nullptr);
}

void testLocalCount() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "{\n"
      "  let a = 1;\n"
      "  { let b = 2; print(b); }\n"
      "  print(a);\n"
      "}\n");
  VM vm;
  CoutCapture capture;
  vm.run(bytecode);

  assert(capture.stream.str() == "2\n1\n");
  // Slots are reused when each scope closes.
  assert(vm.localCount() == 2);
}

void testBitwiseExecution() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let a = 6 & 3;\n"
      "let b = 4 | 1;\n"
      "let c = 5 ^ 1;\n"
      "let d = 1 << 4;\n"
      "let e = 32 >> 2;\n"
      "let f = ~0;\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").asInt() == 2);
  assert(requireGlobal(vm, "b").asInt() == 5);
  assert(requireGlobal(vm, "c").asInt() == 4);
  assert(requireGlobal(vm, "d").asInt() == 16);
  assert(requireGlobal(vm, "e").asInt() == 8);
  assert(requireGlobal(vm, "f").asInt() == -1);
}

void testShiftErrors() {
  TEST_SCOPE();
  assert(runtimeError("let x = 1 << 64;\n") == "shift count must be between 0 and 63");
  assert(runtimeError("let x = 1 >> -1;\n") == "shift count must be between 0 and 63");
  assert(runtimeError("let x = 1.5 & 1;\n").find("unsupported operand types") !=
         std::string::npos);
  assert(runtimeError("let x = ~1.5;\n").find("unsupported unary operator") !=
         std::string::npos);
}

void testLogicalShortCircuit() {
  TEST_SCOPE();
  // The right-hand side must not be evaluated: 1 / 0 would throw a RuntimeError.
  Bytecode bytecode = compileSource(
      "let a = false && (1 / 0);\n"
      "let b = true || (1 / 0);\n"
      "let c = true ? 1 : (1 / 0);\n"
      "let d = false ? (1 / 0) : 2;\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").isBool() && !requireGlobal(vm, "a").asBool());
  assert(requireGlobal(vm, "b").isBool() && requireGlobal(vm, "b").asBool());
  assert(requireGlobal(vm, "c").asInt() == 1);
  assert(requireGlobal(vm, "d").asInt() == 2);
}

void testLogicalOperandValues() {
  TEST_SCOPE();
  // `&&` and `||` return an operand, not a forced boolean.
  Bytecode bytecode = compileSource(
      "let a = nil || 7;\n"
      "let b = false || \"x\";\n"
      "let c = 0 && 5;\n"   // 0 is truthy: the right operand is returned
      "let d = false && 9;\n"
      "let e = \"\" || \"fallback\";\n"  // "" is also truthy: the left operand is returned
      "let f = nil || \"fallback\";\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").asInt() == 7);
  assert(requireGlobal(vm, "b").isStr() && requireGlobal(vm, "b").asStr() == "x");
  assert(requireGlobal(vm, "c").asInt() == 5);
  assert(requireGlobal(vm, "d").isBool() && !requireGlobal(vm, "d").asBool());
  assert(requireGlobal(vm, "e").isStr() && requireGlobal(vm, "e").asStr().empty());
  assert(requireGlobal(vm, "f").isStr() && requireGlobal(vm, "f").asStr() == "fallback");
}

void testLogicalEvaluatesRightWhenNeeded() {
  TEST_SCOPE();
  assert(runtimeError("let x = true && (1 / 0);\n") == "division by zero");
  assert(runtimeError("let x = false || (1 / 0);\n") == "division by zero");
  assert(runtimeError("let x = true ? (1 / 0) : 2;\n") == "division by zero");
}

// ------------------------------------------------- PHASE 6: shared Runtime

void testVmCallsNatives() {
  TEST_SCOPE();
  VM vm;
  registerBuiltins(vm);

  const Value* toStr = vm.findGlobal("str");
  assert(toStr != nullptr && toStr->isFunc());
  Value result = vm.call(*toStr, {Value(42)}, 1, 1);
  assert(result.isStr() && result.asStr() == "42");

  // A failing native reports the caller's position, exactly like the
  // interpreter does, so both engines print the same diagnostic.
  const Value* assertEq = vm.findGlobal("assertEq");
  assert(assertEq != nullptr);
  bool threw = false;
  try {
    vm.call(*assertEq, {Value(1), Value(2)}, 7, 9);
  } catch (const RuntimeError& error) {
    threw = true;
    assert(error.message.find("assertion failed") != std::string::npos);
    assert(error.line == 7 && error.col == 9);
  }
  assert(threw);
}

void testArgsExcludeTheScriptName() {
  TEST_SCOPE();
  // `args()` is the arguments that follow the script name, never the script
  // name itself (Lua's `arg`, not C's `argv`). The engine only stores what the
  // CLI hands it, so set them the way `runSource` does and check the array.
  VM vm;
  registerBuiltins(vm);
  vm.scriptArgs = {"one", "two"};

  const Value* args = vm.findGlobal("args");
  assert(args != nullptr && args->isFunc());
  Value result = vm.call(*args, {}, 1, 1);
  assert(result.isArray());
  const auto& items = result.arrayPtr()->items;
  assert(items.size() == 2);
  assert(items[0].isStr() && items[0].asStr() == "one");
  assert(items[1].isStr() && items[1].asStr() == "two");

  // No script arguments is an empty array, not a missing value.
  vm.scriptArgs.clear();
  Value empty = vm.call(*args, {}, 1, 1);
  assert(empty.isArray() && empty.arrayPtr()->items.empty());
}

void testIterYieldsMapValue() {
  TEST_SCOPE();
  // `ITER` now writes the paired value straight into the loop variable's
  // register (operand `d`), so `for k, v in map` is one instruction per turn.
  Bytecode bytecode = compileSource(
      "let m = {a: 1, b: 2, c: 3};\n"
      "let seen = [];\n"
      "for k, v in m { seen.push(\"${k}=${v}\"); }\n");
  VM vm;
  runOrFail(vm, bytecode);
  const Value seen = requireGlobal(vm, "seen");
  assert(seen.isArray() && seen.arr().items.size() == 3);
  assert(seen.arr().items[0].asStr() == "a=1");
  assert(seen.arr().items[1].asStr() == "b=2");
  assert(seen.arr().items[2].asStr() == "c=3");

  // A key-only loop over a map still yields the keys (operand `d` is -1, so no
  // value slot is written).
  Bytecode keysOnly = compileSource(
      "let keys = [];\n"
      "for k in {x: 1, y: 2} { keys.push(k); }\n");
  VM vm2;
  runOrFail(vm2, keysOnly);
  const Value keys = requireGlobal(vm2, "keys");
  assert(keys.isArray() && keys.arr().items.size() == 2);
  assert(keys.arr().items[0].asStr() == "x");
  assert(keys.arr().items[1].asStr() == "y");
}

void testIterValueFormRejectsNonMap() {
  TEST_SCOPE();
  // The value form is only meaningful for a map; every other iterable is the
  // runtime error the retired `$mapValue` helper raised, now from `ITER`.
  assert(runtimeError("for k, v in [1, 2] { print(k, v); }")
             .find("key/value iteration ('for k, v in ...') requires a map, got 'array'") !=
         std::string::npos);
  assert(runtimeError("for k, v in \"ab\" { print(k, v); }")
             .find("requires a map, got 'string'") != std::string::npos);
  assert(runtimeError("for k, v in 1..3 { print(k, v); }")
             .find("requires a map, got 'range'") != std::string::npos);
}

void testPcallCatchesHostExceptions() {
  TEST_SCOPE();
  // A native can fail with a host exception (std::bad_alloc from an oversized
  // `buffer`, std::length_error from an oversized `repeat`), which is not a
  // RuntimeError. `pcall` must still turn it into an error value instead of
  // letting it escape and abort the process.
  VM vm;
  registerBuiltins(vm);
  vm.defineGlobal("boom", makeNative("boom", [](Runtime&, std::vector<Value>&) -> Value {
    throw std::length_error("host failure");
  }));

  const Value* pcall = vm.findGlobal("pcall");
  assert(pcall != nullptr && pcall->isFunc());
  const Value* boom = vm.findGlobal("boom");
  assert(boom != nullptr);

  Value result = vm.call(*pcall, {*boom}, 1, 1);
  assert(result.isMap());
  Map& map = result.map();
  assert(map.get("ok") != nullptr && map.get("ok")->isBool() && !map.get("ok")->asBool());
  const Value* error = map.get("error");
  assert(error != nullptr && error->isError());
  assert(error->err().message.find("host failure") != std::string::npos);
}

void testVmCallsBoundMethods() {
  TEST_SCOPE();
  VM vm;
  registerBuiltins(vm);

  ArrayPtr array = makeArray({Value(1)});
  Value push = ops::memberGet(vm, Value(array), "push", 1, 1);
  assert(push.isFunc());
  vm.call(push, {Value(2)}, 1, 1);

  assert(array->items.size() == 2);
  assert(array->items[1].isInt() && array->items[1].asInt() == 2);
}

void testArrayCallbackReentersTheVm() {
  TEST_SCOPE();
  // The callback passed to `map` is a VM closure, so the builtin must re-enter
  // the VM while its own frame is still live. The result comes back to the
  // builtin, which returns the mapped array.
  VM vm;
  registerBuiltins(vm);
  runOrFail(vm, compileSource("fn twice(x) { return x * 2; }"));
  const Value& twice = requireGlobal(vm, "twice");

  ArrayPtr array = makeArray({Value(1), Value(2), Value(3)});
  Value map = ops::memberGet(vm, Value(array), "map", 1, 1);
  assert(map.isFunc());
  Value result = vm.call(map, {twice}, 1, 1);
  assert(result.isArray());
  const auto& items = result.arr().items;
  assert(items.size() == 3);
  assert(items[0].asInt() == 2 && items[1].asInt() == 4 && items[2].asInt() == 6);

  // An error raised inside the callback unwinds out of the builtin and reaches
  // the caller as an ordinary runtime error.
  VM inner;
  registerBuiltins(inner);
  runOrFail(inner, compileSource("fn boom(x) { panic(\"boom\"); }"));
  const Value& boom = requireGlobal(inner, "boom");
  ArrayPtr source = makeArray({Value(1)});
  Value innerMap = ops::memberGet(inner, Value(source), "map", 1, 1);
  bool threw = false;
  try {
    inner.call(innerMap, {boom}, 1, 1);
  } catch (const RuntimeError& error) {
    threw = true;
    assert(error.message == "boom");
  }
  assert(threw);
}

void testNativeCallReusesOneBufferPerDepth() {
  TEST_SCOPE();
  // `CALL` fills one argument vector per native depth instead of building a new
  // one per call, so the buffer must hold exactly the arguments of the call in
  // progress: a three-argument call followed by a one-argument call must not
  // leave the old tail where `len` can see it.
  VM vm;
  registerBuiltins(vm);
  runOrFail(vm, compileSource("let xs = [];\n"
                              "xs.push(1, 2, 3);\n"
                              "let n = len(\"abc\");\n"
                              "let total = xs[0] + xs[1] + xs[2];\n"));
  assert(requireGlobal(vm, "n").asInt() == 3);
  assert(requireGlobal(vm, "total").asInt() == 6);

  // `map` inside `map` keeps two native depths live at once: the inner call
  // must fill a different vector than the outer one it is running under.
  VM nested;
  registerBuiltins(nested);
  runOrFail(nested, compileSource("let rows = [[1, 2], [3]];\n"
                                  "let doubled = rows.map(row => row.map(x => x * 2));\n"
                                  "let sum = doubled[0][0] + doubled[0][1] + doubled[1][0];\n"));
  assert(requireGlobal(nested, "sum").asInt() == 12);
}

void testScratchCellsAreReleasedAfterNestedCall() {
  TEST_SCOPE();
  // `VM::call` hands the callee's result back through a per-depth scratch
  // cell. Once the caller has read it, the cell must not keep the value alive
  // until the next `run()`, and the vector must not retain the slots of calls
  // that already returned: a long-running program with re-entrant builtins
  // would otherwise hold one result per depth forever.
  VM vm;
  registerBuiltins(vm);
  runOrFail(vm, compileSource("let big = () => {\n"
                              "  let out = [];\n"
                              "  for (var i = 0; i < 64; i++) out.push(i);\n"
                              "  return out;\n"
                              "};\n"
                              "let viaMap = () => [1, 2, 3].map((x) => [x]);\n"
                              "let boom = () => { panic(\"boom\"); };\n"));

  Value big = requireGlobal(vm, "big");
  Value result = vm.call(big, {}, 0, 0);
  assert(result.isArray() && result.arr().items.size() == 64);
  assert(vm.scratchCellCount() == 1);
  assert(vm.scratchCellValue(0).isNil());

  // `map` re-enters `call` for the callback: the deeper slot is dropped when
  // the callback returns, so repeating the call keeps the vector at one slot.
  Value viaMap = requireGlobal(vm, "viaMap");
  for (int i = 0; i < 50; ++i) {
    Value mapped = vm.call(viaMap, {}, 0, 0);
    assert(mapped.isArray() && mapped.arr().items.size() == 3);
    assert(vm.scratchCellCount() == 1);
    assert(vm.scratchCellValue(0).isNil());
  }

  // The unwind path releases it too: a callee that raises must not leave its
  // cell holding a partial result.
  Value boom = requireGlobal(vm, "boom");
  bool threw = false;
  try {
    vm.call(boom, {}, 0, 0);
  } catch (const RuntimeError&) {
    threw = true;
  }
  assert(threw);
  assert(vm.scratchCellCount() == 1);
  assert(vm.scratchCellValue(0).isNil());
}

void testRuntimeErrorCarriesSourcePosition() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("let a = 1;\nlet b = 1 / 0;\n");
  VM vm;
  bool threw = false;
  try {
    vm.run(bytecode);
  } catch (const RuntimeError& error) {
    threw = true;
    assert(error.message == "division by zero");
    // The instruction points at the operator, not at the start of the line.
    assert(error.line == 2);
    assert(error.col == 11);
  }
  assert(threw);
}

// ------------------------------------------------- PHASE 6a: functions
// Note: slice 6a supports top-level `fn` declarations with parameters,
// `return`, recursion and general calls. Lambdas, upvalues, collections and
// for-in arrive in 6b-6d.

void testFunctionCallAndReturn() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn add(a, b) { return a + b; }\n"
      "let sum = add(2, 3);\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "sum").isInt() && requireGlobal(vm, "sum").asInt() == 5);

  const Value& add = requireGlobal(vm, "add");
  assert(add.isFunc() && add.func().isVm());
  assert(add.func().name == "add");
}

void testFunctionWithoutReturnYieldsNil() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn noop() {}\n"
      "let r = noop();\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "r").isNil());
}

void testEarlyReturn() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn sign(n) {\n"
      "  if (n < 0) { return -1; }\n"
      "  if (n == 0) { return 0; }\n"
      "  return 1;\n"
      "}\n"
      "let a = sign(-5);\n"
      "let b = sign(0);\n"
      "let c = sign(7);\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").asInt() == -1);
  assert(requireGlobal(vm, "b").asInt() == 0);
  assert(requireGlobal(vm, "c").asInt() == 1);
}

void testRecursion() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn fact(n) {\n"
      "  if (n <= 1) { return 1; }\n"
      "  return n * fact(n - 1);\n"
      "}\n"
      "fn fib(n) {\n"
      "  if (n < 2) { return n; }\n"
      "  return fib(n - 1) + fib(n - 2);\n"
      "}\n"
      "let a = fact(0);\n"
      "let b = fact(5);\n"
      "let c = fact(10);\n"
      "let d = fib(10);\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").asInt() == 1);
  assert(requireGlobal(vm, "b").asInt() == 120);
  assert(requireGlobal(vm, "c").asInt() == 3628800);
  assert(requireGlobal(vm, "d").asInt() == 55);
}

void testMutualRecursion() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn isEven(n) { if (n == 0) { return true; } return isOdd(n - 1); }\n"
      "fn isOdd(n) { if (n == 0) { return false; } return isEven(n - 1); }\n"
      "let a = isEven(10);\n"
      "let b = isOdd(7);\n"
      "let c = isEven(7);\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").isBool() && requireGlobal(vm, "a").asBool());
  assert(requireGlobal(vm, "b").isBool() && requireGlobal(vm, "b").asBool());
  assert(requireGlobal(vm, "c").isBool() && !requireGlobal(vm, "c").asBool());
}

void testFunctionParametersAreLocals() {
  TEST_SCOPE();
  // A parameter shadows a global of the same name, and can be called.
  Bytecode bytecode = compileSource(
      "let x = 100;\n"
      "fn double(x) { return x * 2; }\n"
      "fn apply(f, a) { return f(a); }\n"
      "let a = double(21);\n"
      "let b = apply(double, 21);\n"
      "let c = x;\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").asInt() == 42);
  assert(requireGlobal(vm, "b").asInt() == 42);
  // The global was not mutated by the parameter with the same name.
  assert(requireGlobal(vm, "c").asInt() == 100);
}

void testFunctionLocalsAndLoops() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn sum(n) {\n"
      "  var total = 0;\n"
      "  for (var i = 1; i <= n; i += 1) { total += i; }\n"
      "  return total;\n"
      "}\n"
      "let a = sum(5);\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "a").asInt() == 15);
  // `total` and `i` lived in the call frame, never in the global table.
  assert(vm.findGlobal("total") == nullptr);
  assert(vm.findGlobal("i") == nullptr);
}

void testFunctionValueInVariable() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn double(x) { return x * 2; }\n"
      "let d = double;\n"
      "let r = d(21);\n");
  VM vm;
  vm.run(bytecode);

  assert(requireGlobal(vm, "r").asInt() == 42);
}

void testPrintInsideFunction() {
  TEST_SCOPE();
  std::string output = runAndCapture(
      "fn show(x) { print(x); }\n"
      "show(5);\n");
  assert(output == "5\n");
}

void testFunctionSurvivesRunBoundary() {
  TEST_SCOPE();
  // The closure owns its proto, so a global function stays callable after the
  // Bytecode that produced it has been destroyed.
  VM vm;
  vm.run(compileSource("fn inc(x) { return x + 1; }\n"));
  vm.run(compileSource("let y = inc(41);\n"));
  assert(requireGlobal(vm, "y").asInt() == 42);
}

void testVmCallIntoBytecodeFunction() {
  TEST_SCOPE();
  VM vm;
  vm.run(compileSource("fn add(a, b) { return a + b; }\n"));

  const Value* add = vm.findGlobal("add");
  assert(add != nullptr && add->isFunc());
  Value result = vm.call(*add, {Value(20), Value(22)}, 1, 1);
  assert(result.isInt() && result.asInt() == 42);
}

void testFunctionArityErrors() {
  TEST_SCOPE();
  // A direct call is rejected by the compiler, so the run-time guard is
  // exercised through an indirect one: the callee is a value of unknown type
  // (`g`), which is exactly the case the VM still has to catch.
  assert(runtimeError("fn f(a) { return a; }\nlet g = f;\ng();\n") ==
         "f() expects 1 argument, got 0");
  assert(runtimeError("fn f(a) { return a; }\nlet g = f;\ng(1, 2);\n") ==
         "f() expects 1 argument, got 2");
  assert(runtimeError("fn f() { return nil; }\nlet g = f;\ng(1);\n") ==
         "f() expects 0 arguments, got 1");
}

void testFunctionDepthLimit() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn loop(n) { return loop(n + 1); }\n"
      "let x = loop(0);\n");
  VM vm;
  vm.maxDepth = 20;
  bool threw = false;
  try {
    vm.run(bytecode);
  } catch (const RuntimeError& error) {
    threw = true;
    assert(error.message.find("maximum call depth exceeded") != std::string::npos);
  }
  assert(threw);
}

void testFunctionStackTrace() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "fn inner() { return 1 / 0; }\n"
      "fn outer() { return inner(); }\n"
      "let x = outer();\n");
  VM vm;
  bool threw = false;
  try {
    vm.run(bytecode);
  } catch (const RuntimeError& error) {
    threw = true;
    assert(error.message == "division by zero");
    bool sawOuter = false;
    bool sawInner = false;
    for (const Frame& frame : error.stack) {
      if (frame.function == "outer") sawOuter = true;
      if (frame.function == "inner") sawInner = true;
    }
    assert(sawOuter && sawInner);
  }
  assert(threw);
}

void testMultiArgumentPrintThroughNative() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource("print(1, 2, 3);\n");
  VM vm;
  registerBuiltins(vm);
  CoutCapture capture;
  vm.run(bytecode);

  assert(capture.stream.str() == "1 2 3\n");
}

// ------------------------------------------- PHASE 6b: lambdas, upvalues, closures

void testLambdaCompilesToClosureAndGetUpval() {
  TEST_SCOPE();
  // A lambda that captures an enclosing local reads it through GETUPVAL;
  // the closure value survives in a global slot.
  Bytecode bytecode = compileSource(
      "fn makeAdder(n) { return x => x + n; }\n"
      "let add5 = makeAdder(5);\n"
      "let r = add5(40);\n");
  VM vm;
  runOrFail(vm, bytecode);

  assert(requireGlobal(vm, "r").asInt() == 45);
  const Value& adder = requireGlobal(vm, "add5");
  assert(adder.isFunc() && adder.func().isVm());
  assert(!adder.func().upvalues.empty());  // `n` captured as one cell
}

void testClosureCapturesParameterAndLocalTogether() {
  // A parameter and a local of the same enclosing function are captured from
  // different slots; both must read their own value, not nil.
  Bytecode bytecode = compileSource(
      "fn f(a) { let y = 2; return () => a + y; }\n"
      "let r = f(40)();\n");
  VM vm;
  runOrFail(vm, bytecode);
  assert(requireGlobal(vm, "r").asInt() == 42);
}

void testNestedClosuresShareTheOuterParameter() {
  // Three levels: the innermost lambda reaches `x` and `y` through the
  // upvalues of the lambdas around it.
  Bytecode bytecode = compileSource(
      "fn outer(x) { return y => z => x + y + z; }\n"
      "let r = outer(1)(2)(3);\n");
  VM vm;
  runOrFail(vm, bytecode);
  assert(requireGlobal(vm, "r").asInt() == 6);
}

void testClosureOverTheParameterSeesLaterWrites() {
  // The closure captures the variable, not its value at creation time.
  Bytecode bytecode = compileSource(
      "fn f(v) { let read = () => v; v = 9; return read(); }\n"
      "let r = f(1);\n");
  VM vm;
  runOrFail(vm, bytecode);
  assert(requireGlobal(vm, "r").asInt() == 9);
}

void testCounterClosuresShareMutableCell() {
  TEST_SCOPE();
  // Two closures created by the same call share the counter's cells: writes
  // from one (SETUPVAL) are visible through the other (GETUPVAL), and two
  // separate calls own independent state. Collections arrive in 6c, so the
  // pair is passed back through an out-parameter style call instead.
  Bytecode bytecode = compileSource(
      "fn makeCounter(start, setBump, setPeek) {\n"
      "  var count = start;\n"
      "  setBump(() => { count += 1; return count; });\n"
      "  setPeek(() => count);\n"
      "}\n"
      "var bump1 = nil;\n"
      "var peek1 = nil;\n"
      "var bump2 = nil;\n"
      "makeCounter(0, f => { bump1 = f; }, f => { peek1 = f; });\n"
      "makeCounter(100, f => { bump2 = f; }, f => {});\n"
      "let a = bump1();\n"
      "let b = bump1();\n"
      "let p = peek1();\n"
      "let d = bump2();\n");
  VM vm;
  runOrFail(vm, bytecode);

  assert(requireGlobal(vm, "a").asInt() == 1);
  assert(requireGlobal(vm, "b").asInt() == 2);
  // `peek` sees the write `bump` made through SETUPVAL: shared cell.
  assert(requireGlobal(vm, "p").asInt() == 2);
  // The second counter has its own cell chain.
  assert(requireGlobal(vm, "d").asInt() == 101);
}

void testCapturedLocalsSurviveFrameExit() {
  TEST_SCOPE();
  // After the defining frame returns, its captured cells stay alive through the
  // closure that captured them and keep their values.
  Bytecode bytecode = compileSource(
      "fn scopeTest() {\n"
      "  let y = 5;\n"
      "  if (true) {\n"
      "    let z = 1;\n"
      "    return () => y + z;\n"
      "  }\n"
      "}\n"
      "let f = scopeTest();\n"
      "let r = f();\n");
  VM vm;
  runOrFail(vm, bytecode);

  assert(requireGlobal(vm, "r").asInt() == 6);
}

void testCapturedCellsAreNotRetainedByTheVM() {
  TEST_SCOPE();
  VM vm;                          // build the VM first
  gcCollect();                    // then collect (builtins are already registered)
  const std::size_t before = gcTrackedCount();
  Bytecode bytecode = compileSource(
      "fn make(i) {\n"
      "  let inner = () => i;\n"
      "  let outer = () => inner();\n"
      "  return outer();\n"
      "}\n"
      "var total = 0;\n"
      "var n = 0;\n"
      "while (n < 1000) { total += make(n); n += 1; }\n");
  runOrFail(vm, bytecode);

  assert(requireGlobal(vm, "total").asInt() == 499500);
  gcCollect();
  assert(gcTrackedCount() <= before + 2);
}

void testClosureCyclesAreCollected() {
  TEST_SCOPE();
  VM vm;                                          // VM first
  gcCollect();                                    // then collect
  const std::size_t before = gcTrackedCount();    // `before` includes the builtins
  Bytecode bytecode = compileSource(
      "fn make(i) {\n"
      "  var a = () => b();\n"
      "  var b = () => a();\n"
      "  return i;\n"
      "}\n"
      "var total = 0;\n"
      "var n = 0;\n"
      "while (n < 40000) { total += make(n); n += 1; }\n");
  runOrFail(vm, bytecode);

  assert(requireGlobal(vm, "total").asInt() == 799980000);
  assert(gcTrackedCount() < before + 20000);
  gcCollect();
  assert(gcTrackedCount() <= before + 2);
}

void testTableCyclesAreCollectedWithoutClosures() {
  TEST_SCOPE();
  // A table that contains itself is a cycle reference counting cannot free. No
  // closure is created here, so nothing but the tables themselves may trigger
  // the collector.
  VM vm;
  gcCollect();
  const std::size_t before = gcTrackedCount();
  Bytecode bytecode = compileSource(R"OSKEL(
fn make(i) {
  let m = {};
  m.me = m;
  let a = [0];
  a[0] = a;
  return i;
}
var total = 0;
var k = 0;
while (k < 30000) { total += make(k); k += 1; }
)OSKEL");
  runOrFail(vm, bytecode);

  assert(requireGlobal(vm, "total").asInt() == 449985000);
  // 60000 cyclic tables were created; the collector must have run meanwhile.
  assert(gcTrackedCount() < before + 20000);
  gcCollect();
  assert(gcTrackedCount() <= before + 2);
}

void testClosureStoredInTheTableItCapturesIsCollected() {
  TEST_SCOPE();
  // map -> closure -> captured cell -> map, and the same through an array. The
  // collector has to follow a function's captured cells to see these cycles.
  VM vm;
  gcCollect();
  const std::size_t before = gcTrackedCount();
  Bytecode bytecode = compileSource(R"OSKEL(
fn make(i) {
  let m = {};
  m.cb = () => m;
  let xs = [0];
  xs[0] = () => xs;
  return i;
}
var total = 0;
var k = 0;
while (k < 10000) { total += make(k); k += 1; }
)OSKEL");
  runOrFail(vm, bytecode);

  assert(requireGlobal(vm, "total").asInt() == 49995000);
  // 60000 objects were left in cycles (table, closure and cell, twice).
  assert(gcTrackedCount() < before + 20000);
  gcCollect();
  assert(gcTrackedCount() <= before + 2);
}

void testNestedClosureThroughTwoLevels() {
  TEST_SCOPE();
  // An inner lambda resolves an outer-local via the parent's upvalue list
  // (UpvalDesc with inParentLocal = false), not via the frame's locals.
  Bytecode bc = compileSource(
      "let outer = a => (b => () => a + b);\n"
      "let g = outer(10)(3);\n"
      "let r = g();\n");
  VM vm;
  runOrFail(vm, bc);

  assert(requireGlobal(vm, "r").asInt() == 13);
}

void testUpvalueIndexOutOfRangeFailsCleanly() {
  TEST_SCOPE();
  // Hand-built chunk: GETUPVAL with no upvalues bound must raise a runtime
  // error instead of touching memory out of bounds.
  Bytecode chunk;
  chunk.numRegisters = 2;
  chunk.code.push_back(Instruction{OpCode::GETUPVAL, 0, 0, 0, 0, 1, 1});
  chunk.code.push_back(Instruction{OpCode::HALT, 0, 0, 0, 0, 1, 1});
  VM vm;
  bool threw = false;
  try {
    vm.run(chunk);
  } catch (const RuntimeError& error) {
    threw = true;
    assert(error.message.find("upvalue index out of range") != std::string::npos);
  }
  assert(threw);
}

void testClosureWriteBackIntoEnclosingLocal() {
  TEST_SCOPE();
  // The enclosing function keeps running after creating the closure and
  // observes writes made through the shared cell while it is still open.
  Bytecode bytecode = compileSource(
      "fn writer() {\n"
      "  var v = 1;\n"
      "  let set = x => { v = x; };\n"
      "  set(42);\n"
      "  return v;\n"
      "}\n"
      "let r = writer();\n");
  VM vm;
  runOrFail(vm, bytecode);

  assert(requireGlobal(vm, "r").asInt() == 42);
}

void testVmRejectsAstFunctions() {
  TEST_SCOPE();
  // A function with neither a native body nor a proto cannot be executed by
  // the VM; it must refuse instead of silently running the AST.
  VM vm;
  auto function = makeRef<Function>();
  function->name = "user";
  bool threw = false;
  try {
    vm.call(Value(function), {}, 3, 4);
  } catch (const RuntimeError& error) {
    threw = true;
    assert(error.message.find("cannot call") != std::string::npos);
    assert(error.line == 3 && error.col == 4);
  }
  assert(threw);
}

void testErrorValues() {
  // An error is a distinct runtime type, not a map. The reference counting of
  // the underlying ErrorObj must behave like a string: copying a Value bumps
  // the count, moving transfers it, and the last handle frees it.
  Value e = makeError("boom", 42);
  assert(e.isError());
  assert(e.type() == VType::Error);
  assert(e.typeName() == std::string("error"));
  assert(e.err().message == "boom");
  assert(e.err().code == 42);

  // `errorPtr()` returns a handle by value, so hold the raw pointer to observe
  // the count without the temporary handle skewing it.
  ErrorObj* object = e.errorPtr().get();
  assert(object->refs == 1);

  // Copy bumps the count.
  Value copy = e;
  assert(object->refs == 2);
  assert(copy.isError() && copy.err().message == "boom");
  assert(copy.equals(e));

  // Move transfers the reference without touching the count.
  Value moved = std::move(copy);
  assert(moved.isError());
  assert(object->refs == 2);
  // The moved-from value is left nil, as for every other reference type.
  assert(copy.isNil());

  // Equality is by value (message and code).
  assert(makeError("x", 1).equals(makeError("x", 1)));
  assert(!makeError("x", 1).equals(makeError("x", 2)));
  assert(!makeError("x", 0).equals(Value("x")));

  // Dropping every handle frees the object.
  moved = Value();
  e = Value();
}

void testErrorValuesAreNotConfusedWithMaps() {
  // The whole point of a dedicated type: `isError` is exact, so a user map that
  // happens to have an `ok` field can never be mistaken for an error.
  assert(!Value("error").isError());
  assert(!Value().isError());
  assert(!Value(int64_t{0}).isError());
  MapPtr lookalike = makeMap();
  lookalike->set("ok", Value(false));
  lookalike->set("error", Value("boom"));
  assert(!Value(lookalike).isError());
}

// ------------------------------------------------------------- FFI pointers

void testFfiCStringRoundTrip() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let s = cstring(\"hello\");\n"
      "let t = cstr(s);\n"
      "let n = byteLen(s);\n"
      "let kind = type(s);\n");
  VM vm;
  registerBuiltins(vm);
  runOrFail(vm, bytecode);
  assert(requireGlobal(vm, "t").asStr() == "hello");
  assert(requireGlobal(vm, "n").asInt() == 5);
  assert(std::string(requireGlobal(vm, "kind").asStr()) == "cstring");
  assert(requireGlobal(vm, "s").isPtr());
}

void testFfiBufferLoadStore() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let b = buffer(4);\n"
      "storeByte(b, 1, 65);\n"
      "let v = loadByte(b, 1);\n"
      "let n = byteLen(b);\n");
  VM vm;
  registerBuiltins(vm);
  runOrFail(vm, bytecode);
  assert(requireGlobal(vm, "v").asInt() == 65);
  assert(requireGlobal(vm, "n").asInt() == 4);
}

void testFfiVoidTokenRoundTrip() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "let p = intToPtr(4096);\n"
      "let token = ptrToInt(p);\n"
      "let same = (p == p);\n"
      "let distinct = (p == intToPtr(4096));\n");
  VM vm;
  registerBuiltins(vm);
  runOrFail(vm, bytecode);
  assert(requireGlobal(vm, "token").asInt() == 4096);
  assert(requireGlobal(vm, "same").asBool());
  // A distinct handle with the same token is not the same pointer.
  assert(!requireGlobal(vm, "distinct").asBool());
}

// C-linkage host functions the `extern "C"` tests resolve by name.
extern "C" int oskelTestAdd(int a, int b) { return a + b; }
extern "C" double oskelTestScale(double x) { return x * 2.0; }
extern "C" const char* oskelTestGreeting() { return "hi"; }
// Writes through the pointer C receives. The engine must pass a copy, so the
// Oskel string the argument came from is unchanged; the AOT backend does the
// same by materialising the string in the arena.
extern "C" char* oskelTestMutateCString(char* s) {
  if (s != nullptr) s[0] = 'X';
  return s;
}
extern "C" int oskelTestBump(int* p) {
  if (!p) return -1;
  int previous = *p;
  *p = previous + 1;
  return previous;
}
// Returns a `const char *` with no NUL terminator, the contract the marshalling
// must not trust: the read has to stop at its own bound instead of walking past
// the buffer. The array is one byte longer than the cap so the capped scan stays
// in bounds while it proves the guard fires.
extern "C" const char* oskelTestUnterminated() {
  static char unterminated[(1u << 24) + 1];
  std::memset(unterminated, 'a', sizeof(unterminated));
  return unterminated;
}

// Struct-by-value host functions (PHASE 6.6). Each returns or takes a small
// struct so the marshalling is exercised across the six System V register
// shapes: I, S, II, SS, IS and SI.
extern "C" struct OskelPairInt { int a; int b; };
extern "C" struct OskelPairDouble { double a; double b; };
extern "C" struct OskelMixed { int a; double b; };
extern "C" struct OskelMixedRev { double a; int b; };
extern "C" struct OskelOneDouble { double a; };

extern "C" OskelPairInt oskelTestMakePair(int a, int b) { return OskelPairInt{a, b}; }
extern "C" OskelPairDouble oskelTestMakePairDouble(double a, double b) {
  return OskelPairDouble{a, b};
}
extern "C" OskelMixed oskelTestMakeMixed(int a, double b) { return OskelMixed{a, b}; }
extern "C" OskelMixedRev oskelTestMakeMixedRev(double a, int b) { return OskelMixedRev{a, b}; }
extern "C" OskelOneDouble oskelTestMakeOneDouble(double a) { return OskelOneDouble{a}; }
// Takes a struct by value and returns an integer derived from it, so a struct
// *argument* is proven to arrive with the right bytes in the right registers.
extern "C" int oskelTestSumPair(OskelPairInt p) { return p.a + p.b; }
extern "C" double oskelTestScalePair(OskelPairDouble p) { return p.a * 100.0 + p.b; }
extern "C" double oskelTestMixMagnitude(OskelMixed m) { return m.a + m.b; }

// A struct smaller than one eightbyte: `{char; char}` is 2 bytes, so the whole
// struct travels in a single INTEGER register with the upper bytes unspecified.
// Reading the return must touch only the two declared bytes.
extern "C" struct OskelTwoBytes { char a; char b; };
extern "C" OskelTwoBytes oskelTestMakeTwoBytes(char a, char b) { return OskelTwoBytes{a, b}; }

// Structs larger than 16 bytes, class MEMORY (PHASE 6.6): passed on the stack
// and returned through a hidden `sret` pointer. `{int; double; int; int64}` is
// 32 bytes after alignment, so it exercises both directions of the stub path.
extern "C" struct OskelBig { int a; double b; int c; long long d; };
extern "C" OskelBig oskelTestMakeBig(int a, double b, int c, long long d) {
  return OskelBig{a, b, c, d};
}
extern "C" long long oskelTestSumBig(OskelBig x) {
  return static_cast<long long>(x.a) + static_cast<long long>(x.b) + x.c + x.d;
}
// A MEMORY struct argument beside a scalar on each side, so the stack slot is
// placed correctly among the register arguments.
extern "C" long long oskelTestMixBig(int lead, OskelBig x, double tail) {
  return lead + static_cast<long long>(x.a) + x.c + x.d + static_cast<long long>(tail);
}
// Two MEMORY structs at once, so the stack layout of both is exercised.
extern "C" long long oskelTestSumTwoBig(OskelBig x, OskelBig y) {
  return x.a + x.c + x.d + y.a + y.c + y.d;
}

// C functions that call a Oskel callback, one per ABI shape: a GPR argument and
// return, an SSE argument and return, and a `void` callback.
extern "C" int oskelTestApply(int (*f)(int), int x) { return f(x); }
extern "C" double oskelTestApplyDouble(double (*f)(double), double x) { return f(x); }
extern "C" int oskelTestApplyTwice(int (*f)(int), int x) { return f(x) + f(x); }
extern "C" int oskelTestApplyVoid(void (*f)(int), int x) {
  f(x);
  return x;
}

// A C variadic host function (PHASE 6.6): sums its trailing integer arguments
// and appends the format-like prefix, so a test proves both the named prefix and
// the promoted tail reach C. `oskelTestVCount` counts them; `oskelTestVDouble`
// sums one trailing `double` after the fixed `int`, exercising the `float`-to-
// `double` promotion.
extern "C" int oskelTestVCount(const char* tag, ...) {
  (void)tag;
  return 3;
}
extern "C" int oskelTestVSumInts(int seed, ...) {
  va_list ap;
  va_start(ap, seed);
  int total = seed;
  for (int i = 0; i < 3; ++i) total += va_arg(ap, int);
  va_end(ap);
  return total;
}
extern "C" double oskelTestVSumDouble(double seed, ...) {
  va_list ap;
  va_start(ap, seed);
  double total = seed;
  total += va_arg(ap, double);
  total += va_arg(ap, double);
  va_end(ap);
  return total;
}
// A callback whose declared return is a single byte: the error path must zero
// exactly that width, not eight bytes (which would overrun the return slot).
extern "C" int oskelTestApplyNarrow(signed char (*f)(int), int x) {
  return static_cast<int>(f(x));
}
// A callback that *returns* a struct (PHASE 6.6): C calls it and receives the
// struct by value. Two shapes are covered, an INTEGER eightbyte (`PairInt`) and
// a mixed IS pair (`Mixed`), so both return-class layouts are exercised.
extern "C" OskelPairInt oskelTestApplyStruct(OskelPairInt (*f)(int), int x) { return f(x); }
extern "C" OskelMixed oskelTestApplyMixedStruct(OskelMixed (*f)(int), int x) { return f(x); }

// A host that resolves the symbols above. Everything else behaves like the
// dev platform (writes go to captured strings, so a test can read them).
struct SymbolPlatform final : Platform {
  std::string out;
  std::string err;
  void write(int fd, const char* data, std::size_t length) override {
    if (fd == kStdout) out.append(data, length);
  }
  void writeErr(const char* data, std::size_t length) override { err.append(data, length); }
  void flush(int) override {}
  std::size_t read(int, char*, std::size_t) override { return 0; }
  int open(const char*, OpenMode, unsigned) override { return kInvalidFd; }
  void close(int) override {}
  bool seek(int, std::int64_t, SeekOrigin) override { return false; }
  [[noreturn]] void exit(int) override { std::abort(); }
  void* alloc(std::size_t, std::size_t) override { return nullptr; }
  void dealloc(void*) override {}
  std::uint64_t physicalMemory() const override { return 0; }
  void* lookupSymbol(const char* name) override {
    const std::string symbol = name;
    if (symbol == "oskelTestAdd") return reinterpret_cast<void*>(&oskelTestAdd);
    if (symbol == "oskelTestScale") return reinterpret_cast<void*>(&oskelTestScale);
    if (symbol == "oskelTestGreeting") return reinterpret_cast<void*>(&oskelTestGreeting);
    if (symbol == "oskelTestMutateCString") return reinterpret_cast<void*>(&oskelTestMutateCString);
    if (symbol == "oskelTestUnterminated")
      return reinterpret_cast<void*>(&oskelTestUnterminated);
    if (symbol == "oskelTestBump") return reinterpret_cast<void*>(&oskelTestBump);
    if (symbol == "oskelTestMakePair") return reinterpret_cast<void*>(&oskelTestMakePair);
    if (symbol == "oskelTestMakePairDouble")
      return reinterpret_cast<void*>(&oskelTestMakePairDouble);
    if (symbol == "oskelTestMakeMixed") return reinterpret_cast<void*>(&oskelTestMakeMixed);
    if (symbol == "oskelTestMakeMixedRev") return reinterpret_cast<void*>(&oskelTestMakeMixedRev);
    if (symbol == "oskelTestMakeOneDouble")
      return reinterpret_cast<void*>(&oskelTestMakeOneDouble);
    if (symbol == "oskelTestSumPair") return reinterpret_cast<void*>(&oskelTestSumPair);
    if (symbol == "oskelTestScalePair") return reinterpret_cast<void*>(&oskelTestScalePair);
    if (symbol == "oskelTestMixMagnitude") return reinterpret_cast<void*>(&oskelTestMixMagnitude);
    if (symbol == "oskelTestMakeTwoBytes") return reinterpret_cast<void*>(&oskelTestMakeTwoBytes);
    if (symbol == "oskelTestMakeBig") return reinterpret_cast<void*>(&oskelTestMakeBig);
    if (symbol == "oskelTestSumBig") return reinterpret_cast<void*>(&oskelTestSumBig);
    if (symbol == "oskelTestMixBig") return reinterpret_cast<void*>(&oskelTestMixBig);
    if (symbol == "oskelTestSumTwoBig") return reinterpret_cast<void*>(&oskelTestSumTwoBig);
    if (symbol == "oskelTestApply") return reinterpret_cast<void*>(&oskelTestApply);
    if (symbol == "oskelTestApplyDouble") return reinterpret_cast<void*>(&oskelTestApplyDouble);
    if (symbol == "oskelTestApplyTwice") return reinterpret_cast<void*>(&oskelTestApplyTwice);
    if (symbol == "oskelTestApplyVoid") return reinterpret_cast<void*>(&oskelTestApplyVoid);
    if (symbol == "oskelTestApplyNarrow")
      return reinterpret_cast<void*>(&oskelTestApplyNarrow);
    if (symbol == "oskelTestApplyStruct")
      return reinterpret_cast<void*>(&oskelTestApplyStruct);
    if (symbol == "oskelTestApplyMixedStruct")
      return reinterpret_cast<void*>(&oskelTestApplyMixedStruct);
    if (symbol == "oskelTestVCount") return reinterpret_cast<void*>(&oskelTestVCount);
    if (symbol == "oskelTestVSumInts") return reinterpret_cast<void*>(&oskelTestVSumInts);
    if (symbol == "oskelTestVSumDouble") return reinterpret_cast<void*>(&oskelTestVSumDouble);
    return nullptr;
  }
};

// Compiles `source` and runs it on a VM backed by `SymbolPlatform`, returning
// the captured stdout. Runtime failures abort with their message, so a broken
// marshalling is a clear failure rather than a wrong string.
std::string runWithSymbols(const std::string& source) {
  Bytecode bytecode = compileSource(source);
  SymbolPlatform platform;
  VM vm(platform);
  registerBuiltins(vm);
  try {
    vm.run(bytecode);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "runtime failure in %s: %s\n", g_currentTest, error.what());
    std::exit(1);
  }
  return platform.out;
}

void testExternResolvesAndMarshalsIntegers() {
  TEST_SCOPE();
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestAdd(a: int, b: int): int; }\n"
      "print(oskelTestAdd(2, 40));\n");
  assert(out == "42\n");
}

void testExternTruncatesNarrowReturnToDeclaredWidth() {
  TEST_SCOPE();
  // `oskelTestAdd` returns a 32-bit `int`; the upper half of `rax` is undefined
  // after the call. Reading it as a 64-bit value would surface garbage here,
  // so a correct `int` (not `int64`) result proves the truncation.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestAdd(a: int, b: int): int; }\n"
      "var total = 0;\n"
      "for (var i = 0; i < 100; i = i + 1) { total = total + oskelTestAdd(i, i); }\n"
      "print(total);\n");
  assert(out == "9900\n");
}

void testExternMarshalsDoubleReturnAndArgument() {
  TEST_SCOPE();
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestScale(x: double): double; }\n"
      "print(oskelTestScale(21.0));\n");
  assert(out == "42\n");
}

void testExternMarshalsStringReturnAsCString() {
  TEST_SCOPE();
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestGreeting(): cstring; }\n"
      "print(cstr(oskelTestGreeting()));\n");
  assert(out == "hi\n");
}

void testExternUnterminatedCStringReturnIsBounded() {
  TEST_SCOPE();
  // The host returns a `const char *` with no NUL: the read must stop at its
  // own bound with a clear runtime error, not walk off the buffer (UB). The
  // test also proves the capped scan stays in bounds (the array is one byte
  // longer than the cap), so it is safe under ASan.
  Bytecode bytecode = compileSource(
      "extern \"C\" { fn oskelTestUnterminated(): cstring; }\n"
      "let s = oskelTestUnterminated();\n"
      "print(byteLen(s));\n");
  SymbolPlatform platform;
  VM vm(platform);
  registerBuiltins(vm);
  std::string message;
  try {
    vm.run(bytecode);
  } catch (const RuntimeError& error) {
    message = error.message;
  }
  assert(message.find("NUL terminator") != std::string::npos);
}

void testExternMutatesAStringCopy() {
  TEST_SCOPE();
  // A `cstring` is a `const char *` for the call, but a C function may still
  // write through it. The engine hands C a NUL-terminated copy, so the Oskel
  // string stays intact; the returned handle sees the bytes C wrote.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestMutateCString(s: cstring): cstring; }\n"
      "let original = \"hello\";\n"
      "let returned = oskelTestMutateCString(original);\n"
      "print(original);\n"
      "print(cstr(returned));\n");
  assert(out == "hello\nXello\n");
}

void testExternMarshalsPointerArgument() {
  TEST_SCOPE();
  // The buffer's bytes are passed as the address the callee writes through.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestBump(p: ptr): int; }\n"
      "let b = buffer(4);\n"
      "storeByte(b, 0, 7);\n"
      "let before = oskelTestBump(b);\n"
      "print(before);\n"
      "print(loadByte(b, 0));\n");
  assert(out == "7\n8\n");
}

#if OSKEL_FFI_STRUCT_BY_VALUE
void testExternMarshalsStructReturnTwoIntegers() {
  TEST_SCOPE();
  // A two-`int` struct is 8 bytes, class INTEGER: it comes back wholly in `rax`.
  const std::string out = runWithSymbols(
      "struct PairInt { a: int; b: int; }\n"
      "extern \"C\" { fn oskelTestMakePair(a: int, b: int): PairInt; }\n"
      "let p = oskelTestMakePair(3, 4);\n"
      "print(p.a);\n"
      "print(p.b);\n");
  assert(out == "3\n4\n");
}

void testExternMarshalsStructReturnTwoDoubles() {
  TEST_SCOPE();
  // Two `double` fields are 16 bytes, class SSE: the eightbytes come back in
  // `xmm0`/`xmm1`.
  const std::string out = runWithSymbols(
      "struct PairDouble { a: double; b: double; }\n"
      "extern \"C\" { fn oskelTestMakePairDouble(a: double, b: double): PairDouble; }\n"
      "let p = oskelTestMakePairDouble(1.5, 2.5);\n"
      "print(p.a);\n"
      "print(p.b);\n");
  assert(out == "1.5\n2.5\n");
}

void testExternMarshalsStructReturnMixedClasses() {
  TEST_SCOPE();
  // `{int; double}` is class INTEGER+SSE: `rax` + `xmm0`. `{double; int}` is the
  // reverse: `xmm0` + `rax`. Both must be read from the right registers.
  const std::string out = runWithSymbols(
      "struct Mixed { a: int; b: double; }\n"
      "struct MixedRev { a: double; b: int; }\n"
      "extern \"C\" {\n"
      "  fn oskelTestMakeMixed(a: int, b: double): Mixed;\n"
      "  fn oskelTestMakeMixedRev(a: double, b: int): MixedRev;\n"
      "}\n"
      "let m = oskelTestMakeMixed(7, 8.5);\n"
      "print(m.a);\n"
      "print(m.b);\n"
      "let r = oskelTestMakeMixedRev(1.25, 9);\n"
      "print(r.a);\n"
      "print(r.b);\n");
  assert(out == "7\n8.5\n1.25\n9\n");
}

void testExternMarshalsStructArgument() {
  TEST_SCOPE();
  // A struct argument is flattened to its eightbytes and passed in the right
  // registers; the callee reads them back as the struct it declared.
  const std::string out = runWithSymbols(
      "struct PairInt { a: int; b: int; }\n"
      "extern \"C\" { fn oskelTestSumPair(p: PairInt): int; }\n"
      "print(oskelTestSumPair(PairInt { a: 20, b: 22 }));\n");
  assert(out == "42\n");
}

void testExternMarshalsMixedStructArgument() {
  TEST_SCOPE();
  // `{int; double}` argument: the INTEGER eightbyte goes in a GPR and the SSE
  // eightbyte in an xmm register, in that order.
  const std::string out = runWithSymbols(
      "struct Mixed { a: int; b: double; }\n"
      "extern \"C\" { fn oskelTestMixMagnitude(m: Mixed): double; }\n"
      "print(oskelTestMixMagnitude(Mixed { a: 2, b: 0.5 }));\n");
  assert(out == "2.5\n");
}

void testExternMarshalsStructArgumentAndReturnTogether() {
  TEST_SCOPE();
  // Two `double` fields passed in `xmm0`/`xmm1` and the result read back from
  // `xmm0`: the full round trip for the SSE shape.
  const std::string out = runWithSymbols(
      "struct PairDouble { a: double; b: double; }\n"
      "extern \"C\" { fn oskelTestScalePair(p: PairDouble): double; }\n"
      "print(oskelTestScalePair(PairDouble { a: 1.5, b: 0.25 }));\n");
  assert(out == "150.25\n");
}

void testExternMarshalsSubEightbyteStruct() {
  TEST_SCOPE();
  // A 2-byte struct is one INTEGER eightbyte: it comes back in `rax`, and only
  // the two declared bytes are read (the rest of the register is unspecified).
  const std::string out = runWithSymbols(
      "struct TwoBytes { a: int8; b: int8; }\n"
      "extern \"C\" { fn oskelTestMakeTwoBytes(a: int8, b: int8): TwoBytes; }\n"
      "let t = oskelTestMakeTwoBytes(65, 66);\n"
      "print(t.a);\n"
      "print(t.b);\n");
  assert(out == "65\n66\n");
}
#endif  // OSKEL_FFI_STRUCT_BY_VALUE

#if OSKEL_FFI_MEMORY_STRUCTS
// A struct larger than 16 bytes is class MEMORY: it is passed on the stack and
// returned through a hidden `sret` pointer, which only the stub-backed call
// path expresses. These tests prove both directions and the mixed cases.
void testExternMarshalsMemoryStructReturn() {
  TEST_SCOPE();
  const std::string out = runWithSymbols(
      "struct Big { a: int; b: double; c: int; d: int64; }\n"
      "extern \"C\" { fn oskelTestMakeBig(a: int, b: double, c: int, d: int64): Big; }\n"
      "let r = oskelTestMakeBig(7, 2.5, 9, 1000000000000);\n"
      "print(r.a);\n"
      "print(r.b);\n"
      "print(r.c);\n"
      "print(r.d);\n");
  assert(out == "7\n2.5\n9\n1000000000000\n");
}

void testExternMarshalsMemoryStructArgument() {
  TEST_SCOPE();
  // The struct argument is placed on the stack; the callee reads its fields
  // back and returns a scalar, so a wrong byte layout changes the result.
  const std::string out = runWithSymbols(
      "struct Big { a: int; b: double; c: int; d: int64; }\n"
      "extern \"C\" { fn oskelTestSumBig(x: Big): int64; }\n"
      "let s = oskelTestSumBig({a: 4, b: 0.0, c: 6, d: 10});\n"
      "print(s);\n");
  assert(out == "20\n");
}

void testExternMarshalsMemoryStructAmongScalars() {
  TEST_SCOPE();
  // A MEMORY struct between two register scalars: the stack slot must not
  // disturb the register arguments.
  const std::string out = runWithSymbols(
      "struct Big { a: int; b: double; c: int; d: int64; }\n"
      "extern \"C\" { fn oskelTestMixBig(lead: int, x: Big, tail: double): int64; }\n"
      "let s = oskelTestMixBig(100, {a: 1, b: 0.0, c: 2, d: 3}, 4.0);\n"
      "print(s);\n");
  assert(out == "110\n");
}

void testExternMarshalsTwoMemoryStructs() {
  TEST_SCOPE();
  // Two MEMORY structs at once, so both stack slots are exercised.
  const std::string out = runWithSymbols(
      "struct Big { a: int; b: double; c: int; d: int64; }\n"
      "extern \"C\" { fn oskelTestSumTwoBig(x: Big, y: Big): int64; }\n"
      "let s = oskelTestSumTwoBig({a: 1, b: 0.0, c: 2, d: 3}, {a: 10, b: 0.0, c: 20, d: 30});\n"
      "print(s);\n");
  assert(out == "66\n");
}
#endif  // OSKEL_FFI_MEMORY_STRUCTS

#if OSKEL_FFI_CALLBACKS
void testExternCallbackGprShape() {
  TEST_SCOPE();
  // The callback is a Oskel function; C calls it through a closure stub that
  // re-enters the VM with the C argument boxed as a Oskel value.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestApply(f: fn(int): int, x: int): int; }\n"
      "fn inc(v: int): int { return v + 1; }\n"
      "print(oskelTestApply(inc, 41));\n");
  assert(out == "42\n");
}

void testExternCallbackSseShape() {
  TEST_SCOPE();
  // A `double` callback argument and return travel through SSE registers; the
  // trampoline boxes and writes them as `double`, not as a general-purpose word.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestApplyDouble(f: fn(double): double, x: double): double; }\n"
      "fn twice(v: double): double { return v * 2.0; }\n"
      "print(oskelTestApplyDouble(twice, 21.0));\n");
  assert(out == "42\n");
}

void testExternCallbackVoidReturnAndClosure() {
  TEST_SCOPE();
  // A `void` callback writes no return value, and a closure works: the
  // trampoline re-enters the VM, so the callback sees its captured variable.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestApplyVoid(f: fn(int): void, x: int): int; }\n"
      "var seen = 0;\n"
      "let record = (v) => { seen = v; };\n"
      "print(oskelTestApplyVoid(record, 7));\n"
      "print(seen);\n");
  assert(out == "7\n7\n");
}

void testExternCallbackInvokedRepeatedly() {
  TEST_SCOPE();
  // C calls the same trampoline twice within one extern call: the closure must
  // stay valid for the whole call, not just the first entry.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestApplyTwice(f: fn(int): int, x: int): int; }\n"
      "fn inc(v: int): int { return v + 1; }\n"
      "print(oskelTestApplyTwice(inc, 10));\n");
  assert(out == "22\n");
}

void testExternCallbackErrorIsReraisedAfterCReturns() {
  TEST_SCOPE();
  // A Oskel error inside the callback cannot unwind through the C frame, so the
  // extern call captures it and re-raises it once C returns; `pcall` catches it.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestApply(f: fn(int): int, x: int): int; }\n"
      "fn boom(v: int): int { panic(\"callback failed\"); }\n"
      "let r = pcall(() => oskelTestApply(boom, 1));\n"
      "print(r.ok);\n"
      "print(r.error.message);\n");
  assert(out == "false\ncallback failed\n");
}

void testExternCallbackNarrowReturnIsWrittenAtItsOwnWidth() {
  TEST_SCOPE();
  // The callback's declared return is one byte. The trampoline must write the
  // result at that width and, on the error path, zero exactly that width: a
  // hard-coded eight-byte `memset` would overrun the return slot the stub sized
  // for a `signed char` (caught under ASan; a wrong result otherwise).
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestApplyNarrow(f: fn(int): int8, x: int): int; }\n"
      "fn narrow(v: int): int8 { return 7; }\n"
      "print(oskelTestApplyNarrow(narrow, 0));\n");
  assert(out == "7\n");

  // The same callback raising: C observes a zero byte, and the error is
  // re-raised once the extern call returns.
  const std::string raised = runWithSymbols(
      "extern \"C\" { fn oskelTestApplyNarrow(f: fn(int): int8, x: int): int; }\n"
      "fn boom(v: int): int8 { panic(\"narrow failed\"); }\n"
      "let r = pcall(() => oskelTestApplyNarrow(boom, 0));\n"
      "print(r.ok);\n"
      "print(r.error.message);\n");
  assert(raised == "false\nnarrow failed\n");
}

void testExternCallbackReturnsStruct() {
  TEST_SCOPE();
  // A callback returning a struct by value (PHASE 6.6). The trampoline
  // serialises the map the Oskel function returns into the C return storage,
  // so C reads the two INTEGER fields back from `rax`.
  const std::string out = runWithSymbols(
      "struct PairInt { a: int; b: int; }\n"
      "extern \"C\" { fn oskelTestApplyStruct(f: fn(int): PairInt, x: int): PairInt; }\n"
      "fn make(v: int): PairInt { return {a: v, b: v + 1}; }\n"
      "let r = oskelTestApplyStruct(make, 41);\n"
      "print(r.a);\n"
      "print(r.b);\n");
  assert(out == "41\n42\n");
}

void testExternCallbackReturnsMixedStruct() {
  TEST_SCOPE();
  // A mixed INTEGER/SSE struct return: the first eightbyte goes to a GPR and the
  // second to an xmm register, so a wrong layout changes the observed values.
  const std::string out = runWithSymbols(
      "struct Mixed { a: int; b: double; }\n"
      "extern \"C\" { fn oskelTestApplyMixedStruct(f: fn(int): Mixed, x: int): Mixed; }\n"
      "fn make(v: int): Mixed { return {a: v, b: 2.5}; }\n"
      "let r = oskelTestApplyMixedStruct(make, 7);\n"
      "print(r.a);\n"
      "print(r.b);\n");
  assert(out == "7\n2.5\n");
}

void testExternCallbackStructReturnErrorIsReraised() {
  TEST_SCOPE();
  // A struct-returning callback that raises: the trampoline must record the
  // error (not unwind through the C frame) and leave a zeroed buffer, and the
  // extern call re-raises it once C returns.
  const std::string out = runWithSymbols(
      "struct PairInt { a: int; b: int; }\n"
      "extern \"C\" { fn oskelTestApplyStruct(f: fn(int): PairInt, x: int): PairInt; }\n"
      "fn boom(v: int): PairInt { panic(\"struct callback failed\"); }\n"
      "let r = pcall(() => oskelTestApplyStruct(boom, 1));\n"
      "print(r.ok);\n"
      "print(r.error.message);\n");
  assert(out == "false\nstruct callback failed\n");
}
#endif  // OSKEL_FFI_CALLBACKS

// The C variadic path (PHASE 6.6). A variadic declaration is accepted only where
// the build can express it (`kCVariadicSupported`, i.e. an x86-64 descriptor
// AMD64), so the tests that run one are guarded exactly like the callback ones.
#if OSKEL_FFI_VARIADIC
void testExternVariadicPassesPromotedIntegers() {
  TEST_SCOPE();
  // `seed` is the named prefix; the three trailing `int`s are promoted and read
  // back with `va_arg`, proving the tail reaches C in order.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestVSumInts(seed: int, ...): int; }\n"
      "print(oskelTestVSumInts(10, 1, 2, 3));\n");
  assert(out == "16\n");
}

void testExternVariadicPromotesFloatToDouble() {
  TEST_SCOPE();
  // A trailing Oskel `float` is a C `float`, which the default promotion widens
  // to `double`; the callee reads `double`, so passing `1.5` as a float literal
  // must still arrive as 1.5 (not as a misread eightbyte).
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestVSumDouble(seed: double, ...): double; }\n"
      "print(oskelTestVSumDouble(1.0, 2.5, 3.5));\n");
  assert(out == "7\n");
}

void testExternVariadicAcceptsZeroTrailingArguments() {
  TEST_SCOPE();
  // A variadic call may pass only the named prefix; the tail is empty, so the
  // descriptor stub is built with zero variadic arguments.
  const std::string out = runWithSymbols(
      "extern \"C\" { fn oskelTestVCount(tag: cstring, ...): int; }\n"
      "print(oskelTestVCount(\"x\"));\n");
  assert(out == "3\n");
}

void testExternVariadicRejectsWrongFixedArity() {
  TEST_SCOPE();
  // The named prefix is mandatory: a call with fewer arguments than the fixed
  // parameters is a compile error, exactly like a fixed-arity native.
  bool threw = false;
  try {
    auto tokens = lex("extern \"C\" { fn oskelTestVSumInts(seed: int, ...): int; }\n"
                      "oskelTestVSumInts();\n");
    Parser parser(std::move(tokens), "<vm-test>");
    auto program = parser.parseProgram();
    compileLoose(program);
  } catch (const CompileError& error) {
    threw = true;
    assert(error.message.find("expects 1 argument or more") != std::string::npos);
  }
  assert(threw);
}
#endif  // OSKEL_FFI_VARIADIC

void testExternRejectsOskelRestInExternDeclaration() {
  TEST_SCOPE();
  // A Oskel `rest...` collects arguments into an array, which a C call cannot
  // pass; the parser must reject it and point at the C spelling instead.
  bool threw = false;
  try {
    auto tokens = lex("extern \"C\" { fn printf(fmt: cstring, rest...): int; }");
    Parser parser(std::move(tokens), "<vm-test>");
    parser.parseProgram();
  } catch (const CompileError& error) {
    threw = true;
    assert(error.message.find("rest...") != std::string::npos);
  }
  assert(threw);
}

void testExternRejectsBareEllipsisNotLast() {
  TEST_SCOPE();
  bool threw = false;
  try {
    auto tokens = lex("extern \"C\" { fn bad(a: int, ..., b: int): int; }");
    Parser parser(std::move(tokens), "<vm-test>");
    parser.parseProgram();
  } catch (const CompileError& error) {
    threw = true;
    assert(error.message.find("last parameter") != std::string::npos);
  }
  assert(threw);
}

void testExternVariadicAndFixedDeclarationsConflict() {
  TEST_SCOPE();
  // `printf(a: int)` and `printf(a: int, ...)` are different C types; declaring
  // one symbol both ways must be a compile error, not a silent last-wins. The
  // check needs the variadic declaration to pass `validateSignature` first, so
  // it only runs where a variadic is expressible.
#if OSKEL_FFI_VARIADIC
  bool threw = false;
  try {
    auto tokens = lex("extern \"C\" {\n"
                      "  fn foo(a: int, ...): int;\n"
                      "  fn foo(a: int): int;\n"
                      "}");
    Parser parser(std::move(tokens), "<vm-test>");
    auto program = parser.parseProgram();
    compileLoose(program);
  } catch (const CompileError& error) {
    threw = true;
    assert(error.message.find("two different signatures") != std::string::npos);
  }
  assert(threw);
#endif
}

void testExternVariadicStructPrefix() {
  TEST_SCOPE();
  // A struct in a variadic's fixed prefix is placed by the ordinary struct path
  // on both engines, so the declaration compiles (BACKLOG §6 item 45). A
  // callback there stays refused: the tail walker and the stub's argument
  // staging cannot both own a generated function pointer. Where a struct cannot
  // cross by value at all, the compiler rejects the first shape earlier with the
  // struct message, so it is only observable where a struct is expressible.
#if OSKEL_FFI_VARIADIC && OSKEL_FFI_STRUCT_BY_VALUE
  {
    auto tokens =
        lex("struct P { x: int; y: int; }\n"
            "extern \"C\" { fn foo(p: P, ...): int; }");
    Parser parser(std::move(tokens), "<vm-test>");
    auto program = parser.parseProgram();
    compileLoose(program);
  }
  {
    bool threw = false;
    try {
      auto tokens = lex("extern \"C\" { fn bar(cb: fn(): void, ...): int; }");
      Parser parser(std::move(tokens), "<vm-test>");
      auto program = parser.parseProgram();
      compileLoose(program);
    } catch (const CompileError& error) {
      threw = true;
      assert(error.message.find("scalar parameters") != std::string::npos);
    }
    assert(threw);
  }
#endif
}

void testExternVariadicRejectedWithoutSupport() {
  TEST_SCOPE();
  // Where the build cannot express a variadic call, the declaration is rejected
  // at compile time with a message naming the missing support, so it never
  // reaches a run-time failure.
#if !OSKEL_FFI_VARIADIC
  bool threw = false;
  try {
    auto tokens = lex("extern \"C\" { fn printf(fmt: cstring, ...): int; }");
    Parser parser(std::move(tokens), "<vm-test>");
    auto program = parser.parseProgram();
    compileLoose(program);
  } catch (const CompileError& error) {
    threw = true;
    assert(error.message.find("variadic") != std::string::npos);
  }
  assert(threw);
#endif
}

void testExternValidatedAgainstDestinationAbi() {
  TEST_SCOPE();
  // The compiler validates `extern "C"` against the destination, not against
  // how the engine was built. The AOT backend emits its own thunks, so it
  // marshals a class-MEMORY struct even on an engine without a host FFI library: a
  // build that can only reject it in the interpreter must still accept it for
  // `oskel build`. The same holds for a C variadic, which the backend walks at
  // run time without a host FFI library (PHASE 7f.5).
  const std::string memoryStruct =
      "struct Big { a: int64; b: int64; c: int64; }\n"
      "extern \"C\" { fn f(x: Big): int64; }\n";
  const std::string variadic = "extern \"C\" { fn printf(fmt: cstring, ...): int; }\n";

  auto compileFor = [](const std::string& source, ffi::AbiCapabilities caps) {
    auto tokens = lex(source);
    Parser parser(std::move(tokens), "<vm-test>");
    auto program = parser.parseProgram();
    Compiler compiler;
    compiler.setAbiCapabilities(caps);
    return compiler.compile(program);
  };
  auto compileErrorFor = [](const std::string& source, ffi::AbiCapabilities caps) {
    auto tokens = lex(source);
    Parser parser(std::move(tokens), "<vm-test>");
    auto program = parser.parseProgram();
    Compiler compiler;
    compiler.setAbiCapabilities(caps);
    try {
      compiler.compile(program);
    } catch (const CompileError& error) {
      return error.message;
    }
    std::fprintf(stderr, "expected a compile error but the source compiled\n");
    std::exit(1);
  };

  // A class-MEMORY struct is accepted for the AOT destination on every build.
  compileFor(memoryStruct, ffi::kAotAbiCapabilities);
  // The interpreter keeps this build's capability: where the x86-64 stub provides the
  // marshalling it is accepted, otherwise the rejection names the reason.
  if (ffi::kMemoryStructsSupported) {
    compileFor(memoryStruct, ffi::AbiCapabilities{});
  } else {
    const std::string message = compileErrorFor(memoryStruct, ffi::AbiCapabilities{});
    assert(message.find("MEMORY") != std::string::npos);
  }
  // A C variadic is lowered by the AOT backend, so it is accepted for that
  // destination on every build.
  compileFor(variadic, ffi::kAotAbiCapabilities);
  // The interpreter keeps this build's capability: where the x86-64 stub provides the
  // marshalling it is accepted, otherwise the rejection names the reason.
  if (ffi::kCVariadicSupported) {
    compileFor(variadic, ffi::AbiCapabilities{});
  } else {
    const std::string message = compileErrorFor(variadic, ffi::AbiCapabilities{});
    assert(message.find("variadic") != std::string::npos);
  }
}

void testExternRejectsLargeStructAtCompileTime() {
  TEST_SCOPE();
  // A struct larger than 16 bytes is class MEMORY: passed on the stack and
  // returned through a hidden pointer. Where the stub-backed marshalling can
  // express that (System V + the x86-64 stub) the declaration is accepted; elsewhere it
  // is rejected up front with a message naming the reason.
  const std::string source =
      "struct Big { a: int; b: int; c: int; d: int; e: int; }\n"
      "extern \"C\" { fn f(x: Big): int; }\n";
#if OSKEL_FFI_MEMORY_STRUCTS
  // Accepted where the stub-backed marshalling expresses class MEMORY.
  compileSource(source);
#else
  // Two wordings reach this branch: an ABI that passes register structs but has
  // no MEMORY class, and one with no struct-by-value marshalling at all (arm64,
  // whose message says the value cannot cross the boundary). Both refuse the
  // declaration and name the struct, and neither mis-compiles it.
  const std::string message = compileErrorMessage(source);
  assert(message.find("struct") != std::string::npos);
#endif
}

void testExternAcceptsNestedStructField() {
  TEST_SCOPE();
  // A struct field may itself be a struct: the layout is recursive and the
  // leaves decide the eightbyte classes.
  const std::string source =
      "struct Inner { a: int; b: int; }\n"
      "struct Outer { p: Inner; q: int; }\n"
      "extern \"C\" { fn f(x: Outer): int; }\n";
#if OSKEL_FFI_STRUCT_BY_VALUE
  compileSource(source);
#else
  // arm64 has no struct-by-value marshalling, so the nested layout is never
  // described -- the declaration is refused, which is the clean failure the
  // capability promises.
  const std::string message = compileErrorMessage(source);
  assert(message.find("by value") != std::string::npos);
#endif
}

void testExternRejectsNullAddress() {
  TEST_SCOPE();
  // `VM::installExtern` rejects an unresolved symbol before reaching the
  // marshalling, but the factory itself must not bind a thunk to NULL: another
  // caller (the AOT backend, a test) could otherwise turn a bad declaration into
  // a call to address zero.
  SymbolPlatform platform;
  VM vm(platform);
  registerBuiltins(vm);
  std::string message;
  try {
    ffi::makeExternNative(vm, "whatever", nullptr, {}, ffi::TypeSpec{});
  } catch (const RuntimeError& error) {
    message = error.message;
  }
  assert(message.find("whatever") != std::string::npos);
  assert(message.find("no address") != std::string::npos);
}

void testExternMissingSymbolIsAClearRuntimeError() {
  TEST_SCOPE();
  Bytecode bytecode = compileSource(
      "extern \"C\" { fn noSuchSymbolHere(x: int): int; }\n"
      "print(noSuchSymbolHere(1));\n");
  SymbolPlatform platform;
  VM vm(platform);
  registerBuiltins(vm);
  std::string message;
  try {
    vm.run(bytecode);
  } catch (const RuntimeError& error) {
    message = error.message;
  }
  assert(message.find("noSuchSymbolHere") != std::string::npos);
  assert(message.find("not found") != std::string::npos);
}

void testExternRejectsUnsupportedSignatureAtCompileTime() {
  TEST_SCOPE();
  // A `map` cannot cross the C boundary: the compiler must reject the
  // declaration before any bytecode is produced.
  bool threw = false;
  try {
    auto tokens = lex("extern \"C\" { fn bad(m: map): int; }");
    Parser parser(std::move(tokens), "<vm-test>");
    auto program = parser.parseProgram();
    compileLoose(program);
  } catch (const CompileError& error) {
    threw = true;
    assert(error.message.find("bad") != std::string::npos);
  }
  assert(threw);
}

void testExternRejectsVariadicDeclarationAtCompileTime() {
  TEST_SCOPE();
  // A Oskel `rest...` is not a C variadic: it collects into an array, which a C
  // call cannot pass, so the declaration is rejected at parse time.
  bool threw = false;
  try {
    auto tokens = lex("extern \"C\" { fn bad(rest...): int; }");
    Parser parser(std::move(tokens), "<vm-test>");
    auto program = parser.parseProgram();
    compileLoose(program);
  } catch (const CompileError& error) {
    threw = true;
    assert(error.message.find("array") != std::string::npos);
  }
  assert(threw);
}

void testFfiErrorsAreCleanRuntimeFailures() {
  assert(runtimeError("loadByte(cstring(\"x\"), 9);").find("out of range") != std::string::npos);
  assert(runtimeError("storeByte(cstring(\"x\"), 0, 65);").find("read-only") != std::string::npos);
  assert(runtimeError("loadByte(1, 0);").find("expects a pointer") != std::string::npos);
  assert(runtimeError("buffer(-1);").find("must not be negative") != std::string::npos);
  assert(runtimeError("let p = buffer(2); free(p); loadByte(p, 0);").find("after it was freed") !=
         std::string::npos);
  assert(runtimeError("let p = buffer(2); free(p); free(p);").find("after it was freed") !=
         std::string::npos);
}

}  // namespace

void testPlatformOpenMode() {
  TEST_SCOPE();
#ifndef _WIN32
  // `open` takes the creation mode. 0600 survives the usual 022 umask, so the
  // file ends up with exactly the mode the caller asked for.
  const std::string path = "/tmp/oskel_platform_open_mode_" + std::to_string(::getpid()) + ".txt";
  Platform& platform = platformPosix();
  const int fd = platform.open(path.c_str(), Platform::OpenMode::Write, 0600);
  assert(fd != Platform::kInvalidFd);
  platform.close(fd);
  struct stat info{};
  assert(::stat(path.c_str(), &info) == 0);
  assert((info.st_mode & 0777) == 0600);
  std::remove(path.c_str());
#endif
}

int main() {
  testIntegerArithmetic();
  testFloatArithmetic();
  testFloatDoublePromotion();
  testSubtractionAndMultiplication();
  testModulo();
  testPower();
  testStringConcatenation();
  testGlobalAssignmentAndRead();
  testCompoundAssignment();
  testNilAndBoolLiterals();
  testUnaryOperators();
  testComparisons();
  testPrint();
  testPrintUsesInjectedPlatform();
  testBuiltinIoUsesInjectedPlatform();
  testMemSizeReadsThePlatform();
  testPlatformOpenMode();
  testDivisionByZero();
  testModuloByZero();
  testUndefinedGlobal();
  testJitGlobalKindChangeFallsBack();
  testUndefinedGlobalSuggestsNamespace();
  testNamespaceHintIsCachedAndInvalidated();
  testInvalidComparison();
  testGlobalsPersistBetweenRuns();
  testRuntimeEnforcesGlobalImmutability();
  testDefineGlobalCarriesImmutability();
  testRegisterCount();
  testCallReadsArgumentsFromTheWindow();
  testVariadicWithoutParamsIsRejected();
  testNullUpvalueIsRejected();
  testNullUpvalueWriteIsRejected();
  testRootReturnBehavesLikeHalt();
  testFailOutsideCallLeavesVmClean();
  testIfElseExecution();
  testElseIfChain();
  testIfBranchIsSkipped();
  testTruthinessInConditions();
  testWhileLoop();
  testForLoop();
  testForWithoutCondition();
  testBreakOutOfWhile();
  testContinueInWhile();
  testContinueInForRunsStep();
  testNestedLoops();
  testBlockScopingAndShadowing();
  testBlockLocalIsNotGlobal();
  testLocalCompoundAssignment();
  testLocalCount();
  testBitwiseExecution();
  testShiftErrors();
  testLogicalShortCircuit();
  testLogicalOperandValues();
  testLogicalEvaluatesRightWhenNeeded();
  testVmCallsNatives();
  testArgsExcludeTheScriptName();
  testIterYieldsMapValue();
  testIterValueFormRejectsNonMap();
  testPcallCatchesHostExceptions();
  testVmCallsBoundMethods();
  testArrayCallbackReentersTheVm();
  testNativeCallReusesOneBufferPerDepth();
  testScratchCellsAreReleasedAfterNestedCall();
  testRuntimeErrorCarriesSourcePosition();
  testFunctionCallAndReturn();
  testFunctionWithoutReturnYieldsNil();
  testEarlyReturn();
  testRecursion();
  testMutualRecursion();
  testFunctionParametersAreLocals();
  testFunctionLocalsAndLoops();
  testFunctionValueInVariable();
  testPrintInsideFunction();
  testFunctionSurvivesRunBoundary();
  testVmCallIntoBytecodeFunction();
  testFunctionArityErrors();
  testFunctionDepthLimit();
  testFunctionStackTrace();
  testMultiArgumentPrintThroughNative();
  testLambdaCompilesToClosureAndGetUpval();
  testClosureCapturesParameterAndLocalTogether();
  testNestedClosuresShareTheOuterParameter();
  testClosureOverTheParameterSeesLaterWrites();
  testCounterClosuresShareMutableCell();
  testCapturedLocalsSurviveFrameExit();
  testCapturedCellsAreNotRetainedByTheVM();
  testClosureCyclesAreCollected();
  testTableCyclesAreCollectedWithoutClosures();
  testClosureStoredInTheTableItCapturesIsCollected();
  testNestedClosureThroughTwoLevels();
  testUpvalueIndexOutOfRangeFailsCleanly();
  testClosureWriteBackIntoEnclosingLocal();
  testVmRejectsAstFunctions();
  testErrorValues();
  testErrorValuesAreNotConfusedWithMaps();
  testFfiCStringRoundTrip();
  testFfiBufferLoadStore();
  testFfiVoidTokenRoundTrip();
  testFfiErrorsAreCleanRuntimeFailures();
  testExternResolvesAndMarshalsIntegers();
  testExternTruncatesNarrowReturnToDeclaredWidth();
  testExternMarshalsDoubleReturnAndArgument();
  testExternMarshalsStringReturnAsCString();
  testExternUnterminatedCStringReturnIsBounded();
  testExternMutatesAStringCopy();
  testExternMarshalsPointerArgument();
#if OSKEL_FFI_STRUCT_BY_VALUE
  testExternMarshalsStructReturnTwoIntegers();
  testExternMarshalsStructReturnTwoDoubles();
  testExternMarshalsStructReturnMixedClasses();
  testExternMarshalsStructArgument();
  testExternMarshalsMixedStructArgument();
  testExternMarshalsStructArgumentAndReturnTogether();
  testExternMarshalsSubEightbyteStruct();
#endif
#if OSKEL_FFI_MEMORY_STRUCTS
  testExternMarshalsMemoryStructReturn();
  testExternMarshalsMemoryStructArgument();
  testExternMarshalsMemoryStructAmongScalars();
  testExternMarshalsTwoMemoryStructs();
#endif
#if OSKEL_FFI_CALLBACKS
  testExternCallbackGprShape();
  testExternCallbackSseShape();
  testExternCallbackVoidReturnAndClosure();
  testExternCallbackInvokedRepeatedly();
  testExternCallbackErrorIsReraisedAfterCReturns();
  testExternCallbackNarrowReturnIsWrittenAtItsOwnWidth();
  testExternCallbackReturnsStruct();
  testExternCallbackReturnsMixedStruct();
  testExternCallbackStructReturnErrorIsReraised();
#endif
  testExternValidatedAgainstDestinationAbi();
  testExternRejectsLargeStructAtCompileTime();
  testExternAcceptsNestedStructField();
  testExternMissingSymbolIsAClearRuntimeError();
  testExternRejectsNullAddress();
  testExternRejectsUnsupportedSignatureAtCompileTime();
  testExternRejectsVariadicDeclarationAtCompileTime();
#if OSKEL_FFI_VARIADIC
  testExternVariadicPassesPromotedIntegers();
  testExternVariadicPromotesFloatToDouble();
  testExternVariadicAcceptsZeroTrailingArguments();
  testExternVariadicRejectsWrongFixedArity();
#endif
  testExternVariadicStructPrefix();
  testExternRejectsOskelRestInExternDeclaration();
  testExternRejectsBareEllipsisNotLast();
  testExternVariadicAndFixedDeclarationsConflict();
  testExternVariadicRejectedWithoutSupport();

  std::puts("vm tests passed");
  return 0;
}
