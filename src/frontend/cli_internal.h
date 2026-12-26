#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "bytecode_io.h"
#include "compiler.h"
#include "frontend/module_resolver.h"
#include "platform.h"
#include "frontend/parser.h"
#include "native/link.h"
#include "native/target.h"

// Shared plumbing for the two entry points of the toolchain.
//
// `oskel` (the development engine) and `oskelc` (the host compiler) are two
// front ends of one language: they parse and compile with the same code and
// differ only in what they do with the bytecode. `oskel` runs it on the VM and
// offers the REPL; `oskelc` lowers it to a native image. Keeping the shared
// part here is what makes the split a second `main` instead of a fork
// (DEVELOPMENT.md §2, toolchain boundary). Each binary supplies its own `main`
// and links this file; nothing else includes this header.

// The version both binaries print (`include/version.h` is the only source).
extern const char *kVersion;

// Directory of the standard library shipped with the toolchain. `std.*`
// imports resolve here; `$OSKEL_STDLIB` overrides the search.
std::string standardLibraryDir(const std::string& argv0);

// Full path of `name` on `$PATH` (with the Windows extensions), or empty when
// it is not there; and whether a path names a file that can be executed.
std::string findExecutableInPath(const std::string& name);
bool isExecutableFile(const std::string& path);

// Installed-packages root: `$OSKEL_PACKAGES`, else `$HOME/.oskel/packages`.
std::string packagesDir();

// Resolver for a program named `name`: imports resolve from the project root,
// the directory of the file being compiled (or the working directory for
// `-e`/stdin).
ModuleResolver resolverFor(const std::string& name, const std::string& argv0,
                           const std::string& platform = hostPlatformName());

// The module loader the compiler uses for `import` declarations.
// `deps`, when not null, collects the file of every module the loader reads.
Compiler::ImportLoader makeImportLoader(ModuleResolver resolver,
                                        std::vector<std::string>* deps = nullptr);

struct ModuleScanners {
  Parser::EnumScanner enums;
  Parser::InterfaceScanner interfaces;
  Parser::ClassScanner classes;
  Parser::AnnotationScanner annotations;
  Parser::StructScanner structs;
  // "<path>:<line>: <error>" for every module a probe could not parse, in the
  // order the probes hit them. A probe swallows the error because the compiler
  // reports it when it loads the module; the parser names the first one when an
  // annotation fails before that, so the user sees the cause, not
  // "unknown type name".
  std::shared_ptr<std::vector<std::string>> failures;
};

// Builds the five module probes over one shared resolver. They are wired to
// each other, so a probe parsing a module that mixes enums, structs,
// interfaces, class inheritance and annotations still sees every imported
// declaration.
ModuleScanners makeModuleScanners(ModuleResolver resolver);

// Installs the probes and their failure log on a parser, so a type annotation
// written before its `import` is resolved and a probe failure is reported with
// the annotation error.
void installModuleProbes(Parser& parser, const ModuleScanners& scanners);

// The AOT target `--target` names, and the host's own target.
bool parseTargetName(const std::string& name, Target& out);
Target hostTarget();

// The link mode `--mode` names.
bool parseLinkModeName(const std::string& name, LinkMode& out);

// How a hosted object is closed (PHASE 10.1): `Host` drives the host C
// compiler, `Own` uses the project's own linker (`native/link.*`). The choice
// is a command-line flag, never language syntax.
enum class Linker { Host, Own };
bool parseLinkerName(const std::string& name, Linker& out);
const char* linkerName(Linker linker);

// The C compiler the hosted link drives (PHASE 7f.4), from `$CC` or `cc`.
std::string hostedLinkerCommand();

// Quotes a path for a POSIX shell.
std::string shellQuote(const std::string& path);

// Links a relocatable object into a hosted executable with the host C
// compiler. `linkLibs` are library names (`SDL3`, passed as `-l<name>`) or
// paths (the bundled `libSDL3.so`/`SDL3.lib`), which is how a program's
// `extern "C"` symbols in a third-party library resolve. `linkObjects` are
// extra object files or `ar` archives passed to the compiler driver as
// additional inputs (PHASE 10.2); `runPaths` become rpath entries on POSIX.
// Returns 0 on success, 65 when the toolchain is missing or the link fails --
// never a half-linked image.
int linkHostedObject(const std::string& objectPath, const std::string& output,
                     const Target& target, const std::string& tool,
                     const std::vector<std::string>& linkLibs,
                     const std::vector<std::string>& libraryPaths,
                     const std::vector<std::string>& linkObjects,
                     const std::vector<std::string>& runPaths);

