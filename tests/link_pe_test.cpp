#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "native/link.h"
#include "native/object.h"
#include "native/pe.h"
#include "native/target.h"

namespace {

// COFF characteristics and DLL characteristics this image relies on; spelled
// out here so the test states the loader contract rather than importing it.
constexpr std::uint16_t kRelocsStripped = 0x0001;
constexpr std::uint16_t kNxCompat = 0x0100;
constexpr std::uint16_t kDynamicBase = 0x0040;

int failures = 0;

void check(bool condition, const std::string& message) {
  if (condition) {
    std::cout << "ok: " << message << "\n";
  } else {
    std::cerr << "not ok: " << message << "\n";
    ++failures;
  }
}

std::uint16_t read16(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  if (offset + 2 > bytes.size()) return 0;
  return static_cast<std::uint16_t>(bytes[offset]) |
         static_cast<std::uint16_t>(bytes[offset + 1] << 8);
}

std::uint32_t read32(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  if (offset + 4 > bytes.size()) return 0;
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value |= static_cast<std::uint32_t>(bytes[offset + i]) << (8 * i);
  }
  return value;
}

std::uint64_t read64(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  if (offset + 8 > bytes.size()) return 0;
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(bytes[offset + i]) << (8 * i);
  }
  return value;
}

bool contains(const std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::size_t size, const char* text) {
  const std::size_t length = std::strlen(text);
  if (offset > bytes.size() || size > bytes.size() - offset) return false;
  for (std::size_t i = 0; i + length <= size; ++i) {
    if (std::memcmp(bytes.data() + offset + i, text, length) == 0) return true;
  }
  return false;
}

std::size_t findSection(const std::vector<std::uint8_t>& pe, const char* name) {
  const std::size_t sectionCount = read16(pe, 0x46);
  const std::size_t table = 0x58 + 240;
  for (std::size_t i = 0; i < sectionCount; ++i) {
    const std::size_t base = table + i * 40;
    if (base + 40 > pe.size()) return 0;
    if (std::strncmp(reinterpret_cast<const char*>(pe.data() + base), name,
                     std::strlen(name)) == 0) {
      return base;
    }
  }
  return 0;
}

[[maybe_unused]] std::vector<std::uint8_t> buildMinimalCoff(const char* sectionName) {
  std::vector<std::uint8_t> object(20 + 40 + 4, 0);
  object[0] = 0x64;  // AMD64
  object[1] = 0x86;
  object[2] = 1;     // one section
  std::memcpy(object.data() + 20, sectionName,
              std::min<std::size_t>(std::strlen(sectionName), 8));
  object[20 + 16] = 4;   // raw size
  object[20 + 20] = 60;  // raw offset
  object[20 + 36] = 0x40;  // read/write initialized data
  object[20 + 38] = 0x00;
  object[20 + 39] = 0xC0;
  return object;
}

std::vector<std::uint8_t> buildCoffWithPdata() {
  std::vector<std::uint8_t> object(20 + 80 + 4 + 12 + 18 + 4, 0);
  object[0] = 0x64;  // AMD64
  object[1] = 0x86;
  object[2] = 2;    // .text and .pdata
  object[8] = 116;  // symtab
  object[12] = 1;   // one symbol
  std::memcpy(object.data() + 20, ".text", 5);
  object[20 + 16] = 4;
  object[20 + 20] = 100;
  object[20 + 36] = 0x20;
  object[20 + 38] = 0x60;  // 0x60000020
  std::memcpy(object.data() + 60, ".pdata", 6);
  object[60 + 16] = 12;
  object[60 + 20] = 104;
  object[60 + 36] = 0x40;
  object[60 + 38] = 0x40;  // 0x40000040
  object[100] = 0xC3;      // ret
  std::memcpy(object.data() + 116, "main", 4);
  object[116 + 12] = 1;     // section 1
  object[116 + 14] = 0x20;  // function
  object[116 + 16] = 2;     // external
  object[134] = 4;          // string table size
  return object;
}

void testUnwindLoaded() {
  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> pe =
      linkHostedExecutable(std::vector<LinkInput>{{"pdata.obj", buildCoffWithPdata()}}, options);
  const std::size_t oh = 0x44 + 20;
  const std::uint32_t exceptionRva = read32(pe, oh + 112 + 3 * 8);
  const std::uint32_t exceptionSize = read32(pe, oh + 112 + 3 * 8 + 4);
  check(exceptionRva != 0, "the PE exception directory points at .pdata");
  check(exceptionSize == 12, "the exception directory covers .pdata");
  const std::size_t rdata = findSection(pe, ".rdata");
  check(rdata != 0, "the .pdata lives in a PE section");
  if (rdata != 0) {
    const std::uint32_t rdataRva = read32(pe, rdata + 12);
    const std::uint32_t rdataRaw = read32(pe, rdata + 20);
    const std::uint32_t rdataSize = read32(pe, rdata + 8);
    const bool inside =
        exceptionRva >= rdataRva && exceptionRva + exceptionSize <= rdataRva + rdataSize;
    check(inside, "the exception directory lies inside .rdata");
    if (inside) {
      const std::size_t pdataAt = rdataRaw + (exceptionRva - rdataRva);
      check(read32(pe, pdataAt) == 0, "the .pdata RUNTIME_FUNCTION starts at the directory");
    }
  }
}

