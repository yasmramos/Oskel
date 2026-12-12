// Test for the arm64 runtime prelude and the scalar program lowering (PHASE
// 10.3f.3b/10.3f.3c). It checks the emitted helper/entry words, wraps the text
// in an arm64 `MH_OBJECT`, links a structural `MH_EXECUTE` and verifies that
// the two libSystem calls became stubs. It also compiles a hello, an
// arithmetic, a loop and a bool/nil/branch program through the real front end,
// lowers each to a complete image and links it. On an arm64 macOS host it runs
// every image and checks stdout; on every other host the image cannot execute,
// so only the structure is checked.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "compiler.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"

#include "native/arm64_lower.h"
#include "native/link.h"
#include "native/lower.h"
#include "native/macho.h"
#include "native/object.h"
#include "native/target.h"

#if defined(__APPLE__) && defined(__aarch64__)
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static int g_failures = 0;

static void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  } else {
    std::printf("ok: %s\n", what);
  }
}

static std::uint32_t read32(const std::vector<std::uint8_t>& b, std::size_t off) {
  return static_cast<std::uint32_t>(b[off]) | (static_cast<std::uint32_t>(b[off + 1]) << 8) |
         (static_cast<std::uint32_t>(b[off + 2]) << 16) |
         (static_cast<std::uint32_t>(b[off + 3]) << 24);
}

static std::uint64_t read64(const std::vector<std::uint8_t>& b, std::size_t off) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(b[off + i]) << (8 * i);
  return v;
}

static std::string fixedName(const std::vector<std::uint8_t>& b, std::size_t off) {
  std::string s;
  for (std::size_t i = 0; i < 16 && b[off + i] != 0; ++i) {
    s.push_back(static_cast<char>(b[off + i]));
  }
  return s;
}

static std::size_t findCommand(const std::vector<std::uint8_t>& b, std::uint32_t want) {
  const std::uint32_t ncmds = read32(b, 16);
  std::size_t at = 32;
  for (std::uint32_t i = 0; i < ncmds; ++i) {
    if (read32(b, at) == want) return at;
    at += read32(b, at + 4);
  }
  return 0;
}

static Bytecode compileSource(const std::string& source) {
  auto tokens = lex(source);
  Parser parser(std::move(tokens), "<arm64-runtime-test>");
  auto program = parser.parseProgram();
  Compiler compiler;
  compiler.setStrictTypes(false);
  return compiler.compile(program);
}

struct Section {
  bool found = false;
  std::uint64_t addr = 0;
  std::uint64_t size = 0;
  std::uint32_t offset = 0;
  std::uint32_t reserved2 = 0;
};

static Section findSection(const std::vector<std::uint8_t>& b, const char* segName,
                           const char* sectName) {
  const std::uint32_t ncmds = read32(b, 16);
  std::size_t at = 32;
  for (std::uint32_t i = 0; i < ncmds; ++i) {
    const std::uint32_t cmd = read32(b, at);
    const std::uint32_t size = read32(b, at + 4);
    if (cmd == 0x19) {
      const std::uint32_t nsects = read32(b, at + 64);
      std::size_t sect = at + 72;
      for (std::uint32_t s = 0; s < nsects; ++s) {
        if (fixedName(b, sect) == sectName && fixedName(b, sect + 16) == segName) {
          Section out;
          out.found = true;
          out.addr = read64(b, sect + 32);
          out.size = read64(b, sect + 40);
          out.offset = read32(b, sect + 48);
          out.reserved2 = read32(b, sect + 72);
          return out;
        }
        sect += 80;
      }
    }
    at += size;
  }
  return Section{};
}

