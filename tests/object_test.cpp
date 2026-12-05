// Structural test for the relocatable object emitter (PHASE 7f.4): builds an
// ELF64 `ET_REL` for a hand-written code buffer with one external call and one
// exported symbol, and verifies the header, the section table, the relocation
// entry and the symbol table against the ELF/x86-64 specification.

#include <cstdint>
#include <cstdio>
#include <string>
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

static std::uint16_t read16(const std::vector<std::uint8_t>& b, std::size_t off) {
  return static_cast<std::uint16_t>(b[off] | (b[off + 1] << 8));
}

static std::uint32_t read32(const std::vector<std::uint8_t>& b, std::size_t off) {
  std::uint32_t v = 0;
  for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(b[off + i]) << (8 * i);
  return v;
}

static std::uint64_t read64(const std::vector<std::uint8_t>& b, std::size_t off) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(b[off + i]) << (8 * i);
  return v;
}

// Locates a section by its name through `.shstrtab`. Returns its index, or 0
// when the name is not found.
static std::uint16_t findSection(const std::vector<std::uint8_t>& obj, const std::string& name) {
  const std::uint64_t shoff = read64(obj, 40);
  const std::uint16_t shnum = read16(obj, 60);
  const std::uint16_t shstrndx = read16(obj, 62);
  const std::uint64_t shstrOff = read64(obj, shoff + static_cast<std::uint64_t>(shstrndx) * 64 + 24);
  for (std::uint16_t i = 0; i < shnum; ++i) {
    const std::uint64_t entry = shoff + static_cast<std::uint64_t>(i) * 64;
    const std::uint32_t nameOff = read32(obj, entry);
    std::string sectionName;
    for (std::size_t p = shstrOff + nameOff; p < obj.size() && obj[p] != 0; ++p) {
      sectionName.push_back(static_cast<char>(obj[p]));
    }
    if (sectionName == name) return i;
  }
  return 0;
}

static bool fixedNameEquals(const std::vector<std::uint8_t>& b, std::size_t off,
                            std::size_t width, const std::string& expected) {
  for (std::size_t i = 0; i < width; ++i) {
    const char actual = i < b.size() ? static_cast<char>(b[off + i]) : '\0';
    const char want = i < expected.size() ? expected[i] : '\0';
    if (actual != want) return false;
  }
  return true;
}

// A Mach-O `MH_OBJECT` for the same code buffer: the header, the one segment
// with its `__text` section, the `LC_SYMTAB` and the pcrel branch relocation.
static void testMachO() {
  const Target target = Target::macX64();
  CodeGen cg(target);
  cg.callExternal("write");
  cg.exportSymbol("main", 0);
  cg.finalize();
  const std::vector<std::uint8_t> obj = buildRelocatableObject(
      target, cg.code(), {}, cg.externalRefs(), cg.exportedSymbols());

  check(obj.size() > 240, "Mach-O object has a header and section data");
  check(read32(obj, 0) == 0xFEEDFACF, "Mach-O magic is 64-bit");
  check(read32(obj, 4) == 0x01000007, "Mach-O cputype is x86-64");
  check(read32(obj, 12) == 1, "Mach-O filetype is MH_OBJECT");
  check(read32(obj, 16) == 3, "Mach-O has three load commands");
  check(read32(obj, 32) == 0x19, "first load command is LC_SEGMENT_64");
  check(read32(obj, 96) == 1, "the segment has one section");
  check(fixedNameEquals(obj, 104, 16, "__text"), "section is __text");
  check(fixedNameEquals(obj, 120, 16, "__TEXT"), "section segment is __TEXT");
  check(read32(obj, 152) == 240, "section data starts at the 16-byte aligned offset");
  check(read32(obj, 164) == 1, "one relocation in __text");
  check(read32(obj, 208) == 0x2, "third load command is LC_SYMTAB");

  const std::uint32_t symoff = read32(obj, 216);
  const std::uint32_t nsyms = read32(obj, 220);
  const std::uint32_t stroff = read32(obj, 224);
  check(nsyms == 3, "Mach-O symbol table has null, main and write");
  check(read32(obj, symoff + 16) == 1, "main's name is at string offset 1");
  check(obj[symoff + 16 + 4] == 0x0F, "main is a defined external section symbol");
  check(obj[symoff + 16 + 5] == 1, "main is in section 1");
  check(obj[symoff + 32 + 4] == 0x01, "write is an undefined external symbol");
  check(obj[symoff + 32 + 5] == 0, "write has no section");
  check(fixedNameEquals(obj, stroff + 1, 5, "_main"), "Mach-O name carries the underscore");
  check(fixedNameEquals(obj, stroff + 7, 6, "_write"), "Mach-O external name carries the underscore");

  const std::uint32_t reloff = read32(obj, 160);
  check(read32(obj, reloff) == 1, "Mach-O relocation is at the call displacement");
  const std::uint32_t word = read32(obj, reloff + 4);
  check((word & 0x00FFFFFFu) == 2, "Mach-O relocation names symbol 2 (write)");
  check(((word >> 28) & 0xF) == 2, "Mach-O relocation type is X86_64_RELOC_BRANCH");
  check(((word >> 24) & 1) == 1, "Mach-O relocation is PC-relative");
  check(((word >> 27) & 1) == 1, "Mach-O relocation is external");
  check(((word >> 25) & 3) == 2, "Mach-O relocation field is four bytes");
}