std::vector<std::uint8_t> buildCoffWithTls() {
  // 20 header + 4*40 sections + (4+40+4+4) raw + 4*18 symbols + 28 strtab +
  // 3*10 relocations.
  std::vector<std::uint8_t> object(362, 0);
  object[0] = 0x64;  // AMD64
  object[1] = 0x86;
  object[2] = 4;    // .text, .rdata, .tls, .data
  object[8] = 232;  // symtab
  object[12] = 4;   // four symbols
  std::memcpy(object.data() + 20, ".text", 5);
  object[20 + 16] = 4;
  object[20 + 20] = 180;
  object[20 + 36] = 0x20;
  object[20 + 38] = 0x60;  // 0x60000020
  std::memcpy(object.data() + 60, ".rdata", 6);
  object[60 + 16] = 40;
  object[60 + 20] = 184;
  object[60 + 24] = 332 & 0xFF;  // PointerToRelocations
  object[60 + 25] = (332 >> 8) & 0xFF;
  object[60 + 32] = 3;  // NumberOfRelocations
  object[60 + 36] = 0x40;
  object[60 + 38] = 0x40;  // 0x40000040
  std::memcpy(object.data() + 100, ".tls", 4);
  object[100 + 16] = 4;
  object[100 + 20] = 224;
  object[100 + 36] = 0x40;
  object[100 + 38] = 0x40;  // 0x40000040
  std::memcpy(object.data() + 140, ".data", 5);
  object[140 + 16] = 4;
  object[140 + 20] = 228;
  object[140 + 36] = 0x40;
  object[140 + 38] = 0xC0;  // 0xC0000040
  object[180] = 0xC3;       // ret
  object[184 + 8] = 4;      // EndAddressOfRawData = start + 4
  object[224] = 'A';
  object[225] = 'B';
  object[226] = 'C';
  object[227] = 'D';
  std::memcpy(object.data() + 232, "main", 4);
  object[232 + 12] = 1;
  object[232 + 14] = 0x20;
  object[232 + 16] = 2;
  object[232 + 18 + 4] = 4;   // _tls_used, string offset 4
  object[232 + 18 + 12] = 2;  // .rdata
  object[232 + 18 + 16] = 2;
  object[232 + 36 + 4] = 14;  // _tls_index, string offset 14
  object[232 + 36 + 12] = 4;  // .data
  object[232 + 36 + 16] = 2;
  std::memcpy(object.data() + 232 + 54, ".tls", 4);  // section symbol
  object[232 + 54 + 12] = 3;
  object[232 + 54 + 16] = 3;
  object[304] = 28;  // string table size
  std::memcpy(object.data() + 308, "_tls_used", 9);
  std::memcpy(object.data() + 318, "_tls_index", 10);
  object[332 + 4] = 3;  // .rdata+0 -> .tls
  object[332 + 8] = 1;  // ADDR64
  object[342] = 8;      // .rdata+8 -> .tls + 4
  object[342 + 4] = 3;
  object[342 + 8] = 1;
  object[352] = 16;  // .rdata+16 -> _tls_index
  object[352 + 4] = 2;
  object[352 + 8] = 1;
  return object;
}

void testTlsLoaded() {
  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> pe =
      linkHostedExecutable(std::vector<LinkInput>{{"tls.obj", buildCoffWithTls()}}, options);
  const std::size_t oh = 0x44 + 20;
  const std::uint32_t tlsRva = read32(pe, oh + 112 + 9 * 8);
  const std::uint32_t tlsSize = read32(pe, oh + 112 + 9 * 8 + 4);
  check(tlsRva != 0, "the PE TLS directory points at _tls_used");
  check(tlsSize == 40, "the TLS directory covers the IMAGE_TLS_DIRECTORY");
  const std::size_t rdata = findSection(pe, ".rdata");
  const std::size_t data = findSection(pe, ".data");
  check(rdata != 0 && data != 0, "the TLS image has .rdata and .data");
  if (rdata != 0 && data != 0) {
    const std::uint32_t rdataRva = read32(pe, rdata + 12);
    const std::uint32_t rdataRaw = read32(pe, rdata + 20);
    const std::uint32_t dataRva = read32(pe, data + 12);
    check(tlsRva == rdataRva, "the TLS directory points at _tls_used");
    const std::uint64_t start = read64(pe, rdataRaw);
    const std::uint64_t end = read64(pe, rdataRaw + 8);
    const std::uint64_t index = read64(pe, rdataRaw + 16);
    const std::uint64_t callbacks = read64(pe, rdataRaw + 24);
    check(start == kPeImageBase + rdataRva + 48, "StartAddressOfRawData is the .tls block");
    check(end == start + 4, "EndAddressOfRawData follows the raw block");
    check(index == kPeImageBase + dataRva, "AddressOfIndex is _tls_index");
    check(callbacks == 0, "no TLS callbacks");
    check(std::memcmp(pe.data() + rdataRaw + 48, "ABCD", 4) == 0,
          "the .tls initial data travels in .rdata");
  }
}

