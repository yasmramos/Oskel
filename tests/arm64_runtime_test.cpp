// Test for the arm64 runtime prelude (PHASE 10.3f.3b). It checks the emitted
// helper/entry words, wraps the text in an arm64 `MH_OBJECT`, links a
// structural `MH_EXECUTE` and verifies that the two libSystem calls became
// stubs. On an arm64 macOS host it also runs the image and checks stdout; on
// every other host the image cannot execute, so only the structure is checked.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "native/arm64_lower.h"
#include "native/link.h"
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
static void testExecution() {
  const arm64::RuntimePrelude prelude = arm64::emitRuntimePrelude("hello\n");
  const std::vector<std::uint8_t> object = buildRelocatableObject(
      Target::macArm64(), prelude.text, {}, prelude.externals, prelude.exports);
  LinkOptions options;
  options.target = Target::macArm64();
  std::vector<LinkInput> inputs = {{"object", object}};
  const std::vector<std::uint8_t> image = linkMachOExecutable(inputs, options);

  char path[] = "/tmp/oskel-arm64-runtime-XXXXXX";
  const int fd = mkstemp(path);
  if (fd < 0) {
    check(false, "a temporary file for the arm64 image");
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
    check(false, "the arm64 image is written whole");
    unlink(path);
    return;
  }

  std::string output;
  FILE* pipe = popen(path, "r");
  if (pipe != nullptr) {
    char buffer[64];
    std::size_t n = 0;
    while ((n = fread(buffer, 1, sizeof(buffer), pipe)) > 0) output.append(buffer, n);
    const int status = pclose(pipe);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the arm64 image exits 0");
  } else {
    check(false, "the arm64 image starts");
  }
  unlink(path);
  check(output == "hello\n", "the arm64 image writes the message");
}
#endif

int main() {
  testPreludeWords();
  testObjectAndImage();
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