// A COFF `IMAGE_FILE_MACHINE_AMD64` object: the file header, `.text`, the
// `IMAGE_REL_AMD64_REL32` entry and the 18-byte symbol table.
static void testCoff() {
  const Target target = Target::winX64();
  CodeGen cg(target);
  cg.callExternal("write");
  cg.exportSymbol("main", 0);
  cg.finalize();
  const std::vector<std::uint8_t> obj = buildRelocatableObject(
      target, cg.code(), {}, cg.externalRefs(), cg.exportedSymbols());

  check(obj.size() > 128, "COFF object has a header and section data");
  check(read16(obj, 0) == 0x8664, "COFF machine is IMAGE_FILE_MACHINE_AMD64");
  check(read16(obj, 2) == 1, "COFF has one section");
  check(read32(obj, 8) == 92, "COFF symbol table starts after the relocations");
  check(read32(obj, 12) == 2, "COFF symbol table has main and write");
  check(fixedNameEquals(obj, 20, 8, ".text"), "COFF section is .text");
  check(read32(obj, 36) == 5, "COFF .text size is the code length");
  check(read32(obj, 40) == 64, "COFF .text data starts at the 16-byte aligned offset");
  check(read32(obj, 44) == 80, "COFF relocation table follows the text");
  check(read16(obj, 52) == 1, "COFF has one relocation");
  check(read32(obj, 56) == 0x60000020, "COFF .text is code, execute and read");

  check(read32(obj, 80) == 1, "COFF relocation is at the call displacement");
  check(read32(obj, 84) == 1, "COFF relocation names symbol 1 (write)");
  check(read16(obj, 88) == 4, "COFF relocation type is IMAGE_REL_AMD64_REL32");

  check(fixedNameEquals(obj, 92, 8, "main"), "COFF exports main");
  check(read16(obj, 92 + 12) == 1, "COFF main is in section 1");
  check(read16(obj, 92 + 14) == 0x20, "COFF main is a function");
  check(obj[92 + 16] == 2, "COFF main is an external symbol");
  check(fixedNameEquals(obj, 110, 8, "write"), "COFF imports write");
  check(read16(obj, 110 + 12) == 0, "COFF write is undefined");
  check(obj[110 + 16] == 2, "COFF write is an external symbol");
  check(read32(obj, 128) == 4, "COFF empty string table is just its size field");
}

// Returns the load-command offset of the section named `name` in a Mach-O
// object, or 0 when it is absent.
static std::size_t findMachOSection(const std::vector<std::uint8_t>& obj,
                                    const std::string& name) {
  const std::uint32_t ncmds = read32(obj, 16);
  std::size_t cmd = 32;
  for (std::uint32_t i = 0; i < ncmds; ++i) {
    const std::uint32_t c = read32(obj, cmd);
    const std::uint32_t size = read32(obj, cmd + 4);
    if (c == 0x19) {  // LC_SEGMENT_64
      const std::uint32_t nsects = read32(obj, cmd + 64);
      std::size_t sect = cmd + 72;
      for (std::uint32_t s = 0; s < nsects; ++s) {
        if (fixedNameEquals(obj, sect, 16, name)) return sect;
        sect += 80;
      }
    }
    cmd += size;
  }
  return 0;
}

