// Test for the arm64 runtime prelude and the scalar program lowering (PHASE
// 10.3f.3b/10.3f.3c). It checks the emitted helper/entry words, wraps the text
// in an arm64 `MH_OBJECT`, links a structural `MH_EXECUTE` and verifies that
// the two libSystem calls became stubs. It also compiles a hello, an
// arithmetic, a loop and a bool/nil/branch program through the real front end,
// lowers each to a complete image and links it. On an arm64 macOS host it runs
// every image and checks stdout; on every other host the image cannot execute,
// so only the structure is checked.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <exception>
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

// A passing check says nothing: a failure names the check it broke and the
// run prints a summary, so a green run is one line.
static void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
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

// True when `text` occurs in the image. The position blobs are plain bytes, so
// this is the whole check a host that cannot run the image can make.
static bool containsBytes(const std::vector<std::uint8_t>& b, const std::string& text) {
  return std::search(b.begin(), b.end(), text.begin(), text.end()) != b.end();
}

// The position of the first instruction with `op`, which is the one whose
// position a runtime error from that call reports.
static std::pair<int, int> firstPosition(const Bytecode& proto, OpCode op) {
  for (const Instruction& ins : proto.code) {
    if (ins.op == op) return {ins.line, ins.col};
  }
  return {0, 0};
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

// `aotAbi` asks the compiler to validate the declarations against the AOT
// destination instead of the host's. A C variadic is supported by the x86-64
// ABI, so a host-validated build on an arm64 macOS host refuses it in the front
// end (a `CompileError`) before the arm64 lowerer can refuse it by name -- and
// the refusal under test is the lowerer's.
static Bytecode compileSource(const std::string& source, bool aotAbi = false) {
  auto tokens = lex(source);
  Parser parser(std::move(tokens), "<arm64-runtime-test>");
  auto program = parser.parseProgram();
  Compiler compiler;
  // Every driver compiles with the AOT destination's surface, and the arm64
  // backend then refuses the shapes its thunk cannot marshal at lowering time.
  // Leaving the default here asks with the *host's* capabilities instead, which
  // on Apple Silicon is AAPCS64: the compiler then rejects a variadic
  // `extern "C"` declaration outright, the `CompileError` escapes the fixtures
  // that expect a `LoweringError`, and the whole binary aborts.
  compiler.setAbiCapabilities(ffi::kAotAbiCapabilities);
  compiler.setStrictTypes(false);
  if (aotAbi) compiler.setAbiCapabilities(ffi::kAotAbiCapabilities);
  return compiler.compile(program);
}

// The index of the first word of the first place `seq` appears in `text` in
// order, each word within `window` instructions of the previous one, or
// `text.size() / 4` when it does not. The lowering has no label table in the
// image, so a body is pinned by the instructions it is known to contain.
static std::size_t findWindowSequence(const std::vector<std::uint8_t>& text,
                                      const std::vector<std::uint32_t>& seq, std::size_t window) {
  const std::size_t count = text.size() / 4;
  for (std::size_t start = 0; start < count; ++start) {
    if (read32(text, start * 4) != seq.front()) continue;
    std::size_t at = start;
    bool ok = true;
    for (std::size_t k = 1; k < seq.size() && ok; ++k) {
      std::size_t found = count;
      for (std::size_t i = at + 1; i < count && i <= at + window; ++i) {
        if (read32(text, i * 4) == seq[k]) {
          found = i;
          break;
        }
      }
      if (found == count) {
        ok = false;
      } else {
        at = found;
      }
    }
    if (ok) return start;
  }
  return count;
}

static bool hasWindowSequence(const std::vector<std::uint8_t>& text,
                              const std::vector<std::uint32_t>& seq, std::size_t window) {
  return findWindowSequence(text, seq, window) != text.size() / 4;
}

// The arm64 register file grows upward, so a call's window has `args[i]` at
// `+16*i` -- the opposite of the x86-64 stack window. Both range constructors
// read past `args[0]`, and a downward read would still answer `type()` while
// every use of the bounds read a neighbouring slot, so pin the loads and the
// header stores on every host rather than only where the image runs.
// Source positions (PHASE 10.3g). `oskel_fail` prints `oskel: FILE:LINE:COL: `
// before the message, the same prefix the x86-64 backend and the VM produce.
// The blobs and the two hidden globals exist only when the image carries a
// path, so `--no-source-positions` keeps the image byte for byte; that half is
// checked here on every host, and the rendering half in `testExecution`.
static void testSourcePositions() {
  const Bytecode panic = compileSource("panic(\"boom\");\n");
  const arm64::Arm64Image plain = arm64::lowerArm64Program(panic);
  check(!containsBytes(plain.text, "oskel: "), "an image with no path carries no position prefix");
  const arm64::Arm64Image positioned =
      arm64::lowerArm64Program(panic, DebugSource{"probe.oskl", {}, false});
  check(containsBytes(positioned.text, "oskel: "), "a path interns the position prefix");
  check(containsBytes(positioned.text, "probe.oskl"), "the path travels in the image");
  check(positioned.text.size() > plain.text.size(), "the prefix adds bytes to the image");
  const std::pair<int, int> position = firstPosition(panic, OpCode::CALL);
  check(position.first > 0, "the panic call carries a source position");
}

static void testRangeWindow() {
  const Bytecode range = compileSource("print(type(1..3));\nprint(type(range(1, 4)));\n");
  const std::vector<std::uint8_t> text = arm64::lowerArm64Program(range).text;
  const std::size_t count = text.size() / 4;
  // `args[2]` is the inclusive flag: its tag at +32 and its payload at +40.
  const std::size_t reads =
      findWindowSequence(text,
                         {
                             0xF9400A69u,  // ldr x9, [x19, #16] args[1] tag
                             0xF9400E69u,  // ldr x9, [x19, #24] args[1] payload
                             0xF9401669u,  // ldr x9, [x19, #40] args[2] payload
                         },
                         32);
  check(reads != count, "$range reads its window upward (args[1] at +16, args[2] at +40)");
  check(hasWindowSequence(text,
                          {
                              0xF9000009u,  // str x9, [x0, #0]   start
                              0xF9000409u,  // str x9, [x0, #8]   end
                              0xF9000809u,  // str x9, [x0, #16]  inclusive
                          },
                          16),
        "range stores start/end/inclusive at 0/8/16");
  if (reads == count) return;

  // A body that loads +32 is reading the flag's tag where it wants the value.
  // The +40 read above still satisfies the positive checks, so the layout is
  // only fully pinned with this half.
  std::size_t stray = count;
  for (std::size_t i = reads; i < count && i <= reads + 40; ++i) {
    if (read32(text, i * 4) == 0xF9401269u) {  // ldr x9, [x19, #32]
      stray = i;
      break;
    }
  }
  check(stray == count, "$range never reads the inclusive flag's tag (+32) as its value");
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
// A run that fails at exec time is a code-signature or platform-command
// problem, and the reason is in `codesign`'s verdict rather than in the exit
// status: print it, so a runner's log names the cause instead of a bare signal.
static void diagnose(const char* path) {
  // `--verify` answers "valid on disk"; `-d` is what names the CodeDirectory's
  // flags, which is the datum that separates an image the kernel accepts from
  // one it kills at exec while `codesign` still calls it valid.
  const std::string command = std::string("codesign --verify --strict --verbose=4 '") + path +
                              "' 2>&1; codesign -d --verbose=4 '" + path + "' 2>&1; file '" + path +
                              "'; otool -l '" + path + "' | grep -A4 LC_BUILD_VERSION";
  FILE* pipe = popen(command.c_str(), "r");
  if (pipe == nullptr) return;
  char buffer[256];
  std::size_t n = 0;
  while ((n = fread(buffer, 1, sizeof(buffer), pipe)) > 0) {
    std::printf("  ");
    std::fwrite(buffer, 1, n, stdout);
  }
  std::printf("\n");
  pclose(pipe);
}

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
    if (!ok && WIFSIGNALED(status)) {
      std::printf("  the image died with signal %d\n", WTERMSIG(status));
      diagnose(path);
    }
  }
  unlink(path);
  if (!ok) std::printf("  expected %s, got %s\n", expected.c_str(), output.c_str());
  check(ok, what);
}

static void runImageFailure(const std::vector<std::uint8_t>& image, int expectedCode,
                            const std::string& expected, const char* what,
                            bool prefixOnly = false) {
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
    const bool matched =
        prefixOnly ? output.rfind(expected, 0) == 0 : output.find(expected) != std::string::npos;
    ok = WIFEXITED(status) && WEXITSTATUS(status) == expectedCode && matched;
    if (!ok && WIFSIGNALED(status)) {
      std::printf("  the image died with signal %d\n", WTERMSIG(status));
      diagnose(path);
    }
  }
  unlink(path);
  if (!ok)
    std::printf("  expected exit %d with %s, got %s\n", expectedCode, expected.c_str(),
                output.c_str());
  check(ok, what);
}

#else

// Every fixture still compiles and links on any host; only the run needs an
// arm64 macOS kernel. Keeping the helpers defined means `testExecution` is
// compiled everywhere, so a fixture that stops compiling fails on Linux
// instead of aborting the binary on the one runner that executes it.
static void runImage(const std::vector<std::uint8_t>& image, const std::string& expected,
                     const char* what) {
  (void)image;
  (void)expected;
  (void)what;
}