std::vector<std::uint8_t> buildCoffWithTlsCallbacks() {
  // 20 header + 5*40 sections + (8+40+4+4+8) raw + 6*18 symbols + 32 strtab +
  // 5*10 relocations.
  std::vector<std::uint8_t> object(474, 0);
  object[0] = 0x64;
  object[1] = 0x86;
  object[2] = 5;           // .text, .rdata, .tls, .data, .CRT$XLB
  object[8] = 284 & 0xFF;  // symtab
  object[9] = (284 >> 8) & 0xFF;
  object[12] = 6;  // six symbols
  std::memcpy(object.data() + 20, ".text", 5);
  object[20 + 16] = 8;
  object[20 + 20] = 220;
  object[20 + 36] = 0x20;
  object[20 + 38] = 0x60;
  std::memcpy(object.data() + 60, ".rdata", 6);
  object[60 + 16] = 40;
  object[60 + 20] = 228;
  object[60 + 24] = 424 & 0xFF;
  object[60 + 25] = (424 >> 8) & 0xFF;
  object[60 + 32] = 4;
  object[60 + 36] = 0x40;
  object[60 + 38] = 0x40;
  std::memcpy(object.data() + 100, ".tls", 4);
  object[100 + 16] = 4;
  object[100 + 20] = 268 & 0xFF;
  object[100 + 21] = (268 >> 8) & 0xFF;
  object[100 + 36] = 0x40;
  object[100 + 38] = 0x40;
  std::memcpy(object.data() + 140, ".data", 5);
  object[140 + 16] = 4;
  object[140 + 20] = 272 & 0xFF;
  object[140 + 21] = (272 >> 8) & 0xFF;
  object[140 + 36] = 0x40;
  object[140 + 38] = 0xC0;
  std::memcpy(object.data() + 180, ".CRT$XLB", 8);
  object[180 + 16] = 8;
  object[180 + 20] = 276 & 0xFF;
  object[180 + 21] = (276 >> 8) & 0xFF;
  object[180 + 24] = 464 & 0xFF;
  object[180 + 25] = (464 >> 8) & 0xFF;
  object[180 + 32] = 1;
  object[180 + 36] = 0x40;
  object[180 + 38] = 0x40;
  object[220] = 0xC3;  // main
  object[224] = 0xC3;  // cb
  object[228 + 8] = 4;
  object[268] = 'A';
  object[269] = 'B';
  object[270] = 'C';
  object[271] = 'D';
  std::memcpy(object.data() + 284, "main", 4);
  object[284 + 12] = 1;
  object[284 + 14] = 0x20;
  object[284 + 16] = 2;
  std::memcpy(object.data() + 302, "cb", 2);
  object[302 + 8] = 4;
  object[302 + 12] = 1;
  object[302 + 14] = 0x20;
  object[302 + 16] = 2;
  object[324] = 4;  // _tls_used, string offset 4
  object[332] = 2;  // .rdata
  object[336] = 2;
  object[342] = 14;  // _tls_index, string offset 14
  object[350] = 4;   // .data
  object[354] = 2;
  object[360] = 25;  // __xl_a, string offset 25 (undefined)
  object[368] = 0;
  object[372] = 2;
  std::memcpy(object.data() + 374, ".tls", 4);  // section symbol
  object[386] = 3;
  object[390] = 3;
  object[392] = 32;  // string table size
  std::memcpy(object.data() + 396, "_tls_used", 9);
  std::memcpy(object.data() + 406, "_tls_index", 10);
  std::memcpy(object.data() + 417, "__xl_a", 6);
  object[424 + 4] = 5;  // .rdata+0 -> .tls
  object[424 + 8] = 1;
  object[434] = 8;  // .rdata+8 -> .tls + 4
  object[434 + 4] = 5;
  object[434 + 8] = 1;
  object[444] = 16;  // .rdata+16 -> _tls_index
  object[444 + 4] = 3;
  object[444 + 8] = 1;
  object[454] = 24;  // .rdata+24 -> __xl_a
  object[454 + 4] = 4;
  object[454 + 8] = 1;
  object[464 + 4] = 1;  // .CRT$XLB+0 -> cb
  object[464 + 8] = 1;
  return object;
}

void testTlsCallbacks() {
  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> pe = linkHostedExecutable(
      std::vector<LinkInput>{{"tlscb.obj", buildCoffWithTlsCallbacks()}}, options);
  const std::size_t oh = 0x44 + 20;
  check(read32(pe, oh + 112 + 9 * 8) != 0, "the TLS directory exists with callbacks");
  const std::size_t rdata = findSection(pe, ".rdata");
  const std::size_t text = findSection(pe, ".text");
  check(rdata != 0 && text != 0, "the callback image has .rdata and .text");
  if (rdata != 0 && text != 0) {
    const std::uint32_t rdataRva = read32(pe, rdata + 12);
    const std::uint32_t rdataRaw = read32(pe, rdata + 20);
    const std::uint32_t textRva = read32(pe, text + 12);
    const std::uint64_t callbacks = read64(pe, rdataRaw + 24);
    check(callbacks == kPeImageBase + rdataRva + 64,
          "AddressOfCallBacks is the linker-defined __xl_a");
    check(read64(pe, rdataRaw + 64) == kPeImageBase + textRva + 4,
          "the .CRT$XLB entry points at the callback");
  }
}