// PHASE 10.3e.1: the object carries `__LD,__compact_unwind` for the bodies a
// `RBP_FRAME` encoding describes exactly, and skips the root chunk (whose
// prologue is non-standard) rather than describing it wrongly.
static void testMachOCompactUnwind() {
  const Target target = Target::macX64();
  CodeGen cg(target);
  cg.callExternal("write");
  cg.exportSymbol("main", 0);
  cg.finalize();
  std::vector<FunctionUnwind> functions;
  functions.push_back(FunctionUnwind{0, 2, 0, 0, false, {}, {}});
  functions.push_back(FunctionUnwind{2, 3, 0, 0, true, {3, 12, 13, 14, 15}, {2, 3, 4, 5, 6}});
  functions.push_back(FunctionUnwind{3, 4, 0, 0, false, {}, {}});
  const std::vector<std::uint8_t> obj = buildRelocatableObject(
      target, cg.code(), {}, cg.externalRefs(), cg.exportedSymbols(), functions);

  const std::size_t sect = findMachOSection(obj, "__compact_unwind");
  check(sect != 0, "the Mach-O object carries __compact_unwind");
  check(fixedNameEquals(obj, sect + 16, 16, "__LD"), "its segment is __LD");
  check(read64(obj, sect + 40) == 64, "two entries, 32 bytes each (the root is skipped)");
  const std::uint32_t off = read32(obj, sect + 48);
  const std::uint32_t reloff = read32(obj, sect + 56);
  check(read32(obj, sect + 60) == 2, "one relocation per entry");

  check(read32(obj, off + 8) == 2, "entry 0 covers the first function");
  check(read32(obj, off + 12) == 0x01000000, "entry 0 is RBP_FRAME");
  check(read32(obj, off + 32 + 8) == 1, "entry 1 covers main");
  check(read32(obj, off + 32 + 12) == 0x01000000, "entry 1 is RBP_FRAME");

  // A local relocation names a section ordinal, not a symbol index, and the
  // addend lives in the field: entry 0 points at `__text` + 0, entry 1 at
  // `__text` + 3. The old encoding wrote the symbol index into `r_symbolnum`,
  // so entry 1 named section 3 and `ld` refused the object.
  check(read32(obj, reloff) == 0, "relocation 0 is at the section start");
  check((read32(obj, reloff + 4) & 0x00FFFFFFu) == 1, "relocation 0 names section __text");
  check(read64(obj, off) == 0, "entry 0's addend is the first function's offset");
  check(read32(obj, reloff + 8) == 32, "relocation 1 is at the second entry");
  check((read32(obj, reloff + 12) & 0x00FFFFFFu) == 1, "relocation 1 names section __text");
  check(read64(obj, off + 32) == 3, "entry 1's addend is main's offset, not a symbol index");
  check(((read32(obj, reloff + 12) >> 27) & 1) == 0, "the relocation is local (not external)");
  check(((read32(obj, reloff + 12) >> 25) & 3) == 3, "the relocation field is eight bytes");
}

// A Mach-O object with writable data keeps one unnamed segment and lists
// `__data` inside it. A second `__DATA` segment command would start at vmaddr 0
// like the unnamed one, and ld64 rejects the object as overlapping.
static void testMachODataSegment() {
  const Target target = Target::macX64();
  CodeGen cg(target);
  cg.leaRipData(X64Reg::Rax, 0);
  cg.retInsn();
  cg.exportSymbol("oskel_module_init", 0);
  cg.finalize();
  const std::vector<std::uint8_t> data(48, 0);
  const std::vector<std::uint8_t> obj = buildRelocatableObject(
      target, cg.code(), {}, cg.externalRefs(), cg.exportedSymbols(), {}, data);

  check(read32(obj, 16) == 3, "Mach-O with data still has three load commands");
  check(read32(obj, 32) == 0x19, "the only segment command is LC_SEGMENT_64");
  check(fixedNameEquals(obj, 40, 16, ""), "the object segment is unnamed");
  check(read32(obj, 96) == 2, "the segment holds __text and __data");

  const std::size_t dataSect = findMachOSection(obj, "__data");
  check(dataSect != 0, "the Mach-O object carries __data");
  check(fixedNameEquals(obj, dataSect + 16, 16, "__DATA"), "its output segment is __DATA");
  const std::uint32_t textOffset = read32(obj, 104 + 48);
  const std::uint32_t dataOffset = read32(obj, dataSect + 48);
  check(read64(obj, dataSect + 32) == dataOffset - textOffset,
        "__data addr is relative to the object segment");
  check(read64(obj, 64) == dataOffset + data.size() - textOffset,
        "the object segment covers __data, so there is no overlapping segment");
}