static void testPreludeWords() {
  const arm64::RuntimePrelude prelude = arm64::emitRuntimePrelude("hello\n");
  const std::vector<std::uint8_t>& text = prelude.text;

  check(prelude.externals.size() == 2, "prelude names two libSystem calls");
  if (prelude.externals.size() == 2) {
    check(
        prelude.externals[0].symbol == "write" && prelude.externals[0].kind == RelocKind::Branch26,
        "first external is a BRANCH26 to write");
    check(prelude.externals[1].symbol == "exit" && prelude.externals[1].kind == RelocKind::Branch26,
          "second external is a BRANCH26 to exit");
    check(prelude.externals[0].patchAt == 8, "write call is the third word");
    check(prelude.externals[1].patchAt == 28, "exit call follows the second prologue");
  }
  check(prelude.exports.size() == 1 && prelude.exports[0].name == "main", "prelude exports main");

  check(text.size() >= 82, "prelude carries both helpers, main and the message");
  if (text.size() < 82) return;
  check(read32(text, 0) == 0xA9BF7BFDu, "oskel_write saves x29/x30");
  check(read32(text, 4) == 0x910003FDu, "oskel_write sets the frame pointer");
  check(read32(text, 8) == 0x94000000u, "oskel_write calls write");
  check(read32(text, 12) == 0xA8C17BFDu, "oskel_write restores x29/x30");
  check(read32(text, 16) == 0xD65F03C0u, "oskel_write returns");

  check(read32(text, 20) == 0xA9BF7BFDu, "oskel_exit saves x29/x30");
  check(read32(text, 28) == 0x94000000u, "oskel_exit calls exit");
  check(read32(text, 36) == 0xD65F03C0u, "oskel_exit returns");

  check(prelude.exports[0].offset == 40, "main starts after the two helpers");
  const std::size_t main = prelude.exports[0].offset;
  check(read32(text, main + 0) == 0xA9BF7BFDu, "main saves x29/x30");
  check(read32(text, main + 4) == 0x910003FDu, "main sets the frame pointer");
  check(read32(text, main + 8) == 0xD2800020u, "main selects stdout");
  check(read32(text, main + 12) == 0x100000C1u, "main addresses the message");
  check(read32(text, main + 16) == 0xD28000C2u, "main passes the message length");
  check(read32(text, main + 20) == 0x97FFFFF1u, "main calls oskel_write");
  check(read32(text, main + 24) == 0xD2800000u, "main returns zero");
  check(read32(text, main + 32) == 0xD65F03C0u, "main returns");

  check(text.size() == main + 36 + 6, "the message follows main");
  check(std::memcmp(text.data() + main + 36, "hello\n", 6) == 0,
        "the message bytes are embedded after main");
}

static void testObjectAndImage() {
  const arm64::RuntimePrelude prelude = arm64::emitRuntimePrelude("hello\n");
  const std::vector<std::uint8_t> object = buildRelocatableObject(
      Target::macArm64(), prelude.text, {}, prelude.externals, prelude.exports);
  check(read32(object, 4) == 0x0100000Cu, "object cputype is CPU_TYPE_ARM64");
  const Section textSection = findSection(object, "__TEXT", "__text");
  check(textSection.found && textSection.size == prelude.text.size(),
        "object __text holds the prelude");

  LinkOptions options;
  options.target = Target::macArm64();
  std::vector<LinkInput> inputs = {{"object", object}};
  const std::vector<std::uint8_t> image = linkMachOExecutable(inputs, options);

  check(read32(image, 4) == 0x0100000Cu, "image cputype is CPU_TYPE_ARM64");
  check(read32(image, 12) == 2u, "image filetype is MH_EXECUTE");
  const Section text = findSection(image, "__TEXT", "__text");
  const Section stubs = findSection(image, "__TEXT", "__stubs");
  const Section got = findSection(image, "__DATA", "__got");
  check(text.found && text.size == prelude.text.size(), "image __text holds the prelude");
  check(stubs.found && stubs.size == 24u, "image has two twelve-byte stubs");
  check(got.found && got.size == 16u, "image has two __got slots");
  if (!text.found || !stubs.found) return;

  const std::size_t main = findCommand(image, 0x80000028);
  check(main != 0, "image has LC_MAIN");
  if (main != 0) {
    check(read64(image, main + 8) == text.offset + prelude.exports[0].offset,
          "LC_MAIN enters at main, not at the first helper");
  }

  // The `bl write` and `bl exit` displacements now name the two stubs.
  for (int i = 0; i < 2; ++i) {
    const std::size_t callOffset = prelude.externals[static_cast<std::size_t>(i)].patchAt;
    const std::uint32_t word = read32(image, text.offset + callOffset);
    std::int64_t imm = static_cast<std::int64_t>(word & 0x03FFFFFFu);
    if (imm & 0x02000000) imm -= 0x04000000;
    const std::int64_t target = static_cast<std::int64_t>(text.addr + callOffset) + imm * 4;
    check(target == static_cast<std::int64_t>(stubs.addr) + i * 12,
          i == 0 ? "bl write reaches the first stub" : "bl exit reaches the second stub");
  }
}