void testRelocatable() {
  // main: call helper; ret. The call field is at offset 1.
  const std::vector<std::uint8_t> mainText = {0xE8, 0x00, 0x00, 0x00,
                                              0x00, 0xC3};
  const std::vector<std::uint8_t> helperText = {0xB8, 42, 0x00, 0x00,
                                                0x00, 0xC3};
  const std::vector<std::uint8_t> mainObject = buildRelocatableObject(
      Target::winX64(), mainText, {}, {{1, "helper", true}}, {{"main", 0}});
  const std::vector<std::uint8_t> helperObject = buildRelocatableObject(
      Target::winX64(), helperText, {}, {}, {{"helper", 0}});

  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> combined = linkRelocatable(
      std::vector<LinkInput>{{"main.obj", mainObject},
                             {"helper.obj", helperObject}},
      options);
  check(combined.size() > 20, "-r produced a COFF object");
  check(read16(combined, 0) == 0x8664, "-r machine is AMD64");
  check(read16(combined, 2) >= 1, "-r has sections");

  const std::vector<std::uint8_t> pe = linkHostedExecutable(
      std::vector<LinkInput>{{"combined.obj", combined}}, options);
  const std::size_t textSection = findSection(pe, ".text");
  check(textSection != 0, "the -r output links into a PE");
  if (textSection == 0) return;
  const std::uint32_t textOffset = read32(pe, textSection + 20);
  const std::int32_t displacement =
      static_cast<std::int32_t>(read32(pe, textOffset + 1));
  check(displacement == 11,
        "the -r output preserves the call relocation to helper");
  check(pe[textOffset + 16] == 0xB8 && pe[textOffset + 17] == 42,
        "the helper body is at its merged offset");
}

// The object carries sixteen bytes of writable state; `main` is a `lea` into
// the middle of it, so the displacement the linker writes proves the
// relocation named `.data` and not something else.
void testCoffDataSection() {
  const std::vector<std::uint8_t> text = {0x48, 0x8D, 0x05, 0x00,
                                          0x00, 0x00, 0x00,  // lea rax, [rip + .data+8]
                                          0xC3};             // ret
  ExternalRef toData;
  toData.patchAt = 3;
  toData.sectionRelative = true;
  toData.addend = 8;
  std::vector<std::uint8_t> block(16);
  for (std::size_t i = 0; i < block.size(); ++i) {
    block[i] = static_cast<std::uint8_t>(0xA0 + i);
  }
  const std::vector<std::uint8_t> object =
      buildRelocatableObject(Target::winX64(), text, {}, {toData}, {{"main", 0}}, {}, block);

  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> pe =
      linkHostedExecutable(std::vector<LinkInput>{{"data.obj", object}}, options);

  const std::size_t data = findSection(pe, ".data");
  check(data != 0, "the COFF .data becomes a PE .data section");
  if (data == 0) return;
  const std::uint32_t dataRva = read32(pe, data + 12);
  const std::uint32_t dataSize = read32(pe, data + 16);
  const std::uint32_t dataRaw = read32(pe, data + 20);
  check(dataSize >= block.size(), "the writable block is placed whole");
  check(std::memcmp(pe.data() + dataRaw, block.data(), block.size()) == 0,
        "the writable block reaches the image byte for byte");
  check((read32(pe, data + 36) & 0x80000000u) != 0, "the .data section is writable");

  const std::size_t textSection = findSection(pe, ".text");
  check(textSection != 0, "the image has a .text section");
  if (textSection == 0) return;
  const std::uint32_t textRva = read32(pe, textSection + 12);
  const std::uint32_t textRaw = read32(pe, textSection + 20);
  const std::int32_t displacement = static_cast<std::int32_t>(read32(pe, textRaw + 3));
  const std::uint64_t target =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(textRva) + 3 + 4 + displacement);
  check(target == static_cast<std::uint64_t>(dataRva) + 8,
        "the lea displacement lands on .data + 8");
}

void appendArchiveMember(std::vector<std::uint8_t>& archive,
                         const std::string& name,
                         const std::vector<std::uint8_t>& data) {
  const std::size_t header = archive.size();
  archive.resize(header + 60, ' ');
  std::memcpy(archive.data() + header, name.data(),
              std::min<std::size_t>(name.size(), 16));
  const std::string size = std::to_string(data.size());
  std::memcpy(archive.data() + header + 48, size.data(),
              std::min<std::size_t>(size.size(), 10));
  archive[header + 58] = '`';
  archive[header + 59] = '\n';
  archive.insert(archive.end(), data.begin(), data.end());
  if ((data.size() & 1) != 0) archive.push_back('\n');
}

std::vector<std::uint8_t> buildCoffArchive(
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& members) {
  std::vector<std::uint8_t> archive = {'!', '<', 'a', 'r', 'c', 'h', '>', '\n'};
  const std::vector<std::uint8_t> emptyLinker = {0, 0, 0, 0};
  appendArchiveMember(archive, "/", emptyLinker);
  appendArchiveMember(archive, "/", emptyLinker);
  std::string longNames;
  std::vector<std::pair<std::string, std::vector<std::uint8_t>>> longMembers;
  for (const auto& member : members) {
    longMembers.push_back({std::to_string(longNames.size()), member.second});
    longNames += member.first;
    longNames += '\0';
  }
  appendArchiveMember(archive, "//",
                      std::vector<std::uint8_t>(longNames.begin(), longNames.end()));
  for (const auto& member : longMembers) {
    appendArchiveMember(archive, "/" + member.first, member.second);
  }
  return archive;
}

