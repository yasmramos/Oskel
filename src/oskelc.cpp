// `oskelc`: the host compiler (DEVELOPMENT.md §2).
//
// Sources in, a native image out. It links the lexer, the parser, the bytecode
// compiler and the AOT backend, and never the VM or the JIT, so the shipped
// compiler carries no interpreter. The pipeline itself is `buildBinary` in
// `src/frontend/cli.cpp`, the same function `oskel build` calls, so the two cannot
// diverge in what they emit.

#include <iostream>
#include <string>
#include <vector>

#include "frontend/cli_internal.h"
#include "native/target.h"
#include "version.h"

namespace {

const char* kUsage =
    "usage:\n"
    "  oskelc <file.oskl> [-o <out>]   compile to a native binary (AOT)\n"
    "  oskelc -c <file.oskl> [-o <out>]  compile to a portable .oskc image\n"
    "  oskelc --list-tests <file.oskl> [-o <out>]  list top-level @Test names\n"
    "  oskelc --docs-json <file.oskl> [-o <out>]  write the documentation model\n"
    "  oskelc --annotations-json <file.oskl> [-o <out>]  write the annotations model\n"
    "  oskelc --dump-liveness <file.oskl> [-o <out>]  registers live at each instruction\n"
    "  oskelc --dump-register-plan <file.oskl> [-o <out>]  the allocation those live sets give\n"
    "  oskelc <file.oskc> [-o <out>]   build a native binary from a .oskc image\n"
    "\n"
    "options:\n"
    "  -h, --help                show this help\n"
    "  -v, --version             show the version\n"
    "  -c, --bytecode            write a .oskc bytecode image instead of a binary\n"
    "  -o, --output <file>       output path (default: the script's base name,\n"
    "                            or its base name plus .oskc under -c)\n"
    "  --target <name>           build target (default: the host);\n"
    "                            x86_64-linux-sysv (linux-x64),\n"
    "                            x86_64-windows-win64 (windows-x64),\n"
    "                            x86_64-macos-sysv (macos-x64, hosted only),\n"
    "                            x86_64-freestanding-sysv (baremetal-x64) or\n"
    "                            wasm32-freestanding-wasm (wasm32)\n"
    "  --mode <name>             link mode (default: freestanding);\n"
    "                            freestanding (self-contained) or hosted (links libc)\n"
    "  --no-source-positions     omit FILE:LINE from a runtime error (frozen\n"
    "                            freestanding image)\n"
    "  --source-table            keep FILE:LINE and the trace through a PC side\n"
    "                            table (the default)\n"
    "  --source-snippet          embed the failing source line and caret\n"
    "                            (default: omitted; saves image bytes)\n"
    "  --inline-source-positions store the position before each instruction\n"
    "                            instead of using the side table (larger image)\n"
    "  --link-lib <name>         library for the hosted link (repeatable), e.g. SDL3\n"
    "  -L, --library-path <dir>  where the hosted link finds lib<name>.so (repeatable)\n"
    "  --link-object <file>      extra object or ar archive for the hosted link (repeatable)\n"
    "  --linker <name>           how a hosted build is closed: host (default, $CC)\n"
    "                            or own (the project's linker: Linux, Windows, macOS)\n"
    "  --emit-object             write the hosted relocatable object (input of oskelld)\n"
    "  --emit-shared             close the hosted object into a shared library\n"
    "                            ($CC -shared, -dynamiclib or cl /LD; PHASE 10.5)\n"
    "  --emit-header <file>      write the C header for the `export fn` entry\n"
    "                            points (with --emit-object or --emit-shared)\n"
    "  --deps-file <file>        write the files the build read, one per line\n"
    "\n"
    "`oskel <file.oskl>` is the development engine that runs the same sources\n"
    "on the VM.\n";

} // namespace

int main(int argc, char **argv) {
  std::vector<std::string> arguments(argv + 1, argv + argc);

  for (const std::string &arg : arguments) {
    if (arg == "-v" || arg == "--version") {
      std::cout << "Oskel " << kVersion << '\n';
      return 0;
    }
  }

  // `--dump-liveness` is a front-end-only query: it prints every proto with the
  // registers live at each instruction, the input the AOT register allocation
  // is built on.
  for (size_t i = 0; i < arguments.size(); ++i) {
    if (arguments[i] == "--dump-liveness") {
      return runDumpLivenessCommand(
          std::vector<std::string>(arguments.begin() + static_cast<std::ptrdiff_t>(i + 1),
                                   arguments.end()),
          argv[0], "oskelc", kUsage);
    }
  }

  // `--dump-register-plan` is the same dump with the allocation appended.
  for (size_t i = 0; i < arguments.size(); ++i) {
    if (arguments[i] == "--dump-register-plan") {
      return runDumpLivenessCommand(
          std::vector<std::string>(arguments.begin() + static_cast<std::ptrdiff_t>(i + 1),
                                   arguments.end()),
          argv[0], "oskelc", kUsage, true);
    }
  }

  // `--list-tests` is a front-end-only query: parse the file and print the
  // top-level `@Test` names, with no lowering and no output binary.
  for (size_t i = 0; i < arguments.size(); ++i) {
    if (arguments[i] == "--list-tests") {
      return runListTestsCommand(
          std::vector<std::string>(arguments.begin() + static_cast<std::ptrdiff_t>(i + 1),
                                   arguments.end()),
          argv[0], "oskelc", kUsage);
    }
  }

  // `--docs-json` is a front-end-only query: parse the file and write the doc
  // comments attached to its declarations, with no lowering. The flag is
  // removed from the arguments so `-o` may appear on either side of it.
  for (size_t i = 0; i < arguments.size(); ++i) {
    if (arguments[i] == "--docs-json") {
      std::vector<std::string> docsArguments;
      docsArguments.reserve(arguments.size() - 1);
      for (size_t j = 0; j < arguments.size(); ++j) {
        if (j != i) docsArguments.push_back(arguments[j]);
      }
      return runDocsCommand(docsArguments, argv[0], "oskelc", kUsage);
    }
  }

  // `--annotations-json` is the annotations model: the `@interface`
  // declarations and every use with its arguments resolved. The flag is
  // removed from the arguments so `-o` may appear on either side of it.
  for (size_t i = 0; i < arguments.size(); ++i) {
    if (arguments[i] == "--annotations-json") {
      std::vector<std::string> annotationsArguments;
      annotationsArguments.reserve(arguments.size() - 1);
      for (size_t j = 0; j < arguments.size(); ++j) {
        if (j != i) annotationsArguments.push_back(arguments[j]);
      }
      return runAnnotationsCommand(annotationsArguments, argv[0], "oskelc", kUsage);
    }
  }

  // `-c` selects the bytecode image: the front end runs and the image is
  // written, with no lowering. It is the "compile once" half of the format;
  // `oskelc <file.oskc>` is the "use anywhere" half.
  for (const std::string &arg : arguments) {
    if (arg == "-c" || arg == "--bytecode") {
      return runBytecodeCommand(arguments, argv[0], "oskelc", kUsage);
    }
    // `-pkg` (a package) still has no serializer, so it is refused by name
    // instead of being read as a typo.
    if (arg == "-pkg" || arg == "--package") {
      std::cerr << "oskelc: '" << arg
                << "' is not implemented yet\n";
      return 64;
    }
  }

  return runBuildCommand(arguments, argv[0], "oskelc", kUsage);
}
