#include "frontend/module_resolver.h"

#include <cstdlib>
#include <fstream>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "core/util.h"

namespace {

bool fileExists(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  return static_cast<bool>(file);
}

// `internal/net.oskl` + `windows` -> `internal/net.windows.oskl`.
std::string platformVariant(const std::string& relative, const std::string& platform) {
  if (platform.empty()) return {};
  const std::string suffix = ".oskl";
  if (relative.size() <= suffix.size() ||
      relative.compare(relative.size() - suffix.size(), suffix.size(), suffix) != 0) {
    return {};
  }
  return relative.substr(0, relative.size() - suffix.size()) + "." + platform + suffix;
}

std::string joinPath(const std::string& dir, const std::string& relative) {
  if (dir.empty()) return relative;
  char last = dir.back();
  if (last == '/' || last == '\\') return dir + relative;
  return dir + "/" + relative;
}

}  // namespace

std::string modulePathToFile(const std::string& path) {
  std::string result;
  result.reserve(path.size() + 5);
  for (char c : path) result += (c == '.') ? '/' : c;
  result += ".oskl";
  return result;
}

bool ModuleResolver::isReservedStd(const std::string& path) {
  return path == "std" || startsWith(path, "std.");
}

bool ModuleResolver::resolve(const std::string& path, std::string& file,
                             std::string& message) const {
  message = "module '" + path + "' not found";

  std::string relative = modulePathToFile(path);

  if (isReservedStd(path)) {
    std::string rest = path == "std" ? std::string() : path.substr(4);
    if (!rest.empty() && !stdlibDir_.empty()) {
      std::string relative = modulePathToFile(rest);
      std::string variant = platformVariant(relative, platform_);
      if (!variant.empty()) {
        std::string candidate = joinPath(stdlibDir_, variant);
        if (fileExists(candidate)) {
          file = std::move(candidate);
          return true;
        }
      }
      std::string candidate = joinPath(stdlibDir_, relative);
      if (fileExists(candidate)) {
        file = std::move(candidate);
        return true;
      }
    }
    // `std.` is reserved for the standard library: a user file that happens to
    // sit at the same path (std/foo.oskl) is an error, not a valid module.
    if (fileExists(joinPath(projectDir_, relative)) ||
        (!packagesDir_.empty() && fileExists(joinPath(packagesDir_, relative)))) {
      message = "module '" + path + "' is reserved for the standard library";
    }
    return false;
  }

  const std::string variant = platformVariant(relative, platform_);
  if (!variant.empty()) {
    std::string candidate = joinPath(projectDir_, variant);
    if (fileExists(candidate)) {
      file = std::move(candidate);
      return true;
    }
  }
  std::string projectCandidate = joinPath(projectDir_, relative);
  if (fileExists(projectCandidate)) {
    file = std::move(projectCandidate);
    return true;
  }
  if (!packagesDir_.empty()) {
    if (!variant.empty()) {
      std::string candidate = joinPath(packagesDir_, variant);
      if (fileExists(candidate)) {
        file = std::move(candidate);
        return true;
      }
    }
    std::string packageCandidate = joinPath(packagesDir_, relative);
    if (fileExists(packageCandidate)) {
      file = std::move(packageCandidate);
      return true;
    }
  }
  return false;
}

// Absolute path of the running executable, so `standardLibraryDir` can locate
// the shipped `std/` even when the toolchain was invoked through `PATH` and
// `argv[0]` has no directory part. Falls back to `argv0` when it cannot be
// determined.
std::string executablePath(const std::string& argv0) {
  if (argv0.find('/') != std::string::npos || argv0.find('\\') != std::string::npos) {
    return argv0;
  }
#ifdef _WIN32
  char buffer[MAX_PATH];
  DWORD n = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
  if (n > 0 && n < MAX_PATH) return std::string(buffer, n);
#elif defined(__linux__)
  char buffer[4096];
  ssize_t n = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
  if (n > 0) return std::string(buffer, static_cast<size_t>(n));
#endif
  // Last resort: search `PATH` for the bare name.
  if (const char* path = std::getenv("PATH")) {
    std::string dirs(path);
    size_t start = 0;
    while (start <= dirs.size()) {
      size_t end = dirs.find(':', start);
      std::string dir =
          dirs.substr(start, end == std::string::npos ? std::string::npos : end - start);
      if (!dir.empty()) {
        std::string candidate = joinPath(dir, argv0);
        std::ifstream probe(candidate, std::ios::binary);
        if (probe.good()) return candidate;
      }
      if (end == std::string::npos) break;
      start = end + 1;
    }
  }
  return argv0;
}

// Directory of the standard library shipped with the toolchain. `std.*`
// imports resolve here (see docs/language.md §18: `std.` is reserved).
//
// `$OSKEL_STDLIB` overrides the search. Otherwise the standard library is
// looked for in the working directory and, walking up from the executable's
// directory, in `<dir>/std`. The upward walk is what lets an import resolve
// whether the binary sits in the source tree, in a single-config build
// (`<root>/build`), in a multi-config build (`<root>/build/<config>`, MSVC) or
// in an install prefix; the `share/oskel/std` location covers the install
// layout explicitly.
std::string standardLibraryDir(const std::string& argv0) {
  if (const char* env = std::getenv("OSKEL_STDLIB")) return env;

  auto hasStd = [](const std::string& dir) {
    std::string ignored;
    return readSourceFile(joinPath(dir, "math.oskl"), ignored);
  };

  if (hasStd("std")) return "std";

  std::string dir = directoryOf(executablePath(argv0));
  for (int depth = 0; depth < 4; ++depth) {
    std::string candidate = joinPath(dir, "std");
    if (hasStd(candidate)) return candidate;
    dir = joinPath(dir, "..");
  }

  std::string installed = joinPath(directoryOf(executablePath(argv0)), "../share/oskel/std");
  if (hasStd(installed)) return installed;

  return "std";  // Nothing found: imports report "module not found".
}

// Installed-packages root: `$OSKEL_PACKAGES`, else `$HOME/.oskel/packages`.
// Empty when the home directory cannot be determined, which disables the
// package lookup step.
std::string packagesDir() {
  if (const char* explicitDir = std::getenv("OSKEL_PACKAGES")) return explicitDir;
  const char* home = std::getenv("HOME");
#ifdef _WIN32
  if (home == nullptr || *home == '\0') home = std::getenv("USERPROFILE");
#endif
  if (home == nullptr || *home == '\0') return std::string();
  return std::string(home) + "/.oskel/packages";
}

// Resolver for a program named `name`. Imports resolve from the project root:
// the directory of the file being compiled, or the current directory for
// `-e`/stdin. A nested import resolves from the same root, so `modules.util`
// names `<root>/modules/util.oskl` no matter which module declares it.
//
// `$OSKEL_MODULE_ROOT` overrides that root. `oskelp` sets it to a package's
// `src/`, so `import pkg.mod` resolves to `<project>/src/pkg/mod.oskl` even
// though the entry point lives in `src/pkg/`. Both engines go through this
// function, so the VM and the AOT backend resolve imports identically.
ModuleResolver resolverFor(const std::string& name, const std::string& argv0,
                           const std::string& platform) {
  bool isFile = !name.empty() && name[0] != '<';
  const char* moduleRoot = std::getenv("OSKEL_MODULE_ROOT");
  std::string projectDir = (moduleRoot != nullptr && *moduleRoot != '\0')
                               ? std::string(moduleRoot)
                               : (isFile ? directoryOf(name) : std::string("."));
  return ModuleResolver(projectDir, standardLibraryDir(argv0), packagesDir(), platform);
}