// Links a relocatable object into a **shared** library with the host C
// compiler (PHASE 10.5): `$CC -shared` on Linux, `-dynamiclib` on macOS and
// `cl /LD` on Windows, which is what `--emit-shared` delegates to until the
// own linker grows `ET_DYN`, a `SONAME` and GOT-based PIC. `exports` names the
// symbols a Windows DLL must export; the ELF and Mach-O writers already export
// every global symbol, so the list is only read on Windows. Returns 0 on
// success and 65 when the toolchain is missing or the link fails.
int linkHostedSharedObject(const std::string& objectPath, const std::string& output,
                           const Target& target, const std::string& tool,
                           const std::vector<std::string>& linkLibs,
                           const std::vector<std::string>& libraryPaths,
                           const std::vector<std::string>& linkObjects,
                           const std::vector<std::string>& runPaths,
                           const std::vector<std::string>& exports);

// Compiles `source` (resolving imports) and writes a native binary to
// `output`. Returns 0 on success, 65 for compile errors and 74 for a write
// failure. `tool` names the binary in diagnostics (`oskel build` or `oskelc`).
// `linker` selects how a hosted object is closed and `emitObject` stops after
// writing that object (the input of `oskelld`); `emitShared` closes it into a
// shared library instead (PHASE 10.5). `linkLibs` and `linkObjects`
// reach the hosted linker; both are empty in freestanding mode. When
// `autoHostedForUi` is set, a program that imports a native UI backend selects
// the hosted mode and the bundled libraries itself; an explicit mode still
// wins. `deps`, when not null, receives the file of every module the program
// read, so the caller can write the list `--deps-file` asks for.
int buildBinary(const std::string& source, const std::string& name, const std::string& output,
                const std::string& argv0, const Target& target, LinkMode mode, Linker linker,
                bool emitObject, bool emitShared, bool autoHostedForUi, bool staticUi,
                bool sourcePositions, bool sourceTable, bool sourceSnippet,
                const std::vector<std::string>& linkLibs,
                const std::vector<std::string>& libraryPaths,
                const std::vector<std::string>& linkObjects, const std::string& headerPath,
                const std::string& tool, std::optional<PeSubsystem> subsystem = std::nullopt,
                std::vector<std::string>* deps = nullptr);

// Compiles a `.oskc` file (the already-compiled form of a program) to a native
// binary. The file carries the FFI capabilities it was validated against, and
// this path checks them against the destination before lowering, so a chunk
// written on one machine builds on another or fails with a message -- never a
// mis-compiled binary. Returns 0 on success, 65 for a lowering error, 66 for an
// unreadable or malformed file and 74 for a write failure.
int buildBinaryFromBytecode(const std::string& path, const std::string& output,
                            const Target& target, LinkMode mode, Linker linker, bool emitObject,
                            bool emitShared, bool staticUi, bool sourcePositions, bool sourceTable,
                            bool sourceSnippet, const std::vector<std::string>& linkLibs,
                            const std::vector<std::string>& libraryPaths,
                            const std::vector<std::string>& linkObjects,
                            const std::string& headerPath, const std::string& tool,
                            std::optional<PeSubsystem> subsystem = std::nullopt);

// Reads a `.oskc` image, checks its FFI capabilities against `destination` and
// rebuilds the chunk. `needs` receives the requirement bitset the header
// records (`kOskcNeedsSdl`, `kOskcNeedsSkia`), so the AOT path can link the same
// UI backend the source path would. Returns true on success; prints a
// diagnostic and returns false otherwise.
bool loadBytecodeImage(const std::string& path,
                       const ffi::AbiCapabilities& destination, Bytecode& chunk,
                       std::uint32_t& needs, const std::string& tool);

// Compiles `source` to a `.oskc` image at `output` (`oskelc -c`), or wraps that
// image in a `.oskpkg` archive when `package` is set (`oskelc -pkg`). Validates
// the FFI surface against `kAotAbiCapabilities`, the fixed surface the format
// records, so the file does not depend on how the writing engine was built.
// Returns 0 on success, 65 for a compile error and 74 for a write failure.
int emitBytecodeFile(const std::string& source, const std::string& name, const std::string& output,
                     const std::string& argv0, const std::string& tool, bool emitDocs,
                     bool package);

// Parses the `.oskc`/`.oskpkg` command line (`<file.oskl> [-o <out>]`) and
// writes the image. Drives `oskelc -c` and `oskelc -pkg`.
int runBytecodeCommand(const std::vector<std::string>& arguments,
                       const std::string& argv0, const std::string& tool,
                       const std::string& usage);

