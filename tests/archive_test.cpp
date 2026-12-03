// Structural test for the archive writer (PHASE 10.4): packs emitted objects
// into a System V/GNU `ar` archive (ELF and Mach-O members) and an MSVC `.lib`
// (COFF members), then reads the container back -- the header, the `/` symbol
// index, the `//` long-name table and the member payloads -- and links an
// executable from the archive alone, which is what a library is for.
//
// The archive is also compared byte for byte with a second build: a library
// carries no timestamp, uid or gid, so two runs over the same objects are
// identical, the same determinism rule the images follow.
//
// The image cases need the target libc for the symbol check, so they run on
// Linux; the container checks run everywhere.

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "native/archive.h"
#include "native/codegen.h"
#include "native/link.h"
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

static std::uint32_t readBig32(const std::vector<std::uint8_t>& b, std::size_t off) {
  return (static_cast<std::uint32_t>(b[off]) << 24) |
         (static_cast<std::uint32_t>(b[off + 1]) << 16) |
         (static_cast<std::uint32_t>(b[off + 2]) << 8) | static_cast<std::uint32_t>(b[off + 3]);
}

static std::string readField(const std::vector<std::uint8_t>& b, std::size_t off,
                             std::size_t width) {
  std::string text(reinterpret_cast<const char*>(b.data() + off), width);
  while (!text.empty() && text.back() == ' ') text.pop_back();
  return text;
}

// One member header as the archive stores it: the name field, the payload and
// where the next header starts.
struct MemberView {
  std::string name;
  std::vector<std::uint8_t> data;
  std::size_t next = 0;
};

static MemberView readMember(const std::vector<std::uint8_t>& archive, std::size_t at) {
  MemberView member;
  member.name = readField(archive, at, 16);
  std::size_t size = 0;
  for (std::size_t i = 48; i < 58; ++i) {
    if (archive[at + i] == ' ') continue;
    size = size * 10 + static_cast<std::size_t>(archive[at + i] - '0');
  }
  member.data.assign(archive.begin() + static_cast<std::ptrdiff_t>(at + 60),
                     archive.begin() + static_cast<std::ptrdiff_t>(at + 60 + size));
  member.next = at + 60 + size + (size % 2);
  return member;
}

// The `/` symbol index: a big-endian count, one offset per symbol, then the
// names NUL-terminated. Returns each name with the header offset it points at.
static std::vector<std::pair<std::string, std::size_t>> readSymbolIndex(
    const std::vector<std::uint8_t>& index) {
  std::vector<std::pair<std::string, std::size_t>> entries;
  if (index.size() < 4) return entries;
  const std::uint32_t count = readBig32(index, 0);
  std::size_t namesAt = 4 + 4 * static_cast<std::size_t>(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::size_t offset = readBig32(index, 4 + 4 * static_cast<std::size_t>(i));
    const std::size_t start = namesAt;
    std::size_t end = start;
    while (end < index.size() && index[end] != 0) ++end;
    entries.emplace_back(
        std::string(reinterpret_cast<const char*>(index.data() + start), end - start), offset);
    namesAt = end + 1;
  }
  return entries;
}

static std::vector<std::uint8_t> makeElfObject(const std::string& exportName,
                                               const std::string& externalName) {
  // `call <external>; ret`, so the object has a text byte, one relocation and
  // one exported symbol -- the shape a real object has.
  std::vector<std::uint8_t> text = {0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3};
  std::vector<ExternalRef> externals;
  externals.push_back(ExternalRef{1, externalName, true});
  std::vector<ExportedSymbol> exports;
  exports.push_back(ExportedSymbol{exportName, 0});
  return buildRelocatableObject(Target::linuxX64(), text, {}, externals, exports);
}