static void runImageFailure(const std::vector<std::uint8_t>& image, int expectedCode,
                            const std::string& expected, const char* what,
                            bool prefixOnly = false) {
  (void)image;
  (void)expectedCode;
  (void)expected;
  (void)what;
  (void)prefixOnly;
}

#endif

static std::vector<std::uint8_t> linkProgram(const arm64::Arm64Image& lowered) {
  const std::vector<std::uint8_t> object =
      buildRelocatableObject(Target::macArm64(), lowered.text, {}, lowered.externals,
                             lowered.exports, {}, {}, lowered.functions);
  LinkOptions options;
  options.target = Target::macArm64();
  std::vector<LinkInput> inputs = {{"object", object}};
  return linkMachOExecutable(inputs, options);
}

// The `extern "C"` fixture: an int, a string argument, a `cstring` return and a
// double, all against libSystem symbols every macOS runner exports.
static const char* const kExternSource =
    "extern \"C\" {\n"
    "  fn abs(x: int): int;\n"
    "  fn strlen(s: cstring): int;\n"
    "  fn getenv(name: cstring): cstring;\n"
    "  fn sqrt(x: double): double;\n"
    "}\n"
    "print(abs(-7), abs(7));\n"
    "print(strlen(\"hello\"), strlen(\"\"));\n"
    "print(type(getenv(\"PATH\")));\n"
    "print(getenv(\"OSKEL_NO_SUCH_VARIABLE\") == nil);\n"
    "print(sqrt(2.0) > 1.41);\n";

// The container fixture: the shapes `print`/`str` bracket, including the
// escapes and the ellipsis a cycle-less nest reaches at depth 8.
[[maybe_unused]] static const char* const kContainerSource =
    "print([1, \"a\", nil, true, 1.5]);\n"
    "print({\"a\": [1, 2], \"b\": nil});\n"
    "print([]);\n"
    "print({});\n"
    "print(str([1, 2]));\n"
    "print([\"q\\\"uote\", \"tab\\there\"]);\n"
    "print([[[[[[[[[[1]]]]]]]]]]);\n"
    "print(\"a,b,,c\".split(\",\"));\n";

// The failure fixtures: each program raises on its first statement, so the
// expected text is the one `oskel_fail` writes.
[[maybe_unused]] static const char* const kPanicSource = "panic(\"boom\");\n";
[[maybe_unused]] static const char* const kPanicErrorSource = "panic(error(\"deep\", 7));\n";
[[maybe_unused]] static const char* const kAssertSource = "assert(false, \"nope\");\n";
[[maybe_unused]] static const char* const kNonNullSource = "let x = nil;\nprint(x!!);\n";

// The map-key fixture: the literal/index form renders a non-string key and
// escapes a string that begins with the tag byte.
[[maybe_unused]] static const char* const kMapKeySource =
    "let m = {};\n"
    "m[1] = \"one\";\n"
    "m[true] = \"yes\";\n"
    "m[1.5] = \"half\";\n"
    "m[2.0] = \"two\";\n"
    "m[nil] = \"none\";\n"
    "m[[1, 2]] = \"pair\";\n"
    "print(m);\n"
    "print(m[1], m[true], m[1.5], m[2.0], m[nil], m[[1, 2]]);\n"
    "print(m[\"1\"], m[2], len(m));\n"
    "let tagged = chr(1) + \"i1\";\n"
    "let escaped = {};\n"
    "escaped[tagged] = 7;\n"
    "print(escaped[tagged], len(escaped));\n"
    "for k in m { print(k); }\n";

// The range fixture: construction, rendering, `len`/`length`, the structural
// equality and iteration in both directions.
[[maybe_unused]] static const char* const kRangeSource =
    "print(1..3, 1..=3, 5..1);\n"
    "print(len(1..=3), len(1..3), (1..=3).length);\n"
    "print(range(3), range(2, 5));\n"
    "print(1..3 == 1..3, 1..3 == 1..=3, str(2..=4), type(1..2));\n"
    "var total = 0;\n"
    "for i in 0..5 { total = total + i; }\n"
    "print(total);\n"
    "for i in 0..=3 { print(i); }\n"
    "for i in 5..0 { print(i); }\n"
    "for i in 3..=0 { print(i); }\n";

// The bit casts: `doubleBits`/`bitsDouble` move the binary64 pattern and
// `floatBits`/`bitsFloat` narrow to binary32 and widen back.
[[maybe_unused]] static const char* const kBitCastSource =
    "print(doubleBits(1.5), bitsDouble(doubleBits(1.5)));\n"
    "print(floatBits(1.5), bitsFloat(floatBits(1.5)));\n"
    "print(doubleBits(0.0), doubleBits(-0.0), doubleBits(1.0));\n"
    "print(floatBits(0.1), bitsFloat(floatBits(0.1)));\n"
    "print(type(bitsFloat(1069547520)), bitsFloat(1069547520));\n"
    "print(floatBits(1.0e30), floatBits(-2.5f));\n";

// The bit casts' argument errors: each quotes the VM's own sentence.
[[maybe_unused]] static const char* const kDoubleBitsTypeSource = "print(doubleBits(\"x\"));\n";
[[maybe_unused]] static const char* const kBitsDoubleTypeSource = "print(bitsDouble(1.5));\n";
[[maybe_unused]] static const char* const kFloatBitsTypeSource = "print(floatBits(1));\n";
[[maybe_unused]] static const char* const kBitsFloatTypeSource = "print(bitsFloat(\"x\"));\n";
[[maybe_unused]] static const char* const kBitCastAritySource = "print(bitsFloat(1, 2));\n";

// The pointer builtins: a `Ptr` is a header plus the bytes it owns, `free`
// retires the handle, and the arena pair answers the VM's 0/no-op shape.
[[maybe_unused]] static const char* const kPointerSource =
    "let cs = cstring(\"hi\");\n"
    "print(type(cs), byteLen(cs), cstr(cs));\n"
    "print(byteLen(cstring(\"\")), byteLen(cstring(\"abc\")));\n"
    "let buf = buffer(3);\n"
    "print(type(buf), byteLen(buf), buf);\n"
    "print(storeByte(buf, 0, 65), storeByte(buf, 2, 66));\n"
    "print(loadByte(buf, 0), loadByte(buf, 2), cstr(buf));\n"
    "let borrowed = bufferPtrAt(buf, 1);\n"
    "print(type(borrowed), byteLen(borrowed));\n"
    "print(type(intToPtr(9)), ptrToInt(intToPtr(9)));\n"
    "print(free(cs), free(buf), cstr(cstring(\"z\")));\n";

[[maybe_unused]] static const char* const kArenaSource =
    "let m = arenaMark();\n"
    "print(m, type(arenaRelease(m)));\n"
    "print(type(arenaMark()), len([1, 2, 3]));\n";

// The pointer builtins' argument and lifetime errors, word for word.
[[maybe_unused]] static const char* const kCstringTypeSource = "print(cstring(1));\n";
[[maybe_unused]] static const char* const kBufferNegativeSource = "print(buffer(-1));\n";
[[maybe_unused]] static const char* const kLoadByteRangeSource = "print(loadByte(buffer(2), 9));\n";
[[maybe_unused]] static const char* const kLoadByteVoidSource =
    "print(loadByte(intToPtr(7), 0));\n";
[[maybe_unused]] static const char* const kStoreByteCStringSource =
    "print(storeByte(cstring(\"a\"), 0, 1));\n";
[[maybe_unused]] static const char* const kBufferPtrAtRangeSource =
    "print(bufferPtrAt(buffer(1), 5));\n";
[[maybe_unused]] static const char* const kCstrTypeSource = "print(cstr(5));\n";
[[maybe_unused]] static const char* const kFreeTwiceSource =
    "let c = cstring(\"a\");\nfree(c);\nfree(c);\n";
[[maybe_unused]] static const char* const kFreedByteLenSource =
    "let c = cstring(\"a\");\nfree(c);\nprint(byteLen(c));\n";
[[maybe_unused]] static const char* const kArenaMarkAritySource = "print(arenaMark(1));\n";
[[maybe_unused]] static const char* const kArenaReleaseTypeSource = "print(arenaRelease(\"x\"));\n";