void testArchive() {
  const std::vector<std::uint8_t> mainText = {0xE8, 0x00, 0x00, 0x00,
                                              0x00, 0xC3};
  const std::vector<std::uint8_t> helperText = {0xB8, 42, 0x00, 0x00,
                                                0x00, 0xC3};
  const std::vector<std::uint8_t> mainObject = buildRelocatableObject(
      Target::winX64(), mainText, {}, {{1, "helper", true}}, {{"main", 0}});
  const std::vector<std::uint8_t> helperObject = buildRelocatableObject(
      Target::winX64(), helperText, {}, {}, {{"helper", 0}});
  const std::vector<std::uint8_t> archive = buildCoffArchive(
      {{"helper_object_with_a_long_name.obj", helperObject}});
  LinkOptions options;
  options.target = Target::winX64();

  const std::vector<std::uint8_t> pe = linkHostedExecutable(
      std::vector<LinkInput>{{"main.obj", mainObject},
                             {"helper.lib", archive}},
      options);
  const std::size_t textSection = findSection(pe, ".text");
  check(textSection != 0, "a .lib member links into a PE");
  if (textSection == 0) return;
  const std::uint32_t textOffset = read32(pe, textSection + 20);
  check(static_cast<std::int32_t>(read32(pe, textOffset + 1)) == 11,
        "the .lib member resolves the call");
  check(pe[textOffset + 16] == 0xB8 && pe[textOffset + 17] == 42,
        "the .lib helper body is linked");

  const std::vector<std::uint8_t> combined = linkRelocatable(
      std::vector<LinkInput>{{"main.obj", mainObject},
                             {"helper.lib", archive}},
      options);
  const std::vector<std::uint8_t> relocPe = linkHostedExecutable(
      std::vector<LinkInput>{{"combined.obj", combined}}, options);
  const std::size_t relocText = findSection(relocPe, ".text");
  check(relocText != 0, "a .lib member combines with -r");
  if (relocText != 0) {
    const std::uint32_t relocOffset = read32(relocPe, relocText + 20);
    check(static_cast<std::int32_t>(read32(relocPe, relocOffset + 1)) == 11,
          "-r resolves a .lib member");
  }
}

// The PE must be internally consistent even on a host that cannot load it:
// each section's file range lies in the file, section RVAs are page aligned and
// inside `SizeOfImage`, the optional header's directory table and entry point
// name real addresses, and the import descriptors terminate with a zero entry.
void testContainerStructure() {
  const std::vector<std::uint8_t> text = {0x48, 0x83, 0xEC, 0x28, 0xE8,
                                          0x00, 0x00, 0x00, 0x00, 0xC3};
  const std::vector<std::uint8_t> object =
      buildRelocatableObject(Target::winX64(), text, {}, {{5, "printf", true}}, {{"main", 0}});
  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> pe =
      linkHostedExecutable(std::vector<LinkInput>{{"structure.obj", object}}, options);
  if (pe.size() < 0x200) {
    check(false, "the PE has a DOS and NT header");
    return;
  }

  const std::uint32_t sizeOfImage = read32(pe, 0x58 + 56);
  const std::uint32_t sizeOfHeaders = read32(pe, 0x58 + 60);
  const std::uint32_t entry = read32(pe, 0x58 + 16);
  check(sizeOfHeaders != 0 && sizeOfHeaders <= pe.size(), "SizeOfHeaders fits in the file");
  check(read16(pe, 0x58 + 108) == 16, "sixteen data directories");

  // A fixed-base image: the emitter resolves every reference at link time and
  // strips the relocation table, so the loader must not try to move it. Setting
  // DYNAMIC_BASE alongside RELOCS_STRIPPED asks for exactly that and the process
  // is terminated with a relocation error before main runs.
  check(read16(pe, 0x56) & kRelocsStripped, "the relocation table is stripped");
  check((read16(pe, 0x58 + 70) & kDynamicBase) == 0,
        "a stripped image does not claim to be relocatable");
  check(read16(pe, 0x58 + 70) & kNxCompat, "the image asks for a non-executable stack");

  // Walk the section table: every section must lie inside the file and inside
  // the image, and its RVA must be page aligned.
  const std::size_t sectionCount = read16(pe, 0x46);
  const std::size_t table = 0x58 + 240;
  bool sectionsOk = true;
  bool aligned = true;
  bool entriesOk = true;
  std::uint32_t previousEnd = sizeOfHeaders;
  for (std::size_t i = 0; i < sectionCount; ++i) {
    const std::size_t base = table + i * 40;
    const std::uint32_t virtualSize = read32(pe, base + 8);
    const std::uint32_t address = read32(pe, base + 12);
    const std::uint32_t rawSize = read32(pe, base + 16);
    const std::uint32_t rawOffset = read32(pe, base + 20);
    if (rawSize != 0 && (rawOffset > pe.size() || rawSize > pe.size() - rawOffset)) {
      sectionsOk = false;
    }
    if (address % 0x1000 != 0) aligned = false;
    if (virtualSize != 0 && address + virtualSize > sizeOfImage) sectionsOk = false;
    if (address < previousEnd) entriesOk = false;
    previousEnd = address + virtualSize;
  }
  check(sectionsOk, "every section lies in the file and inside SizeOfImage");
  check(aligned, "every section RVA is page aligned");
  check(entriesOk, "the sections are in ascending, non-overlapping order");

  check(entry != 0 && entry < sizeOfImage, "the entry point lies in the image");
  const std::size_t textSection = findSection(pe, ".text");
  check(textSection != 0, ".text is present");
  if (textSection != 0) {
    const std::uint32_t textRva = read32(pe, textSection + 12);
    const std::uint32_t textSize = read32(pe, textSection + 8);
    check(entry >= textRva && entry < textRva + textSize, "the entry point lies in .text");
  }

  // Each non-empty data directory must name a mapped range.
  const std::size_t directories = 0x58 + 112;
  bool directoriesOk = true;
  for (std::size_t i = 0; i < 16; ++i) {
    const std::uint32_t rva = read32(pe, directories + i * 8);
    const std::uint32_t size = read32(pe, directories + i * 8 + 4);
    if (rva == 0 && size == 0) continue;
    if (rva >= sizeOfImage || size > sizeOfImage - rva) directoriesOk = false;
  }
  check(directoriesOk, "every data directory lies in the image");

  // The import descriptors are a NULL-terminated array; a missing terminator
  // makes the loader read past the table.
  const std::uint32_t importRva = read32(pe, directories + 8);
  const std::size_t idata = findSection(pe, ".idata");
  check(importRva != 0 && idata != 0, "the import directory is in .idata");
  if (idata != 0 && importRva != 0) {
    const std::uint32_t idataRva = read32(pe, idata + 12);
    const std::uint32_t idataSize = read32(pe, idata + 8);
    const std::uint32_t idataOffset = read32(pe, idata + 20);
    std::size_t descriptor = idataOffset + (importRva - idataRva);
    int descriptors = 0;
    bool terminated = false;
    while (descriptor + 20 <= idataOffset + idataSize) {
      const std::uint32_t originalFirstThunk = read32(pe, descriptor);
      const std::uint32_t name = read32(pe, descriptor + 12);
      const std::uint32_t firstThunk = read32(pe, descriptor + 16);
      if (originalFirstThunk == 0 && name == 0 && firstThunk == 0) {
        terminated = true;
        break;
      }
      if (name < idataRva || name >= idataRva + idataSize) {
        terminated = false;
        break;
      }
      // The loader binds through FirstThunk; a descriptor that names a DLL but
      // carries no address table imports nothing and the image faults on the
      // first call.
      if (firstThunk < idataRva || firstThunk >= idataRva + idataSize) {
        terminated = false;
        break;
      }
      ++descriptors;
      descriptor += 20;
    }
    check(terminated, "the import descriptors are NULL terminated");
    check(descriptors > 0, "the import table has at least one DLL");
  }
}

}  // namespace

