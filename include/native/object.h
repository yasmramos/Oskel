#pragma once

#include <cstdint>
#include <vector>

#include "native/codegen.h"
#include "native/pe.h"
#include "native/target.h"

// Generates a relocatable object for the target's hosted link (PHASE 7f.4):
// ELF64 `ET_REL` for Linux, Mach-O `MH_OBJECT` for macOS and COFF
// `IMAGE_FILE_MACHINE_AMD64` for Windows.
//
// This is the container the *hosted* link mode needs. A freestanding image is
// closed by the emitter itself -- every `call` resolves through a label and the
// entry point is a fixed address -- so it needs no linker. A hosted image must
// resolve symbols the program does not define (libc's `write`, `exit`, `malloc`
// and, from 7f.5, any `extern "C"` the source names), and only a linker can do
// that. The emitter therefore wraps the code buffer in an object with the
// format's relocation and symbol tables:
//
//   - ELF: `.rela.text` (`R_X86_64_PLT32` for a call, `R_X86_64_PC32` for an
//     address) plus `.symtab`/`.strtab`.
//   - Mach-O: pcrel `X86_64_RELOC_BRANCH`/`X86_64_RELOC_SIGNED` entries plus
//     `LC_SYMTAB`; every symbol name carries the Mach-O leading underscore.
//   - COFF: `IMAGE_REL_AMD64_REL32` entries plus the 18-byte symbol table and
//     its string table.
//
// The result is fed to the host C compiler, which links it against the system C
// library. The object carries no program header and no entry point: those are
// the linker's job, exactly as for an object a C compiler emits.
// A local Mach-O relocation names a *section ordinal*, never a symbol index.
// `__text` is always the first section of the object, so its ordinal is 1; the
// writer (`object.cpp`) and the reader (`macho.cpp`) share this constant so the
// `__compact_unwind` relocations cannot drift apart again.
inline constexpr std::uint32_t kMachOTextSectionOrdinal = 1;

// `data` is the object's writable state: bytes that live in `.data` and that
// the code reaches with `CodeGen::leaRipData`. It is how a module keeps the
// global table and the arena cursor between calls from outside. Every x86-64
// container emits it -- ELF `.data`, COFF `.data`, Mach-O `__DATA,__data` --
// and the arm64 Mach-O writer rejects a block, because it addresses data
// through an ADRP/PAGEOFF12 pair it does not emit (BACKLOG section 6 item 28).
std::vector<std::uint8_t> buildRelocatableObject(const Target& target,
                                                 const std::vector<std::uint8_t>& text,
                                                 const std::vector<std::uint8_t>& rodata,
                                                 const std::vector<ExternalRef>& externals,
                                                 const std::vector<ExportedSymbol>& exports,
                                                 const std::vector<FunctionUnwind>& functions = {},
                                                 const std::vector<std::uint8_t>& data = {});