static void testExecution() {
  const arm64::RuntimePrelude prelude = arm64::emitRuntimePrelude("hello\n");
  const std::vector<std::uint8_t> object = buildRelocatableObject(
      Target::macArm64(), prelude.text, {}, prelude.externals, prelude.exports);
  LinkOptions options;
  options.target = Target::macArm64();
  std::vector<LinkInput> inputs = {{"object", object}};
  const std::vector<std::uint8_t> image = linkMachOExecutable(inputs, options);
  runImage(image, "hello\n", "the prelude image writes its message");

  // The `extern "C"` thunks against the real libSystem: an int, a string
  // argument, a `cstring` return (with its NULL and its `type`), and a double.
  const arm64::Arm64Image externImage = arm64::lowerArm64Program(compileSource(kExternSource));
  runImage(linkProgram(externImage), "7 7\n5 0\ncstring\ntrue\ntrue\n",
           "the extern thunk image matches the VM");

  // `print`/`str` of a container: the brackets, the quoted strings, the nested
  // shapes, the empty ones and the depth-8 ellipsis, all as the VM writes them.
  const arm64::Arm64Image containerImage =
      arm64::lowerArm64Program(compileSource(kContainerSource));
  runImage(linkProgram(containerImage),
           "[1, \"a\", nil, true, 1.5]\n"
           "{\"a\": [1, 2], \"b\": nil}\n"
           "[]\n"
           "{}\n"
           "[1, 2]\n"
           "[\"q\\\"uote\", \"tab\\there\"]\n"
           "[[[[[[[[[...]]]]]]]]]\n"
           "[\"a\", \"b\", \"\", \"c\"]\n",
           "the container image matches the VM");

  // A range: construction (`..`, `..=`, `range`), the rendering, `len`/`length`,
  // the structural equality and iteration in both directions, inclusive or not,
  // all as the VM answers them.
  const arm64::Arm64Image rangeImage = arm64::lowerArm64Program(compileSource(kRangeSource));
  runImage(linkProgram(rangeImage),
           "1..3 1..=3 5..1\n"
           "3 2 3\n"
           "0..3 2..5\n"
           "true false 2..=4 range\n"
           "10\n"
           "0\n1\n2\n3\n"
           "5\n4\n3\n2\n1\n"
           "3\n2\n1\n0\n",
           "the range image matches the VM");

  // A map's literal/index key: a non-string key is rendered through `str`, so
  // `{1: ...}` and `{"1": ...}` name one entry, and a string that begins with
  // the tag byte is escaped so a literal can never be read as a tagged key.
  const arm64::Arm64Image mapKeyImage = arm64::lowerArm64Program(compileSource(kMapKeySource));
  runImage(linkProgram(mapKeyImage),
           "{\"1\": \"one\", \"true\": \"yes\", \"1.5\": \"half\", \"2\": \"two\", "
           "\"nil\": \"none\", \"[1, 2]\": \"pair\"}\n"
           "one yes half two none pair\n"
           "one two 6\n"
           "7 1\n"
           "1\ntrue\n1.5\n2\nnil\n[1, 2]\n",
           "the map-key image matches the VM");

  // The bit casts, then their argument errors.
  const arm64::Arm64Image bitCastImage = arm64::lowerArm64Program(compileSource(kBitCastSource));
  runImage(linkProgram(bitCastImage),
           "4609434218613702656 1.5\n"
           "1069547520 1.5\n"
           "0 -9223372036854775808 4607182418800017408\n"
           "1036831949 0.1\n"
           "float 1.5\n"
           "1900671690 3223322624\n",
           "the bit-cast image matches the VM");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kDoubleBitsTypeSource))), 70,
                  "doubleBits() expects a float or double argument, got 'string'",
                  "doubleBits quotes the argument type");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kBitsDoubleTypeSource))), 70,
                  "bitsDouble() expects an integer argument, got 'double'",
                  "bitsDouble quotes the argument type");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kFloatBitsTypeSource))), 70,
                  "floatBits() expects a float or double argument, got 'int'",
                  "floatBits quotes the argument type");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kBitsFloatTypeSource))), 70,
                  "bitsFloat() expects an integer argument, got 'string'",
                  "bitsFloat quotes the argument type");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kBitCastAritySource))), 70,
                  "bitsFloat() expects 1 argument, got 2", "a bit cast reports its arity");

  // The pointer builtins and the arena pair, then their failure paths.
  runImage(linkProgram(arm64::lowerArm64Program(compileSource(kPointerSource))),
           "cstring 2 hi\n"
           "0 3\n"
           "ptr 3 <ptr>\n"
           "nil nil\n"
           "65 66 AB\n"
           "ptr 0\n"
           "ptr 9\n"
           "nil nil z\n",
           "the pointer image matches the VM");
  runImage(linkProgram(arm64::lowerArm64Program(compileSource(kArenaSource))), "0 nil\nint 3\n",
           "the arena pair answers the VM's 0 and no-op");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kCstringTypeSource))), 70,
                  "cstring() expects a string argument, got 'int'",
                  "cstring quotes the argument type");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kBufferNegativeSource))), 70,
                  "buffer() size must not be negative", "buffer rejects a negative size");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kLoadByteRangeSource))), 70,
                  "loadByte() index 9 is out of range", "loadByte names the index it rejected");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kLoadByteVoidSource))), 70,
                  "loadByte() needs a cstring or buffer", "loadByte rejects a void handle");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kStoreByteCStringSource))), 70,
                  "storeByte() needs a buffer (a cstring is read-only)",
                  "storeByte rejects a cstring");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kBufferPtrAtRangeSource))), 70,
                  "bufferPtrAt() offset is out of range",
                  "bufferPtrAt reports an offset out of range");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kCstrTypeSource))), 70,
                  "cstr() expects a pointer argument, got 'int'", "cstr quotes the argument type");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kFreeTwiceSource))), 70,
                  "free() used a pointer after it was freed", "a second free is rejected");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kFreedByteLenSource))), 70,
                  "byteLen() used a pointer after it was freed", "a reader rejects a freed handle");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kArenaMarkAritySource))), 70,
                  "arenaMark() expects 0 arguments, got 1", "arenaMark reports its arity");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kArenaReleaseTypeSource))), 70,
                  "arenaRelease() expects an integer argument, got 'string'",
                  "arenaRelease quotes the argument type");

  // The failure paths: `panic` renders its argument (a string's bytes, an
  // error value's message), `assert` names its own message, and `!!` reports
  // the VM's sentence -- each through `oskel_fail` with exit 70.
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kPanicSource))), 70, "boom",
                  "panic reports its argument");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kPanicErrorSource))), 70,
                  "deep", "panic reports an error value's message");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kAssertSource))), 70, "nope",
                  "assert reports its message");
  runImageFailure(linkProgram(arm64::lowerArm64Program(compileSource(kNonNullSource))), 70,
                  "unexpected nil (non-null assertion '!!' failed)",
                  "the non-null assertion reports the VM's sentence");

  // The position prefix (PHASE 10.3g): the line and column come from the same
  // instruction metadata the VM draws its caret from, so the expected text is
  // read out of the bytecode instead of being hard-coded here.
  const Bytecode panicProto = compileSource(kPanicSource);
  const std::pair<int, int> at = firstPosition(panicProto, OpCode::CALL);
  const std::string prefix =
      "oskel: probe.oskl:" + std::to_string(at.first) + ":" + std::to_string(at.second) + ": ";
  const std::vector<std::uint8_t> positionedImage =
      linkProgram(arm64::lowerArm64Program(panicProto, DebugSource{"probe.oskl", {}, false}));
  runImageFailure(positionedImage, 70, prefix, "a runtime error starts with its source position",
                  true);
  runImageFailure(positionedImage, 70, "boom", "the message follows the position prefix");

  // The arity guard is a second body (`oskel_arity_fail`) and prints the same
  // prefix. A direct call is checked by the compiler, so the call goes through
  // a value of unknown type, which is the only way to reach the run-time guard.
  const Bytecode arityProto = compileSource(
      "fn add(a: int, b: int): int {\n  return a + b;\n}\nlet g = add;\nprint(g(1));\n");
  const std::pair<int, int> arityAt = firstPosition(arityProto, OpCode::CALL);
  const std::string arityPrefix = "oskel: probe.oskl:" + std::to_string(arityAt.first) + ":" +
                                  std::to_string(arityAt.second) + ": ";
  runImageFailure(
      linkProgram(arm64::lowerArm64Program(arityProto, DebugSource{"probe.oskl", {}, false})), 70,
      arityPrefix, "an arity error starts with its source position", true);
}

static std::string cStringAt(const std::vector<std::uint8_t>& b, std::size_t off) {
  std::string s;
  while (off < b.size() && b[off] != 0) s.push_back(static_cast<char>(b[off++]));
  return s;
}

// The undefined symbols of a Mach-O object: one per import its relocations name.
static std::vector<std::string> undefinedSymbols(const std::vector<std::uint8_t>& object) {
  std::vector<std::string> names;
  const std::size_t symtab = findCommand(object, 0x2);  // LC_SYMTAB
  if (symtab == 0) return names;
  const std::uint32_t symoff = read32(object, symtab + 8);
  const std::uint32_t nsyms = read32(object, symtab + 12);
  const std::uint32_t stroff = read32(object, symtab + 16);
  for (std::uint32_t i = 0; i < nsyms; ++i) {
    const std::size_t base = symoff + i * 16u;
    if ((object[base + 4] & 0x0Eu) != 0) continue;  // not N_UNDF
    std::string name = cStringAt(object, stroff + read32(object, base));
    if (!name.empty()) names.push_back(std::move(name));  // index 0 is the null symbol
  }
  return names;
}

