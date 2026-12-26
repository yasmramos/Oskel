// `oskel`: the development engine (DEVELOPMENT.md §2).
//
// This binary owns the VM and the JIT. It runs scripts, hosts the REPL and
// offers `-c`; `oskel build` stays as a thin alias over the AOT command in
// `src/frontend/cli.cpp`, which `oskelc` drives directly. Everything the two binaries
// share (module resolution, the standard library, the AOT pipeline) lives
// there, so the split is a second `main`, not a fork.
#include <algorithm>
#include <cctype>
#include <iostream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#include "bytecode_io.h"
#include "compiler.h"
#include "core/util.h"
#include "frontend/ast.h"
#include "frontend/check.h"
#include "frontend/cli_internal.h"
#include "frontend/diagnostic.h"
#include "frontend/format.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "jit/jit.h"
#include "package.h"
#include "runtime/builtins.h"
#include "version.h"
#include "vm.h"

namespace {

const char* kUsage =
    "usage:\n"
    "  oskel                      start the interactive REPL\n"
    "  oskel <file.oskl> [args]   run a script\n"
    "  oskel <file.oskpkg> [args] run the entry chunk of a package\n"
    "  oskel -e \"<code>\" [args]   run inline code\n"
    "  oskel -c <file.oskl>       parse a script without running it\n"
    "  oskel --list-tests <file.oskl>  list the top-level @Test names\n"
    "  oskel --docs-json <file.oskl|.oskc> [-o <out>]  write the documentation model\n"
    "  oskel --annotations-json <file.oskl> [-o <out>]  write the annotations model\n"
    "  oskel --dump-tokens <file.oskl>... [-o <out>]  the lexer's token stream, one line\n"
    "                            per token (docs/selfhost.md)\n"
    "  oskel --dump-ast <file.oskl>... [-o <out>]  the parsed program, one line per\n"
    "                            node (docs/selfhost.md)\n"
    "  oskel fmt <file.oskl>...    rewrite a file into the canonical layout\n"
    "                            (`--check` reports instead of writing)\n"
    "  oskel build <file.oskl>...  compile to a native binary; the arguments go\n"
    "                            to `oskelc` (`oskelc --help` lists them)\n"
    "\n"
    "options:\n"
    "  -h, --help                show this help\n"
    "  -v, --version             show the version\n"
    "  -e, --eval <code>         evaluate code from the command line\n"
    "  -c, --check               only check the script for errors\n"
    "  --json                    with --check: report as one JSON object\n"
    "  --no-jit                  disable the JIT (development engine only)\n"
    "\n"
    "`oskel` is the development engine: it runs the VM and nothing else. `build`\n"
    "starts `oskelc`, the compiler, in a child process; set `$OSKELC` to name one\n"
    "other than the binary installed beside this one.\n"
    "\n"
    "`oskelc <file.oskl> -o <out>` is the compiler without the interpreter.\n"
    "`oskelld <object.o>... [-o <out>]` links objects and ar archives;\n"
    "`oskelld -r <object.o>...` combines them into a new relocatable object;\n"
    "`oskelld --emit-archive <object.o>...` packs them into a library.\n";

// Runs a compiled chunk on the VM. Shared by the source path and by
// `oskel app.oskc`, so a chunk behaves the same however it was produced.
//
// A runtime error is reported with the chunk's own name and source text. A
// `.oskc` file carries no source, so `source` is empty there and the printer
// falls back to the message alone -- the positions in the chunk still point at
// the original program, which is why they travel in the file.
int runChunk(const Bytecode &bytecode, const std::string &name,
             const std::string &source,
             const std::vector<std::string> &scriptArgs, bool useJit);

// Compiles `source` (resolving any imports) and, unless `checkOnly`, runs it.
// Returns 0 on success, 65 for compile errors, 70 for runtime errors.
int runSource(const std::string& source, const std::string& name,
              const std::vector<std::string>& scriptArgs, bool checkOnly, const std::string& argv0,
              bool useJit, bool jsonOutput = false) {
  CompileCheck checked = checkProgram(source, name, argv0);
  if (jsonOutput) {
    std::cout << checkResultJson(name, checked.warnings, checked.ok, checked.error) << '\n';
    return checked.ok ? 0 : 65;
  }
  // Parse warnings come before a compile error, as the CLI has always printed
  // them: the parser produced them before the compiler rejected the program.
  for (const Warning& warning : checked.warnings) {
    printCompileWarning(name, source, warning, platformPosix());
  }
  if (!checked.ok) {
    printCompileError(name, source, checked.error, platformPosix());
    return 65;
  }

  if (checkOnly) return 0;

  return runChunk(checked.bytecode, name, source, scriptArgs, useJit);
}

// Runs a compiled chunk on the VM. Shared by the source path and by
// `oskel app.oskc`, so a chunk behaves the same however it was produced.
//
// A runtime error is reported with the chunk's own name and source text. A
// `.oskc` file carries no source, so `source` is empty there and the printer
// falls back to the message alone -- the positions in the chunk still point at
// the original program, which is why they travel in the file.
int runChunk(const Bytecode &bytecode, const std::string &name,
             const std::string &source,
             const std::vector<std::string> &scriptArgs, bool useJit) {
  // A C callback may be stored and invoked after the chunk returns (an
  // `atexit` handler), so the engine outlives this function for the whole
  // process, exactly like the AOT image's runtime (BACKLOG §6 item 57). The
  // static pointer keeps it reachable, so a leak checker does not report it.
  static VM *const processVm = new VM();
  VM &vm = *processVm;
  vm.sourceName = name;
  vm.scriptArgs = scriptArgs;
  vm.setJitEnabled(useJit);
  if (useJit && !jitHostSupported()) {
    std::cerr << "oskel: the JIT is unavailable on this host (" << jitUnsupportedReason()
              << "); running interpreted\n";
  }
  registerBuiltins(vm);
  try {
    vm.run(bytecode);
  } catch (const RuntimeError &error) {
    printRuntimeError(name, source, error, platformPosix());
    return 70;
  }
  return 0;
}

// Runs a `.oskc` image (`oskel app.oskc`).
//
// The chunk is validated and checked against the VM's FFI surface before it
// runs, so a file written by a newer engine or a corrupt one is a clean error.
// Returns 0 on success, 65 for an unreadable or incompatible file and 70 for a
// runtime error.
int runBytecodeImage(const std::vector<std::uint8_t>& image, const std::string& name,
                     const std::vector<std::string>& scriptArgs, bool useJit) {
  Bytecode bytecode;
  try {
    const ffi::AbiCapabilities required =
        decodeAbiCapabilities(readBytecodeImageAbi(image));
    if (!abiSatisfies(ffi::kAotAbiCapabilities, required)) {
      std::cerr << "oskel: " << name << ": the bytecode needs FFI support this engine cannot run\n";
      return 65;
    }
    bytecode = readBytecodeImage(image);
  } catch (const BytecodeIoError &error) {
    std::cerr << "oskel: " << name << ": " << error.what() << '\n';
    return 65;
  }
  return runChunk(bytecode, name, std::string(), scriptArgs, useJit);
}

int runBytecodeFile(const std::string& path, const std::vector<std::string>& scriptArgs,
                    const std::string& argv0, bool useJit) {
  (void)argv0;
  std::string bytes;
  if (!readSourceFile(path, bytes)) {
    std::cerr << "oskel: cannot read file '" << path << "'\n";
    return 66;
  }
  return runBytecodeImage(std::vector<std::uint8_t>(bytes.begin(), bytes.end()), path, scriptArgs,
                          useJit);
}

// Runs a `.oskpkg`: the archive names its entry chunk in `bin/main.oskc`, and
// the chunk runs exactly as a bare `.oskc` does.
int runPackageFile(const std::string& path, const std::vector<std::string>& scriptArgs,
                   bool useJit) {
  std::string bytes;
  if (!readSourceFile(path, bytes)) {
    std::cerr << "oskel: cannot read file '" << path << "'\n";
    return 66;
  }
  std::vector<oskel::package::Entry> entries;
  try {
    entries = oskel::package::readArchive(bytes);
  } catch (const std::runtime_error& error) {
    std::cerr << "oskel: " << path << ": " << error.what() << '\n';
    return 65;
  }
  for (const auto& entry : entries) {
    if (entry.name == "bin/main.oskc") {
      return runBytecodeImage(std::vector<std::uint8_t>(entry.data.begin(), entry.data.end()), path,
                              scriptArgs, useJit);
    }
  }
  std::cerr << "oskel: " << path << ": the package has no 'bin/main.oskc' entry\n";
  return 65;
}

void printReplHelp() {
  std::cout << "commands:\n"
               "  :help            show this help\n"
               "  :quit            exit the REPL\n"
               "  :clear           forget all user definitions\n"
               "  :load <file>     run a script in this session\n"
               "  :vars            list global variables\n";
}

// The compile-time state a REPL entry inherits from the entries before it: the
// interfaces the session has discovered plus the compiler's struct, class and
// enum tables. It owns neither -- it is a view over the session's `Compiler`
// and interface map -- but every parse goes through `makeParser`, which seats
// all seven metadata tables in one place. A new scanner is wired here once, so
// an entry cannot seed six of seven and quietly behave differently from a
// script.
struct CompilerSession {
  Compiler& compiler;
  std::unordered_map<std::string, Parser::InterfaceInfo>& interfaces;

