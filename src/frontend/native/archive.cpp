#include "native/archive.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "native/link.h"

namespace {

// --- little-endian field readers, bounds-checked against the member ----------

std::uint16_t read16(const std::vector<std::uint8_t>& bytes, std::size_t at,
                     const std::string& member) {
  if (at + 2 > bytes.size()) {
    throw LinkError("'" + member + "' ends inside a header field");
  }
  return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

std::uint32_t read32(const std::vector<std::uint8_t>& bytes, std::size_t at,
                     const std::string& member) {
  if (at + 4 > bytes.size()) {
    throw LinkError("'" + member + "' ends inside a header field");
  }
  return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

std::uint64_t read64(const std::vector<std::uint8_t>& bytes, std::size_t at,
                     const std::string& member) {
  const std::uint64_t low = read32(bytes, at, member);
  const std::uint64_t high = read32(bytes, at + 4, member);
  return low | (high << 32);
}

std::string cStringAt(const std::vector<std::uint8_t>& bytes, std::size_t at, std::size_t end) {
  std::size_t stop = at;
  while (stop < end && stop < bytes.size() && bytes[stop] != 0) ++stop;
  return std::string(reinterpret_cast<const char*>(bytes.data() + at), stop - at);
}

// --- the symbols a member defines, per container ----------------------------

// ELF64: every global or weak symbol with a defined section. Section and file
// symbols carry no callable name and are what `.symtab` otherwise leads with.
std::vector<std::string> elfDefinedSymbols(const std::vector<std::uint8_t>& bytes,
                                           const std::string& member) {
  if (bytes.size() < 64 || bytes[0] != 0x7f || bytes[1] != 'E' || bytes[2] != 'L' ||
      bytes[3] != 'F' || bytes[4] != 2) {
    throw LinkError("'" + member + "' is not a 64-bit ELF object");
  }
  const std::uint64_t sectionOffset = read64(bytes, 0x28, member);
  const std::uint16_t sectionSize = read16(bytes, 0x3A, member);
  const std::uint16_t sectionCount = read16(bytes, 0x3C, member);
  if (sectionSize < 64) {
    throw LinkError("'" + member + "' has a malformed section header size");
  }

  std::vector<std::string> names;
  for (std::uint16_t i = 0; i < sectionCount; ++i) {
    const std::size_t at =
        static_cast<std::size_t>(sectionOffset) + static_cast<std::size_t>(i) * sectionSize;
    const std::uint32_t type = read32(bytes, at + 4, member);
    if (type != 2) continue;  // SHT_SYMTAB
    const std::uint64_t symbolsAt = read64(bytes, at + 24, member);
    const std::uint64_t symbolsSize = read64(bytes, at + 32, member);
    const std::uint32_t stringSection = read32(bytes, at + 40, member);
    const std::size_t stringHeader = static_cast<std::size_t>(sectionOffset) +
                                     static_cast<std::size_t>(stringSection) * sectionSize;
    const std::uint64_t stringsAt = read64(bytes, stringHeader + 24, member);
    const std::uint64_t stringsSize = read64(bytes, stringHeader + 32, member);
    const std::uint64_t end = symbolsAt + symbolsSize;
    if (end > bytes.size() || stringsAt + stringsSize > bytes.size()) {
      throw LinkError("'" + member + "' has a truncated symbol table");
    }
    for (std::uint64_t symbol = symbolsAt; symbol + 24 <= end; symbol += 24) {
      const std::uint32_t nameOffset = read32(bytes, symbol, member);
      const std::uint8_t info = bytes[symbol + 4];
      const std::uint16_t section = read16(bytes, symbol + 6, member);
      const std::uint8_t binding = static_cast<std::uint8_t>(info >> 4);
      const std::uint8_t kind = static_cast<std::uint8_t>(info & 0x0f);
      if (section == 0) continue;                  // SHN_UNDEF
      if (binding != 1 && binding != 2) continue;  // GLOBAL, WEAK
      if (kind == 3 || kind == 4) continue;        // SECTION, FILE
      const std::string name = cStringAt(bytes, static_cast<std::size_t>(stringsAt) + nameOffset,
                                         static_cast<std::size_t>(stringsAt + stringsSize));
      if (!name.empty()) names.push_back(name);
    }
  }
  return names;
}

// COFF: the external symbols a `.lib` index lists. The 18-byte record is
// followed by `NumberOfAuxSymbols` records that belong to it, so the walk skips
// them instead of reading them as symbols of their own.
std::vector<std::string> coffDefinedSymbols(const std::vector<std::uint8_t>& bytes,
                                            const std::string& member) {
  if (bytes.size() < 20 || read16(bytes, 0, member) != 0x8664) {
    throw LinkError("'" + member + "' is not an x86-64 COFF object");
  }
  const std::uint32_t symbolTable = read32(bytes, 8, member);
  const std::uint32_t symbolCount = read32(bytes, 12, member);
  if (symbolTable == 0 || symbolCount == 0) return {};
  const std::size_t stringsAt = static_cast<std::size_t>(symbolTable) + 18ull * symbolCount;
  if (stringsAt + 4 > bytes.size()) {
    throw LinkError("'" + member + "' has a truncated symbol table");
  }

  std::vector<std::string> names;
  for (std::uint32_t i = 0; i < symbolCount;) {
    const std::size_t at = static_cast<std::size_t>(symbolTable) + 18ull * i;
    if (at + 18 > bytes.size()) {
      throw LinkError("'" + member + "' has a truncated symbol table");
    }
    const std::int16_t section = static_cast<std::int16_t>(read16(bytes, at + 12, member));
    const std::uint8_t storageClass = bytes[at + 16];
    const std::uint8_t aux = bytes[at + 17];
    const bool external = storageClass == 2 && section > 0;
    if (external) {
      std::string name;
      if (read32(bytes, at, member) == 0) {
        const std::uint32_t offset = read32(bytes, at + 4, member);
        const std::size_t start = stringsAt + offset;
        if (start >= bytes.size()) {
          throw LinkError("'" + member + "' has an invalid long symbol name");
        }
        name = cStringAt(bytes, start, bytes.size());
      } else {
        name.assign(reinterpret_cast<const char*>(bytes.data() + at), 8);
        const std::size_t nul = name.find('\0');
        if (nul != std::string::npos) name.resize(nul);
      }
      if (!name.empty()) names.push_back(name);
    }
    i += 1u + aux;
  }
  return names;
}

// Mach-O `MH_OBJECT`: `LC_SYMTAB` and every `nlist_64` marked external, with a
// defined type and no debug (`N_STAB`) bits.
std::vector<std::string> machoDefinedSymbols(const std::vector<std::uint8_t>& bytes,
                                             const std::string& member) {
  if (bytes.size() < 32 || read32(bytes, 0, member) != 0xfeedfacf) {
    throw LinkError("'" + member + "' is not a 64-bit Mach-O object");
  }
  const std::uint32_t commandCount = read32(bytes, 16, member);
  std::size_t at = 32;
  std::uint32_t symbolTable = 0;
  std::uint32_t symbolCount = 0;
  std::uint32_t stringsAt = 0;
  for (std::uint32_t i = 0; i < commandCount; ++i) {
    const std::uint32_t command = read32(bytes, at, member);
    const std::uint32_t size = read32(bytes, at + 4, member);
    if (size < 8) throw LinkError("'" + member + "' has a malformed load command");
    if (command == 0x2) {  // LC_SYMTAB
      symbolTable = read32(bytes, at + 8, member);
      symbolCount = read32(bytes, at + 12, member);
      stringsAt = read32(bytes, at + 16, member);
    }
    at += size;
  }
  if (symbolTable == 0 || symbolCount == 0) return {};
  if (static_cast<std::size_t>(symbolTable) + 16ull * symbolCount > bytes.size()) {
    throw LinkError("'" + member + "' has a truncated symbol table");
  }
  std::vector<std::string> names;
  for (std::uint32_t i = 0; i < symbolCount; ++i) {
    const std::size_t symbol = static_cast<std::size_t>(symbolTable) + 16ull * i;
    const std::uint32_t nameOffset = read32(bytes, symbol, member);
    const std::uint8_t type = bytes[symbol + 4];
    if ((type & 0x01) == 0) continue;  // not N_EXT
    if ((type & 0x0e) == 0) continue;  // N_UNDF
    if ((type & 0xe0) != 0) continue;  // N_STAB
    const std::string name =
        cStringAt(bytes, static_cast<std::size_t>(stringsAt) + nameOffset, bytes.size());
    if (!name.empty()) names.push_back(name);
  }
  return names;
}

// --- the `ar` container -----------------------------------------------------

void writeField(std::vector<std::uint8_t>& out, const std::string& text, std::size_t width) {
  if (text.size() > width) {
    throw LinkError("archive header field '" + text + "' does not fit");
  }
  out.insert(out.end(), text.begin(), text.end());
  out.insert(out.end(), width - text.size(), ' ');
}

void writeBigEndian32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value >> 24));
  out.push_back(static_cast<std::uint8_t>(value >> 16));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
  out.push_back(static_cast<std::uint8_t>(value));
}

