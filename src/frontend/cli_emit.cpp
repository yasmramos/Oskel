// The artifact-producing half of the compiler's command line: the `.oskc`
// image (`runBytecodeCommand`) and the native binary (`runBuildCommand`), plus
// the host link and the gates each target answers.
//
// `oskelc` links this translation unit; `oskel` does not. The development
// engine hands `oskel build` to `oskelc` as a child process, so the VM binary
// carries no lowering, no code generator and no linker. That only holds while
// nothing in `cli.cpp` refers to a symbol defined here: one reference pulls
// this object into `oskel` and the whole AOT backend with it.

#include "frontend/cli_internal.h"

#include "frontend/export_header.h"
#include "package.h"

#include <algorithm>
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
#include "frontend/docs.h"
#include "native/ir.h"
#include "frontend/lexer.h"
#include "frontend/module_resolver.h"
#include "frontend/parser.h"
#include "native/arm64_lower.h"
#include "native/asm.h"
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
#include "tls_runtime.h"
#include "ui_runtime.h"
#include "version.h"

// The link modes `--mode` accepts, keyed by the name `linkModeName()` prints.
// The default is `freestanding`, the mode Linux, Windows and bare metal support
// and the one that keeps the "not a dynamic executable" invariant, so an
// existing command line keeps producing the same binary. macOS has only the
// hosted backend, so its default is `hosted` (and an explicit `--mode
// freestanding` is reported as unsupported).
bool parseLinkModeName(const std::string& name, LinkMode& out) {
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

bool parseLinkerName(const std::string& name, Linker& out) {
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

const char* linkerName(Linker linker) {
  switch (linker) {
    case Linker::Host:
      return "host";
    case Linker::Own:
      return "own";
  }
  return "unknown";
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
  if (const char* cc = std::getenv("CC")) {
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

// The compiler that closes the object for `target`. `$CC` always wins, because
// it is how a caller selects a cross toolchain by hand. Without it the host
// driver is right for a target whose architecture is the host's, and a
// destination of another architecture needs the cross driver that emits it: an
// arm64 Linux image is linked by `aarch64-linux-gnu-gcc`, which is what makes
// the destination testable on an x86-64 machine under `qemu-aarch64`.
std::string hostedLinkerCommandFor(const Target& target) {
  if (const char* cc = std::getenv("CC")) {
    if (*cc != '\0') return cc;
  }
  if (target.arch == Arch::Aarch64 && target.os == Os::Linux) {
    static const char* const candidates[] = {"aarch64-linux-gnu-gcc", "aarch64-linux-gnu-cc"};
    for (const char* candidate : candidates) {
      const std::string found = findExecutableInPath(candidate);
      if (!found.empty()) return found;
    }
  }
  return hostedLinkerCommand();
}

// Quotes a path for the shell the link command runs under. POSIX gets the
// single-quote form (the only character a single-quoted string cannot contain
// is the quote itself, so each one is closed, escaped and reopened); Windows
// `cmd.exe` gets double quotes, which is what it understands.
std::string shellQuote(const std::string& path) {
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
bool isMicrosoftCompiler(const std::string& compiler) {
  if (const char* kind = std::getenv("OSKEL_CC_KIND")) {
    if (std::string(kind) == "msvc") return true;
    if (std::string(kind) == "posix") return false;
  }
  std::string name = compiler;
  const std::size_t slash = name.find_last_of("/\\");
  if (slash != std::string::npos) name = name.substr(slash + 1);
  for (char& c : name) {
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
bool isSafeLinkLibName(const std::string& name) {
  if (name.empty()) return false;
  for (char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '+' || c == '-' || c == '.';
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
int runHostedLinkCommand(const std::string& command) {
#ifdef _WIN32
  std::string line = "cmd.exe /c \"" + command + "\"";
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  std::vector<char> mutableLine(line.begin(), line.end());
  mutableLine.push_back('\0');
  if (!CreateProcessA(nullptr, mutableLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                      &startup, &process)) {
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
  bool clib = false;
  bool process = false;
  bool tls = false;
  // The program embeds a page: the native view engine behind
  // `std.ui.webview.WebView` needs a window server and a toolkit, both reached
  // through the bundled bridge.
  bool webview = false;
  // The program opens its own window, so its Windows image is a GUI binary:
  // the loader then creates no console behind the frame.
  bool window = false;

  bool anyUi() const { return sdl || skia; }

  // The requirement bitset a `.oskc` header records. The mapping lives here so
  // the writer and the reader cannot disagree about which bit means what.
  std::uint32_t bits() const {
    std::uint32_t value = 0;
    if (sdl) value |= kOskcNeedsSdl;
    if (skia) value |= kOskcNeedsSkia;
    if (sockets) value |= kOskcNeedsSockets;
    if (clib) value |= kOskcNeedsClib;
    if (process) value |= kOskcNeedsProcess;
    if (window) value |= kOskcNeedsWindow;
    if (tls) value |= kOskcNeedsTls;
    if (webview) value |= kOskcNeedsWebview;
    return value;
  }

  static HostRequirements fromBits(std::uint32_t value) {
    HostRequirements needs;
    needs.sdl = (value & kOskcNeedsSdl) != 0;
    needs.skia = (value & kOskcNeedsSkia) != 0;
    needs.sockets = (value & kOskcNeedsSockets) != 0;
    needs.clib = (value & kOskcNeedsClib) != 0;
    needs.process = (value & kOskcNeedsProcess) != 0;
    needs.window = (value & kOskcNeedsWindow) != 0;
    needs.tls = (value & kOskcNeedsTls) != 0;
    needs.webview = (value & kOskcNeedsWebview) != 0;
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
    auto isModule = [&generic](const char* name) {
      const std::string dotted = name;
      if (generic == dotted) return true;
      const std::string suffix = "/" + dotted + ".oskl";
      return generic.size() >= suffix.size() &&
             generic.compare(generic.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    if (isModule("std.internal.net")) needs.sockets = true;
    // The page engine behind `std.ui.webview.WebView`. It is reached through
    // the window loop (`std.internal.skia_window`) or directly, and its bridge
    // is the bundled `oskel_webview`, never a toolkit the user installed.
    if (isModule("std.internal.webview")) needs.webview = true;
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
    // `std.ui.window` is the public presentation entry point: a program that
    // imports it opens a real window, which is what makes it a GUI binary on
    // Windows. `std.internal.sdl` alone is a headless binding (its tests run
    // with a dummy driver and print), so it keeps the console.
    if (isModule("std.ui.window")) needs.window = true;
  }

  // A program may also declare an `SDL_*`/`skia_*` symbol directly, without
  // the standard modules. Those prefixes are unambiguous; `oskel_*` is not.
  std::vector<const Bytecode*> pending{&root};
  while (!pending.empty()) {
    const Bytecode* current = pending.back();
    pending.pop_back();
    for (const ExternSymbol& symbol : current->externs) {
      if (symbol.name.rfind("SDL_", 0) == 0) needs.sdl = true;
      if (symbol.name.rfind("skia_", 0) == 0) needs.skia = true;
    }
    // Only a *use* needs the TLS bridge. The module declares the whole
    // `oskel_tls_*` surface, so testing the declarations would make every
    // `std.http.client` program -- plain HTTP included -- depend on OpenSSL.
    for (const std::string& used : current->nativeUses) {
      if (used.rfind("oskel_tls_", 0) == 0) needs.tls = true;
    }
    for (const std::shared_ptr<Bytecode>& child : current->children) {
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

// Empty when the destination can host `std.internal.tls`, otherwise the
// diagnostic. The bridge is a C library behind a shared object, so a
// freestanding image has nothing to load it and WebAssembly has no host
// sockets or OpenSSL.
std::string tlsSupportError(const Target& target, LinkMode mode) {
  if (isWasmTarget(target)) {
    return "std.internal.tls is unavailable on WebAssembly; TLS needs a host";
  }
  if (mode != LinkMode::Hosted) {
    return "std.internal.tls requires a hosted binary; add '--mode hosted'";
  }
  return {};
}

// Empty when the destination can host `std.internal.webview`, otherwise the
// diagnostic. The engine embeds a native view into the window the frame is
// drawn into, through a bridge that resolves GTK3/WebKitGTK, WebView2 or
// WKWebView at run time: a freestanding or bare-metal image has no window
// server, and WebAssembly embeds a page through its host instead
// (`hosts/wasm/oskel_ui.mjs`), so neither carries the module.
std::string webviewSupportError(const Target& target, LinkMode mode) {
  if (isWasmTarget(target)) {
    return "std.internal.webview is unavailable on WebAssembly; the browser host "
           "embeds the page";
  }
  if (mode != LinkMode::Hosted) {
    return "std.internal.webview requires a hosted binary; add '--mode hosted'";
  }
  return {};
}

void appendUnique(std::vector<std::string>& values, const std::string& value) {
  for (const std::string& existing : values) {
    if (existing == value) return;
  }
  values.push_back(value);
}

std::string directoryOfPath(const std::string& path) {
  const std::size_t separator = path.find_last_of("/\\");
  return separator == std::string::npos ? std::string() : path.substr(0, separator);
}

std::string fileNameOfPath(const std::string& path) {
  const std::size_t separator = path.find_last_of("/\\");
  return separator == std::string::npos ? path : path.substr(separator + 1);
}

// Windows resolves a DLL through the executable's directory, so a hosted image
// gets the bundled runtime copied beside it. POSIX images record an rpath
// instead and keep the installation as the single copy. The page engine is a
// separate case: `std.internal.webview` links the bridge without the widget
// layer, so `toolkit` can be false while `pageEngine` is true.
void copyUiRuntimeBeside(const std::string& output, bool toolkit, bool pageEngine) {
  const std::string directory = directoryOfPath(output);
  std::vector<const char*> names;
  if (toolkit) names.insert(names.end(), {"SDL3", "skia", "skia_shim"});
  if (pageEngine) names.push_back("oskel_webview");
  for (const char* name : names) {
    const std::string source = oskel::ui::runtimeLibraryPath(name);
    if (source.empty()) continue;
    std::string bytes;
    if (!readSourceFile(source, bytes)) continue;
    const std::string destination =
        (directory.empty() ? std::string() : directory + "/") + fileNameOfPath(source);
    std::vector<std::uint8_t> data(bytes.begin(), bytes.end());
    writeBinaryFile(destination, data);
  }
}

// A Windows image loads the TLS bridge and its OpenSSL DLLs from the
// executable's directory, so the bundle is copied beside it.
void copyTlsRuntimeBeside(const std::string& output) {
  const std::string directory = directoryOfPath(output);
  for (const std::string& source : oskel::tls::runtimeLibraries()) {
    std::string bytes;
    if (!readSourceFile(source, bytes)) continue;
    const std::string destination =
        (directory.empty() ? std::string() : directory + "/") + fileNameOfPath(source);
    std::vector<std::uint8_t> data(bytes.begin(), bytes.end());
    writeBinaryFile(destination, data);
  }
}

// The `-arch` a macOS host link names. The flag describes the *destination*,
// never the host: an arm64 runner cross-links the x86-64 image and vice versa,
// which is how the arm64 tests build both.
const char* machOArchFlag(const Target& target) {
  return target.arch == Arch::Aarch64 ? "arm64" : "x86_64";
}

// Links a relocatable object into a hosted executable by invoking the host C
// compiler (PHASE 7f.4). `objectPath` is the object just written and `output`
// the requested executable. On Linux `-no-pie` keeps the fixed-address
// assumptions of the backend and `-lm` provides the libm symbols a `std.math`
// extern may name; macOS needs neither (`-lm` is part of libSystem and the
// Mach-O relocations are PC-relative) and gets `-arch <destination>` so a host
// of the other architecture can cross-link the object. Windows drives `cl`,
// whose output flag is `/Fe:` and whose default libraries already carry the
// CRT. Each entry of `linkLibs` is appended after the object, so the linker
// sees the undefined symbols before it is asked for the library that defines
// them. Returns 0 on success, 65 when the toolchain is missing or the link
// fails -- never a half-linked image.
int linkHostedObject(const std::string& objectPath, const std::string& output, const Target& target,
                     const std::string& tool, const std::vector<std::string>& linkLibs,
                     const std::vector<std::string>& libraryPaths,
                     const std::vector<std::string>& linkObjects,
                     const std::vector<std::string>& runPaths, PeSubsystem subsystem,
                     bool staticUi = false, const std::vector<std::string>& extraFlags = {}) {
  const std::string compiler = hostedLinkerCommandFor(target);
  auto isPath = [](const std::string& lib) {
    return lib.find('/') != std::string::npos || lib.find('\\') != std::string::npos;
  };
  std::string command;
  if (target.os == Os::Windows && isMicrosoftCompiler(compiler)) {
    // The object was not produced by `cl`, so it carries no `.drectve` section
    // asking the linker for the CRT. Name the CRT and kernel32 explicitly:
    // without them every runtime symbol (`mainCRTStartup`, `_write`, `malloc`,
    // `GetTickCount64`, ...) stays unresolved.
    // The static UI bundle is built against the DLL CRT (Skia's vcpkg static
    // archive uses /MD), so the executable must use the same runtime. A
    // non-UI build keeps the historical /MT image.
    command =
        shellQuote(compiler) + " /nologo " + (staticUi ? "/MD " : "/MT ") + shellQuote(objectPath);
    for (const std::string& object : linkObjects) {
      command += " " + shellQuote(object);
    }
    // A GUI image has no console window: `/SUBSYSTEM:WINDOWS` and the CRT entry
    // that calls the `main` this backend emits, because the default entry of
    // that subsystem looks for `WinMain`.
    const std::string subsystemFlags = subsystem == PeSubsystem::Windows
                                           ? " /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup"
                                           : " /SUBSYSTEM:CONSOLE";
    // `/Brepro` keeps `TimeDateStamp` a hash of the contents instead of the
    // wall clock, so two links of the same object are byte-identical -- the
    // property `oskelc.oskc_ui_requirement` compares, and the one a repeated
    // build of a hosted image has to keep on every platform.
    command += " /Fe:" + shellQuote(output) + " /link /Brepro" + subsystemFlags;
    if (staticUi) {
      command += " msvcrt.lib libucrt.lib libvcruntime.lib kernel32.lib ws2_32.lib";
    } else {
      command += " libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib ws2_32.lib";
    }
    for (const std::string& dir : libraryPaths) {
      command += " /LIBPATH:" + shellQuote(dir);
    }
    for (const std::string& lib : linkLibs) {
      const std::string name =
          isPath(lib) || (lib.size() > 4 && lib.substr(lib.size() - 4) == ".lib") ? lib
                                                                                  : lib + ".lib";
      command += " " + shellQuote(name);
    }
    for (const std::string& flag : extraFlags) command += " " + shellQuote(flag);
  } else {
    command = shellQuote(compiler) + " " + shellQuote(objectPath);
    for (const std::string& object : linkObjects) {
      command += " " + shellQuote(object);
    }
    command += " -o " + shellQuote(output);
    if (target.os == Os::Linux) command += " -no-pie";
    // An arm64 Linux image is executed by `qemu-aarch64` on a machine that is
    // not arm64, which has no aarch64 loader or shared libc. A static link is
    // what makes the artifact runnable there without a cross sysroot.
    if (target.arch == Arch::Aarch64 && target.os == Os::Linux) command += " -static";
    if (target.os == Os::MacOs) command += std::string(" -arch ") + machOArchFlag(target);
    if (target.os == Os::Windows) {
      command += " -lws2_32";
      // `-mwindows` would also select mingw's GUI CRT entry, which calls
      // `WinMain`; this backend emits `main`, so the subsystem and the console
      // CRT entry are named separately.
      if (subsystem == PeSubsystem::Windows) {
        command += " -Wl,--subsystem,windows -Wl,-e,mainCRTStartup";
      }
    }
    // `std.thread` (PHASE 15.2a) reaches pthread_create/join through the hosted
    // prelude. glibc before 2.34 keeps them in libpthread, so name the flag on
    // every POSIX hosted link; macOS accepts it through libSystem.
    command += " -pthread -lm";
    for (const std::string& dir : libraryPaths) command += " -L" + shellQuote(dir);
    for (const std::string& dir : runPaths) {
      command += " -Wl,-rpath," + shellQuote(dir);
    }
    // Static archives can reference each other in either direction; the group
    // makes the linker revisit them until every symbol is resolved. GNU ld
    // (Linux, mingw) supports it; ld64 does not.
    const bool staticGroup = staticUi && target.os != Os::MacOs;
    if (staticGroup) command += " -Wl,--start-group";
    for (const std::string& lib : linkLibs) {
      command += " " + (isPath(lib) ? shellQuote(lib) : "-l" + lib);
    }
    if (staticGroup) command += " -Wl,--end-group";
    for (const std::string& flag : extraFlags) command += " " + shellQuote(flag);
  }
  const int status = runHostedLinkCommand(command);
  if (status != 0) {
    std::string message = tool + ": linking the hosted binary failed (command: " + command + ")\n";
    platformPosix().writeErr(message.data(), message.size());
    return 65;
  }
  return 0;
}

// Closes a relocatable object into a shared library (PHASE 10.5).
//
// The object the backend writes is already position independent -- every
// reference is RIP-relative and every libc call goes through a `PLT32`
// relocation -- so the host C compiler can link it with `-shared`. The own
// linker has no `ET_DYN` writer yet, which is why `--emit-shared` requires the
// host linker. A Windows DLL also needs its export table: the COFF object does
// not mark its exports, so they are named on the link command line.
int linkHostedSharedObject(const std::string& objectPath, const std::string& output,
                           const Target& target, const std::string& tool,
                           const std::vector<std::string>& linkLibs,
                           const std::vector<std::string>& libraryPaths,
                           const std::vector<std::string>& linkObjects,
                           const std::vector<std::string>& runPaths,
                           const std::vector<std::string>& exports) {
  const std::string compiler = hostedLinkerCommand();
  auto isPath = [](const std::string& lib) {
    return lib.find('/') != std::string::npos || lib.find('\\') != std::string::npos;
  };
  std::string command;
  if (target.os == Os::Windows && isMicrosoftCompiler(compiler)) {
    command = shellQuote(compiler) + " /nologo /MT /LD " + shellQuote(objectPath);
    for (const std::string& object : linkObjects) {
      command += " " + shellQuote(object);
    }
    // No `/NOENTRY`: the object has no `DllMain`, but the CRT does, and its
    // `_DllMainCRTStartup` is what initializes the runtime the emitted code
    // uses. A resource-only DLL can skip the entry; this one cannot --
    // `oskel_init_arena` calls `_setmode(1/2, _O_BINARY)` and the arena calls
    // `malloc`, and both read tables only `_CRT_INIT` fills, so `/NOENTRY`
    // crashed the caller with an access violation before the module body ran.
    // The CRT libs are still named explicitly because the object carries no
    // `.drectve` asking for them, and `/IMPLIB:` keeps the import library
    // beside the DLL instead of wherever the linker's directory happens to be.
    std::string importLib = output;
    const std::size_t dot = importLib.find_last_of('.');
    const std::size_t slash = importLib.find_last_of("/\\");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
      importLib = importLib.substr(0, dot) + ".lib";
    } else {
      importLib += ".lib";
    }
    command += " /Fe:" + shellQuote(output) + " /link /DLL /IMPLIB:" + shellQuote(importLib);
    for (const std::string& name : exports) {
      command += " /EXPORT:" + shellQuote(name);
    }
    command += " libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib ws2_32.lib";
    for (const std::string& dir : libraryPaths) {
      command += " /LIBPATH:" + shellQuote(dir);
    }
    for (const std::string& lib : linkLibs) {
      const std::string name =
          isPath(lib) || (lib.size() > 4 && lib.substr(lib.size() - 4) == ".lib") ? lib
                                                                                  : lib + ".lib";
      command += " " + shellQuote(name);
    }
  } else {
    command = shellQuote(compiler) + " " + shellQuote(objectPath);
    for (const std::string& object : linkObjects) {
      command += " " + shellQuote(object);
    }
    command += " -o " + shellQuote(output);
    if (target.os == Os::MacOs) {
      command += std::string(" -dynamiclib -arch ") + machOArchFlag(target);
    } else {
      command += " -shared";
      if (target.os == Os::Linux) {
        // The soname is what a consumer records in `DT_NEEDED`; the file name
        // is the stable spelling, not the path the build used.
        const std::size_t slash = output.find_last_of("/\\");
        const std::string base = slash == std::string::npos ? output : output.substr(slash + 1);
        command += " -Wl,-soname," + shellQuote(base);
      }
    }
    if (target.os == Os::Windows) {
      // MinGW exports nothing from a DLL unless asked, and `ld` writes no
      // import library beside the DLL either: the object carries no
      // `__declspec(dllexport)` and a consumer links through `lib<stem>.dll.a`.
      const std::size_t slash = output.find_last_of("/\\");
      const std::string base = slash == std::string::npos ? output : output.substr(slash + 1);
      std::string implib = base;
      const std::size_t dot = implib.find_last_of('.');
      if (dot != std::string::npos) implib = implib.substr(0, dot);
      command += " -Wl,--export-all-symbols -Wl,--out-implib," +
                 shellQuote("lib" + implib + ".dll.a") + " -lws2_32";
    }
    command += " -pthread -lm";
    for (const std::string& dir : libraryPaths) command += " -L" + shellQuote(dir);
    for (const std::string& dir : runPaths) {
      command += " -Wl,-rpath," + shellQuote(dir);
    }
    for (const std::string& lib : linkLibs) {
      command += " " + (isPath(lib) ? shellQuote(lib) : "-l" + lib);
    }
  }
  const int status = runHostedLinkCommand(command);
  if (status != 0) {
    std::string message = tool + ": linking the shared library failed (command: " + command + ")\n";
    platformPosix().writeErr(message.data(), message.size());
    return 65;
  }
  return 0;
}

std::string platformNameForTarget(const Target& target);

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
                    LinkMode mode, Linker linker, bool emitObject, bool emitShared,
                    bool autoHostedForUi, bool staticUi, bool sourcePositions, bool sourceTable,
                    bool sourceSnippet, const HostRequirements& host,
                    const std::vector<std::string>& linkLibs,
                    const std::vector<std::string>& libraryPaths,
                    const std::vector<std::string>& linkObjects, const std::string& tool,
                    const std::string& sourceName,
                    std::optional<PeSubsystem> subsystemOverride = std::nullopt) {
  std::vector<std::uint8_t> image;
  const bool usesUi = host.anyUi() && !isWasmTarget(target);
  // A Windows image of a window program is a GUI binary, so the loader creates
  // no console behind the frame. `--subsystem` overrides the default.
  const PeSubsystem subsystem = subsystemOverride.value_or(subsystemForProgram(host.window));
  std::vector<std::string> effectiveLinkLibs = linkLibs;
  std::vector<std::string> effectiveLibraryPaths = libraryPaths;
  std::vector<std::string> runPaths;
  std::vector<std::string> staticFlags;
  try {
    // `std.internal.net` is `extern "C"` over the host C library, so a
    // destination that cannot host it says so once, by name, instead of
    // failing on whichever libc symbol the lowerer reaches first ("symbol
    // 'close' cannot be resolved"), which reads like a typo. The mode is not
    // switched automatically: a socket program is a host program, and the
    // caller says so with `--mode hosted`.
    if (host.clib) {
      const std::string reason = clibSupportError(target, mode);
      if (!reason.empty()) throw LoweringError(reason);
    }
    if (host.process) {
      const std::string reason = processSupportError(target, mode);
      if (!reason.empty()) throw LoweringError(reason);
    }
    if (host.tls) {
      const std::string reason = tlsSupportError(target, mode);
      if (!reason.empty()) throw LoweringError(reason);
      if (linker == Linker::Own) {
        throw LoweringError("std.internal.tls requires the host C linker; remove '--linker own'");
      }
      const std::string bridge = oskel::tls::linkLibraryPath();
      if (bridge.empty()) {
        throw LoweringError(
            "std.internal.tls is installed without its TLS runtime; reinstall Oskel "
            "with TLS support or set OSKEL_TLS_LIBDIR to the directory that contains "
            "oskel_tls");
      }
      appendUnique(effectiveLinkLibs, bridge);
      const std::string directory = oskel::tls::libraryDirectory();
      if (!directory.empty()) {
        appendUnique(effectiveLibraryPaths, directory);
        appendUnique(runPaths, directory);
      }
    }
    if (host.sockets) {
      const std::string reason = socketSupportError(target, mode);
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
      const std::string sdl = host.sdl ? (staticUi ? oskel::ui::staticLibraryPath("SDL3")
                                                   : oskel::ui::linkLibraryPath("SDL3"))
                                       : std::string();
      const std::string shim = host.skia ? (staticUi ? oskel::ui::staticLibraryPath("skia_shim")
                                                     : oskel::ui::linkLibraryPath("skia_shim"))
                                         : std::string();
      if ((host.sdl && sdl.empty()) || (host.skia && shim.empty())) {
        const std::string required =
            host.sdl && host.skia ? "SDL3 and skia_shim" : (host.sdl ? "SDL3" : "skia_shim");
        if (staticUi) {
          throw LoweringError(
              "--static-ui needs the static UI bundle, which this installation "
              "does not ship; install the Oskel static UI package or set "
              "OSKEL_UI_STATIC_LIBDIR to the directory that contains " +
              required);
        }
        throw LoweringError(
            "std.ui is installed without its native runtime; reinstall Oskel "
            "with UI support or set OSKEL_UI_LIBDIR to the directory that "
            "contains " +
            required);
      }
      if (!sdl.empty()) appendUnique(effectiveLinkLibs, sdl);
      if (!shim.empty()) appendUnique(effectiveLinkLibs, shim);
      if (staticUi) {
        staticFlags = oskel::ui::staticLinkFlags();
        if (staticFlags.empty()) {
          throw LoweringError(
              "--static-ui needs ui_static_flags.txt in the static UI bundle; "
              "reinstall the Oskel static UI package");
        }
      } else {
        const std::string directory = oskel::ui::libraryDirectory();
        if (!directory.empty()) {
          appendUnique(effectiveLibraryPaths, directory);
          appendUnique(runPaths, directory);
        }
      }
    }
    // The page engine runs after the UI block, because `std.ui.window` imports
    // it and the automatic hosted mode is decided there. Its bridge is always
    // the shared one: `--static-ui` folds SDL3 and Skia into one file, and the
    // page engine is a separate library either way.
    if (host.webview) {
      const std::string reason = webviewSupportError(target, mode);
      if (!reason.empty()) throw LoweringError(reason);
      if (linker == Linker::Own) {
        throw LoweringError(
            "std.internal.webview requires the host C linker; remove '--linker own'");
      }
      const std::string bridge = oskel::ui::linkLibraryPath("oskel_webview");
      if (bridge.empty()) {
        throw LoweringError(
            "std.ui is installed without its page engine; reinstall Oskel with UI "
            "support or set OSKEL_UI_LIBDIR to the directory that contains "
            "oskel_webview");
      }
      appendUnique(effectiveLinkLibs, bridge);
      // The rpath names the directory the linker was handed the bridge from.
      // `libraryDirectory()` probes for SDL3 and the Skia shim, and a build tree
      // without that bundle still ships the page engine: asking it there named a
      // prefix that does not exist, so the image linked fine and then failed to
      // load (`liboskel_webview.so: cannot open shared object file`).
      const std::string bridgeDirectory = directoryOfPath(bridge);
      if (!bridgeDirectory.empty()) {
        appendUnique(effectiveLibraryPaths, bridgeDirectory);
        appendUnique(runPaths, bridgeDirectory);
      }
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
    // The lowering: x86-64 goes through `lowerToX64` and arm64 through its own
    // emitter (PHASE 10.3f). Both answer an object the linkers close; the
    // freestanding containers below stay on the x86-64 path, because the arm64
    // target has no freestanding image -- `requireSupportedLinkMode` enforces
    // that before this point.
    LoweredChunk chunk;
    std::vector<std::uint8_t> object;
    std::vector<ExportedSymbol> exports;
    // The chunk's own `sourcePath` wins over the name the command line gave:
    // an `.oskc` image names the `.oskl` it was compiled from, so a build from
    // the image and a build from the source carry the same position prefix.
    const std::string& origin = bytecode.sourcePath.empty() ? sourceName : bytecode.sourcePath;
    if (isArm64Target(target)) {
      arm64::Arm64Image lowered = arm64::lowerArm64Program(
          bytecode, DebugSource{sourcePositions ? origin : std::string(), {}, false},
          platformNameForTarget(target));
      exports = std::move(lowered.exports);
      object = buildRelocatableObject(target, lowered.text, {}, lowered.externals, exports, {}, {},
                                      lowered.functions);
    } else {
      // A runtime error names the source the program was compiled from
      // (PHASE 7g.3); `origin` above is the path it prints.
      // The snippet quotes the failing line, so the source text travels with
      // the path. An `.oskc` image names its original `.oskl`; if that file is
      // not readable the position and trace still work and only the snippet is
      // lost.
      std::string sourceText;
      if (sourcePositions && sourceSnippet && !bytecode.sourcePath.empty()) {
        readSourceFile(origin, sourceText);
      }
      chunk = lowerToX64(target, bytecode, CodeGen{}, mode,
                         DebugSource{sourcePositions ? origin : std::string(),
                                     std::move(sourceText), sourcePositions && sourceTable},
                         host.sockets);
      exports = chunk.exports;
      if (mode == LinkMode::Hosted) {
        // The hosted image is an object a linker closes against libc
        // (PHASE 7f.4). The object emitter turns the code buffer's external
        // references into relocations; from here either the host C compiler or
        // the project's own linker resolves them and writes the executable.
        object = buildRelocatableObject(target, chunk.code, {}, chunk.externals, chunk.exports,
                                        chunk.functions, chunk.data);
      }
    }
    if (mode == LinkMode::Hosted) {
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
      if (emitShared) {
        // `--emit-shared` closes the same object into a shared library through
        // the host C compiler (PHASE 10.5). The own linker has no `ET_DYN`
        // output yet, so the option is rejected with it before this point.
        const std::string objectPath =
            output + (target.os == Os::Windows ? ".oskel.tmp.obj" : ".oskel.tmp.o");
        if (!writeBinaryFile(objectPath, object)) {
          std::string message = tool + ": cannot write temporary object '" + objectPath + "'\n";
          platformPosix().writeErr(message.data(), message.size());
          return 74;
        }
        std::vector<std::string> exported;
        exported.reserve(exports.size());
        for (const ExportedSymbol& symbol : exports) exported.push_back(symbol.name);
        const int linkStatus =
            linkHostedSharedObject(objectPath, output, target, tool, effectiveLinkLibs,
                                   effectiveLibraryPaths, linkObjects, runPaths, exported);
        std::remove(objectPath.c_str());
        return linkStatus;
      }
      if (linker == Linker::Own) {
        // The project's own linker closes the object itself (PHASE 10.1). It
        // produces the image in memory, so the common write below still runs.
        // Extra `--link-object` files may be objects or `ar` archives.
        std::vector<LinkInput> inputs;
        inputs.push_back({"<main>", object});
        for (const std::string& path : linkObjects) {
          std::string bytes;
          if (!readSourceFile(path, bytes)) {
            std::string message = tool + ": cannot read link object '" + path + "'\n";
            platformPosix().writeErr(message.data(), message.size());
            return 65;
          }
          inputs.push_back({path, std::vector<std::uint8_t>(bytes.begin(), bytes.end())});
        }
        LinkOptions options;
        options.target = target;
        options.libraries = effectiveLinkLibs;
        options.libraryPaths = effectiveLibraryPaths;
        options.subsystem = subsystem;
        image = linkHostedExecutable(inputs, options);
      } else {
        // The historical path: the host C compiler resolves libc and writes the
        // executable. The object is a temporary beside the output and is
        // removed whether the link succeeds or fails.
        const std::string objectPath =
            output + (target.os == Os::Windows ? ".oskel.tmp.obj" : ".oskel.tmp.o");
        if (!writeBinaryFile(objectPath, object)) {
          std::string message = tool + ": cannot write temporary object '" + objectPath + "'\n";
          platformPosix().writeErr(message.data(), message.size());
          return 74;
        }
        const int linkStatus = linkHostedObject(objectPath, output, target, tool, effectiveLinkLibs,
                                                effectiveLibraryPaths, linkObjects, runPaths,
                                                subsystem, staticUi && usesUi, staticFlags);
        std::remove(objectPath.c_str());
        // The page engine stays a shared library even under `--static-ui`, so a
        // program that embeds a page needs it copied whether or not the widget
        // layer is folded in.
        const bool toolkitBeside = usesUi && !staticUi;
        if (linkStatus == 0 && target.os == Os::Windows && (toolkitBeside || host.webview)) {
          copyUiRuntimeBeside(output, toolkitBeside, toolkitBeside || host.webview);
        }
        if (linkStatus == 0 && host.tls && target.os == Os::Windows) {
          copyTlsRuntimeBeside(output);
        }
        return linkStatus;
      }
    } else if (isArm64Target(target)) {
      // Unreachable while `isSupportedLinkMode` says hosted-only, and a hard
      // error rather than an empty image if that ever changes.
      throw LoweringError("native: the arm64 target has no freestanding image");
    } else if (target.os == Os::Windows) {
      image = buildStaticPe(target, chunk.code, chunk.processEntry, chunk.functions);
    } else if (target.os == Os::Freestanding) {
      image = buildBareMetalElf(target, chunk.code, chunk.processEntry);
    } else {
      image = buildStaticElf(target, chunk.code, {}, chunk.processEntry);
    }
  } catch (const LoweringError& error) {
    std::string message = error.what();
    message += '\n';
    platformPosix().writeErr(message.data(), message.size());
    return 65;
  } catch (const std::exception& error) {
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

// Writes the C header for a library build (PHASE 10.5). The prototypes come
// from the chunk's own `export fn` list, so the header cannot drift from the
// object: both are produced from the same `Bytecode`.
int writeExportHeader(const Bytecode& bytecode, const std::string& path, const std::string& tool) {
  std::ofstream out(path, std::ios::binary);
  if (out) out << renderExportHeader(bytecode, path);
  if (!out) {
    std::cerr << tool << ": cannot write '" << path << "'\n";
    return 74;
  }
  return 0;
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
                bool emitObject, bool emitShared, bool autoHostedForUi, bool staticUi,
                bool sourcePositions, bool sourceTable, bool sourceSnippet,
                const std::vector<std::string>& linkLibs,
                const std::vector<std::string>& libraryPaths,
                const std::vector<std::string>& linkObjects, const std::string& headerPath,
                const std::string& tool, std::optional<PeSubsystem> subsystem,
                std::vector<std::string>* deps) {
  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError& error) {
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
  } catch (const CompileError& error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }
  for (const Warning& warning : warnings) {
    printCompileWarning(name, source, warning, platformPosix());
  }

  Bytecode bytecode;
  Compiler compiler;
  // The backend emits its own `extern "C"` thunks, so the shapes it can honour
  // do not depend on how this engine was built. Validating against the build's
  // capabilities would reject a class-MEMORY struct that the backend marshals
  // correctly, on any engine without a host FFI library.
  compiler.setAbiCapabilities(ffi::kAotAbiCapabilities);
  compiler.setEnumScanner(scanners.enums);
  compiler.setStructScanner(scanners.structs);
  compiler.setInterfaceScanner(scanners.interfaces);
  compiler.setAnnotationScanner(scanners.annotations);
  // A library has no entry point: `--emit-object`/`--emit-shared` must not run
  // a top-level `fn main` from `oskel_module_init` (docs/language.md §1).
  compiler.setEntryPoint(!emitObject && !emitShared);
  try {
    compiler.setImportLoader(makeImportLoader(resolver, deps));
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

  const int status =
      emitNativeImage(bytecode, output, target, mode, linker, emitObject, emitShared,
                      autoHostedForUi, staticUi, sourcePositions, sourceTable, sourceSnippet,
                      hostRequirements(compiler.loadedModulePaths(), bytecode), linkLibs,
                      libraryPaths, linkObjects, tool, name, subsystem);
  if (status == 0 && !headerPath.empty()) return writeExportHeader(bytecode, headerPath, tool);
  return status;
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
bool loadBytecodeImage(const std::string& path, const ffi::AbiCapabilities& destination,
                       Bytecode& chunk, std::uint32_t& needs, const std::string& tool) {
  std::string bytes;
  if (!readSourceFile(path, bytes)) {
    std::cerr << tool << ": cannot read file '" << path << "'\n";
    return false;
  }
  const std::vector<std::uint8_t> image(bytes.begin(), bytes.end());

  std::uint32_t recordedAbi = 0;
  try {
    recordedAbi = readBytecodeImageAbi(image);
  } catch (const BytecodeIoError& error) {
    std::cerr << tool << ": " << path << ": " << error.what() << '\n';
    return false;
  }

  const ffi::AbiCapabilities required = decodeAbiCapabilities(recordedAbi);
  if (!abiSatisfies(destination, required)) {
    std::string missing;
    const auto add = [&missing](const char* name) {
      if (!missing.empty()) missing += ", ";
      missing += name;
    };
    if (required.structByValue && !destination.structByValue) add("structs by value");
    if (required.memoryStructs && !destination.memoryStructs) add("class-MEMORY structs");
    if (required.variadic && !destination.variadic) add("C variadics");
    if (required.callbacks && !destination.callbacks) add("callbacks");
    std::cerr << tool << ": " << path
              << ": the bytecode needs FFI support this target lacks: " << missing << '\n';
    return false;
  }

  try {
    chunk = readBytecodeImage(image);
    needs = readBytecodeImageNeeds(image);
  } catch (const BytecodeIoError& error) {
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
                            bool emitShared, bool staticUi, bool sourcePositions, bool sourceTable,
                            bool sourceSnippet, const std::vector<std::string>& linkLibs,
                            const std::vector<std::string>& libraryPaths,
                            const std::vector<std::string>& linkObjects,
                            const std::string& headerPath, const std::string& tool,
                            std::optional<PeSubsystem> subsystem) {
  Bytecode chunk;
  std::uint32_t needs = 0;
  if (!loadBytecodeImage(path, targetAbiCapabilities(target), chunk, needs, tool)) return 66;
  const int status = emitNativeImage(chunk, output, target, mode, linker, emitObject, emitShared,
                                     /*autoHostedForUi=*/true, staticUi, sourcePositions,
                                     sourceTable, sourceSnippet, HostRequirements::fromBits(needs),
                                     linkLibs, libraryPaths, linkObjects, tool, path, subsystem);
  if (status == 0 && !headerPath.empty()) return writeExportHeader(chunk, headerPath, tool);
  return status;
}

// Where a package's support files may live: the source directory first, then
// the project root when the source sits under `src/<name>/`. A missing
// README/resources directory is not an error; the package simply has no such
// entry.
std::vector<std::filesystem::path> packageRoots(const std::filesystem::path& directory) {
  namespace fs = std::filesystem;
  std::vector<fs::path> roots{directory};
  if (directory.filename() == "src") {
    roots.push_back(directory.parent_path());
  } else if (directory.parent_path().filename() == "src") {
    roots.push_back(directory.parent_path().parent_path());
  }
  return roots;
}

std::string readPackageFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  return std::string((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
}

std::vector<oskel::package::Entry> packageEntries(const std::vector<std::uint8_t>& image,
                                                  const std::string& sourceName) {
  namespace fs = std::filesystem;
  std::vector<oskel::package::Entry> entries;
  const std::string stem = fs::path(sourceName).stem().string();
  std::string manifest = "Manifest-Version: 1.0\n";
  manifest += "Main-Class: " + stem + "\n";
  manifest += "Entry: bin/main.oskc\n";
  manifest += "Created-By: Oskel " + std::string(kVersion) + "\n";
  entries.push_back({"META-INF/MANIFEST.MF", manifest});
  entries.push_back({"bin/main.oskc", std::string(image.begin(), image.end())});

  fs::path directory = fs::path(sourceName).parent_path();
  if (directory.empty()) directory = ".";
  const std::vector<fs::path> roots = packageRoots(directory);
  std::error_code error;
  for (const fs::path& root : roots) {
    const fs::path readme = root / "README.md";
    if (!fs::is_regular_file(readme, error)) continue;
    entries.push_back({"README.md", readPackageFile(readme)});
    break;
  }
  for (const fs::path& root : roots) {
    const fs::path resources = root / "resources";
    error.clear();
    if (!fs::is_directory(resources, error)) continue;
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(resources, error), end; !error && it != end;
         it.increment(error)) {
      if (it->is_regular_file(error)) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    for (const fs::path& file : files) {
      std::string bytes = readPackageFile(file);
      std::error_code relativeError;
      const std::string relative = fs::relative(file, resources, relativeError).generic_string();
      if (!relativeError) entries.push_back({"resources/" + relative, std::move(bytes)});
    }
    break;
  }
  return entries;
}

// Answers the first `asm fn` body in the chunk the assembler refuses, or "".
//
// The rule is `native_asm::validateAsmBody`; this only walks the proto tree.
// The walk has to happen here because `oskelc -c` compiles a body and never
// assembles one, so without it the writer produces an image that exits 0 today
// and fails `oskel build <image>` later -- a distributable artifact that cannot
// be built. `oskel build` itself still refuses at the lowering, which is where
// the position and the message come from either way.
bool asmBodiesAssemble(const Bytecode& proto, std::string& problem) {
  for (const AsmFunction& fn : proto.asmFns) {
    problem = native_asm::validateAsmBody(fn);
    if (!problem.empty()) return false;
  }
  for (const std::shared_ptr<Bytecode>& child : proto.children) {
    if (child && !asmBodiesAssemble(*child, problem)) return false;
  }
  return true;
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
                     const std::string& argv0, const std::string& tool, bool emitDocs,
                     bool package) {
  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError& error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }

  StmtPtr program;
  std::vector<Warning> warnings;
  std::string docsModel;
  ModuleResolver resolver = resolverFor(name, argv0);
  auto scanners = makeModuleScanners(resolver);
  try {
    Parser parser(std::move(tokens), name);
    installModuleProbes(parser, scanners);
    program = parser.parseProgram();
    warnings = parser.warnings();
    if (emitDocs) {
      // The model is the same one `--docs-json` writes, so a rendered image and
      // a rendered source cannot disagree. Built here because the parser (and
      // its interface and module-doc metadata) lives only in this scope.
      docsModel = docsJson(name, *program, parser.declaredInterfaces(), parser.moduleDoc());
    }
  } catch (const CompileError& error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }
  for (const Warning& warning : warnings) {
    printCompileWarning(name, source, warning, platformPosix());
  }

  Bytecode bytecode;
  Compiler compiler;
  compiler.setAbiCapabilities(ffi::kAotAbiCapabilities);
  compiler.setEnumScanner(scanners.enums);
  compiler.setStructScanner(scanners.structs);
  compiler.setInterfaceScanner(scanners.interfaces);
  compiler.setAnnotationScanner(scanners.annotations);
  try {
    compiler.setImportLoader(makeImportLoader(resolver));
    bytecode = compiler.compile(program);
    // The chunk remembers where it came from: a runtime error in a generated
    // binary names this path, and the `.oskc` image carries it so building from
    // the image reproduces the same binary (PHASE 7g.3).
    bytecode.sourcePath = name;
    bytecode.docs = std::move(docsModel);
  } catch (const CompileError& error) {
    printCompileError(name, source, error, platformPosix());
    return 65;
  }
  for (const Warning& warning : compiler.warnings()) {
    printCompileWarning(name, source, warning, platformPosix());
  }

  // A body the assembler refuses must not travel in an image: `-c` never
  // assembles one, and the file would exit 0 here and fail its own build later.
  std::string bodyProblem;
  if (!asmBodiesAssemble(bytecode, bodyProblem)) {
    std::string message = name + ": " + bodyProblem + "\n";
    platformPosix().writeErr(message.data(), message.size());
    return 65;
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

  std::vector<std::uint8_t> artifact = image;
  if (package) {
    try {
      const std::string archive = oskel::package::buildArchive(packageEntries(image, name));
      artifact.assign(archive.begin(), archive.end());
    } catch (const std::runtime_error& error) {
      std::string message = tool + ": " + error.what() + "\n";
      platformPosix().writeErr(message.data(), message.size());
      return 65;
    }
  }
  if (!writeBinaryFile(output, artifact)) {
    std::string message = tool + ": cannot write '" + output + "'\n";
    platformPosix().writeErr(message.data(), message.size());
    return 74;
  }
  return 0;
}

// Parses `<file.oskl> [-o <out>]` and writes a `.oskc` image. The default output
// replaces the source extension with `.oskc`, so `oskelc -c app.oskl` writes
// `app.oskc` beside it.
int runEmitIrCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                     const std::string& tool, const std::string& usage) {
  // `--promote` is this query's own option, so it is taken out before the
  // shared `<file> [-o <out>]` split runs over the rest.
  bool promoted = false;
  bool optimized = false;
  bool slots = false;
  std::vector<std::string> rest;
  for (const std::string& argument : arguments) {
    if (argument == "--promote") {
      promoted = true;
      continue;
    }
    if (argument == "--optimize") {
      optimized = true;
      promoted = true;  // the clean-up runs over the promoted form
      continue;
    }
    if (argument == "--slots") {
      slots = true;
      optimized = true;
      promoted = true;  // the slot form is the end of the pipeline
      continue;
    }
    rest.push_back(argument);
  }
  std::string file;
  std::string output;
  int code = parseJsonQueryArguments(rest, tool, usage, file, output);
  if (code != 0) return code;

  Bytecode bytecode;
  if (const int status = compileQueryFile(file, argv0, tool, bytecode); status != 0) return status;

  std::string listing;
  try {
    oskel::native::ir::Module module = oskel::native::ir::buildModule(bytecode);
    oskel::native::ir::verify(module);
    if (promoted) {
      oskel::native::ir::promote(module);
      oskel::native::ir::verify(module);
    }
    if (optimized) {
      oskel::native::ir::optimize(module);
      oskel::native::ir::verify(module);
    }
    if (slots) {
      oskel::native::ir::demotePhis(module);
      // The form the emitter actually translates: the demotion, then the type
      // proof the specialization reads (docs/aot-ir.md §12.3, §12.4).
      oskel::native::ir::refineTypes(module);
      oskel::native::ir::verify(module);
    }
    listing = oskel::native::ir::dump(module);
  } catch (const oskel::native::ir::IrError& error) {
    std::cerr << tool << ": " << file << ": " << error.message;
    if (!error.function.empty()) std::cerr << " (in " << error.function;
    if (!error.block.empty()) std::cerr << " " << error.block;
    if (!error.function.empty()) std::cerr << ")";
    if (error.bc != 0 || !error.function.empty()) std::cerr << " at bytecode " << error.bc;
    std::cerr << "\n";
    return 65;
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

int runBytecodeCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                       const std::string& tool, const std::string& usage) {
  std::string file;
  std::string output;
  bool emitDocs = false;
  bool bytecode = false;
  bool package = false;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string& arg = arguments[i];
    if (arg == "--emit-docs") {
      emitDocs = true;
      continue;
    }
    if (arg == "-pkg" || arg == "--package") {
      package = true;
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
    if (arg == "-c" || arg == "--bytecode") {
      bytecode = true;
      continue;
    }
    if (arg == "--check") continue;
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
  if (bytecode && package) {
    std::cerr << tool << ": '-c' and '-pkg' are mutually exclusive\n" << usage;
    return 64;
  }
  if (file.empty()) {
    std::cerr << tool << ": no input file\n" << usage;
    return 64;
  }
  if (output.empty()) {
    output = stripExtension(file) + (package ? ".oskpkg" : ".oskc");
  }
  std::string source;
  if (!readSourceFile(file, source)) {
    std::cerr << tool << ": cannot read file '" << file << "'\n";
    return 66;
  }
  return emitBytecodeFile(source, file, output, argv0, tool, emitDocs, package);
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
int runBuildCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                    const std::string& tool, const std::string& usage) {
  std::string buildFile;
  std::string buildOutput;
  Target buildTarget = hostTarget();
  LinkMode buildMode = LinkMode::Freestanding;
  bool buildModeExplicit = false;
  bool buildSourcePositions = true;
  bool buildSourceTable = true;
  bool buildSourceSnippet = false;
  Linker buildLinker = Linker::Host;
  std::optional<PeSubsystem> buildSubsystem;
  bool buildEmitObject = false;
  bool buildEmitShared = false;
  bool buildStaticUi = false;
  std::string buildHeader;
  std::vector<std::string> buildLinkLibs;
  std::vector<std::string> buildLibraryPaths;
  std::vector<std::string> buildLinkObjects;
  std::string buildDepsFile;
  std::vector<std::string> buildDeps;
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string& arg = arguments[i];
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
        std::cerr << tool << ": unknown target '" << name
                  << "' (supported: " << targetName(Target::linuxX64()) << " (linux-x64), "
                  << targetName(Target::winX64()) << " (windows-x64), "
                  << targetName(Target::macX64()) << " (macos-x64), "
                  << targetName(Target::macArm64()) << " (macos-arm64), "
                  << targetName(Target::linuxArm64()) << " (linux-arm64), "
                  << targetName(Target::bareMetalX64()) << " (baremetal-x64), "
                  << targetName(Target::wasm32()) << " (wasm32))\n";
        return 64;
      }
      continue;
    }
    if (arg == "--no-source-positions") {
      buildSourcePositions = false;
      continue;
    }
    if (arg == "--source-snippet") {
      buildSourceSnippet = true;
      continue;
    }
    if (arg == "--no-source-snippet") {
      buildSourceSnippet = false;
      continue;
    }
    if (arg == "--source-table") {
      buildSourceTable = true;
      continue;
    }
    if (arg == "--inline-source-positions") {
      buildSourceTable = false;
      continue;
    }
    if (arg == "--mode") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      const std::string name = arguments[++i];
      if (!parseLinkModeName(name, buildMode)) {
        std::cerr << tool << ": unknown mode '" << name
                  << "' (supported: " << linkModeName(LinkMode::Freestanding) << ", "
                  << linkModeName(LinkMode::Hosted) << ")\n";
        return 64;
      }
      buildModeExplicit = true;
      continue;
    }
    if (arg == "--subsystem") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      const std::string name = arguments[++i];
      PeSubsystem parsed = PeSubsystem::Console;
      if (!parseSubsystemName(name, parsed)) {
        std::cerr << tool << ": unknown subsystem '" << name << "' (supported: console, windows)\n";
        return 64;
      }
      buildSubsystem = parsed;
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
        std::cerr << tool << ": unknown linker '" << name
                  << "' (supported: " << linkerName(Linker::Host) << ", " << linkerName(Linker::Own)
                  << ")\n";
        return 64;
      }
      continue;
    }
    if (arg == "--emit-object") {
      buildEmitObject = true;
      continue;
    }
    if (arg == "--emit-shared") {
      buildEmitShared = true;
      continue;
    }
    if (arg == "--static-ui") {
      buildStaticUi = true;
      continue;
    }
    if (arg == "--emit-header") {
      if (i + 1 >= arguments.size()) {
        std::cerr << tool << ": option '" << arg << "' needs an argument\n";
        return 64;
      }
      buildHeader = arguments[++i];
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
  // Neither arm64 destination has a freestanding image -- macOS's container is
  // Mach-O and the arm64 runtime reaches the system through libc on both -- so
  // their default is the mode they can close. An explicit `--mode freestanding`
  // still reaches the support check and is reported there instead of being
  // silently replaced.
  if (!buildModeExplicit && (buildTarget.os == Os::MacOs || isArm64Target(buildTarget)) &&
      !isWasmTarget(buildTarget)) {
    buildMode = LinkMode::Hosted;
  }
  // `--link-lib` is a hosted-mode concept: the freestanding image has no host
  // linker, so accepting it there would silently ignore a flag the user needs.
  if (!buildLinkLibs.empty() && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '--link-lib' requires '--mode " << linkModeName(LinkMode::Hosted)
              << "'\n";
    return 64;
  }
  if (!buildLibraryPaths.empty() && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '-L' requires '--mode " << linkModeName(LinkMode::Hosted) << "'\n";
    return 64;
  }
  if (!buildLinkObjects.empty() && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '--link-object' requires '--mode " << linkModeName(LinkMode::Hosted)
              << "'\n";
    return 64;
  }
  // `--subsystem` describes a Windows executable image, and the freestanding one
  // is the frozen-image escape hatch that keeps its console subsystem; a hosted
  // link is the only one the flag can describe.
  if (buildSubsystem.has_value()) {
    if (buildTarget.os != Os::Windows) {
      std::cerr << tool << ": '--subsystem' applies to the " << targetName(Target::winX64())
                << " target only\n";
      return 64;
    }
    if (buildMode != LinkMode::Hosted) {
      std::cerr << tool << ": '--subsystem' requires '--mode " << linkModeName(LinkMode::Hosted)
                << "'\n";
      return 64;
    }
    if (buildEmitObject || buildEmitShared) {
      std::cerr << tool << ": '--subsystem' applies to an executable image, not to "
                << (buildEmitObject ? "'--emit-object'" : "'--emit-shared'") << "\n";
      return 64;
    }
  }
  if (!buildLinkObjects.empty() && buildEmitObject) {
    std::cerr << tool
              << ": '--link-object' and '--emit-object' are mutually "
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
    std::cerr << tool << ": '--emit-object' requires '--mode " << linkModeName(LinkMode::Hosted)
              << "'\n";
    return 64;
  }
  if (buildEmitShared && buildEmitObject) {
    std::cerr << tool << ": '--emit-shared' and '--emit-object' are mutually exclusive\n";
    return 64;
  }
  if (buildEmitShared && isWasmTarget(buildTarget)) {
    std::cerr << tool << ": '--emit-shared' is not available for the WebAssembly target\n";
    return 64;
  }
  if (buildEmitShared && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '--emit-shared' requires '--mode " << linkModeName(LinkMode::Hosted)
              << "'\n";
    return 64;
  }
  if (buildStaticUi && buildEmitObject) {
    std::cerr << tool << ": '--static-ui' and '--emit-object' are mutually exclusive\n";
    return 64;
  }
  if (buildStaticUi && buildEmitShared) {
    std::cerr << tool << ": '--static-ui' and '--emit-shared' are mutually exclusive\n";
    return 64;
  }
  if (buildStaticUi && isWasmTarget(buildTarget)) {
    std::cerr << tool << ": '--static-ui' is not available for the WebAssembly target\n";
    return 64;
  }
  if (buildStaticUi && buildModeExplicit && buildMode != LinkMode::Hosted) {
    std::cerr << tool << ": '--static-ui' requires '--mode " << linkModeName(LinkMode::Hosted)
              << "'\n";
    return 64;
  }
  if (buildEmitShared && buildLinker == Linker::Own) {
    std::cerr << tool << ": '--emit-shared' requires the host linker; remove '--linker own'\n";
    return 64;
  }
  // The header declares the `export fn` entry points, which only a library
  // build emits; a header beside an executable would name symbols it lacks.
  if (!buildHeader.empty() && !buildEmitObject && !buildEmitShared) {
    std::cerr << tool << ": '--emit-header' requires '--emit-object' or '--emit-shared'\n";
    return 64;
  }
  if (buildLinker == Linker::Own) {
    if (buildEmitObject) {
      std::cerr << tool << ": '--linker own' and '--emit-object' are mutually exclusive\n";
      return 64;
    }
    if (buildMode != LinkMode::Hosted) {
      std::cerr << tool << ": '--linker own' requires '--mode " << linkModeName(LinkMode::Hosted)
                << "'\n";
      return 64;
    }
    if (!isOwnLinkerTarget(buildTarget)) {
      std::cerr << tool << ": '--linker own' supports " << targetName(Target::linuxX64()) << ", "
                << targetName(Target::winX64()) << ", " << targetName(Target::macX64()) << " and "
                << targetName(Target::macArm64()) << " (PHASE 10.1/10.3)\n";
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
    if (buildEmitShared) {
      // A shared library follows the platform's convention: `lib<stem>.so`,
      // `lib<stem>.dylib` or `<stem>.dll`.
      const std::size_t slash = buildOutput.find_last_of("/\\");
      const std::string dir =
          slash == std::string::npos ? std::string() : buildOutput.substr(0, slash + 1);
      const std::string stem =
          slash == std::string::npos ? buildOutput : buildOutput.substr(slash + 1);
      if (buildTarget.os == Os::Windows) {
        buildOutput = dir + stem + ".dll";
      } else if (buildTarget.os == Os::MacOs) {
        buildOutput = dir + "lib" + stem + ".dylib";
      } else {
        buildOutput = dir + "lib" + stem + ".so";
      }
    } else {
      // The output name follows the target: a Windows image is an `.exe`.
      if (buildTarget.os == Os::Windows) buildOutput += ".exe";
      if (isWasmTarget(buildTarget)) buildOutput += ".wasm";
    }
  }
  // A `.oskc` argument skips the front end entirely: the file is the compiled
  // form of a program, so `oskel build app.oskc` and `oskelc app.oskc` lower it
  // exactly as the source would have been lowered. This is the "compile once,
  // use anywhere" path -- the file written on one machine builds on another.
  if (isBytecodeImagePath(buildFile)) {
    const int code = buildBinaryFromBytecode(
        buildFile, buildOutput, buildTarget, buildMode, buildLinker, buildEmitObject,
        buildEmitShared, buildStaticUi, buildSourcePositions, buildSourceTable, buildSourceSnippet,
        buildLinkLibs, buildLibraryPaths, buildLinkObjects, buildHeader, tool, buildSubsystem);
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
  const int code = buildBinary(buildSource, buildFile, buildOutput, argv0, buildTarget, buildMode,
                               buildLinker, buildEmitObject, buildEmitShared, !buildModeExplicit,
                               buildStaticUi, buildSourcePositions, buildSourceTable,
                               buildSourceSnippet, buildLinkLibs, buildLibraryPaths,
                               buildLinkObjects, buildHeader, tool, buildSubsystem, &buildDeps);
  if (code == 0 && !buildDepsFile.empty() && !writeDepsFile(buildDepsFile, buildDeps)) {
    std::cerr << tool << ": warning: cannot write deps file '" << buildDepsFile << "'\n";
  }
  return code;
}
