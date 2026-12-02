// Structural test for the arm64 Mach-O executable (PHASE 10.3f.2b). Links a
// hand-written arm64 `MH_OBJECT` with one `bl` to an import and checks the
// header, the `adrp`/`ldr`/`br` stub, the `bl` displacement and the load
// commands. The image is not executed here: the arm64 runtime is a later step.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "native/codegen.h"
#include "native/link.h"
#include "native/macho.h"
#include "native/object.h"
#include "native/target.h"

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
  return static_cast<std::uint32_t>(b[off]) |
         (static_cast<std::uint32_t>(b[off + 1]) << 8) |
         (static_cast<std::uint32_t>(b[off + 2]) << 16) |
         (static_cast<std::uint32_t>(b[off + 3]) << 24);
}

static std::uint64_t read64(const std::vector<std::uint8_t>& b, std::size_t off) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(b[off + i]) << (8 * i);
  return v;
}

static void put32(std::vector<std::uint8_t>& b, std::uint32_t v) {
  b.push_back(static_cast<std::uint8_t>(v & 0xFF));
  b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
  b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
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

static void testArm64Executable() {
  // `bl write` (the import) followed by `ret`.
  std::vector<std::uint8_t> text;
  put32(text, 0x94000000);  // bl write
  put32(text, 0xD65F03C0);  // ret

  std::vector<ExternalRef> refs = {{0, "write", true, RelocKind::Branch26}};
  std::vector<ExportedSymbol> exports = {{"main", 0}};
  const std::vector<std::uint8_t> object =
      buildRelocatableObject(Target::macArm64(), text, {}, refs, exports);

  LinkOptions options;
  options.target = Target::macArm64();
  std::vector<LinkInput> inputs = {{"object", object}};
  const std::vector<std::uint8_t> image = linkMachOExecutable(inputs, options);

  check(image.size() > 32, "arm64 image is not empty");
  if (image.size() < 32) return;
  check(read32(image, 0) == 0xFEEDFACFu, "arm64 image magic is MH_MAGIC_64");
  check(read32(image, 4) == 0x0100000Cu, "arm64 image cputype is CPU_TYPE_ARM64");
  check(read32(image, 8) == 0u, "arm64 image cpusubtype is ARM64_ALL");
  check(read32(image, 12) == 2u, "arm64 image filetype is MH_EXECUTE");
  check(read32(image, 16) == 14u, "arm64 image has fourteen load commands");

  const Section textSection = findSection(image, "__TEXT", "__text");
  const Section stubs = findSection(image, "__TEXT", "__stubs");
  const Section got = findSection(image, "__DATA", "__got");
  check(textSection.found, "arm64 image has __text");
  check(stubs.found, "arm64 image has __stubs");
  check(got.found, "arm64 image has __got");
  if (!textSection.found || !stubs.found || !got.found) return;

  check(stubs.size == 12u, "arm64 stub is twelve bytes");
  check(stubs.reserved2 == 12u, "arm64 stub stride is twelve bytes");
  check(got.size == 8u, "arm64 __got slot is eight bytes");

  const std::uint32_t adrp = read32(image, stubs.offset);
  const std::uint32_t ldr = read32(image, stubs.offset + 4);
  const std::uint32_t br = read32(image, stubs.offset + 8);
  check(br == 0xD61F0200u, "arm64 stub ends with br x16");
  check(ldr == 0xF9400210u, "arm64 stub loads the GOT slot through x16");
  check((adrp & 0x1Fu) == 16u, "arm64 stub adrp targets x16");
  // Recompute the adrp page delta from the section addresses.
  const std::uint64_t stubVmaddr = stubs.addr;
  const std::uint64_t slotVmaddr = got.addr;
  const std::int64_t delta = static_cast<std::int64_t>((slotVmaddr & ~0xFFFull) -
                                                      (stubVmaddr & ~0xFFFull));
  const std::uint32_t pages = static_cast<std::uint32_t>(delta >> 12);
  const std::uint32_t expectedAdrp = 0x90000000u | ((pages & 3u) << 29) |
                                     (((pages >> 2) & 0x7FFFFu) << 5) | 16u;
  check(adrp == expectedAdrp, "arm64 stub adrp names the GOT page");

  const std::uint32_t branch = read32(image, textSection.offset);
  check((branch >> 26) == 0x25u, "arm64 text starts with a bl");
  const std::uint32_t imm26 = branch & 0x03FFFFFFu;
  const std::uint32_t expectedImm =
      static_cast<std::uint32_t>((stubs.offset - textSection.offset) / 4) & 0x03FFFFFFu;
  check(imm26 == expectedImm, "arm64 bl reaches the stub");

  check(findCommand(image, 0x26) != 0, "arm64 image has LC_FUNCTION_STARTS");
  check(findCommand(image, 0x1D) != 0, "arm64 image has LC_CODE_SIGNATURE");
}

int main() {
  testArm64Executable();
  if (g_failures != 0) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("all arm64 executable checks passed\n");
  return 0;
}