void testWinsockImport() {
  // `std.internal.net` on Windows binds the Winsock entry points by their
  // plain names. The own linker must group them under `ws2_32.dll`; a fallback
  // to kernel32/ucrtbase produces an image the loader cannot bind.
  const std::vector<std::uint8_t> text = {0xE8, 0, 0, 0, 0, 0xC3};  // call rel32; ret
  std::vector<ExternalRef> externals;
  externals.push_back(ExternalRef{1, "WSAStartup", true});
  std::vector<ExportedSymbol> exports;
  exports.push_back(ExportedSymbol{"main", 0});
  const std::vector<std::uint8_t> object = buildRelocatableObject(
      Target::winX64(), text, {}, externals, exports);
  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> pe = linkHostedExecutable(
      std::vector<LinkInput>{{"net.obj", object}}, options);
  const std::size_t idata = findSection(pe, ".idata");
  check(idata != 0, "the Winsock image has .idata");
  if (idata == 0) return;
  const std::uint32_t size = read32(pe, idata + 8);
  const std::uint32_t offset = read32(pe, idata + 20);
  check(contains(pe, offset, size, "WSAStartup"), "imports WSAStartup");
  check(contains(pe, offset, size, "ws2_32.dll"), "imports ws2_32.dll");
}

void testDnsImport() {
  // `std.internal.net.resolveIPv4` binds `getaddrinfo` by its plain name. The
  // own linker must group it under `ws2_32.dll`; a fallback to kernel32 or
  // ucrtbase produces an image the loader cannot bind.
  const std::vector<std::uint8_t> text = {0xE8, 0, 0, 0, 0, 0xC3};  // call rel32; ret
  std::vector<ExternalRef> externals;
  externals.push_back(ExternalRef{1, "getaddrinfo", true});
  std::vector<ExportedSymbol> exports;
  exports.push_back(ExportedSymbol{"main", 0});
  const std::vector<std::uint8_t> object =
      buildRelocatableObject(Target::winX64(), text, {}, externals, exports);
  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> pe =
      linkHostedExecutable(std::vector<LinkInput>{{"dns.obj", object}}, options);
  const std::size_t idata = findSection(pe, ".idata");
  check(idata != 0, "the DNS image has .idata");
  if (idata == 0) return;
  const std::uint32_t size = read32(pe, idata + 8);
  const std::uint32_t offset = read32(pe, idata + 20);
  check(contains(pe, offset, size, "getaddrinfo"), "imports getaddrinfo");
  check(contains(pe, offset, size, "ws2_32.dll"), "imports ws2_32.dll");
}