void writeLittleEndian32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
  out.push_back(static_cast<std::uint8_t>(value >> 16));
  out.push_back(static_cast<std::uint8_t>(value >> 24));
}

void writeLittleEndian16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
}

// One member: its 60-byte header and its data, padded to an even length so the
// next header starts on an even offset (what every `ar` reader assumes).
void writeMember(std::vector<std::uint8_t>& out, const std::string& name,
                 const std::vector<std::uint8_t>& data) {
  writeField(out, name, 16);
  writeField(out, "0", 12);      // mtime: fixed, so two builds are identical
  writeField(out, "0", 6);       // uid
  writeField(out, "0", 6);       // gid
  writeField(out, "100644", 8);  // mode
  writeField(out, std::to_string(data.size()), 10);
  out.push_back('`');
  out.push_back('\n');
  out.insert(out.end(), data.begin(), data.end());
  if (data.size() % 2 != 0) out.push_back('\n');
}

struct IndexedMember {
  std::string name;
  const std::vector<std::uint8_t>* bytes = nullptr;
  std::vector<std::string> symbols;
  std::size_t headerOffset = 0;
};

// The `//` long-name table and the `/N` references that read it. A name that
// fits in the 16-byte field is stored inline with the trailing `/` every `ar`
// writes; a longer one goes to the table as `name/\n`.
std::map<std::size_t, std::string> buildLongNameTable(std::vector<IndexedMember>& members,
                                                      std::vector<std::uint8_t>& table, bool coff) {
  std::map<std::size_t, std::string> references;
  for (IndexedMember& member : members) {
    if (member.name.size() + 1 <= 16) continue;
    references[table.size()] = member.name;
    table.insert(table.end(), member.name.begin(), member.name.end());
    // GNU `ar` terminates a long name with "/\n"; MSVC `lib` uses a bare NUL,
    // and the COFF reader looks for exactly that terminator.
    if (coff) {
      table.push_back(0);
    } else {
      table.push_back('/');
      table.push_back('\n');
    }
  }
  return references;
}

