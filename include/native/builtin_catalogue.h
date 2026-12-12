// The builtin vocabulary: one name list, and what each name needs from its
// destination.
//
// Every engine writes the same ~90 names by hand -- the VM's `addNative`
// registry, the x86-64 lowerer's seed table and the WebAssembly backend's
// `name == "..."` dispatch -- so a builtin added to one engine and forgotten
// in another only shows up when a program runs on the other one (the
// WebAssembly backend seeds a missing name as a trapping closure, which is a
// run-time failure on Node and WASI alone). The families here say *why* a
// name is absent from a destination, and `tests/check_builtin_catalogue.cmake`
// (CTest `builtin_catalogue`) verifies all three engines against the table:
// the VM and the x86-64 backend implement every name, and the WebAssembly
// backend implements exactly the `Core` ones.
//
// `Files`/`Threads`/`Loader`/`Errno` are hosted surfaces (a file system, the
// OS thread and channel handles, `dlopen`/`dlsym`/`cfn`, the C library's
// error slot): WebAssembly has none of them and rejects the module by name.
// `HostAddress` is `cstrAt`, which dereferences a raw address read out of a
// handle -- meaningless in linear memory, where a host pointer is not an
// address the module can read.
#pragma once

#include <array>
#include <cstddef>
#include <string_view>

namespace native::builtins {

enum class Family { Core, Files, Threads, Loader, Errno, HostAddress };

struct Entry {
  const char* name;
  Family family;
};

inline constexpr Entry kEntries[] = {
    // Core (56)
    {"arch", Family::Core},
    {"arenaMark", Family::Core},
    {"arenaRelease", Family::Core},
    {"args", Family::Core},
    {"assert", Family::Core},
    {"assertEq", Family::Core},
    {"bitsDouble", Family::Core},
    {"bitsFloat", Family::Core},
    {"bool", Family::Core},
    {"buffer", Family::Core},
    {"bufferPtrAt", Family::Core},
    {"byteLen", Family::Core},
    {"ceil", Family::Core},
    {"chr", Family::Core},
    {"clock", Family::Core},
    {"cos", Family::Core},
    {"cstr", Family::Core},
    {"cstring", Family::Core},
    {"double", Family::Core},
    {"doubleBits", Family::Core},
    {"eprint", Family::Core},
    {"error", Family::Core},
    {"exit", Family::Core},
    {"exp", Family::Core},
    {"float", Family::Core},
    {"floatBits", Family::Core},
    {"floor", Family::Core},
    {"free", Family::Core},
    {"input", Family::Core},
    {"int", Family::Core},
    {"intToPtr", Family::Core},
    {"isError", Family::Core},
    {"len", Family::Core},
    {"loadByte", Family::Core},
    {"log", Family::Core},
    {"memSize", Family::Core},
    {"ord", Family::Core},
    {"panic", Family::Core},
    {"pcall", Family::Core},
    {"platform", Family::Core},
    {"pow", Family::Core},
    {"print", Family::Core},
    {"ptrToInt", Family::Core},
    {"random", Family::Core},
    {"range", Family::Core},
    {"repr", Family::Core},
    {"round", Family::Core},
    {"seed", Family::Core},
    {"sin", Family::Core},
    {"sqrt", Family::Core},
    {"storeByte", Family::Core},
    {"str", Family::Core},
    {"tan", Family::Core},
    {"time", Family::Core},
    {"type", Family::Core},
    {"write", Family::Core},

    // Files (16)
    {"readFile", Family::Files},
    {"writeFile", Family::Files},
    {"fileExists", Family::Files},
    {"fsOpen", Family::Files},
    {"fsRead", Family::Files},
    {"fsWrite", Family::Files},
    {"fsSeek", Family::Files},
    {"fsClose", Family::Files},
    {"fsRemove", Family::Files},
    {"fsRename", Family::Files},
    {"fsMkdir", Family::Files},
    {"fsRmdir", Family::Files},
    {"fsList", Family::Files},
    {"fsStat", Family::Files},
    {"fsCwd", Family::Files},
    {"fsChdir", Family::Files},

    // Threads (13)
    {"channelClose", Family::Threads},
    {"channelCreate", Family::Threads},
    {"channelReceive", Family::Threads},
    {"channelSend", Family::Threads},
    {"mutexCreate", Family::Threads},
    {"mutexLock", Family::Threads},
    {"mutexUnlock", Family::Threads},
    {"threadCurrentId", Family::Threads},
    {"threadIsAlive", Family::Threads},
    {"threadJoin", Family::Threads},
    {"threadSleep", Family::Threads},
    {"threadStart", Family::Threads},
    {"threadYield", Family::Threads},

    // Loader (3)
    {"dlopen", Family::Loader},
    {"dlsym", Family::Loader},
    {"cfn", Family::Loader},

    // Errno (2)
    {"cErrno", Family::Errno},
    {"cSetErrno", Family::Errno},

    // HostAddress (1)
    {"cstrAt", Family::HostAddress},

};

inline constexpr std::size_t kCount = sizeof(kEntries) / sizeof(kEntries[0]);

// The family a builtin belongs to, or `nullptr` when the name is not one.
// A linear scan is right here: the table is small and the caller is a
// diagnostic or a test, never a hot path.
inline constexpr const Entry* find(std::string_view name) {
  for (const Entry& entry : kEntries) {
    if (name == entry.name) return &entry;
  }
  return nullptr;
}

// The names of one family, in table order. The x86-64 backend's per-destination
// rejection loops read their names from here instead of repeating the list, so
// the order is user-visible: the first name a program reads is the one the
// error names. `Files` and `Loader` keep the order those loops used before the
// table owned them.
template <Family F>
inline constexpr std::size_t countOf() {
  std::size_t count = 0;
  for (const Entry& entry : kEntries) {
    if (entry.family == F) ++count;
  }
  return count;
}

template <Family F>
inline constexpr auto namesOf() {
  std::array<const char*, countOf<F>()> names{};
  std::size_t index = 0;
  for (const Entry& entry : kEntries) {
    if (entry.family == F) names[index++] = entry.name;
  }
  return names;
}

// `true` when every engine implements the name (the `Core` family).
inline constexpr bool isCore(std::string_view name) {
  const Entry* entry = find(name);
  return entry != nullptr && entry->family == Family::Core;
}

}  // namespace native::builtins
