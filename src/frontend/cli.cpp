#include "frontend/cli_internal.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "compiler.h"
#include "core/errors.h"
#include "core/util.h"
#include "frontend/ast.h"
#include "frontend/diagnostic.h"
#include "frontend/lexer.h"
#include "frontend/module_resolver.h"
#include "frontend/parser.h"
#include "native/bare_metal.h"
#include "native/codegen.h"
#include "native/elf.h"
#include "native/link.h"
#include "native/lower.h"
#include "native/object.h"
#include "native/pe.h"
#include "native/target.h"
#include "native/wasm.h"
#include "platform.h"
#include "ui_runtime.h"
#include "version.h"

const char *kVersion = OSKEL_VERSION;

namespace {

// Joins a directory and a relative path without doubling the separator.
std::string joinPath(const std::string &dir, const std::string &relative) {
  if (dir.empty()) return relative;
  char last = dir.back();
  if (last == '/' || last == '\\') return dir + relative;
  return dir + "/" + relative;
}

// Absolute path of the running executable, so `standardLibraryDir` can locate
// the shipped `std/` even when the toolchain was invoked through `PATH` and
// `argv[0]` has no directory part. Falls back to `argv0` when it cannot be
// determined.
std::string executablePath(const std::string &argv0) {
  if (argv0.find('/') != std::string::npos ||
      argv0.find('\\') != std::string::npos) {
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
  if (const char *path = std::getenv("PATH")) {
    std::string dirs(path);
    size_t start = 0;
    while (start <= dirs.size()) {
      size_t end = dirs.find(':', start);
      std::string dir = dirs.substr(start, end == std::string::npos
                                               ? std::string::npos
                                               : end - start);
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

} // namespace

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
std::string standardLibraryDir(const std::string &argv0) {
  if (const char *env = std::getenv("OSKEL_STDLIB")) return env;

  auto hasStd = [](const std::string &dir) {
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
  if (const char *explicitDir = std::getenv("OSKEL_PACKAGES")) return explicitDir;
  const char *home = std::getenv("HOME");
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
ModuleResolver resolverFor(const std::string &name, const std::string &argv0,
                           const std::string &platform) {
  bool isFile = !name.empty() && name[0] != '<';
  const char *moduleRoot = std::getenv("OSKEL_MODULE_ROOT");
  std::string projectDir = (moduleRoot != nullptr && *moduleRoot != '\0')
                               ? std::string(moduleRoot)
                               : (isFile ? directoryOf(name) : std::string("."));
  return ModuleResolver(projectDir, standardLibraryDir(argv0), packagesDir(), platform);
}

namespace {

// Parses a module once and returns the enums it declares. The parser needs the
// names before the compiler loads the module (so an imported enum is a valid
// annotation and switch label), which is why this lives beside the import
// loader rather than in the compiler. `visiting_` breaks import cycles; a
// module that cannot be parsed here is reported by the compiler later.
class EnumScannerImpl {
 public:
  explicit EnumScannerImpl(ModuleResolver resolver) : resolver_(std::move(resolver)) {}

  void setInterfaceScanner(Parser::InterfaceScanner scanner) {
    interfaceScanner_ = std::move(scanner);
  }
  void setClassScanner(Parser::ClassScanner scanner) { classScanner_ = std::move(scanner); }

  std::unordered_map<std::string, std::vector<EnumMember>> scan(const std::string &path) {
    auto cached = cache_.find(path);
    if (cached != cache_.end()) return cached->second;
    if (!visiting_.insert(path).second) return {};
    std::unordered_map<std::string, std::vector<EnumMember>> result;
    std::string file;
    std::string message;
    if (resolver_.resolve(path, file, message)) {
      std::string source;
      if (readSourceFile(file, source)) {
        try {
          Parser parser(lex(source), file);
          parser.setEnumScanner([this](const std::string &nested) { return scan(nested); });
          parser.setInterfaceScanner(interfaceScanner_);
          parser.setClassScanner(classScanner_);
          StmtPtr program = parser.parseProgram();
          if (const auto *block =
                  program ? std::get_if<BlockStmt>(&program->node) : nullptr) {
            for (const auto &child : block->stmts) {
              if (!child) continue;
              if (const auto *decl = std::get_if<EnumDeclStmt>(&child->node)) {
                result[decl->name] = decl->members;
              }
            }
          }
        } catch (const CompileError& error) {
          // The compiler reports the module's real error when it loads it, but
          // a type annotation in the importing file is checked first: keep the
          // failure so the parser can name it instead of "unknown type name".
          recordFailure(file, error);
        }
      }
    }
    visiting_.erase(path);
    cache_[path] = result;
    return result;
  }

  void setFailureLog(std::shared_ptr<std::vector<std::string>> log) { failures_ = std::move(log); }

 private:
  // "<file>:<line>: <error>" for a module this probe could not parse.
  void recordFailure(const std::string& file, const CompileError& error) {
    if (failures_ == nullptr) return;
    failures_->push_back(file + ":" + std::to_string(error.line) + ": " + error.message);
  }
  std::shared_ptr<std::vector<std::string>> failures_;
  ModuleResolver resolver_;
  Parser::InterfaceScanner interfaceScanner_;
  Parser::ClassScanner classScanner_;
  std::unordered_map<std::string,
                     std::unordered_map<std::string, std::vector<EnumMember>>>
      cache_;
  std::unordered_set<std::string> visiting_;
};

}  // namespace

namespace {

// Parses a module once and returns the interfaces it declares. The enum
// scanner is installed on the probe parser as well, so an interface whose
// module also imports an enum can be read without a spurious annotation error.
class InterfaceScannerImpl {
 public:
  explicit InterfaceScannerImpl(ModuleResolver resolver) : resolver_(std::move(resolver)) {}

  void setEnumScanner(Parser::EnumScanner scanner) { enumScanner_ = std::move(scanner); }
  void setClassScanner(Parser::ClassScanner scanner) { classScanner_ = std::move(scanner); }

  std::unordered_map<std::string, Parser::InterfaceInfo> scan(const std::string &path) {
    auto cached = cache_.find(path);
    if (cached != cache_.end()) return cached->second;
    if (!visiting_.insert(path).second) return {};
    std::unordered_map<std::string, Parser::InterfaceInfo> result;
    std::string file;
    std::string message;
    if (resolver_.resolve(path, file, message)) {
      std::string source;
      if (readSourceFile(file, source)) {
        try {
          Parser parser(lex(source), file);
          parser.setEnumScanner(enumScanner_);
          parser.setInterfaceScanner(
              [this](const std::string &nested) { return scan(nested); });
          parser.setClassScanner(classScanner_);
          parser.parseProgram();
          result = parser.declaredInterfaces();
        } catch (const CompileError& error) {
          // The compiler reports the module's real error when it loads it, but
          // a type annotation in the importing file is checked first: keep the
          // failure so the parser can name it instead of "unknown type name".
          recordFailure(file, error);
        }
      }
    }
    visiting_.erase(path);
    cache_[path] = result;
    return result;
  }

  void setFailureLog(std::shared_ptr<std::vector<std::string>> log) { failures_ = std::move(log); }

 private:
  // "<file>:<line>: <error>" for a module this probe could not parse.
  void recordFailure(const std::string& file, const CompileError& error) {
    if (failures_ == nullptr) return;
    failures_->push_back(file + ":" + std::to_string(error.line) + ": " + error.message);
  }
  std::shared_ptr<std::vector<std::string>> failures_;
  ModuleResolver resolver_;
  Parser::EnumScanner enumScanner_;
  Parser::ClassScanner classScanner_;
  std::unordered_map<std::string, std::unordered_map<std::string, Parser::InterfaceInfo>>
      cache_;
  std::unordered_set<std::string> visiting_;
};

}  // namespace

// Parses a module once and returns the effective shape of every class it
// declares. The enum and interface scanners are installed too, so a class that
// implements an imported interface or uses an imported enum is read without a
// spurious annotation error.
class ClassScannerImpl {
 public:
  explicit ClassScannerImpl(ModuleResolver resolver) : resolver_(std::move(resolver)) {}

  void setEnumScanner(Parser::EnumScanner scanner) { enumScanner_ = std::move(scanner); }
  void setInterfaceScanner(Parser::InterfaceScanner scanner) {
    interfaceScanner_ = std::move(scanner);
  }

  std::unordered_map<std::string, ClassInfo> scan(const std::string& path) {
    auto cached = cache_.find(path);
    if (cached != cache_.end()) return cached->second;
    if (!visiting_.insert(path).second) return {};
    std::unordered_map<std::string, ClassInfo> result;
    std::string file;
    std::string message;
    if (resolver_.resolve(path, file, message)) {
      std::string source;
      if (readSourceFile(file, source)) {
        try {
          Parser parser(lex(source), file);
          parser.setEnumScanner(enumScanner_);
          parser.setInterfaceScanner(interfaceScanner_);
          parser.setClassScanner([this](const std::string& nested) { return scan(nested); });
          parser.parseProgram();
          result = parser.effectiveClassInfos();
        } catch (const CompileError& error) {
          // See `EnumScannerImpl`: the failure is kept for the parser's
          // unknown-type diagnostic.
          recordFailure(file, error);
        }
      }
    }
    visiting_.erase(path);
    cache_[path] = result;
    return result;
  }

  void setFailureLog(std::shared_ptr<std::vector<std::string>> log) { failures_ = std::move(log); }

 private:
  // "<file>:<line>: <error>" for a module this probe could not parse.
  void recordFailure(const std::string& file, const CompileError& error) {
    if (failures_ == nullptr) return;
    failures_->push_back(file + ":" + std::to_string(error.line) + ": " + error.message);
  }
  std::shared_ptr<std::vector<std::string>> failures_;
  ModuleResolver resolver_;
  Parser::EnumScanner enumScanner_;
  Parser::InterfaceScanner interfaceScanner_;
  std::unordered_map<std::string, std::unordered_map<std::string, ClassInfo>> cache_;
  std::unordered_set<std::string> visiting_;
};

ModuleScanners makeModuleScanners(ModuleResolver resolver) {
  auto enums = std::make_shared<EnumScannerImpl>(resolver);
  auto interfaces = std::make_shared<InterfaceScannerImpl>(resolver);
  auto classes = std::make_shared<ClassScannerImpl>(resolver);
  // One log for the three probes: a module is parsed once per probe kind, and
  // the first failure is the one worth reporting.
  auto failures = std::make_shared<std::vector<std::string>>();
  enums->setFailureLog(failures);
  interfaces->setFailureLog(failures);
  classes->setFailureLog(failures);

  Parser::EnumScanner enumScanner = [enums](const std::string& path) { return enums->scan(path); };
  Parser::InterfaceScanner interfaceScanner = [interfaces](const std::string& path) {
    return interfaces->scan(path);
  };
  Parser::ClassScanner classScanner = [classes](const std::string& path) {
    return classes->scan(path);
  };

  // The probes call each other while parsing nested imports. Wire them through
  // weak references so the bundle does not own a reference cycle.
  std::weak_ptr<EnumScannerImpl> weakEnums = enums;
  std::weak_ptr<InterfaceScannerImpl> weakInterfaces = interfaces;
  std::weak_ptr<ClassScannerImpl> weakClasses = classes;
  enums->setInterfaceScanner([weakInterfaces](const std::string& path) {
    auto scanner = weakInterfaces.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, Parser::InterfaceInfo>{};
  });
  enums->setClassScanner([weakClasses](const std::string& path) {
    auto scanner = weakClasses.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, ClassInfo>{};
  });
  interfaces->setEnumScanner([weakEnums](const std::string& path) {
    auto scanner = weakEnums.lock();
    return scanner ? scanner->scan(path)
                   : std::unordered_map<std::string, std::vector<EnumMember>>{};
  });
  interfaces->setClassScanner([weakClasses](const std::string& path) {
    auto scanner = weakClasses.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, ClassInfo>{};
  });
  classes->setEnumScanner([weakEnums](const std::string& path) {
    auto scanner = weakEnums.lock();
    return scanner ? scanner->scan(path)
                   : std::unordered_map<std::string, std::vector<EnumMember>>{};
  });
  classes->setInterfaceScanner([weakInterfaces](const std::string& path) {
    auto scanner = weakInterfaces.lock();
    return scanner ? scanner->scan(path) : std::unordered_map<std::string, Parser::InterfaceInfo>{};
  });
  return {std::move(enumScanner), std::move(interfaceScanner), std::move(classScanner),
          std::move(failures)};
}

void installModuleProbes(Parser& parser, const ModuleScanners& scanners) {
  parser.setEnumScanner(scanners.enums);
  parser.setInterfaceScanner(scanners.interfaces);
  parser.setClassScanner(scanners.classes);
  parser.setImportScanLog(scanners.failures);
}

// Builds the module loader the compiler uses for `import` declarations. It
// resolves the dotted path to a file, reads and parses it, and returns the
// program. A path that cannot be resolved becomes the compile error
// "module 'X' not found"; a parse error inside the module is reported with the
// module's own file name in the message.
Compiler::ImportLoader makeImportLoader(ModuleResolver resolver, std::vector<std::string>* deps) {
  // The loader owns its resolver: it outlives the statement that built it. The
  // same resolver backs the parser's scanners, so a module's own imports make
  // their enums, interfaces and class shapes visible before the compiler
  // compiles the module.
  auto scanners = makeModuleScanners(resolver);
  return
      [resolver, scanners, deps](const std::string& path, int line,
                                 int col) -> Compiler::ImportedSource {
        std::string file;
        std::string message;
        if (!resolver.resolve(path, file, message)) {
          throw CompileError{message, line, col};
        }
        if (deps) deps->push_back(file);
        std::string moduleSource;
        if (!readSourceFile(file, moduleSource)) {
          throw CompileError{"cannot read module '" + path + "' from '" + file + "'", line, col};
        }
        try {
          Parser parser(lex(moduleSource), file);
          installModuleProbes(parser, scanners);
          StmtPtr program = parser.parseProgram();
          for (const Warning& warning : parser.warnings())
            printCompileWarning(file, moduleSource, warning, platformPosix());
          // The module decides its own strictness: a migrated file in `std` must
          // not be dragged into the loose mode of the program that imports it.
          return Compiler::ImportedSource{std::move(program),
                                          Compiler::sourceRequestsLooseTypes(moduleSource)};
        } catch (const CompileError& error) {
          throw CompileError{"in module '" + path + "': " + error.message, error.line, error.col};
        }
      };
}

// The AOT targets `--target` accepts, keyed by the canonical backend name from
// `targetName()`. The default is the host's own target, so a build on Linux
// produces an ELF and on Windows an EXE without a flag.
bool parseTargetName(const std::string &name, Target &out) {
  if (name == targetName(Target::linuxX64())) {
    out = Target::linuxX64();
    return true;
  }
  if (name == targetName(Target::winX64())) {
    out = Target::winX64();
    return true;
  }
  if (name == targetName(Target::macX64())) {
    out = Target::macX64();
    return true;
  }
  if (name == targetName(Target::macArm64())) {
    out = Target::macArm64();
    return true;
  }
  if (name == targetName(Target::bareMetalX64())) {
    out = Target::bareMetalX64();
    return true;
  }
  if (name == targetName(Target::wasm32())) {
    out = Target::wasm32();
    return true;
  }
  return false;
}

Target hostTarget() {
#ifdef _WIN32
  return Target::winX64();
#elif defined(__APPLE__)
  // macOS only has the hosted backend: the image is Mach-O and the host
  // toolchain closes it. Returning the macOS target makes `oskel build --mode
  // hosted` produce a native image without a `--target` flag.
  return Target::macX64();
#else
  return Target::linuxX64();
#endif
}

// The link modes `--mode` accepts, keyed by the name `linkModeName()` prints.
// The default is `freestanding`, the mode Linux, Windows and bare metal support
// and the one that keeps the "not a dynamic executable" invariant, so an
// existing command line keeps producing the same binary. macOS has only the
// hosted backend, so its default is `hosted` (and an explicit `--mode
// freestanding` is reported as unsupported).
bool parseLinkModeName(const std::string &name, LinkMode &out) {
  if (name == linkModeName(LinkMode::Freestanding)) {
    out = LinkMode::Freestanding;
    return true;
  }
  if (name == linkModeName(LinkMode::Hosted)) {
    out = LinkMode::Hosted;
    return true;
  }
  return false;
}

bool parseLinkerName(const std::string &name, Linker &out) {
  if (name == linkerName(Linker::Host)) {
    out = Linker::Host;
    return true;
  }
  if (name == linkerName(Linker::Own)) {
    out = Linker::Own;
    return true;
  }
  return false;
}

const char *linkerName(Linker linker) {
  switch (linker) {
    case Linker::Host:
      return "host";
    case Linker::Own:
      return "own";
  }
  return "unknown";
}

#ifdef _WIN32
constexpr char kPathListSeparator = ';';
#else
constexpr char kPathListSeparator = ':';
#endif

std::vector<std::string> pathDirectories() {
  std::vector<std::string> directories;
  const char* path = std::getenv("PATH");
  if (path == nullptr) return directories;
  std::string current;
  for (const char* p = path;; ++p) {
    if (*p != kPathListSeparator && *p != '\0') {
      current.push_back(*p);
      continue;
    }
    if (!current.empty()) {
#ifdef _WIN32
      if (current.size() >= 2 && current.front() == '"' && current.back() == '"') {
        current = current.substr(1, current.size() - 2);
      }
#endif
      directories.push_back(current);
    }
    current.clear();
    if (*p == '\0') break;
  }
  return directories;
}

bool isExecutableFile(const std::string& path) {
#ifdef _WIN32
  const DWORD attributes = GetFileAttributesA(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
  return ::access(path.c_str(), X_OK) == 0;
#endif
}

// Full path of `name` on `$PATH`, or empty when it is not there. A compiler
// named without a directory is resolved here instead of leaving it to the
// shell: the host may have several toolchains installed, and the first one in
// the preference list is the one the link should use.
std::string findExecutableInPath(const std::string& name) {
  for (const std::string& directory : pathDirectories()) {
#ifdef _WIN32
    for (const char* extension : {"", ".exe", ".cmd", ".bat"}) {
      const std::string candidate = joinPath(directory, name + extension);
      if (isExecutableFile(candidate)) return candidate;
    }
#else
    const std::string candidate = joinPath(directory, name);
    if (isExecutableFile(candidate)) return candidate;
#endif
  }
  return {};
}

// The C compiler the hosted link drives (PHASE 7f.4). It is a *build-time*
// dependency, never a runtime one: the compiler turns the relocatable object
// into an executable by linking it against the host C library, which is what
// lets an `extern "C"` symbol resolve. `$CC` overrides it (so a musl or cross
// toolchain can be selected). Without it, probe the host instead of hardcoding
// one: Windows prefers the MSVC-compatible drivers (`clang-cl`, then `cl`) and
// then falls back to the GNU drivers; elsewhere `cc` is the host's chosen
// default, with `clang` and `gcc` as fallbacks.
std::string hostedLinkerCommand() {
  if (const char *cc = std::getenv("CC")) {
    if (*cc != '\0') return cc;
  }
#ifdef _WIN32
  static const char* const candidates[] = {"clang-cl", "cl", "clang", "gcc", "cc"};
#else
  static const char* const candidates[] = {"cc", "clang", "gcc"};
#endif
  for (const char* candidate : candidates) {
    const std::string found = findExecutableInPath(candidate);
    if (!found.empty()) return found;
  }
#ifdef _WIN32
  return "cl";
#else
  return "cc";
#endif
}

// Quotes a path for the shell the link command runs under. POSIX gets the
// single-quote form (the only character a single-quoted string cannot contain
// is the quote itself, so each one is closed, escaped and reopened); Windows
// `cmd.exe` gets double quotes, which is what it understands.
std::string shellQuote(const std::string &path) {
#ifdef _WIN32
  std::string out = "\"";
  for (char c : path) {
    if (c == '"') {
      out += "\\\"";
    } else {
      out += c;
    }
  }
  out += "\"";
  return out;
#else
  std::string out = "'";
  for (char c : path) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out += c;
    }
  }
  out += "'";
  return out;
#endif
}

// Whether the linker command speaks the Microsoft compiler driver's command
// line. `cl` has a different command line from a POSIX `cc` (an output flag
// `/Fe:` instead of `-o`, and no `-lm`), so the link builder has to know which
// one it is. `$OSKEL_CC_KIND=msvc` names the dialect explicitly, because `$CC`
// may be a wrapper (`vcvarsall.bat` plus `cl`) whose file name says nothing.
bool isMicrosoftCompiler(const std::string &compiler) {
  if (const char *kind = std::getenv("OSKEL_CC_KIND")) {
    if (std::string(kind) == "msvc") return true;
    if (std::string(kind) == "posix") return false;
  }
  std::string name = compiler;
  const std::size_t slash = name.find_last_of("/\\");
  if (slash != std::string::npos) name = name.substr(slash + 1);
  for (char &c : name) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  if (name.size() > 4 && name.compare(name.size() - 4, 4, ".exe") == 0) {
    name.resize(name.size() - 4);
  }
  return name == "cl" || name == "clang-cl";
}

// A library name `--link-lib` accepts. It becomes a `-l<name>` argument of the
// host linker, so it must not smuggle a shell metacharacter or a path
// separator into the command.
bool isSafeLinkLibName(const std::string &name) {
  if (name.empty()) return false;
  for (char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '+' ||
                    c == '-' || c == '.';
    if (!ok) return false;
  }
  return true;
}

// Runs a link command and returns its exit status. On Windows `std::system`
// routes through `cmd.exe`, whose `/c` quote handling strips the first and last
// quote of a command that starts with a quoted path -- every path here is
// quoted, and the compiler path itself may contain spaces. `CreateProcess`
// passes the command line through unchanged, so the documented `cmd /c
// "<command>"` form is used and cmd removes exactly the outer pair.
int runHostedLinkCommand(const std::string &command) {
#ifdef _WIN32
  std::string line = "cmd.exe /c \"" + command + "\"";
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::vector<char> mutableLine(line.begin(), line.end());
  mutableLine.push_back('\0');
  if (!CreateProcessA(nullptr, mutableLine.data(), nullptr, nullptr, TRUE, 0,
                      nullptr, nullptr, &startup, &process)) {
    return -1;
  }
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD status = 1;
  GetExitCodeProcess(process.hProcess, &status);
  CloseHandle(process.hProcess);
  CloseHandle(process.hThread);
  return static_cast<int>(status);
#else
  return std::system(command.c_str());
#endif
}

struct HostRequirements {
  bool sdl = false;
  bool skia = false;
  bool sockets = false;
  bool netAsync = false;
  bool clib = false;
  bool process = false;

  bool anyUi() const { return sdl || skia; }

  // The requirement bitset a `.oskc` header records. The mapping lives here so
  // the writer and the reader cannot disagree about which bit means what.
  std::uint32_t bits() const {
    std::uint32_t value = 0;
    if (sdl) value |= kOskcNeedsSdl;
    if (skia) value |= kOskcNeedsSkia;
    if (sockets) value |= kOskcNeedsSockets;
    if (netAsync) value |= kOskcNeedsNetAsync;
    if (clib) value |= kOskcNeedsClib;
    if (process) value |= kOskcNeedsProcess;
    return value;
  }

  static HostRequirements fromBits(std::uint32_t value) {
    HostRequirements needs;
    needs.sdl = (value & kOskcNeedsSdl) != 0;
    needs.skia = (value & kOskcNeedsSkia) != 0;
    needs.sockets = (value & kOskcNeedsSockets) != 0;
    needs.netAsync = (value & kOskcNeedsNetAsync) != 0;
    needs.clib = (value & kOskcNeedsClib) != 0;
    needs.process = (value & kOskcNeedsProcess) != 0;
    return needs;
  }
};

// The UI backend is reached through a module import, not through a symbol
// name: `std.ui` and its Skia/SDL modules export ordinary `oskel_*` functions,
// which a user binding may also spell (`oskel_Rect_new`). The compiler records
// every module it loaded, including the nested ones, so that is the signal.
// `std.internal.sdl` needs only SDL3; the Skia modules need the shim, and the
// window one needs both.
HostRequirements hostRequirements(const std::vector<std::string>& modulePaths,
                                  const Bytecode& root) {
  HostRequirements needs;
  for (const std::string& path : modulePaths) {
    const std::string generic = std::filesystem::path(path).generic_string();
    auto isModule = [&generic](const char *name) {
      const std::string dotted = name;
      if (generic == dotted) return true;
      const std::string suffix = "/" + dotted + ".oskl";
      return generic.size() >= suffix.size() &&
             generic.compare(generic.size() - suffix.size(), suffix.size(),
                             suffix) == 0;
    };
    if (isModule("std.internal.net")) needs.sockets = true;
    if (isModule("std.internal.net_async")) needs.netAsync = true;
    if (isModule("std.clib")) needs.clib = true;
    if (isModule("std.os.process")) needs.process = true;
    if (isModule("std.internal.sdl")) needs.sdl = true;
    if (isModule("std.internal.skia") || isModule("std.internal.skia_ui")) {
      needs.skia = true;
    }
    if (isModule("std.internal.skia_window")) {
      needs.skia = true;
      needs.sdl = true;
    }
  }

  // A program may also declare an `SDL_*`/`skia_*` symbol directly, without
  // the standard modules. Those prefixes are unambiguous; `oskel_*` is not.
  std::vector<const Bytecode *> pending{&root};
  while (!pending.empty()) {
    const Bytecode *current = pending.back();
    pending.pop_back();
    for (const ExternSymbol &symbol : current->externs) {
      if (symbol.name.rfind("SDL_", 0) == 0) needs.sdl = true;
      if (symbol.name.rfind("skia_", 0) == 0) needs.skia = true;
    }
    for (const std::shared_ptr<Bytecode> &child : current->children) {
      if (child) pending.push_back(child.get());
    }
  }
  return needs;
}

// Empty when `target`/`mode` can host `std.internal.net`, otherwise the
// diagnostic. The module binds the host socket surface -- POSIX on Linux and
// macOS, Winsock on Windows (the resolver picks `net.windows.oskl`) -- so every
// hosted x86-64 destination carries it; WebAssembly has no socket import and a
// freestanding image has no host.
std::string socketSupportError(const Target& target, LinkMode mode) {
  if (isWasmTarget(target)) {
    return "std.internal.net is unavailable on WebAssembly; sockets need a host";
  }
  if (mode != LinkMode::Hosted) {
    return "std.internal.net requires a hosted binary; add '--mode hosted'";
  }
  return {};
}

// Empty when `target`/`mode` can host `std.clib`, otherwise the diagnostic. The
// module reads and writes the C error slot through the `cErrno()`/`cSetErrno()`
// builtins, which bind the accessor the C library names (`__errno_location` on
// glibc and musl, `__error` on macOS, `_errno` on the UCRT), and declares
// `strerror`, which every one of them spells the same way. A hosted image of
// any of the three therefore carries it; WebAssembly and a freestanding image
// have no C library to ask.
std::string clibSupportError(const Target& target, LinkMode mode) {
  if (isWasmTarget(target)) {
    return "std.clib is unavailable on WebAssembly; it reads the host C library";
  }
  if (mode != LinkMode::Hosted) {
    return "std.clib requires a hosted binary; add '--mode hosted'";
  }
  return {};
}

// Empty when `target`/`mode` can host `std.os.process`, otherwise the
// diagnostic. The module declares the C library's `getenv` and `system` and
// runs the host shell, so a hosted image of any of the three platforms carries
// it; WebAssembly has no shell to run and a freestanding or bare-metal image has
// no C library to ask.
std::string processSupportError(const Target& target, LinkMode mode) {
  if (isWasmTarget(target)) {
    return "std.os.process is unavailable on WebAssembly; it runs the host shell";
  }
  if (mode != LinkMode::Hosted) {
    return "std.os.process requires a hosted binary; add '--mode hosted'";
  }
  return {};
}

void appendUnique(std::vector<std::string>& values, const std::string& value) {
  for (const std::string &existing : values) {
    if (existing == value) return;
  }
  values.push_back(value);
}

std::string directoryOfPath(const std::string &path) {
  const std::size_t separator = path.find_last_of("/\\");
  return separator == std::string::npos ? std::string()
                                        : path.substr(0, separator);
}

std::string fileNameOfPath(const std::string &path) {
  const std::size_t separator = path.find_last_of("/\\");
  return separator == std::string::npos ? path : path.substr(separator + 1);
}

// Windows resolves a DLL through the executable's directory, so a hosted image
// gets the bundled runtime copied beside it. POSIX images record an rpath
// instead and keep the installation as the single copy.
void copyUiRuntimeBeside(const std::string &output) {
  const std::string directory = directoryOfPath(output);
  for (const char *name : {"SDL3", "skia", "skia_shim"}) {
    const std::string source = oskel::ui::runtimeLibraryPath(name);
    if (source.empty()) continue;
    std::string bytes;
    if (!readSourceFile(source, bytes)) continue;
    const std::string destination =
        (directory.empty() ? std::string() : directory + "/") +
        fileNameOfPath(source);
    std::vector<std::uint8_t> data(bytes.begin(), bytes.end());
    writeBinaryFile(destination, data);
  }
}

// Links a relocatable object into a hosted executable by invoking the host C
// compiler (PHASE 7f.4). `objectPath` is the object just written and `output`
// the requested executable. On Linux `-no-pie` keeps the fixed-address
// assumptions of the backend and `-lm` provides the libm symbols a `std.math`
// extern may name; macOS needs neither (`-lm` is part of libSystem and the
// Mach-O relocations are PC-relative) and gets `-arch x86_64` so an arm64 host
// can cross-link the x86-64 object. Windows drives `cl`, whose output flag is
// `/Fe:` and whose default libraries already carry the CRT. Each entry of
// `linkLibs` is appended after the object, so the linker sees the undefined
// symbols before it is asked for the library that defines them. Returns 0 on
// success, 65 when the toolchain is missing or the link fails -- never a
// half-linked image.
int linkHostedObject(const std::string &objectPath, const std::string &output,
                     const Target &target, const std::string &tool,
                     const std::vector<std::string> &linkLibs,
                     const std::vector<std::string> &libraryPaths,
                     const std::vector<std::string> &linkObjects,
                     const std::vector<std::string> &runPaths) {
  const std::string compiler = hostedLinkerCommand();
  auto isPath = [](const std::string &lib) {
    return lib.find('/') != std::string::npos ||
           lib.find('\\') != std::string::npos;
  };
  std::string command;
  if (target.os == Os::Windows && isMicrosoftCompiler(compiler)) {
    // The object was not produced by `cl`, so it carries no `.drectve` section
    // asking the linker for the CRT. Name the static CRT and kernel32
    // explicitly: without them every runtime symbol (`mainCRTStartup`,
    // `_write`, `malloc`, `GetTickCount64`, ...) stays unresolved.
    command = shellQuote(compiler) + " /nologo /MT " + shellQuote(objectPath);
    for (const std::string &object : linkObjects) {
      command += " " + shellQuote(object);
    }
    command += " /Fe:" + shellQuote(output) +
               " /link /SUBSYSTEM:CONSOLE"
               " libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib"
               " ws2_32.lib";
    for (const std::string &dir : libraryPaths) {
      command += " /LIBPATH:" + shellQuote(dir);
    }
    for (const std::string &lib : linkLibs) {
      const std::string name =
          isPath(lib) || (lib.size() > 4 && lib.substr(lib.size() - 4) == ".lib")
              ? lib
              : lib + ".lib";
      command += " " + shellQuote(name);
    }
  } else {
    command = shellQuote(compiler) + " " + shellQuote(objectPath);
    for (const std::string &object : linkObjects) {
      command += " " + shellQuote(object);
    }
    command += " -o " + shellQuote(output);
    if (target.os == Os::Linux) command += " -no-pie";
    if (target.os == Os::MacOs) command += " -arch x86_64";
    if (target.os == Os::Windows) command += " -lws2_32";
    // `std.thread` (PHASE 15.2a) reaches pthread_create/join through the hosted
    // prelude. glibc before 2.34 keeps them in libpthread, so name the flag on
    // every POSIX hosted link; macOS accepts it through libSystem.
    command += " -pthread -lm";
    for (const std::string &dir : libraryPaths) command += " -L" + shellQuote(dir);
    for (const std::string &dir : runPaths) {
      command += " -Wl,-rpath," + shellQuote(dir);
    }
    for (const std::string &lib : linkLibs) {
      command += " " + (isPath(lib) ? shellQuote(lib) : "-l" + lib);
    }
  }
  const int status = runHostedLinkCommand(command);
  if (status != 0) {
    std::string message = tool + ": linking the hosted binary failed (command: " +
                          command + ")\n";
    platformPosix().writeErr(message.data(), message.size());
    return 65;
  }
  return 0;
}

// Compiles `source` (resolving imports) and writes a native binary to `output`.
// The whole pipeline is the compiler's: lex, parse, compile to bytecode, then
// lower the bytecode to machine code and wrap it in a static executable. The
// emitted binary embeds only the AOT runtime, never the compiler, so it cannot
// `eval` (DEVELOPMENT.md §3, the GraalVM pitfall).
//
// `target` selects the executable format: Linux gets a static ELF, Windows a
// static PE32+ (PHASE 7e). Both share the lowering and the runtime; only the
// entry prelude and the container differ.
//
// `mode` selects how the image is closed (PHASE 7f.3). `Freestanding` (the
// default) is the self-contained image described above. `Hosted` links against
// the host C library so an `extern "C"` symbol resolves to the real C function;
// it needs a C toolchain at build time and is the mode that makes FFI work.
//
// `tool` names the binary in diagnostics (`oskel build` or `oskelc`).
//
// `linkLibs` names the libraries the hosted link resolves `extern "C"` symbols
// from (`SDL3` becomes `-lSDL3`); it is empty in freestanding mode.
//
// Emits the native image for an already compiled chunk.
//
// This is the shared half of `buildBinary` and of `buildBinaryFromBytecode`:
// once a `Bytecode` exists, lowering it does not care whether it came from the
// parser or from a `.oskc` file. Keeping it in one place is what makes
// "compile once, use anywhere" true: the AOT output of a `.oskc` is produced by
// the same code that produced it from source, so the two cannot drift.
//
// `target` selects the executable format: Linux gets a static ELF, Windows a
// static PE32+ (PHASE 7e). Both share the lowering and the runtime; only the
// entry prelude and the container differ.
//
// `mode` selects how the image is closed (PHASE 7f.3). `Freestanding` (the
// default) is the self-contained image. `Hosted` links against the host C
// library so an `extern "C"` symbol resolves to the real C function; it needs a
// C toolchain at build time and is the mode that makes FFI work.
//
// `autoHostedForUi` lets a program that needs the UI backend build with no
// flags: that backend needs a host, so an unspecified mode becomes `hosted` and
// the bundled libraries are added to the link. An explicit `--mode freestanding`
// still wins, with a diagnostic that names the requirement.
//
// `ui` is what the chunk needs from the UI backend. It is a parameter rather
// than something derived here because the two callers learn it differently: the
// source path reads the modules the compiler loaded, and the `.oskc` path reads
// the requirement bits the writer recorded. Both then run the same code, so a
// program that imports `std.ui` links the same way whichever path built it.
//
// `tool` names the binary in diagnostics (`oskel build` or `oskelc`).
//
// Returns 0 on success, 65 for a lowering error and 74 for a write failure.
int emitNativeImage(const Bytecode& bytecode, const std::string& output, const Target& target,
                    LinkMode mode, Linker linker, bool emitObject, bool autoHostedForUi,
                    bool sourcePositions, const HostRequirements& host,
                    const std::vector<std::string>& linkLibs,
                    const std::vector<std::string>& libraryPaths,
                    const std::vector<std::string>& linkObjects, const std::string& tool,
                    const std::string& sourceName) {
  std::vector<std::uint8_t> image;
  const bool usesUi = host.anyUi() && !isWasmTarget(target);
  std::vector<std::string> effectiveLinkLibs = linkLibs;
  std::vector<std::string> effectiveLibraryPaths = libraryPaths;
  std::vector<std::string> runPaths;
  try {
    // `std.internal.net` is `extern "C"` over the host C library, so a
    // destination that cannot host it says so once, by name, instead of
    // failing on whichever libc symbol the lowerer reaches first ("symbol
    // 'close' cannot be resolved"), which reads like a typo. The mode is not
    // switched automatically: a socket program is a host program, and the
    // caller says so with `--mode hosted`.
    if (host.sockets) {
      const std::string reason = socketSupportError(target, mode);
      if (!reason.empty()) throw LoweringError(reason);
    }
    // The asynchronous binding is still the POSIX `poll` surface. Refuse it by
    // name on Windows instead of lowering a `poll` symbol the destination has
    // no import for; `std.internal.net` (the blocking half) is the Windows path.
    if (host.netAsync && target.os == Os::Windows) {
      throw LoweringError(
          "std.internal.net_async has no Windows binding yet; use the blocking "
          "std.internal.net");
    }
    if (host.clib) {
      const std::string reason = clibSupportError(target, mode);
      if (!reason.empty()) throw LoweringError(reason);
    }
    if (host.process) {
      const std::string reason = processSupportError(target, mode);
      if (!reason.empty()) throw LoweringError(reason);
    }
    if (usesUi) {
      if (autoHostedForUi && mode == LinkMode::Freestanding) mode = LinkMode::Hosted;
      if (mode != LinkMode::Hosted) {
        throw LoweringError(
            "std.ui requires a hosted binary; remove '--mode freestanding' "
            "(the default is chosen automatically)");
      }
      if (linker == Linker::Own) {
        throw LoweringError("std.ui requires the host C linker; remove '--linker own'");
      }
      const std::string sdl = host.sdl ? oskel::ui::linkLibraryPath("SDL3") : std::string();
      const std::string shim = host.skia ? oskel::ui::linkLibraryPath("skia_shim") : std::string();
      if ((host.sdl && sdl.empty()) || (host.skia && shim.empty())) {
        const std::string required =
            host.sdl && host.skia ? "SDL3 and skia_shim" : (host.sdl ? "SDL3" : "skia_shim");
        throw LoweringError(
            "std.ui is installed without its native runtime; reinstall Oskel "
            "with UI support or set OSKEL_UI_LIBDIR to the directory that "
            "contains " +
            required);
      }
      if (!sdl.empty()) appendUnique(effectiveLinkLibs, sdl);
      if (!shim.empty()) appendUnique(effectiveLinkLibs, shim);
      const std::string directory = oskel::ui::libraryDirectory();
      if (!directory.empty()) {
        appendUnique(effectiveLibraryPaths, directory);
        appendUnique(runPaths, directory);
      }
    }
    requireSupportedLinkMode(target, mode);
    if (isWasmTarget(target)) {
      image = lowerToWasm(target, bytecode);
      if (!writeBinaryFile(output, image)) {
        std::string message = tool + ": cannot write '" + output + "'\n";
        platformPosix().writeErr(message.data(), message.size());
        return 74;
      }
      return 0;
    }
    // A runtime error names the source the program was compiled from
    // (PHASE 7g.3). The chunk's own `sourcePath` wins: when the input is an
    // `.oskc` image, `sourceName` is the image's path, but the program's
    // position belongs to the `.oskl` the image was compiled from. Building
    // from the image and from the source therefore emit the same binary.
    const std::string& origin = bytecode.sourcePath.empty() ? sourceName : bytecode.sourcePath;
    // The snippet quotes the failing line, so the source text travels with the
    // path. An `.oskc` image names its original `.oskl`; if that file is not
    // readable the position and trace still work and only the snippet is lost.
    std::string sourceText;
    if (sourcePositions && !bytecode.sourcePath.empty()) readSourceFile(origin, sourceText);
    LoweredChunk chunk =
        lowerToX64(target, bytecode, CodeGen{}, mode,
                   DebugSource{sourcePositions ? origin : std::string(), std::move(sourceText)});
    if (mode == LinkMode::Hosted) {
      // The hosted image is an object a linker closes against libc (PHASE 7f.4).
      // The object emitter turns the code buffer's external references into
      // relocations; from here either the host C compiler or the project's own
      // linker resolves them and writes the executable.
      std::vector<std::uint8_t> object = buildRelocatableObject(
          target, chunk.code, {}, chunk.externals, chunk.exports, chunk.functions, chunk.data);
      if (emitObject) {
        // `--emit-object` stops before the link. The object is the input of
        // `oskelld`, and in PHASE 10.2 it becomes the unit of a relocatable
        // link, so it is written under the requested name and nothing else.
        if (!writeBinaryFile(output, object)) {
          std::string message = tool + ": cannot write '" + output + "'\n";
          platformPosix().writeErr(message.data(), message.size());
          return 74;
        }
        return 0;
      }
      if (linker == Linker::Own) {
        // The project's own linker closes the object itself (PHASE 10.1). It
        // produces the image in memory, so the common write below still runs.
        // Extra `--link-object` files may be objects or `ar` archives.
        std::vector<LinkInput> inputs;
        inputs.push_back({"<main>", object});
        for (const std::string &path : linkObjects) {
          std::string bytes;
          if (!readSourceFile(path, bytes)) {
            std::string message =
                tool + ": cannot read link object '" + path + "'\n";
            platformPosix().writeErr(message.data(), message.size());
            return 65;
          }
          inputs.push_back(
              {path, std::vector<std::uint8_t>(bytes.begin(), bytes.end())});
        }
        LinkOptions options;
        options.target = target;
        options.libraries = effectiveLinkLibs;
        options.libraryPaths = effectiveLibraryPaths;
        image = linkHostedExecutable(inputs, options);
      } else {
        // The historical path: the host C compiler resolves libc and writes the
        // executable. The object is a temporary beside the output and is
        // removed whether the link succeeds or fails.
        const std::string objectPath =
            output + (target.os == Os::Windows ? ".oskel.tmp.obj" : ".oskel.tmp.o");
        if (!writeBinaryFile(objectPath, object)) {
          std::string message =
              tool + ": cannot write temporary object '" + objectPath + "'\n";
          platformPosix().writeErr(message.data(), message.size());
          return 74;
        }
        const int linkStatus = linkHostedObject(
            objectPath, output, target, tool, effectiveLinkLibs,
            effectiveLibraryPaths, linkObjects, runPaths);
        std::remove(objectPath.c_str());
        if (linkStatus == 0 && usesUi && target.os == Os::Windows) {
          copyUiRuntimeBeside(output);
        }
        return linkStatus;
      }
    } else if (target.os == Os::Windows) {
      image = buildStaticPe(target, chunk.code, {}, chunk.processEntry, chunk.functions);
    } else if (target.os == Os::Freestanding) {
      image = buildBareMetalElf(target, chunk.code, chunk.processEntry);
    } else {
      image = buildStaticElf(target, chunk.code, {}, chunk.processEntry);
    }
  } catch (const LoweringError &error) {
    std::string message = error.what();
    message += '\n';
    platformPosix().writeErr(message.data(), message.size());
    return 65;
  } catch (const std::exception &error) {
    std::string message = tool + ": " + error.what() + "\n";
    platformPosix().writeErr(message.data(), message.size());
    return 65;
  }

  if (!writeBinaryFile(output, image)) {
    std::string message = tool + ": cannot write '" + output + "'\n";
    platformPosix().writeErr(message.data(), message.size());
    return 74;
  }
#ifndef _WIN32
  ::chmod(output.c_str(), 0755);
#endif
  return 0;
}

bool strictForSource(const std::string& source, TypeRule rule) {
  switch (rule) {
    case TypeRule::Strict:
      return true;
    case TypeRule::Loose:
      return false;
    case TypeRule::Auto:
      break;
  }
  return !Compiler::sourceRequestsLooseTypes(source);
}

// Compiles `source` (resolving imports) and writes a native binary to `output`.
// The whole pipeline is the compiler's: lex, parse, compile to bytecode, then
// lower the bytecode to machine code and wrap it in a static executable. The
// emitted binary embeds only the AOT runtime, never the compiler, so it cannot
// `eval` (DEVELOPMENT.md §3, the GraalVM pitfall).
//
// The lowering half is `emitNativeImage`, shared with the `.oskc` path, so a
// binary built from a chunk is the same binary the source would have produced.
//
// Returns 0 on success, 65 for compile errors and 74 for a write failure.
// The OS name a module variant targets, matching `hostPlatformName()` for the
// development engine. `oskel build --target` resolves imports for the target,
// so `import std.internal.net` picks `net.windows.oskl` even when the build
// runs on Linux.
std::string platformNameForTarget(const Target& target) {
  if (isWasmTarget(target)) return "wasm";
  switch (target.os) {
    case Os::Windows:
      return "windows";
    case Os::MacOs:
      return "macos";
    case Os::Linux:
      return "linux";
    case Os::Freestanding:
      return "freestanding";
  }
  return "unknown";
}

int buildBinary(const std::string& source, const std::string& name, const std::string& output,
                const std::string& argv0, const Target& target, LinkMode mode, Linker linker,
                bool emitObject, bool autoHostedForUi, bool sourcePositions,
                const std::vector<std::string>& linkLibs,
                const std::vector<std::string>& libraryPaths,
                const std::vector<std::string>& linkObjects, const std::string& tool,
                TypeRule typeRule, std::vector<std::string>* deps) {
  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError &error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }

  StmtPtr program;
  std::vector<Warning> warnings;
  ModuleResolver resolver = resolverFor(name, argv0, platformNameForTarget(target));
  auto scanners = makeModuleScanners(resolver);
  try {
    Parser parser(std::move(tokens), name);
    installModuleProbes(parser, scanners);
    program = parser.parseProgram();
    warnings = parser.warnings();
  } catch (const CompileError &error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }
  for (const Warning &warning : warnings) {
    printCompileWarning(name, source, warning, platformPosix());
  }

  Bytecode bytecode;
  Compiler compiler;
  // The backend emits its own `extern "C"` thunks, so the shapes it can honour
  // do not depend on how this engine was built. Validating against the build's
  // capabilities would reject a class-MEMORY struct that the backend marshals
  // correctly, on any engine without a host FFI library.
  compiler.setAbiCapabilities(ffi::kAotAbiCapabilities);
  compiler.setStrictTypes(strictForSource(source, typeRule));
  compiler.setEnumScanner(scanners.enums);
  compiler.setInterfaceScanner(scanners.interfaces);
  try {
    compiler.setImportLoader(makeImportLoader(resolver, deps));
    bytecode = compiler.compile(program);
    // The chunk remembers where it came from: a runtime error in a generated
    // binary names this path, and the `.oskc` image carries it so building from
    // the image reproduces the same binary (PHASE 7g.3).
    bytecode.sourcePath = name;
  } catch (const CompileError &error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }
  for (const Warning &warning : compiler.warnings()) {
    printCompileWarning(name, source, warning, platformPosix());
  }

  return emitNativeImage(bytecode, output, target, mode, linker, emitObject, autoHostedForUi,
                         sourcePositions, hostRequirements(compiler.loadedModulePaths(), bytecode),
                         linkLibs, libraryPaths, linkObjects, tool, name);
}

// Reads a `.oskc` image and prepares it for a destination.
//
// The file records the FFI capabilities it was validated against. Checking them
// against the destination *here*, before any lowering, is what keeps the format
// portable without lying: a chunk that marshals a struct by value travels in
// one file to every platform, and a target whose ABI cannot carry it says so
// once, with a message, instead of failing halfway through codegen or -- worse
// -- emitting a binary that mis-marshals. `destination` is `kAotAbiCapabilities`
// for the AOT backend and the full set for the VM, which has the host to fall
// back on.
//
// Returns true and fills `chunk` on success; prints a diagnostic and returns
// false otherwise.
bool loadBytecodeImage(const std::string &path, const ffi::AbiCapabilities &destination,
                       Bytecode &chunk, std::uint32_t &needs,
                       const std::string &tool) {
  std::string bytes;
  if (!readSourceFile(path, bytes)) {
    std::cerr << tool << ": cannot read file '" << path << "'\n";
    return false;
  }
  const std::vector<std::uint8_t> image(bytes.begin(), bytes.end());

  std::uint32_t recordedAbi = 0;
  try {
    recordedAbi = readBytecodeImageAbi(image);
  } catch (const BytecodeIoError &error) {
    std::cerr << tool << ": " << path << ": " << error.what() << '\n';
    return false;
  }

  const ffi::AbiCapabilities required = decodeAbiCapabilities(recordedAbi);
  if (!abiSatisfies(destination, required)) {
    std::string missing;
    const auto add = [&missing](const char *name) {
      if (!missing.empty()) missing += ", ";
      missing += name;
    };
    if (required.structByValue && !destination.structByValue) add("structs by value");
    if (required.memoryStructs && !destination.memoryStructs) add("class-MEMORY structs");
    if (required.variadic && !destination.variadic) add("C variadics");
    if (required.callbacks && !destination.callbacks) add("callbacks");
    std::cerr << tool << ": " << path
              << ": the bytecode needs FFI support this target lacks: " << missing
              << '\n';
    return false;
  }

  try {
    chunk = readBytecodeImage(image);
    needs = readBytecodeImageNeeds(image);
  } catch (const BytecodeIoError &error) {
    std::cerr << tool << ": " << path << ": " << error.what() << '\n';
    return false;
  }
  return true;
}

// Compiles an already loaded chunk to a native image.
//
// The chunk comes from a `.oskc` file, so the front end (lex, parse, compile)
// already ran -- possibly on another machine, in another OS. Everything from
// here on is `emitNativeImage`, the same code the source path uses, which is
// what makes the two outputs identical.
//
// Returns 0 on success, 65 for a lowering error, 66 for an unreadable or
// malformed file and 74 for a write failure.
int buildBinaryFromBytecode(const std::string& path, const std::string& output,
                            const Target& target, LinkMode mode, Linker linker, bool emitObject,
                            bool sourcePositions, const std::vector<std::string>& linkLibs,
                            const std::vector<std::string>& libraryPaths,
                            const std::vector<std::string>& linkObjects, const std::string& tool) {
  Bytecode chunk;
  std::uint32_t needs = 0;
  if (!loadBytecodeImage(path, targetAbiCapabilities(target), chunk, needs, tool))
    return 66;
  return emitNativeImage(chunk, output, target, mode, linker, emitObject,
                         /*autoHostedForUi=*/true, sourcePositions,
                         HostRequirements::fromBits(needs), linkLibs, libraryPaths, linkObjects,
                         tool, path);
}

// Compiles `source` to a `.oskc` image and writes it to `output`.
//
// The FFI surface is validated against `kAotAbiCapabilities`, not against the
// host's macros. That is the whole point of the format: a `.oskc` must be the
// same file whichever machine wrote it, so the validation cannot consult
// `kStructByValueSupported` (a compile-time property of the *writing* host).
// Pinning the superset means a chunk that mentions a struct by value is written
// everywhere, and a destination whose ABI cannot carry it refuses it at load
// time with a message (`buildBinaryFromBytecode`), which is where the decision
// belongs.
//
// Returns 0 on success, 65 for a compile error and 74 for a write failure.
int emitBytecodeFile(const std::string& source, const std::string& name, const std::string& output,
                     const std::string& argv0, const std::string& tool, TypeRule typeRule) {
  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError &error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }

  StmtPtr program;
  std::vector<Warning> warnings;
  ModuleResolver resolver = resolverFor(name, argv0);
  auto scanners = makeModuleScanners(resolver);
  try {
    Parser parser(std::move(tokens), name);
    installModuleProbes(parser, scanners);
    program = parser.parseProgram();
    warnings = parser.warnings();
  } catch (const CompileError &error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }
  for (const Warning &warning : warnings) {
    printCompileWarning(name, source, warning, platformPosix());
  }

  Bytecode bytecode;
  Compiler compiler;
  compiler.setAbiCapabilities(ffi::kAotAbiCapabilities);
  compiler.setStrictTypes(strictForSource(source, typeRule));
  compiler.setEnumScanner(scanners.enums);
  compiler.setInterfaceScanner(scanners.interfaces);
  try {
    compiler.setImportLoader(makeImportLoader(resolver));
    bytecode = compiler.compile(program);
    // The chunk remembers where it came from: a runtime error in a generated
    // binary names this path, and the `.oskc` image carries it so building from
    // the image reproduces the same binary (PHASE 7g.3).
    bytecode.sourcePath = name;
  } catch (const CompileError& error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }
  for (const Warning& warning : compiler.warnings()) {
    printCompileWarning(name, source, warning, platformPosix());
  }

  std::vector<std::uint8_t> image;
  try {
    image = writeBytecodeImage(bytecode,
                               hostRequirements(compiler.loadedModulePaths(), bytecode).bits());
  } catch (const BytecodeIoError& error) {
    std::string message = tool + ": " + error.what() + "\n";
    platformPosix().writeErr(message.data(), message.size());
    return 65;
  }

  if (!writeBinaryFile(output, image)) {
    std::string message = tool + ": cannot write '" + output + "'\n";
    platformPosix().writeErr(message.data(), message.size());
    return 74;
  }
  return 0;
}

// Parses `<file.oskl> [-o <out>]` and writes a `.oskc` image. The default output
// replaces the source extension with `.oskc`, so `oskelc -c app.oskl` writes
// `app.oskc` beside it.
int runBytecodeCommand(const std::vector<std::string> &arguments,
                       const std::string &argv0, const std::string &tool,
                       const std::string &usage) {
  std::string file;
  std::string output;
  TypeRule typeRule = TypeRule::Auto;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string &arg = arguments[i];
    if (arg == "--strict-types") {
      typeRule = TypeRule::Strict;
      continue;
    }
    if (arg == "--loose-types") {
      typeRule = TypeRule::Loose;
      continue;
    }
    if (arg == "-o" || arg == "--output") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      output = arguments[++i];
      continue;
    }
    if (arg == "-c" || arg == "--check" || arg == "--bytecode") continue;
    if (!arg.empty() && arg[0] == '-') {
      std::cerr << tool << ": unknown option '" << arg << "'\n" << usage;
      return 64;
    }
    if (!file.empty()) {
      std::cerr << tool << ": more than one input file\n" << usage;
      return 64;
    }
    file = arg;
  }
  if (file.empty()) {
    std::cerr << tool << ": no input file\n" << usage;
    return 64;
  }
  if (output.empty()) {
    output = stripExtension(file) + ".oskc";
  }
  std::string source;
  if (!readSourceFile(file, source)) {
    std::cerr << tool << ": cannot read file '" << file << "'\n";
    return 66;
  }
  return emitBytecodeFile(source, file, output, argv0, tool, typeRule);
}

// Parses `<file.oskl> [-o <out>]` and writes the names of the top-level
// `@Test` functions, one per line. The parser is the same one the compiler
// uses, so a test function is exactly a declaration the compiler accepted with
// `@Test`; no second grammar exists. A file without `@Test` functions writes
// nothing and succeeds, which keeps `oskelp test` backwards compatible with
// whole-program test files.
int runListTestsCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                        const std::string& tool, const std::string& usage) {
  std::string file;
  std::string output;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string& arg = arguments[i];
    if (arg == "-o" || arg == "--output") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      output = arguments[++i];
      continue;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::cerr << tool << ": unknown option '" << arg << "'\n" << usage;
      return 64;
    }
    if (!file.empty()) {
      std::cerr << tool << ": more than one input file\n" << usage;
      return 64;
    }
    file = arg;
  }
  if (file.empty()) {
    std::cerr << tool << ": no input file\n" << usage;
    return 64;
  }

  std::string source;
  if (!readSourceFile(file, source)) {
    std::cerr << tool << ": cannot read file '" << file << "'\n";
    return 66;
  }

  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }

  StmtPtr program;
  ModuleResolver resolver = resolverFor(file, argv0);
  auto scanners = makeModuleScanners(resolver);
  try {
    Parser parser(std::move(tokens), file);
    installModuleProbes(parser, scanners);
    program = parser.parseProgram();
  } catch (const CompileError& error) {
    printCompileError(file, source, error, platformPosix());
    return 65;
  }

  std::string listing;
  std::unordered_set<std::string> seen;
  const auto* block = program ? std::get_if<BlockStmt>(&program->node) : nullptr;
  if (block != nullptr) {
    for (const StmtPtr& child : block->stmts) {
      if (!child) continue;
      const auto* decl = std::get_if<FnDeclStmt>(&child->node);
      if (decl != nullptr && decl->isTest && seen.insert(decl->name).second) {
        listing += decl->name + "\n";
      }
    }
  }

  if (output.empty()) {
    std::cout << listing;
    return 0;
  }
  const std::vector<std::uint8_t> bytes(listing.begin(), listing.end());
  if (!writeBinaryFile(output, bytes)) {
    std::cerr << tool << ": cannot write '" << output << "'\n";
    return 74;
  }
  return 0;
}