int main() {
  const Target target = Target::linuxX64();

  // A code buffer with a single `call rel32` whose displacement slot is an
  // external reference, and one exported symbol. `mov eax, 0; ret` stands in
  // for the program body.
  CodeGen cg(target);
  cg.callExternal("write");
  cg.exportSymbol("main", 0);
  cg.finalize();

  const std::vector<std::uint8_t> obj = buildRelocatableObject(
      target, cg.code(), {}, cg.externalRefs(), cg.exportedSymbols());

  // --- ELF header ---
  check(obj.size() >= 64, "object has at least 64 bytes");
  check(obj[0] == 0x7F && obj[1] == 'E' && obj[2] == 'L' && obj[3] == 'F',
        "ELF magic is 7F 45 4C 46");
  check(obj[4] == 2, "ELF class is 64-bit");
  check(obj[5] == 1, "ELF data is little-endian");
  check(read16(obj, 16) == 1, "e_type is ET_REL");
  check(read16(obj, 18) == 0x3E, "e_machine is EM_X86_64");
  check(read64(obj, 24) == 0, "e_entry is 0 (the linker picks it)");
  check(read64(obj, 32) == 0, "e_phoff is 0 (an object has no program headers)");
  check(read16(obj, 56) == 0, "e_phnum is 0");
  check(read16(obj, 60) == 8, "e_shnum is 8 (the empty .data included)");

  // --- Section table ---
  check(findSection(obj, ".text") != 0, ".text section exists");
  check(findSection(obj, ".rela.text") != 0, ".rela.text section exists");
  check(findSection(obj, ".symtab") != 0, ".symtab section exists");
  check(findSection(obj, ".strtab") != 0, ".strtab section exists");
  check(findSection(obj, ".data") != 0, ".data section exists");

  const std::uint16_t relaIndex = findSection(obj, ".rela.text");
  const std::uint64_t relaOff =
      read64(obj, read64(obj, 40) + static_cast<std::uint64_t>(relaIndex) * 64 + 24);
  const std::uint64_t relaSize =
      read64(obj, read64(obj, 40) + static_cast<std::uint64_t>(relaIndex) * 64 + 32);
  check(relaSize == 24, ".rela.text holds exactly one 24-byte entry");

  // --- Relocation entry ---
  check(read64(obj, relaOff) == 1, "relocation offset is 1 (after the call opcode)");
  const std::uint64_t info = read64(obj, relaOff + 8);
  check(static_cast<std::uint32_t>(info) == 4, "relocation type is R_X86_64_PLT32");
  check(read64(obj, relaOff + 16) == static_cast<std::uint64_t>(-4),
        "relocation addend is -4 (PC-relative)");

  // --- Symbol table: null, the .text section symbol, the .data section
  // symbol, main, write ---
  const std::uint16_t symIndex = findSection(obj, ".symtab");
  const std::uint64_t symOff =
      read64(obj, read64(obj, 40) + static_cast<std::uint64_t>(symIndex) * 64 + 24);
  const std::uint64_t symSize =
      read64(obj, read64(obj, 40) + static_cast<std::uint64_t>(symIndex) * 64 + 32);
  check(symSize == 5 * 24, ".symtab holds five entries (null, .text, .data, main, write)");
  // Entry 2 is the `.data` section symbol a writable reference names.
  check(read16(obj, symOff + 2 * 24 + 6) == 4, "the .data symbol is section 4");
  check((obj[symOff + 2 * 24 + 4] & 0x0F) == 3, "the .data symbol is STT_SECTION");
  check((obj[symOff + 2 * 24 + 4] >> 4) == 0, "the .data symbol is local");
  // Entry 3 is `main`: global function, defined in section 1, value 0.
  check(read16(obj, symOff + 3 * 24 + 6) == 1, "main is defined in section 1 (.text)");
  check(read64(obj, symOff + 3 * 24 + 8) == 0, "main has value 0");
  check((obj[symOff + 3 * 24 + 4] >> 4) == 1, "main is a global symbol");
  // Entry 4 is `write`: global function, undefined.
  check(read16(obj, symOff + 4 * 24 + 6) == 0, "write is undefined (SHN_UNDEF)");
  check((obj[symOff + 4 * 24 + 4] >> 4) == 1, "write is a global symbol");

  testMachO();
  testMachOCompactUnwind();
  testMachODataSegment();
  testCoff();

  if (g_failures != 0) {
    std::printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all object emitter checks passed\n");
  return 0;
}