void testAotUnwind() {
  const std::vector<std::uint8_t> text(32, 0x90);
  const std::vector<FunctionUnwind> functions = {
      {0, 16, 8, 16, true, {3, 12, 13, 14, 15}, {2, 3, 4, 5, 6}},
      {16, 32, 16, 11, false, {}, {}},   // a function: push + mov + sub rsp, 16
      {32, 48, 0, 4, false, {}, {}},     // the main wrapper: push + mov, no sub
      {48, 64, 16, 9, false, {3}, {5}},  // push rbx after the mov, then sub rsp, 16
  };
  const std::vector<std::uint8_t> pe = buildStaticPe(Target::winX64(), text, {}, 0, functions);
  const std::size_t oh = 0x44 + 20;
  const std::uint32_t exceptionRva = read32(pe, oh + 112 + 3 * 8);
  const std::uint32_t exceptionSize = read32(pe, oh + 112 + 3 * 8 + 4);
  check(exceptionRva != 0, "the AOT image has an exception directory");
  check(exceptionSize == 48, "the exception directory covers four functions");
  const std::size_t rdata = findSection(pe, ".rdata");
  const std::size_t textSection = findSection(pe, ".text");
  check(rdata != 0 && textSection != 0, "the AOT image has .rdata and .text");
  if (rdata != 0 && textSection != 0) {
    const std::uint32_t rdataRva = read32(pe, rdata + 12);
    const std::uint32_t rdataRaw = read32(pe, rdata + 20);
    const std::uint32_t textRva = read32(pe, textSection + 12);
    check(exceptionRva == rdataRva, "the exception directory is .pdata");
    check(read32(pe, rdataRaw) == textRva, "the root begins at the .text base");
    check(read32(pe, rdataRaw + 4) == textRva + 16, "the root ends at +16");
    const std::uint32_t unwindRva = read32(pe, rdataRaw + 8);
    check(unwindRva == rdataRva + 48, "the root unwind info follows .pdata");
    const std::uint32_t unwindAt = rdataRaw + (unwindRva - rdataRva);
    check((pe[unwindAt] & 0x07) == 1, "UNWIND_INFO version 1");
    check(pe[unwindAt + 1] == 16, "the root prologue is 16 bytes");
    check((pe[unwindAt + 2] & 0x0F) == 8, "the root has eight unwind codes");
    check((pe[unwindAt + 3] & 0x0F) == 5, "the frame register is RBP");
    check((pe[unwindAt + 5] & 0x0F) == 2, "the first code allocates the frame");
    // The second function's UNWIND_INFO follows the root's (20 bytes, padded).
    const std::uint32_t secondRva = read32(pe, rdataRaw + 12 + 8);
    check(secondRva == unwindRva + 20, "the second unwind info follows the first");
    const std::uint32_t secondAt = rdataRaw + (secondRva - rdataRva);
    check(pe[secondAt + 1] == 11, "the function prologue is 11 bytes");
    check((pe[secondAt + 2] & 0x0F) == 3, "the function has three unwind codes");
    // The main wrapper's UNWIND_INFO follows the function's (12 bytes).
    const std::uint32_t mainRva = read32(pe, rdataRaw + 24 + 8);
    const std::uint32_t mainAt = rdataRaw + (mainRva - rdataRva);
    check(pe[mainAt + 1] == 4, "the main prologue is 4 bytes");
    check((pe[mainAt + 2] & 0x0F) == 2, "the main has two unwind codes");
    check((pe[mainAt + 5] & 0x0F) == 3, "the main sets the frame register");
    // The root's codes are in reverse prologue order: after the allocation the
    // pushes run r15 down to rbx, then the `mov`, then the `push rbp`.
    check((pe[unwindAt + 7] >> 4) == 15, "the second code is push r15");
    // The chain function pushes rbx after `mov rbp, rsp`; its first code is the
    // allocation, the second the rbx push, then the mov and the rbp.
    const std::uint32_t chainRva = read32(pe, rdataRaw + 36 + 8);
    const std::uint32_t chainAt = rdataRaw + (chainRva - rdataRva);
    check(pe[chainAt + 1] == 9, "the chain prologue is 9 bytes");
    check((pe[chainAt + 2] & 0x0F) == 4, "the chain has four unwind codes");
    check((pe[chainAt + 7] & 0x0F) == 0 && (pe[chainAt + 7] >> 4) == 3,
          "the chain's second code is push rbx");
  }
}