// Writes the list `--deps-file` asks for: one absolute path per line, the root
// source first, then every module the program loaded, standard library modules
// included -- they are read from disk like any other, so a build cache has to
// see them. Duplicates are dropped and the order is the load order, which keeps
// the file stable for a program whose imports did not change.
//
// Returns false when the file cannot be written. The caller warns and keeps the
// build's own exit code: the binary is already correct, and a missing list only
// costs the caller its cache.
bool writeDepsFile(const std::string& path, const std::vector<std::string>& deps) {
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  std::vector<std::string> written;
  for (const std::string& dep : deps) {
    std::error_code error;
    std::string absolute = std::filesystem::absolute(dep, error).lexically_normal().string();
    if (error) absolute = dep;
    bool seen = false;
    for (const std::string& previous : written) {
      if (previous == absolute) {
        seen = true;
        break;
      }
    }
    if (seen) continue;
    written.push_back(absolute);
    out << absolute << '\n';
  }
  out.flush();
  return static_cast<bool>(out);
}

// Parses `<file.oskl> [-o <out>] [--target T] [--mode M] [--link-lib L]` and
// writes the binary. Both entry points call this, so `oskel build` and
// `oskelc` cannot drift apart in their flags, their defaults or their exit
// codes.
int runBuildCommand(const std::vector<std::string> &arguments,
                    const std::string &argv0, const std::string &tool,
                    const std::string &usage) {
  std::string buildFile;
  std::string buildOutput;
  Target buildTarget = hostTarget();
  LinkMode buildMode = LinkMode::Freestanding;
  bool buildModeExplicit = false;
  bool buildSourcePositions = true;
  TypeRule buildTypeRule = TypeRule::Auto;
  Linker buildLinker = Linker::Host;
  bool buildEmitObject = false;
  std::vector<std::string> buildLinkLibs;
  std::vector<std::string> buildLibraryPaths;
  std::vector<std::string> buildLinkObjects;
  std::string buildDepsFile;
  std::vector<std::string> buildDeps;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string &arg = arguments[i];
    if (arg == "-o" || arg == "--output") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      buildOutput = arguments[++i];
      continue;
    }
    if (arg == "--deps-file") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      buildDepsFile = arguments[++i];
      continue;
    }
    if (arg == "--target") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      const std::string name = arguments[++i];
      if (!parseTargetName(name, buildTarget)) {
        std::cerr << tool << ": unknown target '" << name << "' (supported: "
                  << targetName(Target::linuxX64()) << ", "
                  << targetName(Target::winX64()) << ", "
                  << targetName(Target::macX64()) << ", "
                  << targetName(Target::bareMetalX64()) << ", "
                  << targetName(Target::wasm32()) << ")\n";
        return 64;
      }
      continue;
    }
    if (arg == "--no-source-positions") {
      buildSourcePositions = false;
      continue;
    }
    if (arg == "--strict-types") {
      buildTypeRule = TypeRule::Strict;
      continue;
    }
    if (arg == "--loose-types") {
      buildTypeRule = TypeRule::Loose;
      continue;
    }
    if (arg == "--mode") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      const std::string name = arguments[++i];
      if (!parseLinkModeName(name, buildMode)) {
        std::cerr << tool << ": unknown mode '" << name << "' (supported: "
                  << linkModeName(LinkMode::Freestanding) << ", "
                  << linkModeName(LinkMode::Hosted) << ")\n";
        return 64;
      }
      buildModeExplicit = true;
      continue;
    }
    if (arg == "--link-lib") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      const std::string name = arguments[++i];
      if (!isSafeLinkLibName(name)) {
        std::cerr << tool << ": invalid library name '" << name
                  << "' (letters, digits, '_', '+', '-', '.' only)\n";
        return 64;
      }
      buildLinkLibs.push_back(name);
      continue;
    }
    if (arg == "-L" || arg == "--library-path") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      buildLibraryPaths.push_back(arguments[++i]);
      continue;
    }
    if (arg == "--link-object") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      buildLinkObjects.push_back(arguments[++i]);
      continue;
    }
    if (arg == "--linker") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      const std::string name = arguments[++i];
      if (!parseLinkerName(name, buildLinker)) {
        std::cerr << tool << ": unknown linker '" << name << "' (supported: "
                  << linkerName(Linker::Host) << ", " << linkerName(Linker::Own)
                  << ")\n";
        return 64;
      }
      continue;
    }
    if (arg == "--emit-object") {
      buildEmitObject = true;
      continue;
    }
    if (arg == "-h" || arg == "--help") {
      std::cout << "Oskel " << kVersion << "\n\n" << usage;
      return 0;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::cerr << tool << ": unknown option '" << arg << "'\n";
      return 64;
    }
    if (!buildFile.empty()) {
      std::cerr << tool << ": a single source file is expected\n";
      return 64;
    }
    buildFile = arg;
  }
  if (buildFile.empty()) {
    std::cerr << tool << ": a source file is required\n";
    return 64;
  }
  // macOS has no freestanding image, so its default is the mode it can close.
  // An explicit `--mode freestanding` still reaches the support check and is
  // reported there instead of being silently replaced.
  if (!buildModeExplicit && buildTarget.os == Os::MacOs &&
      !isWasmTarget(buildTarget)) {
    buildMode = LinkMode::Hosted;
  }
  // `--link-lib` is a hosted-mode concept: the freestanding image has no host
  // linker, so accepting it there would silently ignore a flag the user needs.
  if (!buildLinkLibs.empty() && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '--link-lib' requires '--mode "
              << linkModeName(LinkMode::Hosted) << "'\n";
    return 64;
  }
  if (!buildLibraryPaths.empty() && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '-L' requires '--mode "
              << linkModeName(LinkMode::Hosted) << "'\n";
    return 64;
  }
  if (!buildLinkObjects.empty() && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '--link-object' requires '--mode "
              << linkModeName(LinkMode::Hosted) << "'\n";
    return 64;
  }
  if (!buildLinkObjects.empty() && buildEmitObject) {
    std::cerr << tool << ": '--link-object' and '--emit-object' are mutually "
                 "exclusive (use 'oskelld -r' to combine objects)\n";
    return 64;
  }
  // `--emit-object` writes the relocatable object a linker consumes, so it
  // needs a mode that produces one. The freestanding image is closed by the
  // emitter and WebAssembly has no object format here.
  if (buildEmitObject && isWasmTarget(buildTarget)) {
    std::cerr << tool << ": '--emit-object' is not available for the WebAssembly target\n";
    return 64;
  }
  if (buildEmitObject && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '--emit-object' requires '--mode "
              << linkModeName(LinkMode::Hosted) << "'\n";
    return 64;
  }
  if (buildLinker == Linker::Own) {
    if (buildEmitObject) {
      std::cerr << tool << ": '--linker own' and '--emit-object' are mutually exclusive\n";
      return 64;
    }
    if (buildMode != LinkMode::Hosted) {
      std::cerr << tool << ": '--linker own' requires '--mode "
                << linkModeName(LinkMode::Hosted) << "'\n";
      return 64;
    }
    if (!isOwnLinkerTarget(buildTarget)) {
      std::cerr << tool << ": '--linker own' supports "
                << targetName(Target::linuxX64()) << ", "
                << targetName(Target::winX64()) << " and "
                << targetName(Target::macX64()) << " (PHASE 10.1/10.3)\n";
      return 64;
    }
  }
  if (isWasmTarget(buildTarget) && buildMode != LinkMode::Freestanding) {
    std::cerr << tool << ": the WebAssembly target supports only '--mode "
              << linkModeName(LinkMode::Freestanding) << "'\n";
    return 64;
  }
  if (buildOutput.empty()) {
    buildOutput = stripExtension(buildFile);
    // The output name follows the target: a Windows image is an `.exe`.
    if (buildTarget.os == Os::Windows) buildOutput += ".exe";
    if (isWasmTarget(buildTarget)) buildOutput += ".wasm";
  }
  // A `.oskc` argument skips the front end entirely: the file is the compiled
  // form of a program, so `oskel build app.oskc` and `oskelc app.oskc` lower it
  // exactly as the source would have been lowered. This is the "compile once,
  // use anywhere" path -- the file written on one machine builds on another.
  if (isBytecodeImagePath(buildFile)) {
    const int code = buildBinaryFromBytecode(
        buildFile, buildOutput, buildTarget, buildMode, buildLinker, buildEmitObject,
        buildSourcePositions, buildLinkLibs, buildLibraryPaths, buildLinkObjects, tool);
    // An image carries its own modules, so the list is the image alone.
    if (code == 0 && !buildDepsFile.empty()) {
      buildDeps.push_back(buildFile);
      if (!writeDepsFile(buildDepsFile, buildDeps)) {
        std::cerr << tool << ": warning: cannot write deps file '" << buildDepsFile << "'\n";
      }
    }
    return code;
  }
  std::string buildSource;
  if (!readSourceFile(buildFile, buildSource)) {
    std::cerr << tool << ": cannot read file '" << buildFile << "'\n";
    return 66;
  }
  buildDeps.push_back(buildFile);
  const int code =
      buildBinary(buildSource, buildFile, buildOutput, argv0, buildTarget, buildMode, buildLinker,
                  buildEmitObject, !buildModeExplicit, buildSourcePositions, buildLinkLibs,
                  buildLibraryPaths, buildLinkObjects, tool, buildTypeRule, &buildDeps);
  if (code == 0 && !buildDepsFile.empty() && !writeDepsFile(buildDepsFile, buildDeps)) {
    std::cerr << tool << ": warning: cannot write deps file '" << buildDepsFile << "'\n";
  }
  return code;
}