#if defined(__APPLE__) && defined(__aarch64__)
static void runImage(const std::vector<std::uint8_t>& image, const std::string& expected,
                     const char* what) {
  char path[] = "/tmp/oskel-arm64-runtime-XXXXXX";
  const int fd = mkstemp(path);
  if (fd < 0) {
    check(false, what);
    return;
  }
  std::size_t written = 0;
  while (written < image.size()) {
    const ssize_t n = write(fd, image.data() + written, image.size() - written);
    if (n <= 0) break;
    written += static_cast<std::size_t>(n);
  }
  fchmod(fd, 0755);
  close(fd);
  if (written != image.size()) {
    check(false, what);
    unlink(path);
    return;
  }
  std::string output;
  FILE* pipe = popen(path, "r");
  bool ok = false;
  if (pipe != nullptr) {
    char buffer[256];
    std::size_t n = 0;
    while ((n = fread(buffer, 1, sizeof(buffer), pipe)) > 0) output.append(buffer, n);
    const int status = pclose(pipe);
    ok = WIFEXITED(status) && WEXITSTATUS(status) == 0 && output == expected;
  }
  unlink(path);
  if (!ok) std::printf("  expected %s, got %s\n", expected.c_str(), output.c_str());
  check(ok, what);
}

static void runImageFailure(const std::vector<std::uint8_t>& image, int expectedCode,
                            const std::string& expected, const char* what) {
  char path[] = "/tmp/oskel-arm64-runtime-XXXXXX";
  const int fd = mkstemp(path);
  if (fd < 0) {
    check(false, what);
    return;
  }
  std::size_t written = 0;
  while (written < image.size()) {
    const ssize_t n = write(fd, image.data() + written, image.size() - written);
    if (n <= 0) break;
    written += static_cast<std::size_t>(n);
  }
  fchmod(fd, 0755);
  close(fd);
  if (written != image.size()) {
    check(false, what);
    unlink(path);
    return;
  }
  std::string output;
  bool ok = false;
  const std::string command = std::string(path) + " 2>&1";
  FILE* pipe = popen(command.c_str(), "r");
  if (pipe != nullptr) {
    char buffer[256];
    std::size_t n = 0;
    while ((n = fread(buffer, 1, sizeof(buffer), pipe)) > 0) output.append(buffer, n);
    const int status = pclose(pipe);
    ok = WIFEXITED(status) && WEXITSTATUS(status) == expectedCode &&
         output.find(expected) != std::string::npos;
  }
  unlink(path);
  if (!ok)
    std::printf("  expected exit %d with %s, got %s\n", expectedCode, expected.c_str(),
                output.c_str());
  check(ok, what);
}

static void testExecution() {
  const arm64::RuntimePrelude prelude = arm64::emitRuntimePrelude("hello\n");
  const std::vector<std::uint8_t> object = buildRelocatableObject(
      Target::macArm64(), prelude.text, {}, prelude.externals, prelude.exports);
  LinkOptions options;
  options.target = Target::macArm64();
  std::vector<LinkInput> inputs = {{"object", object}};
  const std::vector<std::uint8_t> image = linkMachOExecutable(inputs, options);
  runImage(image, "hello\n", "the prelude image writes its message");
}
#endif

static std::vector<std::uint8_t> linkProgram(const arm64::Arm64Image& lowered) {
  const std::vector<std::uint8_t> object = buildRelocatableObject(
      Target::macArm64(), lowered.text, {}, lowered.externals, lowered.exports);
  LinkOptions options;
  options.target = Target::macArm64();
  std::vector<LinkInput> inputs = {{"object", object}};
  return linkMachOExecutable(inputs, options);
}