static void testExternThunks() {
  const arm64::Arm64Image image = arm64::lowerArm64Program(compileSource(kExternSource));
  const std::vector<std::uint8_t> object = buildRelocatableObject(
      Target::macArm64(), image.text, {}, image.externals, image.exports, {}, {}, image.functions);
  const std::vector<std::string> imports = undefinedSymbols(object);
  const auto importsName = [&imports](const char* name) {
    return std::find(imports.begin(), imports.end(), name) != imports.end();
  };
  check(importsName("_abs"), "the object imports abs");
  check(importsName("_strlen"), "the object imports strlen");
  check(importsName("_getenv"), "the object imports getenv");
  check(importsName("_sqrt"), "the object imports sqrt");
  check(importsName("_malloc"), "the object imports malloc for the result boxes");

  // One `bl` per declaration reaches a stub: the thunk is what the program
  // calls, and the symbol is what the thunk calls.
  const std::vector<std::uint8_t> executable = linkProgram(image);
  const Section text = findSection(executable, "__TEXT", "__text");
  const Section stubs = findSection(executable, "__TEXT", "__stubs");
  check(text.found && stubs.found, "the extern image has __text and __stubs");
  if (text.found && stubs.found) {
    check(stubs.size == imports.size() * 12u, "the extern image has one stub per import");
    const char* wanted[] = {"abs", "strlen", "getenv", "sqrt"};
    for (const char* symbol : wanted) {
      bool reaches = false;
      for (const ExternalRef& ref : image.externals) {
        if (ref.symbol != symbol) continue;
        const std::uint32_t word = read32(executable, text.offset + ref.patchAt);
        std::int64_t imm = static_cast<std::int64_t>(word & 0x03FFFFFFu);
        if (imm & 0x02000000) imm -= 0x04000000;
        const std::int64_t target = static_cast<std::int64_t>(text.addr + ref.patchAt) + imm * 4;
        if (target >= static_cast<std::int64_t>(stubs.addr) &&
            target < static_cast<std::int64_t>(stubs.addr + stubs.size)) {
          reaches = true;
        }
      }
      check(reaches, symbol == std::string("abs")      ? "bl abs reaches a stub"
                     : symbol == std::string("strlen") ? "bl strlen reaches a stub"
                     : symbol == std::string("getenv") ? "bl getenv reaches a stub"
                                                       : "bl sqrt reaches a stub");
    }
  }

  // A shape the thunk cannot marshal is refused by name when the program calls
  // it, and an unused declaration stays harmless.
  // A `std::exception` rather than `LoweringError`: an uncaught exception
  // aborts the whole binary and hides every check after this one, which is what
  // a front-end refusal did on the arm64 runner.
  bool refused = false;
  try {
    arm64::lowerArm64Program(compileSource(
        "extern \"C\" {\n  fn printf(fmt: cstring, ...): int;\n}\nprint(printf(\"hi\"));\n", true));
  } catch (const std::exception& error) {
    refused = std::string(error.what()).find("C variadic") != std::string::npos;
  }
  check(refused, "a used C variadic is refused by name");
  bool unusedBuilds = true;
  try {
    arm64::lowerArm64Program(compileSource(
        "extern \"C\" {\n  fn printf(fmt: cstring, ...): int;\n}\nprint(\"no call\");\n", true));
  } catch (const std::exception&) {
    unusedBuilds = false;
  }
  check(unusedBuilds, "an unused variadic declaration stays harmless");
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
  const Bytecode withFunction =
      compileSource("fn add(a: int, b: int): int { return a + b; }\nprint(add(1, 2));\n");
  const arm64::Arm64Image functionImage = arm64::lowerArm64Program(withFunction);
  check(functionImage.functions.size() == 1, "the image records the lowered function");
  if (functionImage.functions.size() == 1) {
    const Arm64Function& f = functionImage.functions.front();
    check(f.start < f.end, "the recorded function has a non-empty range");
    check(f.end <= functionImage.text.size(), "the recorded range stays inside __text");
    check(f.frame, "a function body with locals records a frame");
  }
  check(helloImage.exports.size() == 1 && helloImage.exports[0].name == "main",
        "the hello program exports main");
  // The *set* of libSystem symbols, not the number of relocation entries: a
  // helper that calls `malloc` twice adds an entry without adding a dependency,
  // and a new name is what would change the image's portability.
  {
    std::vector<std::string> imported;
    for (const ExternalRef& ref : helloImage.externals) imported.push_back(ref.symbol);
    std::sort(imported.begin(), imported.end());
    imported.erase(std::unique(imported.begin(), imported.end()), imported.end());
    const std::vector<std::string> expected = {"exit",   "fmod",   "malloc", "snprintf",
                                               "strtod", "strtof", "write"};
    check(imported == expected, "the hello program imports only the libSystem symbols it needs");
  }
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

  const Bytecode strings = compileSource(
      "print(\"ab\" + \"cd\");\n"
      "print(\"h\xC3\xA9llo\".length);\n"
      "print(\"h\xC3\xA9llo\".byteLength);\n"
      "print(\"abc\"[1]);\n"
      "print(\"h\xC3\xA9llo\"[1]);\n"
      "print(\"abc\"[-1]);\n"
      "for c in \"h\xC3\xA9llo\" { print(c); }\n"
      "print(\"a\" < \"b\");\n"
      "print(\"b\" <= \"a\");\n"
      "print(\"abc\" == \"abc\");\n"
      "var s = \"foo\";\n"
      "s = s + \"bar\";\n"
      "print(s);\n"
      "print(\"a\" + \"b\" + \"c\");\n");
  const arm64::Arm64Image stringsImage = arm64::lowerArm64Program(strings);
  const std::vector<std::uint8_t> stringsExecutable = linkProgram(stringsImage);
  check(read32(stringsExecutable, 12) == 2u, "the string image is MH_EXECUTE");

  const Bytecode toString = compileSource(
      "print(str(42));\n"
      "print(str(-7));\n"
      "print(str(1.5));\n"
      "print(str(2.0));\n"
      "print(str(0.1));\n"
      "print(str(true));\n"
      "print(str(nil));\n"
      "print(str(\"hi\"));\n"
      "print(\"x\" + str(3));\n"
      "let n = 3;\n"
      "print(\"n=${n}\");\n"
      "fn f(): int { return 1; }\n"
      "print(str(f));\n");
  const arm64::Arm64Image toStringImage = arm64::lowerArm64Program(toString);
  const std::vector<std::uint8_t> toStringExecutable = linkProgram(toStringImage);
  // `int`/`float` follow the VM's own parse: the base comes from the literal
  // prefix (`0x`/`0b`/`0o`, never `strtoll`'s octal guess for "010"), the text
  // is trimmed, and a non-finite text is kept only when it is spelled out.
  const Bytecode conversions = compileSource(
      "print(bool(0));\n"
      "print(bool(nil));\n"
      "print(bool(false));\n"
      "print(bool(\"\"));\n"
      "print(isError(1));\n"
      "print(int(2.9));\n"
      "print(int(-2.9));\n"
      "print(int(true));\n"
      "print(int(\"42\"));\n"
      "print(int(\"  -7 \"));\n"
      "print(int(\"0x1f\"));\n"
      "print(int(\"0b101\"));\n"
      "print(int(\"0o17\"));\n"
      "print(int(\"010\"));\n"
      "print(int(\"+9\"));\n"
      "print(int(1.5f));\n"
      "print(int(\"9223372036854775807\"));\n"
      "print(float(2) == 2.0);\n"
      "print(float(true) == 1.0);\n"
      "print(float(\"1.5\") == 1.5);\n"
      "print(float(\"INFINITY\") > 1e308);\n"
      "print(float(\"NaN\") != float(\"NaN\"));\n"
      "print(float(2.5f) == 2.5);\n");
  const arm64::Arm64Image conversionsImage = arm64::lowerArm64Program(conversions);
  const std::vector<std::uint8_t> conversionsExecutable = linkProgram(conversionsImage);
  check(read32(conversionsExecutable, 12) == 2u, "the conversions image is MH_EXECUTE");
  const Bytecode conversionTypeError = compileSource("print(int(nil));\n");
  const arm64::Arm64Image conversionTypeErrorImage = arm64::lowerArm64Program(conversionTypeError);
  const std::vector<std::uint8_t> conversionTypeErrorExecutable =
      linkProgram(conversionTypeErrorImage);
  const Bytecode conversionTextError = compileSource("print(float(\"1e300\"));\n");
  const arm64::Arm64Image conversionTextErrorImage = arm64::lowerArm64Program(conversionTextError);
  const std::vector<std::uint8_t> conversionTextErrorExecutable =
      linkProgram(conversionTextErrorImage);
  check(read32(toStringExecutable, 12) == 2u, "the str image is MH_EXECUTE");
  const Bytecode slices = compileSource(
      "let a = [10, 20, 30, 40, 50];\n"
      "let r1 = a[1:3];\n"
      "print(r1.length);\n"
      "print(r1[0]);\n"
      "print(r1[1]);\n"
      "let r2 = a[::-1];\n"
      "print(r2.length);\n"
      "print(r2[0]);\n"
      "print(r2[4]);\n"
      "let r3 = a[::2];\n"
      "print(r3.length);\n"
      "print(r3[0]);\n"
      "print(r3[1]);\n"
      "print(r3[2]);\n"
      "let r4 = a[-2:];\n"
      "print(r4.length);\n"
      "print(r4[0]);\n"
      "print(r4[1]);\n"
      "let s = \"hello\";\n"
      "print(s[1:3]);\n"
      "print(s[:2]);\n"
      "print(s[2:]);\n"
      "print(s[-2:]);\n"
      "print(s[::-1]);\n"
      "print(s[::2]);\n");
  const arm64::Arm64Image slicesImage = arm64::lowerArm64Program(slices);
  const std::vector<std::uint8_t> slicesExecutable = linkProgram(slicesImage);
  check(read32(slicesExecutable, 12) == 2u, "the slice image is MH_EXECUTE");
  const Bytecode methods = compileSource(
      "let s = \"hello world\";\n"
      "print(s.contains(\"world\"));\n"
      "print(s.contains(\"xyz\"));\n"
      "print(s.startsWith(\"hell\"));\n"
      "print(s.endsWith(\"world\"));\n"
      "print(s.indexOf(\"world\"));\n"
      "print(s.indexOf(\"o\"));\n"
      "print(\"h\xC3\xA9llo\".indexOf(\"llo\"));\n");
  const arm64::Arm64Image methodsImage = arm64::lowerArm64Program(methods);
  const std::vector<std::uint8_t> methodsExecutable = linkProgram(methodsImage);
  check(read32(methodsExecutable, 12) == 2u, "the string methods image is MH_EXECUTE");

  // The case/split/pad surface shares the byte and code-point helpers above:
  // `upper`/`lower` map through the same Unicode runs the VM reads, `split`
  // has the VM's whitespace, separator and empty-separator shapes, `lines`
  // drops one trailing `\r` and no trailing empty line, and `pad*` cycles the
  // fill's code points. The expected text is the VM's own output.
  const Bytecode stringCases = compileSource(
      "fn show(items: any): void {\n"
      "  print(items.length);\n"
      "  var i = 0;\n"
      "  while (i < items.length) {\n"
      "    print(items[i]);\n"
      "    i += 1;\n"
      "  }\n"
      "}\n"
      "print(\"Hello, World\".upper());\n"
      "print(\"Hello, World\".lower());\n"
      "show(\"a,b,,c\".split(\",\"));\n"
      "show(\"\".split(\",\"));\n"
      "show(\"  a  b \".split());\n"
      "show(\"\".split());\n"
      "print(\"\xCE\xB1\xCE\xB2\xCE\xB3\".upper());\n"
      "print(\"\xCE\x91\xCE\x92\xCE\x93\".lower());\n"
      "show(\"a\\r\\nb\\nc\".lines());\n"
      "show(\"a\\n\\nb\\n\".lines());\n"
      "print(\"banana\".replace(\"an\", \"AN\"));\n"
      "print(\"banana\".replaceFirst(\"an\", \"AN\"));\n"
      "print(\"x\".padStart(5));\n"
      "print(\"x\".padStart(5, \"ab\"));\n"
      "print(\"x\".padEnd(5, \"\xCE\xB1\xCE\xB2\"));\n");
  const arm64::Arm64Image stringCasesImage = arm64::lowerArm64Program(stringCases);
  const std::vector<std::uint8_t> stringCasesExecutable = linkProgram(stringCasesImage);
  check(read32(stringCasesExecutable, 12) == 2u, "the string case/split image is MH_EXECUTE");
  const Bytecode stringEdges = compileSource(
      "print(\"aaa\".replace(\"a\", \"\"));\n"
      "print(\"abc\".replace(\"abc\", \"xy\"));\n"
      "print(\"abc\".replace(\"b\", \"\"));\n"
      "print(\"abc\".replaceFirst(\"z\", \"y\"));\n"
      "print(\"abc\".replaceFirst(\"b\", \"zz\"));\n"
      "print(\"\xC4\xB1\".upper());\n"
      "print(\"\xC3\x9F\".upper());\n"
      "print(\"\xC7\x86\".upper());\n"
      "print(\"\xCE\xA3\".lower());\n"
      "print(\"\xCF\x82\".upper());\n"
      "print(\"x\".padStart(1));\n"
      "print(\"x\".padStart(0));\n"
      "print(\"\".padStart(3, \"ab\"));\n"
      "fn show(items: any): void {\n"
      "  print(items.length);\n"
      "  var i = 0;\n"
      "  while (i < items.length) {\n"
      "    print(items[i]);\n"
      "    i += 1;\n"
      "  }\n"
      "}\n"
      "show(\"a,\".split(\",\"));\n"
      "show(\",a\".split(\",\"));\n"
      "show(\"a\".split(\"a\"));\n"
      "show(\"a b  c\".split());\n"
      "show(\"\\n\".lines());\n"
      "show(\"\\r\\n\".lines());\n"
      "show(\"\".lines());\n"
      "show(\"a\\r\\n\".lines());\n");
  const arm64::Arm64Image stringEdgesImage = arm64::lowerArm64Program(stringEdges);
  const std::vector<std::uint8_t> stringEdgesExecutable = linkProgram(stringEdgesImage);
  check(read32(stringEdgesExecutable, 12) == 2u, "the string edge image is MH_EXECUTE");
  const Bytecode replaceEmpty = compileSource("\"abc\".replace(\"\", \"x\");\n");
  const arm64::Arm64Image replaceEmptyImage = arm64::lowerArm64Program(replaceEmpty);
  const std::vector<std::uint8_t> replaceEmptyExecutable = linkProgram(replaceEmptyImage);
  check(read32(replaceEmptyExecutable, 12) == 2u, "the empty search text image is MH_EXECUTE");
  const Bytecode padEmpty = compileSource("\"x\".padStart(3, \"\");\n");
  const arm64::Arm64Image padEmptyImage = arm64::lowerArm64Program(padEmpty);
  const std::vector<std::uint8_t> padEmptyExecutable = linkProgram(padEmptyImage);
  check(read32(padEmptyExecutable, 12) == 2u, "the empty fill image is MH_EXECUTE");
  const Bytecode splitArity = compileSource("\"a\".split(\"a\", 1);\n");
  const arm64::Arm64Image splitArityImage = arm64::lowerArm64Program(splitArity);
  const std::vector<std::uint8_t> splitArityExecutable = linkProgram(splitArityImage);
  check(read32(splitArityExecutable, 12) == 2u, "the split arity image is MH_EXECUTE");

  // Every argument error quotes the VM's own wording: the method, the expected
  // shape and the actual type, which the type-name helper renders from the tag.
  const auto failureImage = [](const char* source) {
    const Bytecode code = compileSource(source);
    return linkProgram(arm64::lowerArm64Program(code));
  };
  const std::vector<std::uint8_t> containsTypeExecutable = failureImage("\"a\".contains(1);\n");
  check(read32(containsTypeExecutable, 12) == 2u, "the contains type image is MH_EXECUTE");
  const std::vector<std::uint8_t> repeatTypeExecutable = failureImage("\"a\".repeat(\"x\");\n");
  check(read32(repeatTypeExecutable, 12) == 2u, "the repeat type image is MH_EXECUTE");
  const std::vector<std::uint8_t> substrTypeExecutable = failureImage("\"a\".substr(0, \"x\");\n");
  check(read32(substrTypeExecutable, 12) == 2u, "the substr type image is MH_EXECUTE");
  const std::vector<std::uint8_t> padFillTypeExecutable = failureImage("\"a\".padStart(3, 1);\n");
  check(read32(padFillTypeExecutable, 12) == 2u, "the pad fill type image is MH_EXECUTE");
  const std::vector<std::uint8_t> splitTypeExecutable = failureImage("\"a\".split(1);\n");
  check(read32(splitTypeExecutable, 12) == 2u, "the split type image is MH_EXECUTE");
  const std::vector<std::uint8_t> charsArityExecutable = failureImage("\"a\".chars(1);\n");
  check(read32(charsArityExecutable, 12) == 2u, "the chars arity image is MH_EXECUTE");
  const std::vector<std::uint8_t> substrArityExecutable = failureImage("\"a\".substr();\n");
  check(read32(substrArityExecutable, 12) == 2u, "the substr arity image is MH_EXECUTE");

  // The `Core` builtins the fixture file exercises only on the happy path: the
  // type-name table, its map branch and the three argument tails.
  const Bytecode coreBuiltins = compileSource(
      "print(type(1));\n"
      "print(type(\"a\"));\n"
      "print(type([1]));\n"
      "print(type({}));\n"
      "print(type(nil));\n"
      "print(type(true));\n"
      "print(type(1.5));\n"
      "print(len(\"h\xC3\xA9llo\"));\n"
      "print(len([1, 2, 3]));\n"
      "print(len({\"a\": 1}));\n"
      "print(ord(\"A\"));\n"
      "print(ord(\"\xE2\x82\xAC\"));\n"
      "print(chr(65));\n"
      "print(chr(8364));\n");
  const arm64::Arm64Image coreBuiltinsImage = arm64::lowerArm64Program(coreBuiltins);
  const std::vector<std::uint8_t> coreBuiltinsExecutable = linkProgram(coreBuiltinsImage);
  check(read32(coreBuiltinsExecutable, 12) == 2u, "the core builtins image is MH_EXECUTE");
  const std::vector<std::uint8_t> ordTypeExecutable = failureImage("ord(1);\n");
  check(read32(ordTypeExecutable, 12) == 2u, "the ord type image is MH_EXECUTE");
  const std::vector<std::uint8_t> lenTypeExecutable = failureImage("len(1.5);\n");
  check(read32(lenTypeExecutable, 12) == 2u, "the len type image is MH_EXECUTE");
  const std::vector<std::uint8_t> chrTypeExecutable = failureImage("chr(\"x\");\n");
  check(read32(chrTypeExecutable, 12) == 2u, "the chr type image is MH_EXECUTE");
  const std::vector<std::uint8_t> ordSingleExecutable = failureImage("ord(\"ab\");\n");
  check(read32(ordSingleExecutable, 12) == 2u, "the ord single-character image is MH_EXECUTE");

  // `std.math` (PHASE 10.3f.4): the ten numeric builtins, `double()` in each
  // form it accepts and the Oskel layer over them. The fixture declares the
  // bindings itself, because this harness compiles without a module resolver;
  // the names are the ones `std/math.oskl` declares, so the seeded bodies are
  // the ones the module reaches.
  const Bytecode math = compileSource(
      "native fn sqrt(x: double): double;\n"
      "native fn floor(x: double): double;\n"
      "native fn ceil(x: double): double;\n"
      "native fn round(x: double): double;\n"
      "native fn pow(base: double, exponent: double): double;\n"
      "native fn log(x: double): double;\n"
      "native fn exp(x: double): double;\n"
      "native fn sin(x: double): double;\n"
      "native fn cos(x: double): double;\n"
      "native fn tan(x: double): double;\n"
      "fn abs(x: any): any { return x < 0 ? -x : x; }\n"
      "fn clamp(x: any, lo: any, hi: any): any {\n"
      "  if (x < lo) { return lo; }\n"
      "  if (x > hi) { return hi; }\n"
      "  return x;\n"
      "}\n"
      "fn sign(x: any): int {\n"
      "  if (x > 0) { return 1; }\n"
      "  if (x < 0) { return -1; }\n"
      "  return 0;\n"
      "}\n"
      "let INFINITY: double = double(\"inf\");\n"
      "let NAN: double = double(\"nan\");\n"
      "print(sqrt(2.0));\n"
      "print(sqrt(0.0));\n"
      "print(sqrt(1.0));\n"
      "print(floor(2.7));\n"
      "print(floor(-2.7));\n"
      "print(ceil(2.1));\n"
      "print(ceil(-2.1));\n"
      "print(round(2.5));\n"
      "print(round(-2.5));\n"
      "print(round(2.4));\n"
      "print(floor(3));\n"
      "print(ceil(-3));\n"
      "print(round(7));\n"
      "print(pow(2.0, 10.0));\n"
      "print(pow(2.0, 0.5));\n"
      "print(log(1.0));\n"
      "print(exp(0.0));\n"
      "print(sin(0.0));\n"
      "print(cos(0.0));\n"
      "print(tan(0.0));\n"
      "print(double(\"2.5\"));\n"
      "print(double(\"  -1.25  \"));\n"
      "print(double(\"42\"));\n"
      "print(double(\"inf\"));\n"
      "print(double(\"INFINITY\"));\n"
      "print(double(\"-nan\") != double(\"-nan\"));\n"
      "print(double(7));\n"
      "print(double(true));\n"
      "print(double(false));\n"
      "print(double(2.5));\n"
      "print(INFINITY > 1.0);\n"
      "print(NAN != NAN);\n"
      "print(abs(-3.5));\n"
      "print(abs(-4));\n"
      "print(clamp(5, 1, 3));\n"
      "print(clamp(-1, 1, 3));\n"
      "print(sign(-2));\n"
      "print(sign(0));\n");
  const arm64::Arm64Image mathImage = arm64::lowerArm64Program(math);
  const std::vector<std::uint8_t> mathExecutable = linkProgram(mathImage);
  check(read32(mathExecutable, 12) == 2u, "the math image is MH_EXECUTE");
  bool mathHosts = false;
  bool mathPow = false;
  for (const ExternalRef& ref : mathImage.externals) {
    if (ref.symbol == "pow") mathPow = true;
    if (ref.symbol == "log" || ref.symbol == "exp" || ref.symbol == "sin" || ref.symbol == "cos" ||
        ref.symbol == "tan")
      mathHosts = true;
  }
  check(mathHosts && mathPow, "the math image imports pow and the five libSystem primitives");

  // The failures quote the VM's wording: the range checks, the three conversion
  // messages and the arity guard.
  const std::vector<std::uint8_t> mathSqrtNegative = failureImage("sqrt(-1.0);\n");
  check(read32(mathSqrtNegative, 12) == 2u, "the sqrt range image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathLogZero = failureImage("log(0.0);\n");
  check(read32(mathLogZero, 12) == 2u, "the log range image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathArity = failureImage("sqrt();\n");
  check(read32(mathArity, 12) == 2u, "the math arity image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathPowArity = failureImage("pow(1.0);\n");
  check(read32(mathPowArity, 12) == 2u, "the pow arity image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathType = failureImage("sqrt(\"x\");\n");
  check(read32(mathType, 12) == 2u, "the math type image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathDoubleType = failureImage("double([1]);\n");
  check(read32(mathDoubleType, 12) == 2u, "the double type image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathDoubleEmpty = failureImage("double(\"  \");\n");
  check(read32(mathDoubleEmpty, 12) == 2u, "the double empty image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathDoubleText = failureImage("double(\"2.5x\");\n");
  check(read32(mathDoubleText, 12) == 2u, "the double text image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathDoubleOverflow = failureImage("double(\"1e999\");\n");
  check(read32(mathDoubleOverflow, 12) == 2u, "the double overflow image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathDoubleArity = failureImage("double(1, 2);\n");
  check(read32(mathDoubleArity, 12) == 2u, "the double arity image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathPanic = failureImage("panic(\"boom\");\n");
  check(read32(mathPanic, 12) == 2u, "the panic image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathPanicEmpty = failureImage("panic();\n");
  check(read32(mathPanicEmpty, 12) == 2u, "the bare panic image is MH_EXECUTE");
  const std::vector<std::uint8_t> mathPanicArity = failureImage("panic(1, 2);\n");
  check(read32(mathPanicArity, 12) == 2u, "the panic arity image is MH_EXECUTE");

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
  runImage(stringsExecutable,
           "abcd\n5\n6\nb\nÃ©\nc\nh\nÃ©\nl\nl\no\ntrue\nfalse\ntrue\nfoobar\nabc\n",
           "string concat, length, indexing, iteration and comparison match the VM");
  runImage(toStringExecutable, "42\n-7\n1.5\n2\n0.1\ntrue\nnil\nhi\nx3\nn=3\n<fn f>\n",
           "str() over int, float, bool, nil, string, function and interpolation match the VM");
  runImage(conversionsExecutable,
           "true\nfalse\nfalse\ntrue\nfalse\n2\n-2\n1\n42\n-7\n31\n5\n15\n10\n9\n1\n"
           "9223372036854775807\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n",
           "int/float/bool/isError match the VM, prefixes and trimming included");
  runImageFailure(conversionTypeErrorExecutable, 70, "cannot convert 'nil' to int",
                  "a conversion reports the VM's own type message");
  runImageFailure(conversionTextErrorExecutable, 70,
                  "cannot convert '1e300' to float (out of range)",
                  "a finite text that narrows to an infinity is out of range");
  runImage(stringCasesExecutable,
           "HELLO, WORLD\n"
           "hello, world\n"
           "4\n"
           "a\n"
           "b\n"
           "\n"
           "c\n"
           "1\n"
           "\n"
           "2\n"
           "a\n"
           "b\n"
           "0\n"
           "ΑΒΓ\n"
           "αβγ\n"
           "3\n"
           "a\n"
           "b\n"
           "c\n"
           "3\n"
           "a\n"
           "\n"
           "b\n"
           "bANANa\n"
           "bANana\n"
           "    x\n"
           "ababx\n"
           "xαβαβ\n",
           "upper/lower, split, lines, replace and pad match the VM");
  runImage(stringEdgesExecutable,
           "\n"
           "xy\n"
           "ac\n"
           "abc\n"
           "azzc\n"
           "I\n"
           "ß\n"
           "Ǆ\n"
           "σ\n"
           "Σ\n"
           "x\n"
           "x\n"
           "aba\n"
           "2\n"
           "a\n"
           "\n"
           "2\n"
           "\n"
           "a\n"
           "2\n"
           "\n"
           "\n"
           "3\n"
           "a\n"
           "b\n"
           "c\n"
           "1\n"
           "\n"
           "1\n"
           "\n"
           "0\n"
           "1\n"
           "a\n",
           "the string edge cases match the VM");
  runImageFailure(replaceEmptyExecutable, 70, "replace() search text cannot be empty",
                  "an empty search text names the method and the rule");
  runImageFailure(padEmptyExecutable, 70, "padStart() fill cannot be empty",
                  "an empty fill names the method and the rule");
  runImageFailure(splitArityExecutable, 70, "split() expects between 0 and 1 arguments, got 2",
                  "a wrong split arity reports the range and the count");
  runImageFailure(containsTypeExecutable, 70, "contains() expects a string text, got 'int'",
                  "a wrong contains argument quotes the method and the type");
  runImageFailure(repeatTypeExecutable, 70, "repeat() expects an integer count, got 'string'",
                  "a wrong repeat argument quotes the method and the type");
  runImageFailure(substrTypeExecutable, 70, "substr() expects an integer length, got 'string'",
                  "a wrong substr length quotes the method and the type");
  runImageFailure(padFillTypeExecutable, 70, "padStart() expects a string fill, got 'int'",
                  "a wrong pad fill quotes the method and the type");
  runImageFailure(splitTypeExecutable, 70, "split() expects a string separator, got 'int'",
                  "a wrong split separator quotes the method and the type");
  runImageFailure(charsArityExecutable, 70, "chars() expects 0 arguments, got 1",
                  "a wrong chars arity reports the count");
  runImageFailure(substrArityExecutable, 70, "substr() expects between 1 and 2 arguments, got 0",
                  "a wrong substr arity reports the range and the count");
  runImage(coreBuiltinsExecutable,
           "int\nstring\narray\nmap\nnil\nbool\ndouble\n5\n3\n1\n65\n8364\nA\n\xE2\x82\xAC\n",
           "type(), len(), ord() and chr() match the VM");
  runImageFailure(ordTypeExecutable, 70, "ord() expects a string argument, got 'int'",
                  "a wrong ord argument quotes the method and the type");
  runImageFailure(lenTypeExecutable, 70, "len() is not defined for values of type 'double'",
                  "len() names the value's type");
  runImageFailure(chrTypeExecutable, 70, "chr() expects an integer argument, got 'string'",
                  "a wrong chr argument quotes the method and the type");
  runImageFailure(ordSingleExecutable, 70, "ord() expects a single-character string",
                  "ord() rejects a multi-character string");
  runImage(mathExecutable,
           "1.4142135623730951\n0\n1\n2\n-3\n3\n-2\n3\n-3\n2\n3\n-3\n7\n1024\n1."
           "4142135623730951\n0\n1\n0\n1\n0\n2.5\n-1.25\n42\ninf\ninf\ntrue\n7\n1\n0\n2."
           "5\ntrue\ntrue\n3.5\n4\n3\n1\n-1\n0\n",
           "the math program matches the VM on the ten builtins and double()");
  runImageFailure(mathSqrtNegative, 70, "sqrt() of a negative number",
                  "sqrt rejects a negative argument");
  runImageFailure(mathLogZero, 70, "log() of a non-positive number",
                  "log rejects a non-positive argument");
  runImageFailure(mathArity, 70, "sqrt() expects 1 argument, got 0",
                  "a math builtin reports its own arity");
  runImageFailure(mathPowArity, 70, "pow() expects 2 arguments, got 1",
                  "pow reports its own arity");
  runImageFailure(mathType, 70, "sqrt() expects a number argument, got 'string'",
                  "a math builtin quotes the argument type");
  runImageFailure(mathDoubleType, 70, "cannot convert 'array' to double",
                  "double() quotes the type it cannot convert");
  runImageFailure(mathDoubleEmpty, 70, "cannot convert an empty string to double",
                  "double() rejects an empty string");
  runImageFailure(mathDoubleText, 70, "cannot convert '2.5x' to double",
                  "double() rejects trailing text");
  runImageFailure(mathDoubleOverflow, 70, "cannot convert '1e999' to double (use inf, -inf or nan)",
                  "double() rejects an overflow that is not spelled inf");
  runImageFailure(mathDoubleArity, 70, "double() expects 1 argument, got 2",
                  "double() reports its own arity");
  runImageFailure(mathPanic, 70, "boom", "panic reports the value's text");
  runImageFailure(mathPanicEmpty, 70, "panic", "a bare panic reports the word");
  runImageFailure(mathPanicArity, 70, "panic() expects between 0 and 1 arguments, got 2",
                  "panic reports its own arity");
  runImage(slicesExecutable,
           "2\n20\n30\n5\n50\n10\n3\n10\n30\n50\n2\n40\n50\nel\nhe\nllo\nlo\nolleh\nhlo\n",
           "array and string slicing matches the VM");
  runImage(methodsExecutable, "true\nfalse\ntrue\ntrue\n6\n4\n2\n",
           "string contains/startsWith/endsWith/indexOf match the VM");
  const Bytecode repeatReverse = compileSource(
      "print(\"ab\".repeat(3));\n"
      "print(\"x\".repeat(0));\n"
      "print(\"h\xC3\xA9llo\".reversed());\n"
      "print(\"abc\".reversed());\n");
  const arm64::Arm64Image repeatReverseImage = arm64::lowerArm64Program(repeatReverse);
  const std::vector<std::uint8_t> repeatReverseExecutable = linkProgram(repeatReverseImage);
  check(read32(repeatReverseExecutable, 12) == 2u, "the repeat/reversed image is MH_EXECUTE");
  runImage(repeatReverseExecutable, "ababab\n\noll\xC3\xA9h\ncba\n",
           "string repeat/reversed match the VM");
  const Bytecode trim = compileSource(
      "print(\"  hi  \".trim());\n"
      "print(\"  hi  \".trimStart());\n"
      "print(\"  hi  \".trimEnd());\n"
      "print(\"   \".trim());\n"
      "print(\"h\xC3\xA9llo \xE3\x80\x80\".trim());\n");
  const arm64::Arm64Image trimImage = arm64::lowerArm64Program(trim);
  const std::vector<std::uint8_t> trimExecutable = linkProgram(trimImage);
  check(read32(trimExecutable, 12) == 2u, "the trim image is MH_EXECUTE");
  runImage(trimExecutable, "hi\nhi  \n  hi\n\nh\xC3\xA9llo\n",
           "string trim/trimStart/trimEnd match the VM");
  const Bytecode substr = compileSource(
      "print(\"h\xC3\xA9llo\".substr(1));\n"
      "print(\"h\xC3\xA9llo\".substr(1, 3));\n"
      "print(\"h\xC3\xA9llo\".substr(-2));\n"
      "print(\"h\xC3\xA9llo\".substr(10));\n"
      "print(\"h\xC3\xA9llo\".substr(0, 100));\n");
  const arm64::Arm64Image substrImage = arm64::lowerArm64Program(substr);
  const std::vector<std::uint8_t> substrExecutable = linkProgram(substrImage);
  check(read32(substrExecutable, 12) == 2u, "the substr image is MH_EXECUTE");
  runImage(substrExecutable, "\xC3\xA9llo\n\xC3\xA9ll\nlo\n\nh\xC3\xA9llo\n",
           "string substr matches the VM");
  const Bytecode chars = compileSource(
      "let cs = \"h\xC3\xA9llo\".chars();\n"
      "print(cs[0]);\n"
      "print(cs[1]);\n"
      "print(cs[4]);\n"
      "let a = \"abc\".chars();\n"
      "print(a[2]);\n");
  const arm64::Arm64Image charsImage = arm64::lowerArm64Program(chars);
  const std::vector<std::uint8_t> charsExecutable = linkProgram(charsImage);
  check(read32(charsExecutable, 12) == 2u, "the chars image is MH_EXECUTE");
  runImage(charsExecutable, "h\n\xC3\xA9\no\nc\n", "string chars matches the VM");
  // The `Core` builtins: the type-name table (a class instance reports its
  // class), the three `len` shapes, `ord` over one- to four-byte code points
  // and `chr` back to the same text.
  const Bytecode core = compileSource(
      "class P {\n"
      "  x: int = 1;\n"
      "}\n"
      "print(type(1));\n"
      "print(type(1.5));\n"
      "print(type(1.5f));\n"
      "print(type(true));\n"
      "print(type(nil));\n"
      "print(type(\"s\"));\n"
      "print(type([1]));\n"
      "print(type({\"a\": 1}));\n"
      "print(type(1..3));\n"
      "print(type(range(3)));\n"
      "print(type(range(1, 4)));\n"
      "print(type(() => 1));\n"
      "print(type(P()));\n"
      "print(len(\"h\xC3\xA9llo\"));\n"
      "print(len([1, 2, 3]));\n"
      "print(len({\"a\": 1, \"b\": 2}));\n"
      "print(ord(\"A\"));\n"
      "print(ord(\"\xC3\xA9\"));\n"
      "print(ord(\"\xE2\x82\xAC\"));\n"
      "print(ord(\"\xF0\x9F\x98\x80\"));\n"
      "print(chr(65));\n"
      "print(chr(233));\n"
      "print(chr(8364));\n"
      "print(chr(128512));\n");
  const arm64::Arm64Image coreImage = arm64::lowerArm64Program(core);
  const std::vector<std::uint8_t> coreExecutable = linkProgram(coreImage);
  check(read32(coreExecutable, 12) == 2u, "the builtin image is MH_EXECUTE");
  runImage(coreExecutable,
           "int\ndouble\nfloat\nbool\nnil\nstring\narray\nmap\nrange\nrange\nrange\nfunction\nP\n"
           "5\n3\n2\n65\n233\n8364\n128512\nA\n\xC3\xA9\n\xE2\x82\xAC\n"
           "\xF0\x9F\x98\x80\n",
           "type/len/ord/chr match the VM");
  // Classes: the builder's `$setClass` writes the class name and the method
  // table into the instance header, a member call binds the receiver into the
  // body's `self` cell, a method read as a value answers a bound closure, a
  // child clones its parent's table and reaches it through `super`, and
  // `clone` of an instance is a plain map (entries only).
  const Bytecode classes = compileSource(
      "class Point {\n"
      "  x: int = 0;\n"
      "  y: int = 0;\n"
      "  fn init(x: int, y: int) {\n"
      "    self.x = x;\n"
      "    self.y = y;\n"
      "  }\n"
      "  fn sum(): int { return self.x + self.y; }\n"
      "  fn scale(k: int): int { return self.sum() * k; }\n"
      "}\n"
      "class Tagged extends Point {\n"
      "  tag: string = \"\";\n"
      "  fn init(x: int, y: int, tag: string) {\n"
      "    super(x, y);\n"
      "    self.tag = tag;\n"
      "  }\n"
      "  fn sum(): int { return super.sum() + 1; }\n"
      "}\n"
      "let p = Point(1, 2);\n"
      "print(p.sum(), p.scale(3), type(p));\n"
      "let t = Tagged(1, 2, \"t\");\n"
      "print(t.sum(), t.scale(2), t.tag, type(t));\n"
      "let f = p.sum;\n"
      "print(f(), type(f));\n"
      "let c = p.clone();\n"
      "print(type(c), c.x, len(c));\n"
      "p.y = 9;\n"
      "print(p.sum(), t.sum());\n");
  const std::vector<std::uint8_t> classesExecutable =
      linkProgram(arm64::lowerArm64Program(classes));
  check(read32(classesExecutable, 12) == 2u, "the class image is MH_EXECUTE");
  runImage(classesExecutable, "3 9 Point\n4 8 t Tagged\n3 function\nmap 1 2\n10 4\n",
           "the class surface matches the VM");
  const Bytecode noField =
      compileSource("class P {\n  x: int = 1;\n}\nlet p = P();\np.nope = 2;\n");
  runImageFailure(linkProgram(arm64::lowerArm64Program(noField)), 70,
                  "class 'P' has no field 'nope'",
                  "an unknown class field quotes the class and the field");
  const Bytecode notCallable = compileSource("let x = 1;\nx();\n");
  runImageFailure(linkProgram(arm64::lowerArm64Program(notCallable)), 70,
                  "cannot call a value of type 'int'",
                  "a callee that is not a function quotes its type");
  const Bytecode lenBadType = compileSource("print(len(1));\n");
  const arm64::Arm64Image lenBadTypeImage = arm64::lowerArm64Program(lenBadType);
  runImageFailure(linkProgram(lenBadTypeImage), 70, "len() is not defined for values of type 'int'",
                  "len() names the receiver's type");
  const Bytecode lenArity = compileSource("print(len());\n");
  const arm64::Arm64Image lenArityImage = arm64::lowerArm64Program(lenArity);
  runImageFailure(linkProgram(lenArityImage), 70, "len() expects 1 argument, got 0",
                  "len() reports its arity");
  const Bytecode ordSingle = compileSource("print(ord(\"ab\"));\n");
  const arm64::Arm64Image ordSingleImage = arm64::lowerArm64Program(ordSingle);
  runImageFailure(linkProgram(ordSingleImage), 70, "ord() expects a single character",
                  "ord() requires exactly one code point");
  const Bytecode ordType = compileSource("print(ord(1));\n");
  const arm64::Arm64Image ordTypeImage = arm64::lowerArm64Program(ordType);
  runImageFailure(linkProgram(ordTypeImage), 70, "ord() expects a string argument, got 'int'",
                  "ord() quotes the receiver's type");
  const Bytecode chrType = compileSource("print(chr(\"a\"));\n");
  const arm64::Arm64Image chrTypeImage = arm64::lowerArm64Program(chrType);
  runImageFailure(linkProgram(chrTypeImage), 70, "chr() expects an integer argument, got 'string'",
                  "chr() quotes the receiver's type");
  const Bytecode chrRange = compileSource("print(chr(-1));\n");
  const arm64::Arm64Image chrRangeImage = arm64::lowerArm64Program(chrRange);
  runImageFailure(linkProgram(chrRangeImage), 70, "chr() code point out of range",
                  "chr() rejects a negative code point");
  const Bytecode chrSurrogate = compileSource("print(chr(55296));\n");
  const arm64::Arm64Image chrSurrogateImage = arm64::lowerArm64Program(chrSurrogate);
  runImageFailure(linkProgram(chrSurrogateImage), 70, "chr() code point is a surrogate",
                  "chr() rejects a surrogate");
  // The two range constructors: the public `range` names a bad bound and its
  // arity, and the hidden `$range` behind a literal rejects a non-integer bound
  // with the VM's own sentence.
  const Bytecode rangeEndType = compileSource("print(range(1, \"x\"));\n");
  runImageFailure(linkProgram(arm64::lowerArm64Program(rangeEndType)), 70,
                  "range() expects an integer end, got 'string'",
                  "range() quotes the end bound's type");
  const Bytecode rangeStartType = compileSource("print(range(\"x\", 1));\n");
  runImageFailure(linkProgram(arm64::lowerArm64Program(rangeStartType)), 70,
                  "range() expects an integer start, got 'string'",
                  "range() quotes the start bound's type");
  const Bytecode rangeOneEndType = compileSource("print(range(1.5));\n");
  runImageFailure(linkProgram(arm64::lowerArm64Program(rangeOneEndType)), 70,
                  "range() expects an integer end, got 'double'",
                  "range(end) quotes the end bound's type");
  const Bytecode rangeArity = compileSource("print(range());\n");
  runImageFailure(linkProgram(arm64::lowerArm64Program(rangeArity)), 70,
                  "range() expects between 1 and 2 arguments, got 0", "range() reports its arity");
  const Bytecode rangeMany = compileSource("print(range(1, 2, 3));\n");
  runImageFailure(linkProgram(arm64::lowerArm64Program(rangeMany)), 70,
                  "range() expects between 1 and 2 arguments, got 3",
                  "range() rejects too many bounds");
  const Bytecode dollarRangeBounds = compileSource("print(type(1..\"x\"));\n");
  runImageFailure(linkProgram(arm64::lowerArm64Program(dollarRangeBounds)), 70,
                  "range bounds must be integers", "$range rejects a non-integer bound");

  // The value builtins: `bool`, `isError`/`$isError`, `$nonNull`, the range
  // literal and `range()`, `len` over a range, `error`, `assert` and a `for-in`
  // over a range in both directions and both bounds forms. The expected text is
  // the VM's output for the same source.
  const Bytecode values = compileSource(
      "print(bool(0), bool(nil), bool(false), bool(\"\"));\n"
      "let r = 0..3;\n"
      "print(len(r), type(r));\n"
      "var s = 0;\n"
      "for i in 0..3 { s = s + i; }\n"
      "print(s);\n"
      "var d = 0;\n"
      "for i in 3..0 { d = d + i; }\n"
      "print(d);\n"
      "var inc = 0;\n"
      "for i in 0..=3 { inc = inc + i; }\n"
      "print(inc);\n"
      "let e = error(\"boom\", 7);\n"
      "print(isError(e), isError(\"boom\"));\n"
      "print(len(range(0, 5)), len(range(5, 0)), len(0..=5));\n"
      "assert(true);\n"
      "assert(len(0..=9) == 10, \"len\");\n"
      "print(\"done\");\n");
  const arm64::Arm64Image valuesImage = arm64::lowerArm64Program(values);
  const std::vector<std::uint8_t> valuesExecutable = linkProgram(valuesImage);
  check(read32(valuesExecutable, 12) == 2u, "the value-builtin image is MH_EXECUTE");
  runImage(valuesExecutable, "true false false true\n3 range\n3\n6\n6\ntrue false\n5 5 6\ndone\n",
           "bool/range/len/error/isError/assert match the VM");
  const Bytecode nonNull = compileSource("let x: int? = nil;\nprint(x!!);\n");
  const arm64::Arm64Image nonNullImage = arm64::lowerArm64Program(nonNull);
  runImageFailure(linkProgram(nonNullImage), 70, "unexpected nil (non-null assertion '!!' failed)",
                  "a `!!` on nil raises the hosted sentence");
  const Bytecode assertFailed = compileSource("assert(false);\n");
  const arm64::Arm64Image assertFailedImage = arm64::lowerArm64Program(assertFailed);
  runImageFailure(linkProgram(assertFailedImage), 70, "assertion failed",
                  "assert() raises the hosted sentence");
  const Bytecode assertMessage = compileSource("assert(false, 42);\n");
  const arm64::Arm64Image assertMessageImage = arm64::lowerArm64Program(assertMessage);
  runImageFailure(linkProgram(assertMessageImage), 70, "42",
                  "assert() renders a non-string message with str()");
  const Bytecode errorCode = compileSource("error(\"x\", \"y\");\n");
  const arm64::Arm64Image errorCodeImage = arm64::lowerArm64Program(errorCode);
  runImageFailure(linkProgram(errorCodeImage), 70, "error() expects an integer code, got 'string'",
                  "error() quotes the code's type");
  const Bytecode boolArity = compileSource("print(bool());\n");
  const arm64::Arm64Image boolArityImage = arm64::lowerArm64Program(boolArity);
  runImageFailure(linkProgram(boolArityImage), 70, "bool() expects 1 argument, got 0",
                  "bool() reports its arity");
  const Bytecode keyValueArray = compileSource("for k, v in [1, 2] { print(k); }\n");
  const arm64::Arm64Image keyValueArrayImage = arm64::lowerArm64Program(keyValueArray);
  runImageFailure(linkProgram(keyValueArrayImage), 70,
                  "key/value iteration ('for k, v in ...') requires a map, got 'array'",
                  "a key/value loop over an array names the type");
  const Bytecode keyValueRange = compileSource("for k, v in 0..2 { print(k); }\n");
  const arm64::Arm64Image keyValueRangeImage = arm64::lowerArm64Program(keyValueRange);
  runImageFailure(linkProgram(keyValueRangeImage), 70,
                  "key/value iteration ('for k, v in ...') requires a map, got 'range'",
                  "a key/value loop over a range names the type");
}

int main() {
  // A fixture that stops compiling or lowering names itself instead of
  // aborting the binary, so one broken source cannot hide its siblings.
  try {
    testPreludeWords();
    testObjectAndImage();
    testExternThunks();
    testProgram();
    testSourcePositions();
    testRangeWindow();
    testExecution();
  } catch (const std::exception& error) {
    std::printf("  a fixture threw: %s\n", error.what());
    check(false, "every fixture compiles and lowers");
  }
#if !defined(__APPLE__) || !defined(__aarch64__)
  std::printf("note: execution skipped (the host cannot run an arm64 image)\n");
#endif
  if (g_failures != 0) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("all arm64 runtime checks passed\n");
  return 0;
}
