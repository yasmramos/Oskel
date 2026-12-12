#include "native/pe.h"

#include <cstring>
#include <stdexcept>
#include <string>

namespace {

constexpr std::uint16_t kDosMagic = 0x5A4D;
[[maybe_unused]] constexpr std::uint32_t kPeSignature = 0x00004550;
constexpr std::uint16_t kMachineAmd64 = 0x8664;
constexpr std::uint16_t kOptionalMagicPe32Plus = 0x020B;
constexpr std::uint32_t kSectionAlignment = 0x1000;
constexpr std::uint32_t kFileAlignment = 0x200;

// The import directory sits at a fixed RVA, before .text, so the IAT slot
// addresses are constant and the prelude can call through them with a
// constant RIP-relative displacement regardless of the program's size.
constexpr std::uint32_t kIdataRva = 0x1000;
constexpr std::uint32_t kIdataFileOffset = 0x200;

// COFF characteristics: a 64-bit executable that is large-address-aware and,
// because the emitter produces no relocations, has them declared stripped. A
// modern Windows with "Force ASLR" refuses an image without relocations unless
// IMAGE_FILE_RELOCS_STRIPPED is set; without it the loader aborts the process
// with a page fault instead of mapping it at the preferred base.
constexpr std::uint16_t kCharacteristicsExecutable = 0x0002;      // EXECUTABLE_IMAGE
constexpr std::uint16_t kCharacteristicsLargeAddressAware = 0x0020;
constexpr std::uint16_t kCharacteristicsRelocsStripped = 0x0001;

constexpr int kImportCount = static_cast<int>(PeImport::Count);

// The image imports from two DLLs: kernel32.dll for the Windows API and
// msvcrt.dll for `__getmainargs`, which parses the process command line for
// `args()` (the UCRT does not export it). The import directory table holds one
// descriptor per DLL, and each DLL owns its own terminated ILT/IAT run.
constexpr int kMaxDlls = 2;

const char* importName(PeImport import) {
  switch (import) {
    case PeImport::WriteFile:
      return "WriteFile";
    case PeImport::GetStdHandle:
      return "GetStdHandle";
    case PeImport::ExitProcess:
      return "ExitProcess";
    case PeImport::VirtualAlloc:
      return "VirtualAlloc";
    case PeImport::GetSystemTimeAsFileTime:
      return "GetSystemTimeAsFileTime";
    case PeImport::GetTickCount64:
      return "GetTickCount64";
    case PeImport::CreateFileA:
      return "CreateFileA";
    case PeImport::ReadFile:
      return "ReadFile";
    case PeImport::CloseHandle:
      return "CloseHandle";
    case PeImport::SetFilePointerEx:
      return "SetFilePointerEx";
    case PeImport::DeleteFileA:
      return "DeleteFileA";
    case PeImport::MoveFileA:
      return "MoveFileA";
    case PeImport::CreateDirectoryA:
      return "CreateDirectoryA";
    case PeImport::RemoveDirectoryA:
      return "RemoveDirectoryA";
    case PeImport::SetCurrentDirectoryA:
      return "SetCurrentDirectoryA";
    case PeImport::GetCurrentDirectoryA:
      return "GetCurrentDirectoryA";
    case PeImport::FindFirstFileA:
      return "FindFirstFileA";
    case PeImport::FindNextFileA:
      return "FindNextFileA";
    case PeImport::FindClose:
      return "FindClose";
    case PeImport::GetFileAttributesExA:
      return "GetFileAttributesExA";
    case PeImport::QueryPerformanceCounter:
      return "QueryPerformanceCounter";
    case PeImport::QueryPerformanceFrequency:
      return "QueryPerformanceFrequency";
    case PeImport::GetFileType:
      return "GetFileType";
    case PeImport::WaitForMultipleObjects:
      return "WaitForMultipleObjects";
    case PeImport::Sleep:
      return "Sleep";
    case PeImport::GetMainArgs:
      return "__getmainargs";
    case PeImport::Count:
      break;
  }
  return "";
}

constexpr const char* kKernel32 = "kernel32.dll";
constexpr const char* kMsvcrt = "msvcrt.dll";

const char* dllOf(PeImport import) { return import == PeImport::GetMainArgs ? kMsvcrt : kKernel32; }

// RVAs of the pieces of .idata. The order in the file is the descriptors, one
// terminated ILT run per DLL, one terminated IAT run per DLL, the hint/name
// entries and finally the DLL names. Every piece is a multiple of the previous
// one's alignment, so the layout is fixed and can be computed before the bytes
// are written.
struct IdataLayout {
  struct Dll {
    const char* name;
    std::uint32_t ilt;
    std::uint32_t iat;
    int first;  // index of the group's first import in `PeImport` order
    int count;
  };
  std::uint32_t descriptors;
  std::uint32_t hintName;
  std::uint32_t dllName;  // RVA of the first DLL name; the rest follow it
  std::uint32_t dllNameRva[kMaxDlls];
  Dll dlls[kMaxDlls];
  int dllCount;
  std::uint32_t entryRva[kImportCount];  // hint/name entry per import
};

IdataLayout idataLayout() {
  IdataLayout layout{};
  // Group the imports by DLL. The enum puts every kernel32 name first and
  // `__getmainargs` last, so the groups are contiguous.
  for (int i = 0; i < kImportCount; ++i) {
    const char* dll = dllOf(static_cast<PeImport>(i));
    if (layout.dllCount == 0 || std::strcmp(layout.dlls[layout.dllCount - 1].name, dll) != 0) {
      layout.dlls[layout.dllCount] = IdataLayout::Dll{dll, 0, 0, i, 0};
      ++layout.dllCount;
    }
    ++layout.dlls[layout.dllCount - 1].count;
  }

  const std::uint32_t descriptorBytes = static_cast<std::uint32_t>((layout.dllCount + 1) * 20);
  layout.descriptors = kIdataRva;
  std::uint32_t cursor = layout.descriptors + descriptorBytes;
  for (int g = 0; g < layout.dllCount; ++g) {
    layout.dlls[g].ilt = cursor;
    cursor += static_cast<std::uint32_t>((layout.dlls[g].count + 1) * 8);
  }
  for (int g = 0; g < layout.dllCount; ++g) {
    layout.dlls[g].iat = cursor;
    cursor += static_cast<std::uint32_t>((layout.dlls[g].count + 1) * 8);
  }

  // Hint/name entries, each aligned to an even address (the name follows a
  // 2-byte hint, and Windows keeps the table word-aligned).
  layout.hintName = cursor;
  for (int i = 0; i < kImportCount; ++i) {
    layout.entryRva[i] = cursor;
    cursor += 2 + static_cast<std::uint32_t>(std::strlen(importName(static_cast<PeImport>(i)))) + 1;
    if (cursor & 1u) ++cursor;
  }
  layout.dllName = cursor;
  for (int g = 0; g < layout.dllCount; ++g) {
    layout.dllNameRva[g] = cursor;
    cursor += static_cast<std::uint32_t>(std::strlen(layout.dlls[g].name)) + 1;
  }
  return layout;
}

void write16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

void write32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
}

