#pragma once

#include <cstdint>
#include <vector>

#include "native/target.h"

// Generates a static PE32+ executable (Windows x86-64) with no external
// dependencies. Non-PIE: fixed image base (0x140000000).
//
// The generated binary contains:
//   - DOS header (64 bytes)
//   - PE signature + COFF file header
//   - Optional header (PE32+)
//   - Section headers (.idata, .text)
//   - .idata (import directory for the kernel32 functions the prelude calls)
//   - .text (machine code)
//
// This is a minimal PE generator: it has no relocations, resources or TLS. It
// carries the `.pdata`/`.xdata` exception tables when the chunk records its
// functions. It is *not* position independent, so the COFF header carries
// IMAGE_FILE_RELOCS_STRIPPED and the loader maps the image at its preferred
// base. The import table is the only dynamic dependency: the prelude reaches
// the Windows API (WriteFile, GetStdHandle, ExitProcess, VirtualAlloc) through
// kernel32.dll, and parses the process command line for `args()` through
// msvcrt.dll's `__getmainargs`.
//
// The set of imported functions is fixed and known to the prelude, so the
// import table is built from a static list here and the prelude's call sites
// only need each slot's RVA, which `importIatRva` returns.

// The functions the Windows prelude imports, in a fixed order. The order
// defines the IAT layout, so `importIatRva` and the prelude agree on which slot
// holds which function. Every name comes from kernel32.dll except
// `GetMainArgs`: the UCRT does not export `__getmainargs`, so it is resolved
// from msvcrt.dll, the same compatibility DLL the hosted own linker names.
enum class PeImport : int {
  WriteFile = 0,
  GetStdHandle,
  ExitProcess,
  VirtualAlloc,
  GetSystemTimeAsFileTime,
  GetTickCount64,
  CreateFileA,
  ReadFile,
  CloseHandle,
  SetFilePointerEx,
  DeleteFileA,
  MoveFileA,
  CreateDirectoryA,
  RemoveDirectoryA,
  SetCurrentDirectoryA,
  GetCurrentDirectoryA,
  FindFirstFileA,
  FindNextFileA,
  FindClose,
  GetFileAttributesExA,
  QueryPerformanceCounter,
  QueryPerformanceFrequency,
  GetFileType,
  WaitForMultipleObjects,
  Sleep,
  GetMainArgs,
  Count,
};

// The IAT slot RVA for `import`, valid for any image `buildStaticPe` produces
// (the import section sits at a fixed RVA, so the slot addresses do not depend
// on the size of the program). A prelude emits
// `call qword ptr [rip + (slotRva - (textRva + callSiteOffset + 6))]`.
std::uint32_t importIatRva(PeImport import);

// RVA of the `.text` section (where the machine code is mapped). The prelude
// needs it to compute the RIP-relative displacement of an IAT call.
constexpr std::uint32_t kPeTextRva = 0x2000;

// Fixed image base of the generated (non-PIE) executable.
constexpr std::uint64_t kPeImageBase = 0x140000000;

// The stack the loader reserves for the generated process. Windows' own
// default is 1 MiB, but the AOT runtime has no call-depth guard -- the VM's
// call-depth limit is the interpreter's, not the native code's -- so the
// recursion a program reaches is bounded only by the OS stack. Linux hands a
// process 8 MiB by default (`ulimit -s`), so reserving the same here keeps a
// program that runs as a Linux AOT binary from being killed on Windows: a few
// thousand frames with a non-trivial local set overflow 1 MiB, and Windows
// tears the process down with no message. Only the reserve is set; the loader
// commits `kPeStackCommit` up front and grows the stack on demand up to it.
constexpr std::uint64_t kPeStackReserve = 8ull * 1024 * 1024;
constexpr std::uint64_t kPeStackCommit = 0x1000;

// One lowered function's prologue, for the `.pdata`/`.xdata` exception tables.
// `start`/`end` are `.text` offsets (end exclusive), `frameSize` is the stack
// the prologue allocates and `prologueSize` its byte length; `root` selects the
// chunk's six-register prologue instead of a function's one-register prologue.
struct FunctionUnwind {
  std::uint64_t start = 0;
  std::uint64_t end = 0;
  std::uint32_t frameSize = 0;
  std::uint8_t prologueSize = 0;
  bool root = false;
  // Registers pushed after `mov rbp, rsp`, in prologue order, and the code
  // offset just past each push. The unwind codes are emitted in reverse.
  std::vector<std::uint8_t> pushed;
  std::vector<std::uint8_t> pushOffsets;
};

std::vector<std::uint8_t> buildStaticPe(const Target& target, const std::vector<std::uint8_t>& text,
                                        std::uint64_t entryOffset,
                                        const std::vector<FunctionUnwind>& functions = {});