std::string memberFieldName(const IndexedMember& member,
                            const std::map<std::size_t, std::string>& longNames) {
  if (member.name.size() + 1 <= 16) return member.name + "/";
  for (const auto& entry : longNames) {
    if (entry.second == member.name) return "/" + std::to_string(entry.first);
  }
  throw LinkError("internal: no long-name entry for '" + member.name + "'");
}

// The `/` symbol index: a big-endian count, one big-endian header offset per
// symbol, then the names NUL-terminated. This is the System V layout both GNU
// `ar` and Apple's `ar` write.
std::vector<std::uint8_t> buildSymbolIndex(const std::vector<IndexedMember>& members) {
  std::vector<std::uint8_t> data;
  std::vector<std::pair<std::size_t, std::string>> entries;
  for (const IndexedMember& member : members) {
    for (const std::string& symbol : member.symbols) {
      entries.emplace_back(member.headerOffset, symbol);
    }
  }
  writeBigEndian32(data, static_cast<std::uint32_t>(entries.size()));
  for (const auto& entry : entries) {
    writeBigEndian32(data, static_cast<std::uint32_t>(entry.first));
  }
  for (const auto& entry : entries) {
    data.insert(data.end(), entry.second.begin(), entry.second.end());
    data.push_back(0);
  }
  return data;
}

// MSVC `.lib`: two linker members. The first is the big-endian symbol table;
// the second is the little-endian member index `link.exe` uses to decide which
// member to pull in. Both are needed: the first for a symbol lookup, the second
// for the member offsets.
void writeCoffLinkerMembers(std::vector<std::uint8_t>& out,
                            const std::vector<IndexedMember>& members,
                            const std::map<std::size_t, std::string>& longNames) {
  std::vector<std::pair<std::size_t, std::string>> symbols;
  for (const IndexedMember& member : members) {
    for (const std::string& symbol : member.symbols) {
      symbols.emplace_back(member.headerOffset, symbol);
    }
  }

  std::vector<std::uint8_t> first;
  writeBigEndian32(first, static_cast<std::uint32_t>(symbols.size()));
  for (const auto& entry : symbols) {
    writeBigEndian32(first, static_cast<std::uint32_t>(entry.first));
  }
  for (const auto& entry : symbols) {
    first.insert(first.end(), entry.second.begin(), entry.second.end());
    first.push_back(0);
  }
  writeMember(out, "/", first);

  std::vector<std::uint8_t> second;
  writeLittleEndian32(second, static_cast<std::uint32_t>(members.size()));
  for (const IndexedMember& member : members) {
    writeLittleEndian32(second, static_cast<std::uint32_t>(member.headerOffset));
  }
  writeLittleEndian32(second, static_cast<std::uint32_t>(symbols.size()));
  for (const auto& entry : symbols) {
    std::size_t index = 0;
    for (std::size_t i = 0; i < members.size(); ++i) {
      if (members[i].headerOffset == entry.first) {
        index = i + 1;  // 1-based member index
        break;
      }
    }
    writeLittleEndian16(second, static_cast<std::uint16_t>(index));
  }
  for (const auto& entry : symbols) {
    second.insert(second.end(), entry.second.begin(), entry.second.end());
    second.push_back(0);
  }
  writeMember(out, "/", second);
  (void)longNames;
}

}  // namespace