void write64(std::vector<std::uint8_t>& out, std::uint64_t v) {
  for (int i = 0; i < 8; ++i)
    out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
}

void padTo(std::vector<std::uint8_t>& out, std::size_t alignment) {
  while (out.size() % alignment != 0) out.push_back(0);
}

// Little-endian writes into an already-sized buffer (the PE header is laid out
// by field offset, so the writers must not append).
void write16At(std::vector<std::uint8_t>& out, std::size_t off, std::uint16_t v) {
  out[off + 0] = static_cast<std::uint8_t>(v & 0xFF);
  out[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

void write32At(std::vector<std::uint8_t>& out, std::size_t off, std::uint32_t v) {
  for (int i = 0; i < 4; ++i)
    out[off + static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
}

void write64At(std::vector<std::uint8_t>& out, std::size_t off, std::uint64_t v) {
  for (int i = 0; i < 8; ++i)
    out[off + static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
}

std::uint32_t alignUp(std::uint32_t value, std::uint32_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

void appendCString(std::vector<std::uint8_t>& out, const char* text) {
  for (const char* c = text; *c; ++c)
    out.push_back(static_cast<std::uint8_t>(*c));
  out.push_back(0);
}

// Builds the whole .idata section from the layout.
std::vector<std::uint8_t> buildIdata(const IdataLayout& layout) {
  std::vector<std::uint8_t> idata;

  // 1. Import Directory Table: one descriptor per DLL, then a null terminator.
  //    Each descriptor names its own DLL and its own ILT/IAT run.
  for (int g = 0; g < layout.dllCount; ++g) {
    const IdataLayout::Dll& dll = layout.dlls[g];
    write32(idata, dll.ilt);               // OriginalFirstThunk (ILT RVA)
    write32(idata, 0);                     // TimeDateStamp
    write32(idata, 0);                     // ForwarderChain
    write32(idata, layout.dllNameRva[g]);  // Name (DLL name RVA)
    write32(idata, dll.iat);               // FirstThunk (IAT RVA)
  }
  for (int i = 0; i < 5; ++i) write32(idata, 0);  // terminator (20 bytes)

  // 2. Import Lookup Tables: each DLL's entries followed by its own terminator.
  for (int g = 0; g < layout.dllCount; ++g) {
    const IdataLayout::Dll& dll = layout.dlls[g];
    for (int i = 0; i < dll.count; ++i) write64(idata, layout.entryRva[dll.first + i]);
    write64(idata, 0);
  }

  // 3. Import Address Tables: the loader overwrites each slot with the resolved
  //    address, so each run starts out identical to its ILT.
  for (int g = 0; g < layout.dllCount; ++g) {
    const IdataLayout::Dll& dll = layout.dlls[g];
    for (int i = 0; i < dll.count; ++i) write64(idata, layout.entryRva[dll.first + i]);
    write64(idata, 0);
  }

  // 4. Hint/Name entries: a 2-byte hint, the name and a NUL, word-aligned.
  for (int i = 0; i < kImportCount; ++i) {
    write16(idata, 0);  // hint
    appendCString(idata, importName(static_cast<PeImport>(i)));
    if (idata.size() & 1u) idata.push_back(0);
  }

  // 5. DLL names, in descriptor order.
  for (int g = 0; g < layout.dllCount; ++g) appendCString(idata, layout.dlls[g].name);

  return idata;
}

}  // namespace

std::uint32_t importIatRva(PeImport import) {
  const IdataLayout layout = idataLayout();
  const int index = static_cast<int>(import);
  for (int g = 0; g < layout.dllCount; ++g) {
    const IdataLayout::Dll& dll = layout.dlls[g];
    if (index >= dll.first && index < dll.first + dll.count) {
      return dll.iat + static_cast<std::uint32_t>(index - dll.first) * 8;
    }
  }
  return 0;
}

std::vector<std::uint8_t> buildStaticPe(const Target& target, const std::vector<std::uint8_t>& text,
                                        std::uint64_t entryOffset,
                                        const std::vector<FunctionUnwind>& functions) {
  if (target.arch != Arch::X86_64 || target.os != Os::Windows ||
      target.abi != Abi::Win64) {
    throw std::runtime_error("native/pe: only x86_64-windows-win64 is supported");
  }
  if (text.empty()) {
    throw std::runtime_error("native/pe: text section is empty");
  }
  if (entryOffset >= text.size()) {
    throw std::runtime_error("native/pe: entry offset out of range");
  }

  const IdataLayout layout = idataLayout();
  std::vector<std::uint8_t> idata = buildIdata(layout);
  const std::uint32_t idataSize = static_cast<std::uint32_t>(idata.size());
  const std::uint32_t textSize = static_cast<std::uint32_t>(text.size());

  const std::uint32_t idataRawSize = alignUp(idataSize, kFileAlignment);
  const std::uint32_t textRawSize = alignUp(textSize, kFileAlignment);
  const std::uint32_t textRva = kPeTextRva;
  const std::uint32_t textFileOffset = kIdataFileOffset + idataRawSize;
  const std::uint32_t entryRva = textRva + static_cast<std::uint32_t>(entryOffset);

  // The `.pdata`/`.xdata` exception tables: one RUNTIME_FUNCTION per lowered
  // function and one UNWIND_INFO per prologue shape. Both shapes are
  // `push rbp[, rbx, r12-r15]; mov rbp, rsp; sub rsp, N`, so the unwind codes
  // follow directly from `root`, `frameSize` and `prologueSize`.
  const std::uint32_t rdataRva = alignUp(textRva + textSize, kSectionAlignment);
  const std::uint32_t rdataRawOffset = alignUp(textFileOffset + textRawSize, kFileAlignment);
  const bool hasRdata = !functions.empty();
  const std::uint32_t pdataSize = static_cast<std::uint32_t>(functions.size() * 12);
  std::vector<std::uint8_t> pdata;
  std::vector<std::uint8_t> xdata;
  for (const FunctionUnwind& fn : functions) {
    const std::uint32_t unwindRva = rdataRva + pdataSize + static_cast<std::uint32_t>(xdata.size());
    std::vector<std::uint8_t> codes;
    const auto code = [&](std::uint8_t offset, std::uint8_t op, std::uint8_t info) {
      codes.push_back(offset);
      codes.push_back(static_cast<std::uint8_t>((op & 0x0F) | ((info & 0x0F) << 4)));
    };
    if (fn.frameSize != 0) {
      if (fn.frameSize <= 0x78) {
        code(fn.prologueSize, 2, static_cast<std::uint8_t>(fn.frameSize / 8 - 1));
      } else if (fn.frameSize <= 0x7FFF8) {
        code(fn.prologueSize, 1, 0);
        codes.push_back(static_cast<std::uint8_t>((fn.frameSize / 8) & 0xFF));
        codes.push_back(static_cast<std::uint8_t>(((fn.frameSize / 8) >> 8) & 0xFF));
      } else {
        code(fn.prologueSize, 1, 1);
        for (int i = 0; i < 4; ++i) {
          codes.push_back(static_cast<std::uint8_t>((fn.frameSize >> (8 * i)) & 0xFF));
        }
      }
    }
    // The codes follow the prologue in reverse: the pushes after `mov rbp, rsp`
    // (last push first), then the `mov` itself, then the `push rbp` it saved.
    for (std::size_t i = fn.pushed.size(); i-- > 0;) {
      code(fn.pushOffsets[i], 0, fn.pushed[i]);
    }
    code(static_cast<std::uint8_t>(fn.root ? 9 : 4), 3, 0);  // mov rbp, rsp
    code(1, 0, 5);  // push rbp
    xdata.push_back(1);  // version 1, flags 0
    xdata.push_back(fn.prologueSize);
    xdata.push_back(static_cast<std::uint8_t>(codes.size() / 2));
    xdata.push_back(static_cast<std::uint8_t>(5 | (0 << 4)));  // RBP, offset 0
    xdata.insert(xdata.end(), codes.begin(), codes.end());
    while (xdata.size() % 4 != 0) xdata.push_back(0);
    const std::uint32_t begin = textRva + static_cast<std::uint32_t>(fn.start);
    const std::uint32_t end = textRva + static_cast<std::uint32_t>(fn.end);
    for (int i = 0; i < 4; ++i) {
      pdata.push_back(static_cast<std::uint8_t>((begin >> (8 * i)) & 0xFF));
    }
    for (int i = 0; i < 4; ++i) {
      pdata.push_back(static_cast<std::uint8_t>((end >> (8 * i)) & 0xFF));
    }
    for (int i = 0; i < 4; ++i) {
      pdata.push_back(static_cast<std::uint8_t>((unwindRva >> (8 * i)) & 0xFF));
    }
  }
  const std::uint32_t rdataSize = pdataSize + static_cast<std::uint32_t>(xdata.size());
  const std::uint32_t rdataRawSize = alignUp(rdataSize, kFileAlignment);
  const std::uint32_t sizeOfImage = hasRdata ? alignUp(rdataRva + rdataSize, kSectionAlignment)
                                             : alignUp(textRva + textSize, kSectionAlignment);

  std::vector<std::uint8_t> out;

  // --- DOS header (64 bytes) + e_lfanew ---
  out.resize(64, 0);
  out[0] = static_cast<std::uint8_t>(kDosMagic & 0xFF);
  out[1] = static_cast<std::uint8_t>((kDosMagic >> 8) & 0xFF);
  out[0x3C] = 0x40;  // e_lfanew = 0x40

  // --- PE signature + COFF file header ---
  out.resize(0x40 + 4 + 20, 0);
  std::memcpy(out.data() + 0x40, "PE\0\0", 4);

  const std::size_t fh = 0x44;
  write16At(out, fh + 0, kMachineAmd64);
  write16At(out, fh + 2, static_cast<std::uint16_t>(2 + (hasRdata ? 1 : 0)));
  write16At(out, fh + 16, 240);  // SizeOfOptionalHeader (PE32+)
  write16At(out, fh + 18,
            static_cast<std::uint16_t>(kCharacteristicsExecutable |
                                       kCharacteristicsLargeAddressAware |
                                       kCharacteristicsRelocsStripped));

  // --- Optional header (PE32+, 240 bytes) ---
  const std::size_t oh = fh + 20;
  out.resize(oh + 240, 0);

  write16At(out, oh + 0, kOptionalMagicPe32Plus);
  out[oh + 2] = 1;  // MajorLinkerVersion
  write32At(out, oh + 4, textRawSize);   // SizeOfCode
  write32At(out, oh + 8, idataRawSize + (hasRdata ? rdataRawSize : 0));
  write32At(out, oh + 16, entryRva);     // AddressOfEntryPoint
  write32At(out, oh + 20, textRva);      // BaseOfCode
  write64At(out, oh + 24, kPeImageBase); // ImageBase
  write32At(out, oh + 32, kSectionAlignment);
  write32At(out, oh + 36, kFileAlignment);
  write16At(out, oh + 40, 6);  // MajorOperatingSystemVersion
  write16At(out, oh + 48, 6);  // MajorSubsystemVersion
  write32At(out, oh + 56, sizeOfImage);
  write32At(out, oh + 60, kIdataFileOffset);  // SizeOfHeaders
  write16At(out, oh + 68, 3);                 // Subsystem = console
  write64At(out, oh + 72, kPeStackReserve);   // SizeOfStackReserve
  write64At(out, oh + 80, kPeStackCommit);    // SizeOfStackCommit
  write64At(out, oh + 88, 0x100000);          // SizeOfHeapReserve
  write64At(out, oh + 96, 0x1000);            // SizeOfHeapCommit
  write32At(out, oh + 108, 16);               // NumberOfRvaAndSizes

  // DataDirectory[1] = Import Table.
  write32At(out, oh + 112 + 8, layout.descriptors);
  write32At(out, oh + 112 + 12, static_cast<std::uint32_t>((layout.dllCount + 1) * 20));

  // DataDirectory[12] = Import Address Table. Windows reads it to find the
  // bound thunks; a zero entry is tolerated by some loaders but not all, so
  // publish the real range: every slot of every run, terminators included.
  write32At(out, oh + 112 + 12 * 8, layout.dlls[0].iat);
  write32At(out, oh + 112 + 12 * 8 + 4,
            static_cast<std::uint32_t>((kImportCount + layout.dllCount) * 8));

  // DataDirectory[3] = Exception Table (.pdata).
  if (hasRdata) {
    write32At(out, oh + 112 + 3 * 8, rdataRva);
    write32At(out, oh + 112 + 3 * 8 + 4, pdataSize);
  }

  // --- Section headers (2 or 3 * 40 bytes) ---
  const std::size_t sh = oh + 240;
  out.resize(sh + 80 + (hasRdata ? 40 : 0), 0);

  // .idata: initialized data, readable and writable (the loader binds the IAT).
  std::memcpy(out.data() + sh, ".idata\0\0", 8);
  write32At(out, sh + 8, idataSize);       // VirtualSize
  write32At(out, sh + 12, kIdataRva);      // VirtualAddress
  write32At(out, sh + 16, idataRawSize);   // SizeOfRawData
  write32At(out, sh + 20, kIdataFileOffset);  // PointerToRawData
  write32At(out, sh + 36, 0xC0000040);     // INITIALIZED_DATA | READ | WRITE

  // .text: code, executable and readable.
  std::memcpy(out.data() + sh + 40, ".text\0\0\0", 8);
  write32At(out, sh + 40 + 8, textSize);   // VirtualSize
  write32At(out, sh + 40 + 12, textRva);   // VirtualAddress
  write32At(out, sh + 40 + 16, textRawSize);
  write32At(out, sh + 40 + 20, textFileOffset);
  write32At(out, sh + 40 + 36, 0x60000020);  // CODE | EXECUTE | READ

  // .rdata: the .pdata RUNTIME_FUNCTION array then the .xdata UNWIND_INFOs.
  if (hasRdata) {
    std::memcpy(out.data() + sh + 80, ".rdata\0\0", 8);
    write32At(out, sh + 80 + 8, rdataSize);        // VirtualSize
    write32At(out, sh + 80 + 12, rdataRva);        // VirtualAddress
    write32At(out, sh + 80 + 16, rdataRawSize);    // SizeOfRawData
    write32At(out, sh + 80 + 20, rdataRawOffset);  // PointerToRawData
    write32At(out, sh + 80 + 36, 0x40000040);      // INITIALIZED_DATA | READ
  }

  // --- Section contents ---
  padTo(out, kIdataFileOffset);
  out.insert(out.end(), idata.begin(), idata.end());
  padTo(out, textFileOffset);
  out.insert(out.end(), text.begin(), text.end());
  // The file must hold the whole of .text's raw data. SizeOfRawData is the
  // aligned size, and a loader that finds the file short of it rejects the
  // image (Windows returns ERROR_BAD_EXE_FORMAT; Wine is lenient, so an
  // unpadded image can look fine under Wine and still fail on Windows).
  out.resize(static_cast<std::size_t>(textFileOffset) + textRawSize, 0);
  if (hasRdata) {
    padTo(out, rdataRawOffset);
    out.insert(out.end(), pdata.begin(), pdata.end());
    out.insert(out.end(), xdata.begin(), xdata.end());
    out.resize(static_cast<std::size_t>(rdataRawOffset) + rdataRawSize, 0);
  }

  return out;
}
