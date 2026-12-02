// Structural test for the arm64 Mach-O object container (PHASE 10.3f.2a).
// Builds an `MH_OBJECT` for a hand-written AArch64 code buffer with one
// external reference of each AArch64 shape and verifies the header, the
// `__text` section's relocations and the symbol table. It also pins the x86-64
// object's header and relocation types so the arm64 branch cannot change them.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "native/codegen.h"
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

static void put32(std::vector<std::uint8_t>& b, std::uint32_t v) {
  b.push_back(static_cast<std::uint8_t>(v & 0xFF));
  b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
  b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

static bool nameIs(const std::vector<std::uint8_t>& b, std::size_t off,
                   const char* name) {
  for (std::size_t i = 0; i < 16; ++i) {
    const char expected = i < std::strlen(name) ? name[i] : '\0';
    if (static_cast<char>(b[off + i]) != expected) return false;
  }
  return true;
}

// Walks the load commands and returns the offset of the command `want`.
static std::size_t findCommand(const std::vector<std::uint8_t>& obj, std::uint32_t want) {
  const std::uint32_t ncmds = read32(obj, 16);
  std::size_t at = 32;
  for (std::uint32_t i = 0; i < ncmds; ++i) {
    if (read32(obj, at) == want) return at;
    at += read32(obj, at + 4);
  }
  return 0;
}

static std::uint32_t relocType(std::uint32_t info) { return info >> 28; }
static std::uint32_t relocPcrel(std::uint32_t info) { return (info >> 24) & 1u; }
static std::uint32_t relocLength(std::uint32_t info) { return (info >> 25) & 3u; }
static std::uint32_t relocExtern(std::uint32_t info) { return (info >> 27) & 1u; }
static std::uint32_t relocSymbol(std::uint32_t info) { return info & 0xFFFFFFu; }

static void testArm64Object() {
  std::vector<std::uint8_t> text;
  put32(text, 0xD65F03C0);  // ret
  put32(text, 0x94000000);  // bl   (BRANCH26)
  put32(text, 0x90000000);  // adrp (PAGE21)
  put32(text, 0x91000000);  // add  (PAGEOFF12)
  put32(text, 0);           // 8-byte pointer slot (UNSIGNED)
  put32(text, 0);

  std::vector<ExternalRef> refs = {
      {4, "write", true, RelocKind::Branch26},
      {8, "foo", false, RelocKind::Page21},
      {12, "foo", false, RelocKind::PageOff12},
      {16, "bar", false, RelocKind::Unsigned},
  };
  const std::vector<std::uint8_t> obj =
      buildRelocatableObject(Target::macArm64(), text, {}, refs, {});

  check(obj.size() > 32, "arm64 object is not empty");
  if (obj.size() < 32) return;
  check(read32(obj, 0) == 0xFEEDFACFu, "arm64 object magic is MH_MAGIC_64");
  check(read32(obj, 4) == 0x0100000Cu, "arm64 object cputype is CPU_TYPE_ARM64");
  check(read32(obj, 8) == 0u, "arm64 object cpusubtype is ARM64_ALL");
  check(read32(obj, 12) == 1u, "arm64 object filetype is MH_OBJECT");
  check(read32(obj, 16) == 3u, "arm64 object has three load commands");

  const std::size_t seg = findCommand(obj, 0x19);
  check(seg != 0, "arm64 object has LC_SEGMENT_64");
  if (seg == 0) return;
  check(read32(obj, seg + 64) == 1u, "arm64 object has one section");
  const std::size_t sect = seg + 72;
  check(nameIs(obj, sect, "__text"), "arm64 section is __text");

  const std::uint32_t reloff = read32(obj, sect + 56);
  const std::uint32_t nreloc = read32(obj, sect + 60);
  check(nreloc == 4u, "arm64 __text has four relocations");

  if (nreloc == 4) {
    const std::uint32_t i0 = read32(obj, reloff + 4);
    check(read32(obj, reloff) == 4u, "reloc 0 address is the bl field");
    check(relocType(i0) == 2u, "reloc 0 is ARM64_RELOC_BRANCH26");
    check(relocPcrel(i0) == 1u, "reloc 0 is pcrel");
    check(relocLength(i0) == 2u, "reloc 0 spans four bytes");
    check(relocExtern(i0) == 1u, "reloc 0 is external");
    check(relocSymbol(i0) == 1u, "reloc 0 names _write");

    const std::uint32_t i1 = read32(obj, reloff + 12);
    check(read32(obj, reloff + 8) == 8u, "reloc 1 address is the adrp field");
    check(relocType(i1) == 3u, "reloc 1 is ARM64_RELOC_PAGE21");
    check(relocPcrel(i1) == 1u, "reloc 1 is pcrel");
    check(relocLength(i1) == 2u, "reloc 1 spans four bytes");
    check(relocSymbol(i1) == 2u, "reloc 1 names _foo");

    const std::uint32_t i2 = read32(obj, reloff + 20);
    check(read32(obj, reloff + 16) == 12u, "reloc 2 address is the add field");
    check(relocType(i2) == 4u, "reloc 2 is ARM64_RELOC_PAGEOFF12");
    check(relocPcrel(i2) == 0u, "reloc 2 is not pcrel");
    check(relocLength(i2) == 2u, "reloc 2 spans four bytes");
    check(relocSymbol(i2) == 2u, "reloc 2 names _foo");

    const std::uint32_t i3 = read32(obj, reloff + 28);
    check(read32(obj, reloff + 24) == 16u, "reloc 3 address is the pointer slot");
    check(relocType(i3) == 0u, "reloc 3 is ARM64_RELOC_UNSIGNED");
    check(relocPcrel(i3) == 0u, "reloc 3 is not pcrel");
    check(relocLength(i3) == 3u, "reloc 3 spans eight bytes");
    check(relocSymbol(i3) == 3u, "reloc 3 names _bar");
  }

  const std::size_t sym = findCommand(obj, 0x2);
  check(sym != 0, "arm64 object has LC_SYMTAB");
  if (sym != 0) {
    check(read32(obj, sym + 12) == 4u, "arm64 symbol table has null + three names");
  }
}

static void testX86ObjectUnchanged() {
  std::vector<std::uint8_t> text = {0xE8, 0, 0, 0, 0};  // call rel32
  std::vector<ExternalRef> refs = {{1, "write", true}};
  const std::vector<std::uint8_t> obj =
      buildRelocatableObject(Target::macX64(), text, {}, refs, {});
  check(read32(obj, 4) == 0x01000007u, "x86-64 object cputype is CPU_TYPE_X86_64");
  const std::size_t seg = findCommand(obj, 0x19);
  check(seg != 0, "x86-64 object has LC_SEGMENT_64");
  if (seg == 0) return;
  const std::size_t sect = seg + 72;
  const std::uint32_t reloff = read32(obj, sect + 56);
  check(read32(obj, sect + 60) == 1u, "x86-64 __text has one relocation");
  const std::uint32_t info = read32(obj, reloff + 4);
  check(relocType(info) == 2u, "x86-64 call is X86_64_RELOC_BRANCH");
  check(relocPcrel(info) == 1u, "x86-64 call is pcrel");
  check(relocLength(info) == 2u, "x86-64 call spans four bytes");
}

int main() {
  testArm64Object();
  testX86ObjectUnchanged();
  if (g_failures != 0) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("all arm64 object checks passed\n");
  return 0;
}