  Parser makeParser(std::vector<Token> tokens, const std::string& name,
                    const ModuleScanners& scanners) const {
    Parser parser(std::move(tokens), name);
    installModuleProbes(parser, scanners);
    parser.seedInterfaces(interfaces);
    parser.seedStructNames(compiler.structNames());
    parser.seedGenericStructArities(compiler.genericStructArities());
    parser.seedClassNames(compiler.classNames());
    parser.seedClassInfos(compiler.classInfos());
    parser.seedEnumNames(compiler.enumNames());
    parser.seedEnumValues(compiler.enumValues(), compiler.enumMemberOwners());
    return parser;
  }

  // Keeps the interfaces a just-parsed entry made visible for later entries.
  void absorb(const Parser& parsed) {
    for (const auto& entry : parsed.visibleInterfaces()) interfaces[entry.first] = entry.second;
  }
};

// Returns true when the REPL should exit.
bool handleCommand(VM& vm, CompilerSession& session, const std::string& command,
                   const std::string& argv0, const Parser::EnumScanner& replScanner,
                   const Parser::InterfaceScanner& replInterfaceScanner,
                   const Parser::AnnotationScanner& replAnnotationScanner,
                   const Parser::StructScanner& replStructScanner) {
  Compiler& compiler = session.compiler;
  if (command == ":quit" || command == ":q" || command == ":exit")
    return true;

  if (command == ":help" || command == ":?") {
    printReplHelp();
    return false;
  }

  if (command == ":clear") {
    vm.clearGlobals();
    registerBuiltins(vm);
    // The session state (types, structs, imports) belongs to the definitions
    // just forgotten, so it is dropped with them; otherwise a later entry
    // would still see a type or a module the user no longer has.
    compiler.clearSession();
    session.interfaces.clear();
    std::cout << "all definitions cleared\n";
    return false;
  }

  if (command == ":vars") {
    std::vector<std::pair<std::string, std::string>> entries;
    for (const auto &entry : vm.globals()) {
      const Value &value = entry.second;
      if (value.isFunc() && value.func().isNative())
        continue;
      // Internal globals (the `$module$...` tables that keep imported modules
      // alive) are not user definitions, so they stay out of the listing.
      if (!entry.first.empty() && entry.first[0] == '$')
        continue;
      entries.emplace_back(entry.first, value.typeName());
    }
    std::sort(entries.begin(), entries.end());
    if (entries.empty()) {
      std::cout << "(no user definitions)\n";
    }
    for (const auto &entry : entries) {
      std::cout << "  " << entry.first << ": " << entry.second << '\n';
    }
    return false;
  }

  if (startsWith(command, ":load")) {
    std::string path = trim(command.substr(5));
    if (path.empty()) {
      std::cout << "usage: :load <file.oskl>\n";
      return false;
    }
    std::string source;
    if (!readSourceFile(path, source)) {
      std::cout << "cannot read file '" << path << "'\n";
      return false;
    }
    // `:load` runs the file *in the current session*: it sees the session's
    // structs, types and imports, and its own definitions persist for later
    // entries. Its imports still resolve relative to the file, so the file's
    // loader and enum scanner are used only for this call.
    try {
      ModuleResolver fileResolver = resolverFor(path, argv0);
      auto fileScanners = makeModuleScanners(fileResolver);
      struct InterfaceScannerGuard {
        Compiler &compiler;
        Parser::InterfaceScanner saved;
        ~InterfaceScannerGuard() { compiler.setInterfaceScanner(std::move(saved)); }
      } interfaceGuard{compiler, replInterfaceScanner};
      compiler.setInterfaceScanner(fileScanners.interfaces);
      struct ScannerGuard {
        Compiler &compiler;
        Parser::EnumScanner saved;
        ~ScannerGuard() { compiler.setEnumScanner(std::move(saved)); }
      } guard{compiler, replScanner};
      compiler.setEnumScanner(fileScanners.enums);
      struct AnnotationScannerGuard {
        Compiler& compiler;
        Parser::AnnotationScanner saved;
        ~AnnotationScannerGuard() { compiler.setAnnotationScanner(std::move(saved)); }
      } annotationGuard{compiler, replAnnotationScanner};
      compiler.setAnnotationScanner(fileScanners.annotations);
      struct StructScannerGuard {
        Compiler& compiler;
        Parser::StructScanner saved;
        ~StructScannerGuard() { compiler.setStructScanner(std::move(saved)); }
      } structGuard{compiler, replStructScanner};
      compiler.setStructScanner(fileScanners.structs);
      Parser parser = session.makeParser(lex(source), path, fileScanners);
      StmtPtr program = parser.parseProgram();
      session.absorb(parser);
      Bytecode bytecode = compiler.compileLoaded(
          std::move(program), makeImportLoader(fileResolver), path);
      for (const Warning &warning : parser.warnings())
        printCompileWarning(path, source, warning, platformPosix());
      for (const Warning &warning : compiler.warnings())
        printCompileWarning(path, source, warning, platformPosix());
      vm.run(bytecode);
    } catch (const CompileError &error) {
      printCompileError(path, source, error, platformPosix());
    } catch (const RuntimeError &error) {
      printRuntimeError(path, source, error, platformPosix());
    }
    return false;
  }

  std::cout << "unknown command '" << command << "'; try :help\n";
  return false;
}

// Reports the value of a REPL expression and keeps it in `_`, like the AST
// interpreter did.
void publishReplValue(VM &vm, const Value &value) {
  vm.defineGlobal("_", value, false);
  if (!value.isNil())
    std::cout << value.repr() << '\n';
}

void repl(const std::vector<std::string>& scriptArgs, const std::string& argv0, bool useJit) {
  // Same process-lifetime reason as the script engine: a stored callback may
  // run from an `atexit` handler after the REPL exits.
  static VM *const processVm = new VM();
  VM &vm = *processVm;
  vm.sourceName = "<repl>";
  vm.scriptArgs = scriptArgs;
  vm.setJitEnabled(useJit);
  if (useJit && !jitHostSupported()) {
    std::cerr << "oskel: the JIT is unavailable on this host (" << jitUnsupportedReason()
              << "); running interpreted\n";
  }
  registerBuiltins(vm);

  // One compiler for the whole session so a module imported in an earlier
  // entry is compiled once and reused by later entries.
  Compiler compiler;
  ModuleResolver replResolver = resolverFor("<repl>", argv0);
  auto scanners = makeModuleScanners(replResolver);
  std::unordered_map<std::string, Parser::InterfaceInfo> replInterfaces;
  CompilerSession session{compiler, replInterfaces};
  compiler.setImportLoader(makeImportLoader(replResolver));
  compiler.setEnumScanner(scanners.enums);
  compiler.setInterfaceScanner(scanners.interfaces);
  compiler.setAnnotationScanner(scanners.annotations);
  compiler.setStructScanner(scanners.structs);

  std::cout << "Oskel " << kVersion
            << " - a small scripting language written in C++\n";
  std::cout << "Type :help for help, :quit to exit.\n";

  std::string buffer;
  while (true) {
    std::cout << (buffer.empty() ? "oskel> " : "...> ") << std::flush;

    std::string line;
    if (!std::getline(std::cin, line)) {
      std::cout << '\n';
      break;
    }

    std::string trimmed = trim(line);
    if (!buffer.empty() && trimmed.empty()) {
      buffer.clear();
      continue;
    }
    if (buffer.empty() && !trimmed.empty() && trimmed[0] == ':') {
      if (handleCommand(vm, session, trimmed, argv0, scanners.enums, scanners.interfaces,
                        scanners.annotations, scanners.structs))
        break;
      continue;
    }
    if (buffer.empty() && trimmed.empty())
      continue;

    buffer += line;
    buffer += '\n';

    std::vector<Token> tokens;
    try {
      tokens = lex(buffer);
    } catch (const CompileError &error) {
      if (error.message.find("unterminated") != std::string::npos)
        continue;
      printCompileError("<repl>", buffer, error, platformPosix());
      buffer.clear();
      continue;
    }

    // An entry is parsed structurally: it is tried as a bare expression first
    // and, when that parse fails (a `let`, a `fn`, an `import`, ...), as a
    // program. A declaration can never parse as an expression, so the split
    // does not depend on a keyword list that would have to track the grammar.
    {
      try {
        Parser expressionParser = session.makeParser(tokens, "<repl>", scanners);
        // An entry typed with its terminator (`x + 1;`) is still an expression
        // here: a statement would run without printing the value.
        auto expr = expressionParser.parseFullExpression(true);
        Bytecode bytecode = compiler.compileExpression(expr);
        Value value = vm.run(bytecode);
        publishReplValue(vm, value);
        buffer.clear();
        continue;
      } catch (const CompileError &) {
        // Fall through and try to parse it as a program.
      } catch (const RuntimeError &error) {
        printRuntimeError("<repl>", buffer, error, platformPosix());
        buffer.clear();
        continue;
      }
    }

    StmtPtr program;
    std::vector<Warning> parseWarnings;
    try {
      Parser parser = session.makeParser(tokens, "<repl>", scanners);
      program = parser.parseProgram();
      parseWarnings = parser.warnings();
      session.absorb(parser);
    } catch (const CompileError &error) {
      if (error.message.find("end of input") != std::string::npos) {
        // Convenience: accept a missing ';' at the end of a REPL entry.
        try {
          Parser parser = session.makeParser(lex(buffer + ";"), "<repl>", scanners);
          program = parser.parseProgram();
          parseWarnings = parser.warnings();
          session.absorb(parser);
        } catch (const CompileError &retry) {
          // The appended `;` can land right after a `}`, which the language
          // rejects; that says the entry is still open, not that it is wrong.
          bool incomplete = retry.message.find("end of input") != std::string::npos ||
                            retry.message.find("unterminated") != std::string::npos ||
                            retry.message.find("is not allowed after '}'") != std::string::npos;
          if (incomplete)
            continue;
          printCompileError("<repl>", buffer, retry, platformPosix());
          buffer.clear();
          continue;
        }
      } else {
        printCompileError("<repl>", buffer, error, platformPosix());
        buffer.clear();
        continue;
      }
    }

    try {
      const auto &block = std::get<BlockStmt>(program->node);
      if (block.stmts.empty()) {
        buffer.clear();
        continue;
      }

      bool endsWithExpression = false;
      const ExprPtr *tailExpression = nullptr;
      if (const auto *last = std::get_if<ExprStmt>(&block.stmts.back()->node)) {
        endsWithExpression = true;
        tailExpression = &last->expr;
      }

      Bytecode bytecode = compiler.compileRepl(program);
      for (const Warning &warning : parseWarnings)
        printCompileWarning("<repl>", buffer, warning, platformPosix());
      for (const Warning &warning : compiler.warnings())
        printCompileWarning("<repl>", buffer, warning, platformPosix());
      Value value = vm.run(bytecode);
      if (endsWithExpression && tailExpression)
        publishReplValue(vm, value);
      buffer.clear();
    } catch (const CompileError &error) {
      printCompileError("<repl>", buffer, error, platformPosix());
      buffer.clear();
    } catch (const RuntimeError &error) {
      printRuntimeError("<repl>", buffer, error, platformPosix());
      buffer.clear();
    }
  }
}

} // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCP(CP_UTF8);
#endif

  std::vector<std::string> arguments(argv + 1, argv + argc);

  // `oskel fmt <file.oskl> ...`: the formatter. The executable `oskel-fmt`
  // hands the same arguments to the same function, so the two cannot drift.
  if (!arguments.empty() && arguments[0] == "fmt") {
    return oskel_fmt::runCommand(std::vector<std::string>(arguments.begin() + 1, arguments.end()),
                                 "oskel fmt");
  }

  // `oskel --list-tests <file.oskl> [-o <out>]`: front-end-only discovery for
  // `oskelp test`, sharing `runListTestsCommand` with `oskelc` so both report
  // exactly the same names.
  if (!arguments.empty() && arguments[0] == "--list-tests") {
    return runListTestsCommand(std::vector<std::string>(arguments.begin() + 1, arguments.end()),
                               argv[0], "oskel", kUsage);
  }

  // `oskel --docs-json <file.oskl|.oskc> [-o <out>]`: the documentation model of one
  // module, with the doc comments the parser attached. Front-end only, shared
  // with `oskelc`; `oskeldoc` renders it.
  if (!arguments.empty() && arguments[0] == "--docs-json") {
    return runDocsCommand(std::vector<std::string>(arguments.begin() + 1, arguments.end()), argv[0],
                          "oskel", kUsage);
  }

  // `oskel --dump-tokens <file.oskl>... [-o <out>]`: the lexer's token stream,
  // the seam the self-hosted lexer is compared against (docs/selfhost.md).
  // Front-end only, shared with `oskelc`, which is why the parity harness can
  // drive either binary.
  if (!arguments.empty() && arguments[0] == "--dump-tokens") {
    return runDumpTokensCommand(std::vector<std::string>(arguments.begin() + 1, arguments.end()),
                                "oskel", kUsage);
  }

  // `oskel --dump-ast <file.oskl>... [-o <out>]`: the program as the parser
  // produces it, the seam the self-hosted parser is compared against
  // (docs/selfhost.md). Front-end only, shared with `oskelc`.
  if (!arguments.empty() && arguments[0] == "--dump-ast") {
    return runDumpAstCommand(std::vector<std::string>(arguments.begin() + 1, arguments.end()),
                             argv[0], "oskel", kUsage);
  }

  // `oskel --annotations-json <file.oskl> [-o <out>]`: the annotations model of
  // one module -- every `@interface` and every use with its arguments resolved.
  // Front-end only, shared with `oskelc`; a processor reads it instead of
  // parsing Oskel again.
  if (!arguments.empty() && arguments[0] == "--annotations-json") {
    return runAnnotationsCommand(std::vector<std::string>(arguments.begin() + 1, arguments.end()),
                                 argv[0], "oskel", kUsage);
  }

  // `oskel build <file.oskl> ...`: the engine owns the VM and the compiler owns
  // the artifact, so the subcommand starts `oskelc` with the same arguments and
  // returns its exit status. Keeping the build in a child process is what lets
  // this binary link without the AOT backend.
  if (!arguments.empty() && arguments[0] == "build") {
    return runCompiler(std::vector<std::string>(arguments.begin() + 1, arguments.end()), argv[0]);
  }

  std::string file;
  std::string evalCode;
  bool hasEval = false;
  bool checkOnly = false;
  bool jsonOutput = false;
  bool useJit = true;
  std::vector<std::string> scriptArgs;

  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string &arg = arguments[i];
    if (arg == "-h" || arg == "--help") {
      std::cout << "Oskel " << kVersion << "\n\n" << kUsage;
      return 0;
    }
    if (arg == "-v" || arg == "--version") {
      std::cout << "Oskel " << kVersion << '\n';
      return 0;
    }
    if (arg == "-e" || arg == "--eval") {
      if (i + 1 >= arguments.size()) {
        std::cerr << "oskel: option '" << arg << "' needs an argument\n";
        return 64;
      }
      evalCode = arguments[++i];
      hasEval = true;
      scriptArgs.assign(arguments.begin() + static_cast<std::ptrdiff_t>(i + 1),
                        arguments.end());
      break;
    }
    if (arg == "-c" || arg == "--check") {
      checkOnly = true;
      continue;
    }
    if (arg == "--json") {
      jsonOutput = true;
      continue;
    }
    if (arg == "--no-jit") {
      useJit = false;
      continue;
    }
    if (arg == "--binary-stdio") {
      // A tool whose stdout is compared byte for byte asks for this: the UCRT
      // would otherwise turn every `\n` into `\r\n`. It is a no-op elsewhere.
#ifdef _WIN32
      _setmode(_fileno(stdout), _O_BINARY);
      _setmode(_fileno(stderr), _O_BINARY);
#endif
      continue;
    }
    if (arg == "--") {
      if (i + 1 < arguments.size()) {
        file = arguments[i + 1];
        scriptArgs.assign(arguments.begin() +
                              static_cast<std::ptrdiff_t>(i + 2),
                          arguments.end());
      }
      break;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::cerr << "oskel: unknown option '" << arg << "'\n";
      return 64;
    }
    file = arg;
    scriptArgs.assign(arguments.begin() + static_cast<std::ptrdiff_t>(i + 1),
                      arguments.end());
    break;
  }

  if (jsonOutput && !checkOnly) {
    std::cerr << "oskel: option '--json' requires '--check'\n";
    return 64;
  }

  if (hasEval)
    return runSource(evalCode, "<eval>", scriptArgs, checkOnly, argv[0], useJit, jsonOutput);

  if (!file.empty()) {
    // A `.oskc` argument is the compiled form of a program: the VM runs the
    // chunk directly, without lexing or parsing. A `.oskpkg` wraps the same
    // chunk with a manifest. `--check` has nothing to check in a file that
    // already compiled, so it is accepted and does nothing.
    if (isBytecodeImagePath(file)) {
      if (checkOnly) return 0;
      return runBytecodeFile(file, scriptArgs, argv[0], useJit);
    }
    if (oskel::package::isPackagePath(file)) {
      if (checkOnly) return 0;
      return runPackageFile(file, scriptArgs, useJit);
    }
    std::string source;
    if (!readSourceFile(file, source)) {
      std::cerr << "oskel: cannot read file '" << file << "'\n";
      return 66;
    }
    return runSource(source, file, scriptArgs, checkOnly, argv[0], useJit, jsonOutput);
  }

  if (checkOnly) {
    std::cerr << "oskel: --check requires a file\n";
    return 64;
  }

  repl(scriptArgs, argv[0], useJit);
  return 0;
}