static std::vector<std::uint8_t> makeCoffObject(const std::string& exportName) {
  // `sub rsp, 0x28; call _write; add rsp, 0x28; ret`: the shape the PE linker
  // expects of `main` (a `_write` import and a stack argument area).
  std::vector<std::uint8_t> text = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x00, 0x00,
                                    0x00, 0x00, 0x48, 0x83, 0xC4, 0x28, 0xC3};
  std::vector<ExternalRef> externals;
  externals.push_back(ExternalRef{5, "_write", true});
  std::vector<ExportedSymbol> exports;
  exports.push_back(ExportedSymbol{exportName, 0});
  return buildRelocatableObject(Target::winX64(), text, {}, externals, exports);
}

static void testElfArchive() {
  const std::vector<std::uint8_t> first = makeElfObject("alpha", "puts");
  const std::vector<std::uint8_t> second = makeElfObject("beta", "printf");
  const std::vector<ArchiveMemberInput> members = {{"first.o", first}, {"second.o", second}};
  const std::vector<std::uint8_t> archive = buildArchive(Target::linuxX64(), members);

  check(archive.size() > 8 && std::string(archive.begin(), archive.begin() + 8) == "!<arch>\n",
        "the archive starts with the !<arch> magic");

  const MemberView index = readMember(archive, 8);
  check(index.name == "/", "the first member is the symbol index");
  const auto symbols = readSymbolIndex(index.data);
  check(symbols.size() == 2, "the index lists both exported symbols");
  if (symbols.size() == 2) {
    check(symbols[0].first == "alpha" && symbols[1].first == "beta",
          "the index lists the symbol names in member order");
    const MemberView atOffset = readMember(archive, symbols[0].second);
    check(atOffset.name == "first.o/", "the index offset points at the member header");
    check(atOffset.data == first, "the member payload is the object byte for byte");
  }

  const MemberView firstMember = readMember(archive, index.next);
  check(firstMember.name == "first.o/", "the first member carries its own name");
  const MemberView secondMember = readMember(archive, firstMember.next);
  check(secondMember.name == "second.o/", "the second member carries its own name");
  check(secondMember.data == second, "the second payload is the object byte for byte");
  check(secondMember.next == archive.size(), "the members cover the whole archive");

  const std::vector<std::uint8_t> again = buildArchive(Target::linuxX64(), members);
  check(again == archive, "two archives of the same objects are byte-identical");
}

static void testLongNames() {
  const std::string longName = "a_very_long_object_file_name.o";
  const std::vector<std::uint8_t> object = makeElfObject("gamma", "puts");
  const std::vector<std::uint8_t> archive = buildArchive(Target::linuxX64(), {{longName, object}});

  const MemberView index = readMember(archive, 8);
  const MemberView longNames = readMember(archive, index.next);
  check(longNames.name == "//", "a long name adds the // table");
  const std::string table(reinterpret_cast<const char*>(longNames.data.data()),
                          longNames.data.size());
  check(table == longName + "/\n", "the // table holds the name with its /\\n");

  const MemberView member = readMember(archive, longNames.next);
  check(member.name == "/0", "the member header references the // entry");
  check(member.data == object, "the long-named payload is intact");
}

static void testCoffArchive() {
  const std::vector<std::uint8_t> object = makeCoffObject("main");
  const std::vector<std::uint8_t> archive = buildArchive(Target::winX64(), {{"main.obj", object}});

  check(archive.size() > 8 && std::string(archive.begin(), archive.begin() + 8) == "!<arch>\n",
        "the .lib starts with the !<arch> magic");
  const MemberView first = readMember(archive, 8);
  check(first.name == "/", "the .lib leads with the first linker member");
  const MemberView second = readMember(archive, first.next);
  check(second.name == "/", "the .lib carries the second linker member");
  check(second.data.size() >= 14, "the second linker member has the member index");
  check(read16(second.data, 0) == 1, "the second linker member indexes one object");
  check(read16(second.data, 12) == 1, "the symbol's member index is one-based");

  const MemberView member = readMember(archive, second.next);
  check(member.name == "main.obj/", "the COFF member follows the linker members");
  check(member.data == object, "the COFF payload is the object byte for byte");

  const std::vector<std::uint8_t> again = buildArchive(Target::winX64(), {{"main.obj", object}});
  check(again == archive, "two .lib files of the same object are byte-identical");

  // The own Windows linker reads the archive and must find the member.
  LinkOptions options;
  options.target = Target::winX64();
  bool linked = true;
  try {
    linkHostedExecutable(std::vector<LinkInput>{{"libmain.lib", archive}}, options);
  } catch (const LinkError& error) {
    std::printf("link error: %s\n", error.what());
    linked = false;
  }
  check(linked, "the own Windows linker links from the .lib alone");
}