// Parses `<file.oskl> [-o <out>]` and writes the names of the top-level
// `@Test` functions, one per line, to stdout or to `output`. Used by `oskelp`
// to discover tests without linking the engine; a file with no `@Test`
// functions writes nothing and succeeds.
int runListTestsCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                        const std::string& tool, const std::string& usage);

// `oskelc --dump-liveness <file.oskl>`: front-end-only, prints every proto's
// instructions with the registers live on entry and on exit. With `withPlan`
// it appends the register allocation those live sets produce, which is the
// `--dump-register-plan` query.
int runDumpLivenessCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                           const std::string& tool, const std::string& usage,
                           bool withPlan = false);

// `oskelc --dump-tokens <file.oskl>... [-o <out>]`: front-end-only, writes the
// lexer's token stream in the canonical text form `docs/selfhost.md` defines.
// It is the seam the self-hosted lexer is compared against, so it prints every
// field the compiler reads (position, kind, lexeme, literal value, string parts,
// doc comment) and a lex error as a `<<< ERROR:` record: exit 65 when a file
// does not lex, 66 when it cannot be read, 74 for a write failure. Several
// inputs let one process cover a batch, which is what the parity harness drives.
int runDumpTokensCommand(const std::vector<std::string>& arguments, const std::string& tool,
                         const std::string& usage);

// `oskelc --dump-ast <file.oskl>... [-o <out>]`: front-end-only, writes the
// parsed program in the canonical text form `docs/selfhost.md` defines (one
// line per node, `path<TAB>Kind<TAB>field=value`). The module probes are
// installed first, so the tree is the one the compiler parses. Exit 65 when a
// file does not parse (the diagnostic travels in the dump as a `<<< ERROR:`
// record), 66 unreadable, 74 for a write failure. Several inputs let one
// process cover a batch, which is what the parity harness drives.
int runDumpAstCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                      const std::string& tool, const std::string& usage);
// `oskelc --emit-ir <file.oskl> [-o <out>]`: lifts the chunk to the AOT IR
// (docs/aot-ir.md), verifies it and writes the dump. It lives in `cli_emit.cpp`
// with the rest of the AOT half, so `oskel` carries no IR; a program the
// verifier rejects is exit 65 with the place.
int runEmitIrCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                     const std::string& tool, const std::string& usage);

// Splits `<file> [-o <out>]` for a JSON-shaped query, answering 64 on a bad
// argument list and leaving `file`/`output` empty for the caller to check.
int parseJsonQueryArguments(const std::vector<std::string>& arguments, const std::string& tool,
                            const std::string& usage, std::string& file, std::string& output);

// Reads, parses and compiles `file`, answering the exit code a front-end query
// returns on failure (66 unreadable, 65 a diagnostic) and filling `bytecode`
// on success. `--dump-liveness` and `--emit-ir` share it.
int compileQueryFile(const std::string& file, const std::string& argv0, const std::string& tool,
                     Bytecode& bytecode);

// `oskel --docs-json <file.oskl> [-o <out>]`: front-end-only. Parses the file
// and writes the documentation model (doc comments attached to declarations)
// as JSON, with no lowering and no binary. `oskeldoc` renders it.
int runDocsCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                   const std::string& tool, const std::string& usage);

// `oskel --annotations-json <file.oskl> [-o <out>]`: front-end-only. Parses the
// file and writes its `@interface` declarations and every annotation use with
// the arguments resolved, as JSON. A processor reads it instead of parsing
// Oskel again; nothing is lowered and no bytecode changes.
int runAnnotationsCommand(const std::vector<std::string>& arguments, const std::string& argv0,
                          const std::string& tool, const std::string& usage);

// Parses the AOT command line
// (`<file.oskl> [-o <out>] [--target T] [--mode M] [--link-lib L]`) and writes
// the binary. `oskelc` drives it; `oskel` does not link it (see `cli_emit.cpp`).
//
// `tool` is the name used in diagnostics and in the usage line.
int runBuildCommand(const std::vector<std::string>& arguments,
                    const std::string& argv0, const std::string& tool,
                    const std::string& usage);

// Runs `oskelc` with `arguments` and returns its exit status: what `oskel build`
// does. The compiler is `$OSKELC`, else the `oskelc` installed beside this
// executable, else the first one on `PATH`; 69 when none of them exists.
int runCompiler(const std::vector<std::string>& arguments, const std::string& argv0);