std::vector<std::uint8_t> buildArchive(const Target& target,
                                       const std::vector<ArchiveMemberInput>& members) {
  if (members.empty()) {
    throw LinkError("an archive needs at least one member");
  }
  const bool coff = target.os == Os::Windows;
  const bool macho = target.os == Os::MacOs;

  std::vector<IndexedMember> indexed;
  indexed.reserve(members.size());
  for (const ArchiveMemberInput& member : members) {
    if (member.name.empty()) {
      throw LinkError("an archive member needs a name");
    }
    for (const IndexedMember& other : indexed) {
      if (other.name == member.name) {
        throw LinkError("two archive members are named '" + member.name + "'");
      }
    }
    IndexedMember entry;
    entry.name = member.name;
    entry.bytes = &member.bytes;
    entry.symbols = coff    ? coffDefinedSymbols(member.bytes, member.name)
                    : macho ? machoDefinedSymbols(member.bytes, member.name)
                            : elfDefinedSymbols(member.bytes, member.name);
    indexed.push_back(std::move(entry));
  }

  std::vector<std::uint8_t> out;
  out.insert(out.end(), {'!', '<', 'a', 'r', 'c', 'h', '>', '\n'});

  // The long-name table is written before the members, but the member headers
  // are what it refers to, so it is built first and written second: the `/`
  // index and `//` table both sit at the front of the archive.
  std::vector<std::uint8_t> longNameTable;
  const std::map<std::size_t, std::string> longNames =
      buildLongNameTable(indexed, longNameTable, coff);

  if (coff) {
    // The linker members' own offsets are not indexed; only the object members
    // are. Compute them from the size of everything written before them.
    std::size_t offset = out.size();
    std::vector<IndexedMember> sized = indexed;
    // The two linker members and the long-name table precede the objects; their
    // sizes are known once the symbol lists are (the symbol table depends only
    // on names and counts, never on the offsets it records), so one pass with
    // placeholder offsets is enough to size them.
    for (IndexedMember& member : sized) member.headerOffset = 0;
    std::vector<std::uint8_t> probe;
    writeCoffLinkerMembers(probe, sized, longNames);
    offset += probe.size();
    if (!longNameTable.empty()) {
      offset += 60 + longNameTable.size() + (longNameTable.size() % 2);
    }
    std::size_t cursor = offset;
    for (IndexedMember& member : indexed) {
      member.headerOffset = cursor;
      cursor += 60 + member.bytes->size() + (member.bytes->size() % 2);
    }
    writeCoffLinkerMembers(out, indexed, longNames);
  } else {
    std::size_t offset = out.size();
    // The `/` index depends on the member offsets, which depend on the index's
    // own size, which depends on the symbol names only. Size it with a zero
    // offset pass, then fill the real offsets in.
    std::vector<IndexedMember> sized = indexed;
    for (IndexedMember& member : sized) member.headerOffset = 0;
    const std::vector<std::uint8_t> probe = buildSymbolIndex(sized);
    offset += 60 + probe.size() + (probe.size() % 2);
    if (!longNameTable.empty()) {
      offset += 60 + longNameTable.size() + (longNameTable.size() % 2);
    }
    std::size_t cursor = offset;
    for (IndexedMember& member : indexed) {
      member.headerOffset = cursor;
      cursor += 60 + member.bytes->size() + (member.bytes->size() % 2);
    }
    writeMember(out, "/", buildSymbolIndex(indexed));
  }

  if (!longNameTable.empty()) {
    writeMember(out, "//", longNameTable);
  }
  for (const IndexedMember& member : indexed) {
    writeMember(out, memberFieldName(member, longNames), *member.bytes);
  }
  return out;
}