int main() {
  // A minimal `main`: sub rsp, 0x28; call _write; add rsp, 0x28; ret.
  const std::vector<std::uint8_t> text = {
      0x48, 0x83, 0xEC, 0x28, 0xE8, 0x00, 0x00, 0x00,
      0x00, 0x48, 0x83, 0xC4, 0x28, 0xC3};
  std::vector<ExternalRef> externals;
  externals.push_back(ExternalRef{5, "_write", true});
  std::vector<ExportedSymbol> exports;
  exports.push_back(ExportedSymbol{"main", 0});

  const std::vector<std::uint8_t> object = buildRelocatableObject(
      Target::winX64(), text, {}, externals, exports);
  LinkOptions options;
  options.target = Target::winX64();
  const std::vector<std::uint8_t> pe = linkHostedExecutable(
      std::vector<LinkInput>{{"main.obj", object}}, options);

  check(pe.size() > 0x200, "the PE image has a header and sections");
  check(read16(pe, 0) == 0x5A4D, "DOS magic is MZ");
  check(read32(pe, 0x3C) == 0x40, "e_lfanew points at the PE signature");
  check(read32(pe, 0x40) == 0x00004550, "PE signature is present");
  check(read16(pe, 0x44) == 0x8664, "machine is AMD64");
  check(read16(pe, 0x58) == 0x020B, "optional header is PE32+");
  check(read64(pe, 0x58 + 24) == 0x140000000, "image base is 0x140000000");
  check(read16(pe, 0x58 + 68) == 3, "subsystem is console");
  check(read32(pe, 0x58 + 16) != 0, "the image has an entry point");

  const std::size_t idata = findSection(pe, ".idata");
  const std::size_t textSection = findSection(pe, ".text");
  check(idata != 0, ".idata section is present");
  check(textSection != 0, ".text section is present");
  if (idata == 0 || textSection == 0) return 1;

  const std::uint32_t idataRva = read32(pe, idata + 12);
  const std::uint32_t idataSize = read32(pe, idata + 8);
  const std::uint32_t idataOffset = read32(pe, idata + 20);
  const std::uint32_t textRva = read32(pe, textSection + 12);
  const std::uint32_t textSize = read32(pe, textSection + 8);
  const std::uint32_t textOffset = read32(pe, textSection + 20);
  const std::uint32_t entry = read32(pe, 0x58 + 16);

  check(idataRva == 0x1000, ".idata is mapped at 0x1000");
  check(entry >= textRva && entry < textRva + textSize,
        "the entry point lies in .text");
  check(read32(pe, 0x58 + 112 + 8) == idataRva,
        "the import directory points at .idata");
  check(read32(pe, 0x58 + 112 + 12) != 0, "the import directory has a size");
  check(read32(pe, 0x58 + 112 + 12 * 8) != 0, "the IAT directory is present");

  check(contains(pe, idataOffset, idataSize, "_write"), "imports _write");
  check(contains(pe, idataOffset, idataSize, "ExitProcess"),
        "imports ExitProcess");
  check(contains(pe, idataOffset, idataSize, "__getmainargs"),
        "imports __getmainargs");
  check(contains(pe, idataOffset, idataSize, "ucrtbase.dll"),
        "imports ucrtbase.dll");
  check(contains(pe, idataOffset, idataSize, "kernel32.dll"),
        "imports kernel32.dll");
  check(contains(pe, idataOffset, idataSize, "msvcrt.dll"),
        "imports msvcrt.dll");

  // The first thunk follows the 14-byte program text.
  check(textSize >= 14 + 6 * 3 + 88, ".text holds the thunks and _start");
  check(pe[textOffset + 14] == 0xFF && pe[textOffset + 15] == 0x25,
        "the first import thunk is jmp [rip + IAT]");

  const std::uint32_t startOffset = entry - textRva;
  check(startOffset + 88 <= textSize, "_start lies inside .text");
  check(pe[textOffset + startOffset] == 0x48 &&
            pe[textOffset + startOffset + 1] == 0x83 &&
            pe[textOffset + startOffset + 2] == 0xEC,
        "_start aligns the stack");
  check(pe[textOffset + startOffset + 4] == 0x48 &&
            pe[textOffset + startOffset + 5] == 0x83 &&
            pe[textOffset + startOffset + 6] == 0xEC,
        "_start reserves the argument frame");
  std::size_t mainCall = 0;
  for (std::size_t i = startOffset; i + 5 <= textSize; ++i) {
    if (pe[textOffset + i] != 0xE8) continue;
    const std::int64_t target = static_cast<std::int64_t>(i) + 5 +
        static_cast<std::int32_t>(read32(pe, textOffset + i + 1));
    if (target == 0) {
      mainCall = i;
      break;
    }
  }
  check(mainCall != 0, "_start calls main");
  check(mainCall != 0 &&
            static_cast<std::int64_t>(mainCall) + 5 +
                static_cast<std::int32_t>(read32(pe, textOffset + mainCall + 1)) == 0,
        "the _start call lands on main");
  bool exitCall = false;
  if (mainCall != 0) {
    for (std::size_t i = mainCall + 5; i + 6 <= textSize && i < mainCall + 24; ++i) {
      if (pe[textOffset + i] == 0xFF && pe[textOffset + i + 1] == 0x15) {
        exitCall = true;
        break;
      }
    }
  }
  check(exitCall, "_start calls ExitProcess through the IAT");
  check(read32(pe, 0x58 + 112 + 12 * 3) == 0 &&
            read32(pe, 0x58 + 112 + 12 * 3 + 4) == 0,
        "the AOT image has no exception directory");
  check(read32(pe, 0x58 + 112 + 12 * 9) == 0 &&
            read32(pe, 0x58 + 112 + 12 * 9 + 4) == 0,
        "the AOT image has no TLS directory");

  testUnwindLoaded();
  testTlsLoaded();
  testTlsCallbacks();
  testAotUnwind();
  testRelocatable();
  testCoffDataSection();
  testArchive();
  testContainerStructure();
  testWinsockImport();
  testDnsImport();
  return failures == 0 ? 0 : 1;
}