static void testProgram() {
  const Bytecode hello = compileSource("print(\"hello from arm64\");\n");
  arm64::Arm64Image helloImage;
  try {
    helloImage = arm64::lowerArm64Program(hello);
  } catch (const LoweringError& error) {
    std::printf("FAIL: %s\n", error.what());
    ++g_failures;
    return;
  }
  check(!helloImage.text.empty(), "the hello program lowers to code");
  check(helloImage.exports.size() == 1 && helloImage.exports[0].name == "main",
        "the hello program exports main");
  check(helloImage.externals.size() == 13, "the hello program imports thirteen libSystem symbols");
  bool hasWrite = false;
  bool hasExit = false;
  bool hasMalloc = false;
  bool hasFmod = false;
  bool hasSnprintf = false;
  bool hasStrtod = false;
  bool hasStrtof = false;
  for (const ExternalRef& ref : helloImage.externals) {
    if (ref.symbol == "write") hasWrite = true;
    if (ref.symbol == "exit") hasExit = true;
    if (ref.symbol == "malloc") hasMalloc = true;
    if (ref.symbol == "fmod") hasFmod = true;
    if (ref.symbol == "snprintf") hasSnprintf = true;
    if (ref.symbol == "strtod") hasStrtod = true;
    if (ref.symbol == "strtof") hasStrtof = true;
  }
  check(hasWrite && hasExit && hasMalloc && hasFmod && hasSnprintf && hasStrtod && hasStrtof,
        "the hello program imports write, exit, malloc, fmod, snprintf, strtod and strtof");
  const std::vector<std::uint8_t> helloExecutable = linkProgram(helloImage);
  check(read32(helloExecutable, 4) == 0x0100000Cu, "the hello image is arm64");
  check(read32(helloExecutable, 12) == 2u, "the hello image is MH_EXECUTE");
  const Section helloText = findSection(helloExecutable, "__TEXT", "__text");
  check(helloText.found && helloText.size == helloImage.text.size(),
        "the hello image holds the lowered text");

  const Bytecode arithmetic = compileSource("print(1 + 2 * 3);\n");
  const arm64::Arm64Image arithmeticImage = arm64::lowerArm64Program(arithmetic);
  const std::vector<std::uint8_t> arithmeticExecutable = linkProgram(arithmeticImage);
  check(read32(arithmeticExecutable, 12) == 2u, "the arithmetic image is MH_EXECUTE");

  const Bytecode loop = compileSource(
      "var i = 0;\n"
      "while (i < 3) {\n"
      "  print(i);\n"
      "  i = i + 1;\n"
      "}\n");
  const arm64::Arm64Image loopImage = arm64::lowerArm64Program(loop);
  const std::vector<std::uint8_t> loopExecutable = linkProgram(loopImage);
  check(read32(loopExecutable, 12) == 2u, "the loop image is MH_EXECUTE");

  const Bytecode scalars = compileSource(
      "print(true, false, nil);\n"
      "print(7 / 2, 7 % 2, 7 - 9);\n"
      "if (true) { print(\"yes\"); } else { print(\"no\"); }\n");
  const arm64::Arm64Image scalarsImage = arm64::lowerArm64Program(scalars);
  const std::vector<std::uint8_t> scalarsExecutable = linkProgram(scalarsImage);
  check(read32(scalarsExecutable, 12) == 2u, "the scalar image is MH_EXECUTE");

  // Top-level functions: parameters, recursion, a loop with locals, a bool and
  // a string return, and a call in an expression. Each closure is a bare
  // 32-byte header in the root's frame; the callee binds its parameters from
  // the caller's argument window.
  const Bytecode functions = compileSource(
      "fn add(a, b) { return a + b; }\n"
      "fn fib(n) { if (n < 2) { return n; } return fib(n - 1) + fib(n - 2); }\n"
      "fn sum(n) { var i = 0; var s = 0; while (i < n) { s = s + i; i = i + 1; } return s; }\n"
      "fn even(n) { return n % 2 == 0; }\n"
      "fn greeting() { return \"hi\"; }\n"
      "fn square(x) { return x * x; }\n"
      "fn same(a, b) { return a == b; }\n"
      "fn isnil(x) { if (x == nil) { return 1; } return 0; }\n"
      "print(add(2, 3));\n"
      "print(fib(10));\n"
      "print(sum(5));\n"
      "print(even(4), even(5));\n"
      "print(greeting());\n"
      "print(square(3) + square(4));\n"
      "print(same(\"hi\", \"hi\"), same(\"hi\", \"ho\"));\n"
      "print(isnil(nil), isnil(0));\n"
      "print(same(1, nil), same(true, 1));\n");
  const arm64::Arm64Image functionsImage = arm64::lowerArm64Program(functions);
  const std::vector<std::uint8_t> functionsExecutable = linkProgram(functionsImage);
  check(read32(functionsExecutable, 12) == 2u, "the functions image is MH_EXECUTE");
  check(functionsImage.exports.size() == 1 && functionsImage.exports[0].name == "main",
        "the functions image exports main");

  // Captures: a nested function reads and writes a local of its parent through
  // a shared cell, a closure returned from its frame keeps the cell alive, and
  // a grandchild re-exports the parent's upvalue.
  const Bytecode captures = compileSource(
      "fn counter(start) {\n"
      "  var n = start;\n"
      "  fn next() { n = n + 1; return n; }\n"
      "  return next;\n"
      "}\n"
      "fn pair() {\n"
      "  var v = 0;\n"
      "  fn inc() { v = v + 1; }\n"
      "  fn get() { return v; }\n"
      "  inc(); inc();\n"
      "  return get();\n"
      "}\n"
      "fn outer(x) {\n"
      "  fn mid() {\n"
      "    fn inner() { return x + 1; }\n"
      "    return inner;\n"
      "  }\n"
      "  let f = mid();\n"
      "  return f();\n"
      "}\n"
      "let c = counter(10);\n"
      "print(c());\n"
      "print(c());\n"
      "let d = counter(100);\n"
      "print(d());\n"
      "print(pair());\n"
      "print(outer(41));\n");
  const arm64::Arm64Image capturesImage = arm64::lowerArm64Program(captures);
  const std::vector<std::uint8_t> capturesExecutable = linkProgram(capturesImage);
  check(read32(capturesExecutable, 12) == 2u, "the captures image is MH_EXECUTE");
  // A function value prints the display the closure carries, like the VM's
  // `<fn name>`.
  const Bytecode functionDisplay = compileSource(
      "fn add(a, b) { return a + b; }\n"
      "print(add);\n"
      "let f = add;\n"
      "print(f);\n");
  const arm64::Arm64Image functionDisplayImage = arm64::lowerArm64Program(functionDisplay);
  const std::vector<std::uint8_t> functionDisplayExecutable = linkProgram(functionDisplayImage);
  check(read32(functionDisplayExecutable, 12) == 2u, "the function display image is MH_EXECUTE");

  // Float/double arithmetic: the int fast path stays, a Float/Double operand
  // promotes to binary64, a Float result rounds back to binary32, and the
  // comparisons follow the VM's `lessThan` rules.
  const Bytecode numeric = compileSource(
      "print(1.5f + 1.5f == 3.0);\n"
      "print(0.1f + 0.2f == 0.3f);\n"
      "print(0.1 + 0.2 == 0.3);\n"
      "print(0.1f == 0.1);\n"
      "print(1.5f == 1.5);\n"
      "print(1.5 + 1.5 == 3.0);\n"
      "print(1 + 1.5f == 2.5);\n"
      "print(2 * 3 == 6);\n"
      "print(7 % 2.5 == 2.0);\n"
      "print(7.5 % 2 == 1.5);\n"
      "print(1.0 / 4.0 == 0.25);\n"
      "print(1 < 1.5);\n"
      "print(2.0 > 1);\n"
      "print(1.5 <= 1.5);\n"
      "print(1.5 >= 2.5);\n"
      "print(2 == 2.0);\n"
      "print(2 != 2.0);\n"
      "print(-1.5 == -1.5);\n"
      "print(-1.5f == -1.5f);\n");
  const arm64::Arm64Image numericImage = arm64::lowerArm64Program(numeric);
  const std::vector<std::uint8_t> numericExecutable = linkProgram(numericImage);
  check(read32(numericExecutable, 12) == 2u, "the numeric image is MH_EXECUTE");
  // Float/double printing: the shortest round-trip text, the fixed/scientific
  // choice of `std::to_chars`, and the inf/nan/zero special cases.
  const Bytecode floatPrint = compileSource(
      "print(1.5);\n"
      "print(0.1);\n"
      "print(0.1f);\n"
      "print(100.0);\n"
      "print(1e20);\n"
      "print(1e-7);\n"
      "print(-2.5);\n"
      "print(1.0 / 3.0);\n"
      "print(1.0f / 3.0f);\n"
      "print(0.0);\n"
      "print(-0.0);\n"
      "print(1e308 * 10);\n"
      "print(-1e308 * 10);\n"
      "print(1e308 * 10 - 1e308 * 10);\n"
      "print(123456789012345680.0);\n"
      "print(0.000123);\n"
      "print(2.5e-10);\n"
      "print(-0.5f);\n"
      "print(1.25e300);\n");
  const arm64::Arm64Image floatPrintImage = arm64::lowerArm64Program(floatPrint);
  const std::vector<std::uint8_t> floatPrintExecutable = linkProgram(floatPrintImage);
  check(read32(floatPrintExecutable, 12) == 2u, "the float print image is MH_EXECUTE");

  // A wrong arity is a run-time error the callee raises: `f` is a value, so the
  // compile-time call check cannot see it and the prologue's guard must.
  const Bytecode arity = compileSource(
      "fn add(a, b) { return a + b; }\n"
      "let f = add;\n"
      "f(1);\n");
  const arm64::Arm64Image arityImage = arm64::lowerArm64Program(arity);
  const std::vector<std::uint8_t> arityExecutable = linkProgram(arityImage);
  check(read32(arityExecutable, 12) == 2u, "the arity image is MH_EXECUTE");

  // A variadic function packs its extras into a fixed array; the body reads
  // `length` and indexes it. The arity guard accepts `fixed` or more and the
  // message says so.
  const Bytecode variadic = compileSource(
      "fn sum(rest: int...): int {\n"
      "  var total = 0;\n"
      "  var i = 0;\n"
      "  while (i < rest.length) {\n"
      "    total = total + rest[i];\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return total;\n"
      "}\n"
      "fn head(first: int, rest: int...): int { return first + rest.length; }\n"
      "print(sum());\n"
      "print(sum(1));\n"
      "print(sum(1, 2, 3));\n"
      "print(sum(10, 20, 30, 40));\n"
      "print(head(10, 20, 30));\n"
      "print(head(5));\n");
  const arm64::Arm64Image variadicImage = arm64::lowerArm64Program(variadic);
  const std::vector<std::uint8_t> variadicExecutable = linkProgram(variadicImage);
  check(read32(variadicExecutable, 12) == 2u, "the variadic image is MH_EXECUTE");

  const Bytecode variadicArity = compileSource(
      "fn head(first: int, rest: int...): int { return first + rest.length; }\n"
      "let f = head;\n"
      "f();\n");
  const arm64::Arm64Image variadicArityImage = arm64::lowerArm64Program(variadicArity);
  const std::vector<std::uint8_t> variadicArityExecutable = linkProgram(variadicArityImage);
  check(read32(variadicArityExecutable, 12) == 2u, "the variadic arity image is MH_EXECUTE");

  const Bytecode arrays = compileSource(
      "let a = [10, 20, 30];\n"
      "print(a[0]);\n"
      "print(a[2]);\n"
      "print(a[-1]);\n"
      "print(a.length);\n"
      "a[1] = 99;\n"
      "print(a[1]);\n"
      "a[3] = 40;\n"
      "print(a.length);\n"
      "var total = 0;\n"
      "for x in a { total = total + x; }\n"
      "print(total);\n");
  const arm64::Arm64Image arraysImage = arm64::lowerArm64Program(arrays);
  const std::vector<std::uint8_t> arraysExecutable = linkProgram(arraysImage);
  check(read32(arraysExecutable, 12) == 2u, "the array image is MH_EXECUTE");

  const Bytecode maps = compileSource(
      "let m = {\"a\": 1, \"b\": 2};\n"
      "print(m[\"a\"]);\n"
      "print(m[\"b\"]);\n"
      "print(m[\"z\"]);\n"
      "print(m.length);\n"
      "m[\"a\"] = 10;\n"
      "print(m[\"a\"]);\n"
      "m[\"c\"] = 3;\n"
      "print(m.length);\n"
      "var total = 0;\n"
      "for k, v in m { total = total + v; }\n"
      "print(total);\n"
      "print(m.a);\n"
      "m.d = 4;\n"
      "print(m.d);\n"
      "let g = {};\n"
      "g[\"k0\"] = 0;\n"
      "g[\"k1\"] = 2;\n"
      "g[\"k2\"] = 4;\n"
      "g[\"k3\"] = 6;\n"
      "g[\"k4\"] = 8;\n"
      "g[\"k5\"] = 10;\n"
      "g[\"k6\"] = 12;\n"
      "g[\"k7\"] = 14;\n"
      "g[\"k8\"] = 16;\n"
      "g[\"k9\"] = 18;\n"
      "print(g.length);\n"
      "var gs = 0;\n"
      "for k, v in g { gs = gs + v; }\n"
      "print(gs);\n"
      "print(g[\"k9\"]);\n");
  const arm64::Arm64Image mapsImage = arm64::lowerArm64Program(maps);
  const std::vector<std::uint8_t> mapsExecutable = linkProgram(mapsImage);
  check(read32(mapsExecutable, 12) == 2u, "the map image is MH_EXECUTE");

#if defined(__APPLE__) && defined(__aarch64__)
  runImage(helloExecutable, "hello from arm64\n", "the hello program prints its string");
  runImage(arithmeticExecutable, "7\n", "the arithmetic program prints 7");
  runImage(loopExecutable, "0\n1\n2\n", "the loop program prints 0, 1, 2");
  runImage(scalarsExecutable, "true false nil\n3 1 -2\nyes\n",
           "the scalar program prints bools, nil, division and a branch");
  runImage(functionsExecutable, "5\n55\n10\ntrue false\nhi\n25\ntrue false\n1 0\nfalse false\n",
           "the functions program calls, recurses and returns");
  runImage(capturesExecutable, "11\n12\n101\n2\n42\n",
           "the captures program shares cells and keeps a closure alive");
  runImage(functionDisplayExecutable, "<fn add>\n<fn add>\n", "a function value prints <fn name>");
  runImage(numericExecutable,
           "true\ntrue\nfalse\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n"
           "true\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\n",
           "float/double arithmetic matches the VM");
  runImage(floatPrintExecutable,
           "1.5\n0.1\n0.1\n100\n1e+20\n1e-07\n-2.5\n0.3333333333333333\n"
           "0.33333334\n0\n-0\ninf\n-inf\nnan\n123456789012345680\n0.000123\n"
           "2.5e-10\n-0.5\n1.25e+300\n",
           "float/double printing matches the VM");
  runImageFailure(arityExecutable, 70, "add() expects 2 arguments, got 1",
                  "a wrong arity exits 70 with the function's message");
  runImage(variadicExecutable, "0\n1\n6\n100\n12\n5\n", "variadic packing matches the VM");
  runImageFailure(variadicArityExecutable, 70, "head() expects 1 argument or more, got 0",
                  "a variadic arity guard names the minimum and the count");
  runImage(arraysExecutable, "10\n30\n30\n3\n99\n4\n179\n",
           "array literals, indexing, appends and for-in match the VM");
  runImage(mapsExecutable, "1\n2\nnil\n2\n10\n3\n15\n10\n4\n10\n90\n18\n",
           "map literals, keyed access, for key/value and growth match the VM");
#endif
}

int main() {
  testPreludeWords();
  testObjectAndImage();
  testProgram();
#if defined(__APPLE__) && defined(__aarch64__)
  testExecution();
#else
  std::printf("ok: execution skipped (the host cannot run an arm64 image)\n");
#endif
  if (g_failures != 0) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("all arm64 runtime checks passed\n");
  return 0;
}
