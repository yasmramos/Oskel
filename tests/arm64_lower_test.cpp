// Test for the first arm64 lowering piece (PHASE 10.3f.3a): the minimal `main`
// for a program with no statements. It checks the five instructions, wraps them
// in an arm64 `MH_OBJECT` and links a structural `MH_EXECUTE`, proving the
// encoder -> object -> container chain end to end. The image is not executed.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "native/arm64_lower.h"
#include "native/link.h"
#include "native/lower.h"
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
          return out;
        }
        sect += 80;
      }
    }
    at += size;
  }
  return Section{};
}

static void testWords() {
  const std::vector<std::uint8_t> text = arm64::lowerEmptyMain();
  check(text.size() == 20, "minimal main is five instructions");
  if (text.size() != 20) return;
  check(read32(text, 0) == 0xA9BF7BFDu, "prologue saves x29/x30");
  check(read32(text, 4) == 0x910003FDu, "frame pointer is set from sp");
  check(read32(text, 8) == 0xD2800000u, "main returns zero");
  check(read32(text, 12) == 0xA8C17BFDu, "epilogue restores x29/x30");
  check(read32(text, 16) == 0xD65F03C0u, "main returns to its caller");
}

static void testObject() {
  const std::vector<std::uint8_t> text = arm64::lowerEmptyMain();
  std::vector<ExportedSymbol> exports = {{"main", 0}};
  const std::vector<std::uint8_t> object =
      buildRelocatableObject(Target::macArm64(), text, {}, {}, exports);
  check(read32(object, 4) == 0x0100000Cu, "object cputype is CPU_TYPE_ARM64");
  const Section textSection = findSection(object, "__TEXT", "__text");
  check(textSection.found && textSection.size == text.size(),
        "object __text holds the minimal main");

  const std::size_t sym = findCommand(object, 0x2);
  check(sym != 0, "object has LC_SYMTAB");
  if (sym == 0) return;
  check(read32(object, sym + 12) == 2u, "object exports null + main");
  const std::uint32_t stroff = read32(object, sym + 16);
  const std::uint32_t strsize = read32(object, sym + 20);
  bool hasMain = false;
  for (std::uint32_t i = 0; i + 5 <= strsize; ++i) {
    if (std::memcmp(object.data() + stroff + i, "_main", 5) == 0) hasMain = true;
  }
  check(hasMain, "object string table names _main");
}

static void testImage() {
  const std::vector<std::uint8_t> text = arm64::lowerEmptyMain();
  std::vector<ExportedSymbol> exports = {{"main", 0}};
  const std::vector<std::uint8_t> object =
      buildRelocatableObject(Target::macArm64(), text, {}, {}, exports);

  LinkOptions options;
  options.target = Target::macArm64();
  std::vector<LinkInput> inputs = {{"object", object}};
  const std::vector<std::uint8_t> image = linkMachOExecutable(inputs, options);

  check(read32(image, 4) == 0x0100000Cu, "image cputype is CPU_TYPE_ARM64");
  check(read32(image, 12) == 2u, "image filetype is MH_EXECUTE");
  const Section textSection = findSection(image, "__TEXT", "__text");
  check(textSection.found && textSection.size == text.size(),
        "image __text holds the minimal main");
  if (!textSection.found) return;
  check(std::memcmp(image.data() + textSection.offset, text.data(), text.size()) == 0,
        "image __text bytes match the lowering");

  const std::size_t main = findCommand(image, 0x80000028);
  check(main != 0, "image has LC_MAIN");
  if (main == 0) return;
  check(read64(image, main + 8) == textSection.offset,
        "LC_MAIN enters at the __text start");
  check(read64(image, main + 16) == 0u, "LC_MAIN asks for the default stack");
}

static void testChunk() {
  Bytecode chunk;
  chunk.numRegisters = 2;
  chunk.constants.push_back(Value(static_cast<std::int64_t>(42)));
  chunk.code.push_back(Instruction{OpCode::LOADK, 0, 0});
  chunk.code.push_back(Instruction{OpCode::MOVE, 1, 0});
  chunk.code.push_back(Instruction{OpCode::RETURN, 1});

  const std::vector<std::uint8_t> text = arm64::lowerArm64Chunk(chunk);
  const std::uint32_t expected[] = {
      0xA9BF7BFDu,  // stp x29, x30, [sp, #-16]!
      0x910003FDu,  // mov x29, sp
      0xA9BF53F3u,  // stp x19, x20, [sp, #-16]!
      0xD10083FFu,  // sub sp, sp, #32
      0x910003F3u,  // mov x19, sp
      0xD2800540u,  // movz x0, #42
      0xD2800041u,  // movz x1, #2 (Int)
      0xF9000261u,  // str x1, [x19, #0]
      0xF9000660u,  // str x0, [x19, #8]
      0xF9400260u,  // ldr x0, [x19, #0]
      0xF9000A60u,  // str x0, [x19, #16]
      0xF9400660u,  // ldr x0, [x19, #8]
      0xF9000E60u,  // str x0, [x19, #24]
      0xD2800000u,  // movz x0, #0
      0x910083FFu,  // add sp, sp, #32
      0xA8C153F3u,  // ldp x19, x20, [sp], #16
      0xA8C17BFDu,  // ldp x29, x30, [sp], #16
      0xD65F03C0u,  // ret
  };
  const std::size_t count = sizeof(expected) / sizeof(expected[0]);
  bool matches = text.size() == count * 4;
  for (std::size_t i = 0; matches && i < count; ++i) {
    const std::uint32_t got = read32(text, i * 4);
    if (got != expected[i]) {
      std::printf("  word %zu: expected %08x, got %08x\n", i, expected[i], got);
      matches = false;
    }
  }
  check(matches, "chunk lowering matches the expected instruction sequence");

  bool threw = false;
  try {
    Bytecode bad;
    bad.code.push_back(Instruction{OpCode::ADD, 0, 0, 0});
    arm64::lowerArm64Chunk(bad);
  } catch (const LoweringError&) {
    threw = true;
  }
  check(threw, "an unsupported opcode is rejected");
}

int main() {
  testWords();
  testChunk();
  testObject();
  testImage();
  if (g_failures != 0) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("all arm64 lowering checks passed\n");
  return 0;
}
