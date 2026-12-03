#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "native/target.h"

// PHASE 10.4: the archive writer.
//
// `oskel build --emit-object` writes one relocatable object and `oskelld -r`
// combines several into another. This module packs those objects into the file
// a linker consumes as a single library:
//
//   - System V/GNU `ar` (`libfoo.a`) for ELF and Mach-O members: the
//     `!<arch>` container, a `/` symbol index and a `//` long-name table.
//   - MSVC `.lib` for COFF members: the same container carrying the two linker
//     members `link.exe` reads -- the big-endian symbol table and the
//     little-endian member index.
//
// The symbol index is what lets `ld`/`cl` pull a member in by name without a
// separate `ranlib`/`lib` step. The project's own linker ignores it and scans
// each member's own symbol table instead, so one file serves both consumers.
//
// The output is deterministic -- no timestamp, no uid/gid, a fixed mode -- so
// two builds of the same objects are byte-identical, the rule every image in
// this project follows.
struct ArchiveMemberInput {
  std::string name;                 // stored member name, e.g. "math.o"
  std::vector<std::uint8_t> bytes;  // a relocatable object for `target`
};

// Throws `LinkError` (`native/link.h`) when a member is not a relocatable
// object this module understands, when two members share a name, or when the
// member's container does not match the target's.
std::vector<std::uint8_t> buildArchive(const Target& target,
                                       const std::vector<ArchiveMemberInput>& members);
