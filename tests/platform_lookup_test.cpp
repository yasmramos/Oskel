// Windows-only: `PlatformPosix::lookupSymbol` must search every loaded module,
// not just the process image, kernel32 and the CRT. The test loads a DLL built
// beside it and resolves an export that only that DLL provides.
//
// Both branches also cover the dynamic-loading hooks the `dlopen`/`dlsym`
// builtins sit on (BACKLOG §20 item 10): a null path is the running process, a
// resolved symbol is callable, and a missing library or symbol reports through
// `libraryError()` instead of crashing.

#include <cstdio>
#include <string>

#include "platform_posix.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

// `strlen` is in the process image of both branches, so it is the one symbol
// this test resolves without a library of its own.
bool checkDynamicLoading() {
  Platform& platform = platformPosix();
  using Strlen = std::size_t (*)(const char*);

  void* process = platform.openLibrary(nullptr);
  if (process == nullptr) {
    std::fprintf(stderr, "openLibrary(nullptr) failed: %s\n", platform.libraryError());
    return false;
  }
  auto strlen = reinterpret_cast<Strlen>(platform.lookupInLibrary(process, "strlen"));
  if (strlen == nullptr) {
    std::fprintf(stderr, "lookupInLibrary did not find strlen: %s\n", platform.libraryError());
    return false;
  }
  if (strlen("hello") != 5) {
    std::fprintf(stderr, "strlen through the loader returned the wrong value\n");
    return false;
  }

  if (platform.lookupInLibrary(process, "oskelNoSuchSymbol") != nullptr) {
    std::fprintf(stderr, "lookupInLibrary resolved a symbol that does not exist\n");
    return false;
  }
  const std::string symbolError = platform.libraryError();
  if (symbolError.empty()) {
    std::fprintf(stderr, "a missing symbol left libraryError() empty\n");
    return false;
  }
#ifndef _WIN32
  // `dlerror()` names the symbol; `FormatMessage` on Windows only describes the
  // failure ("The specified procedure could not be found"), and the builtin
  // prefixes the name itself.
  if (symbolError.find("oskelNoSuchSymbol") == std::string::npos) {
    std::fprintf(stderr, "libraryError() does not name the missing symbol: %s\n",
                 symbolError.c_str());
    return false;
  }
#endif

  if (platform.openLibrary("oskel-no-such-library") != nullptr) {
    std::fprintf(stderr, "openLibrary opened a library that does not exist\n");
    return false;
  }
  if (std::string(platform.libraryError()).empty()) {
    std::fprintf(stderr, "a missing library left libraryError() empty\n");
    return false;
  }
  return true;
}

}  // namespace

#ifdef _WIN32
int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <dll>\n", argv[0]);
    return 2;
  }
  HMODULE module = LoadLibraryA(argv[1]);
  if (module == nullptr) {
    std::fprintf(stderr, "LoadLibraryA(%s) failed: %lu\n", argv[1], GetLastError());
    return 1;
  }
  using Symbol = int (*)();
  auto symbol = reinterpret_cast<Symbol>(platformPosix().lookupSymbol("oskelLoadedDllSymbol"));
  if (symbol == nullptr) {
    std::fprintf(stderr, "lookupSymbol did not find oskelLoadedDllSymbol\n");
    FreeLibrary(module);
    return 1;
  }
  const int value = symbol();
  FreeLibrary(module);
  if (value != 4242) {
    std::fprintf(stderr, "oskelLoadedDllSymbol returned %d, expected 4242\n", value);
    return 1;
  }
  if (!checkDynamicLoading()) return 1;
  std::printf("loaded dll symbol ok\n");
  return 0;
}
#else
// A symbol the test executable itself defines. `dlsym(RTLD_DEFAULT)` only
// finds it when the executable exports its dynamic symbols, which is what
// `ENABLE_EXPORTS` (CMake) or `-rdynamic` adds.
extern "C" int oskelOwnExecutableSymbol() { return 4242; }

int main() {
  using Symbol = int (*)();
  auto symbol = reinterpret_cast<Symbol>(platformPosix().lookupSymbol("oskelOwnExecutableSymbol"));
  if (symbol == nullptr) {
    std::fprintf(stderr, "lookupSymbol did not find oskelOwnExecutableSymbol\n");
    return 1;
  }
  if (symbol() != 4242) {
    std::fprintf(stderr, "oskelOwnExecutableSymbol returned the wrong value\n");
    return 1;
  }
  if (!checkDynamicLoading()) return 1;
  std::printf("own executable symbol ok\n");
  return 0;
}
#endif