static void testMachoArchive() {
  std::vector<std::uint8_t> text = {0xE8, 0x00, 0x00, 0x00, 0x00, 0xC3};
  std::vector<ExternalRef> externals;
  externals.push_back(ExternalRef{1, "_puts", true});
  std::vector<ExportedSymbol> exports;
  exports.push_back(ExportedSymbol{"main", 0});
  const std::vector<std::uint8_t> object =
      buildRelocatableObject(Target::macX64(), text, {}, externals, exports);

  const std::vector<std::uint8_t> archive = buildArchive(Target::macX64(), {{"main.o", object}});
  const MemberView index = readMember(archive, 8);
  const auto symbols = readSymbolIndex(index.data);
  check(symbols.size() == 1 && symbols[0].first == "_main",
        "the Mach-O index keeps the leading underscore");
  const MemberView member = readMember(archive, index.next);
  check(member.data == object, "the Mach-O payload is the object byte for byte");
}

static void testErrors() {
  const std::vector<std::uint8_t> object = makeElfObject("alpha", "puts");
  bool duplicate = false;
  try {
    buildArchive(Target::linuxX64(), {{"a.o", object}, {"a.o", object}});
  } catch (const LinkError& error) {
    duplicate = std::string(error.what()).find("named 'a.o'") != std::string::npos;
  }
  check(duplicate, "two members with one name are rejected");

  bool notObject = false;
  try {
    buildArchive(Target::linuxX64(), {{"junk.o", {1, 2, 3, 4}}});
  } catch (const LinkError& error) {
    notObject = std::string(error.what()).find("ELF") != std::string::npos;
  }
  check(notObject, "a member that is not an object is rejected");

  bool empty = false;
  try {
    buildArchive(Target::linuxX64(), {});
  } catch (const LinkError&) {
    empty = true;
  }
  check(empty, "an empty archive is rejected");
}

#ifdef __linux__
static void testLinkFromArchive() {
  // A program whose only member is the archive's: the executable link seeds
  // `main`, so the member is pulled in even though no other object asks for it.
  const std::vector<std::uint8_t> program = makeElfObject("main", "puts");
  const std::vector<std::uint8_t> archive =
      buildArchive(Target::linuxX64(), {{"program.o", program}});
  LinkOptions options;
  options.target = Target::linuxX64();
  bool linked = true;
  std::vector<std::uint8_t> image;
  try {
    image = linkHostedExecutable(std::vector<LinkInput>{{"libprogram.a", archive}}, options);
  } catch (const LinkError& error) {
    std::printf("link error: %s\n", error.what());
    linked = false;
  }
  check(linked && image.size() > 64, "the own linker links an executable from the archive");
  if (image.size() > 64) {
    check(image[0] == 0x7F && image[1] == 'E' && image[2] == 'L' && image[3] == 'F',
          "the image is an ELF executable");
  }

  // The same input through `-r`: a relocatable output must leave `main`
  // undefined, so the archive contributes nothing and the link reports it.
  bool relocatableRejected = false;
  try {
    linkRelocatable(std::vector<LinkInput>{{"libprogram.a", archive}}, options);
  } catch (const LinkError& error) {
    relocatableRejected = std::string(error.what()).find("no input objects") != std::string::npos;
  }
  check(relocatableRejected, "-r pulls no member without an undefined symbol");
}
#endif

int main() {
  testElfArchive();
  testLongNames();
  testCoffArchive();
  testMachoArchive();
  testErrors();
#ifdef __linux__
  testLinkFromArchive();
#else
  std::printf("skipping image checks: the own linker targets x86-64 Linux\n");
#endif
  if (g_failures != 0) {
    std::printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all archive checks passed\n");
  return 0;
}
