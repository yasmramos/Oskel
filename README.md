[![Ask DeepWiki](https://deepwiki.com/badge.svg)](https://deepwiki.com/yasmramos/Oskel)

# Oskel Programming Language 

**Oskel** is a dynamic, general-purpose programming language implemented from scratch in **C++17**. The project includes the lexer, the parser, the AST, the bytecode compiler, the register-based virtual machine and the standard library, with no external dependencies beyond the C++ standard library.

Its goal is to be small, readable and easy to study: a single executable, a Lua-style bytecode architecture and a familiar syntax with braces and semicolons.

```oskel
fn greet(name: string): string {
  return "Hello, ${name}!";
}

let languages = ["C++", "Oskel"];
for language in languages {
  print(greet(language));
}
```

## Coming from Python, Lua or JavaScript

### Truthiness

The syntax is familiar, but truthiness is not Python's. **Only `false` and
`nil` are falsy**: `0`, `0.0`, `""`, `[]` and `{}` are truthy. `0 == false` is
`false` (there is no coercion), and `??` falls back only on `nil`, never on a
falsy value, so `0 ?? 5` is `0`.

That means `if (items)` is **not** "if `items` is non-empty" -- it is always
true. Write `if (len(items) > 0)` or `if (items != nil)` when that is what you
mean.

This is deliberate: it keeps `if (x)` a nil check and avoids turning every
value into a boolean. The opt-in `truthy-condition` lint reports a condition
that tests a known non-bool:

```sh
oskelint --enable truthy-condition src/*.oskl
```

A project can make it permanent with `[lint] enabled = ["truthy-condition"]`
in `oskel.toml`. See [Truthiness](docs/language.md#31-truthiness) and
[oskelint](docs/oskelint.md#truthy-condition-opt-in).

### Typed signatures

Unlike Python, Lua or JavaScript, a `fn` **must spell out its parameter and
return types** -- the compiler rejects an unannotated signature (strict by
default). Write `any` when a value really is dynamic:

```oskel
fn greet(name: string): string { return "Hello, ${name}!"; }
fn identity(x: any): any { return x; }
let double = n => n * 2;  // a lambda infers its parameter, so it needs no type
```

A lambda is not covered by the rule: it infers its parameter types from context
(a callback's callee, or the annotation on the binding it is assigned to) and is
dynamic when there is none.

A file that predates the rule can opt out with a leading `// oskel: loose-types`
comment, and `--loose-types` does the same for one run; `--strict-types`
ignores the marker so CI measures the migration. Local variables are still
inferred (`let x = 5`) or annotated (`let x: int = 5`).

## Features

- Dynamic types: `nil`, `bool`, `int` (64-bit), `float` (binary32), `double` (binary64), `string`, `error`, `array`, `map`, `function` and `range`.
- Variables with `var` (mutable), `let` (immutable, runtime) and `const` (immutable, folded at compile time), block scope and real closures.
- First-class functions, recursion, `=>` lambdas (`(x: int) => x * 2`) and variadic `rest...` parameters.
- Typed signatures and nullability: every `fn` and lambda spells out its parameter and return types (strict by default; write `any` for a dynamic value, or opt out with a leading `// oskel: loose-types` or `--loose-types`). Locals are inferred or annotated (`let x: int = 5`), and nullable `T?`, unions (`T | E`, narrowed by `type`/`isError`/`nil` checks in an `if`) and the null-safe `?.`, `??` and `!!` operators are available.
- `struct` declarations (data only, no methods) checked against their literal at compile time.
- Generic functions and structs (type erasure): `fn identity<T>(x: T): T`, `struct Box<T> { value: T }`, with explicit (`identity<int>(1)`, `Box<int> { ... }`) or inferred (`identity(1)`, `Box { value: 1 }`) type arguments. The compiler substitutes and checks the instantiated signature, but the value stays a closure or a plain map, so the VM, `oskel build` and WASM agree.
- `class` declarations (fields plus methods): instantiating is calling the class name (`Point(3, 4)`, no `new`) and `self` is explicit. A class may extend one parent with `extends` and use `super`/`super.method`; a child instance is assignable to its base class and inherited interfaces. A class is parser sugar over a map plus closures, so it runs identically on the VM and under `oskel build`. Field and method annotations are checked at compile time.
- `interface`/`trait` contracts with `class X implements A, B`: compile-time method and arity checking, optional default method bodies, importable across modules, with no runtime interface value. Interfaces add contracts, not state; class inheritance is limited to one parent.
- `enum` declarations: scoped integer constants folded at compile time; module imports expose them like any other name.
- `async fn` / `await` (PHASE 11.2.2/11.2.3): a call returns a pending `Future`, `await` suspends the current task until the future settles and yields its payload, and the declared return type is the payload. `spawn f()` enqueues an async call explicitly, `yield()` requeues the current task so the other ready tasks run, and a script drains its queue before exiting, so `async fn main` needs no top-level `await` (a top-level `await` is also accepted, PHASE 11.2.4a). The scheduler and the splitter are ordinary Oskel over maps and arrays, so the VM, `oskel build` and WASM agree. Async lambdas, `then`/`catch` chaining, cancellation and the `joinAll`/`allFutures`/`race` combinators are implemented; the hosted POSIX TCP foundation is `std.internal.net`, the parking event loop is PHASE 11.2.6c, and asynchronous socket reads are `std.internal.net_async` (PHASE 11.2.6d). The compiler treats `Future` as opaque: indexing, slicing, iteration and member access on a `Future`-typed value are compile errors, so only `await` reads its state. At run time a future is a class-tagged map (`type(f) == "Future"`), so an `any`-erased value cannot index it and its ordinary member names are not exposed; the scheduler reaches the private `$`-prefixed fields through map accessors.
- String interpolation with `"${expression}"` and UTF-8 support.
- **Real OS threads (`std.thread`)**: `thread.start` runs a closure on a new
  OS thread that shares the program's heap and global table, with `Mutex` and
  `Channel` for synchronization. The VM has no global interpreter lock, so
  workers execute in parallel. The hosted AOT backend supports the start/join
  base (PHASE 15.2a), `Mutex` (PHASE 15.2b) and `Channel` (PHASE 15.2c); a
  freestanding or WASM image rejects the module.
- Ordered arrays and maps that preserve insertion order, with `for k, v in map` key/value iteration.
- Ascending and descending ranges: `1..5`, `0..=10`, `5..0`.
- Arithmetic, logical, bitwise, comparison, ternary, increment/decrement and compound assignment operators.
- Control flow: `if`/`else`, `while`, classic `for`, `for ... in`, `switch`, `break`/`continue` and `defer`.
- Error handling as values: `error(message, code?)`, `isError`, `pcall`, `try`/`catch` and `@MustUse`.
- User-defined annotations: `@interface Route { path: string = "/"; }` and
  `@Route(path = "/users")` before a top-level `fn`, `async fn`, `native fn`,
  `struct`, `class` or `enum`. The parser validates every use (unknown field,
  duplicate, missing required field, non-constant or wrong-typed value) and the
  metadata never reaches the bytecode, so a program is identical with and
  without it. An annotation is importable from the module that declares it
  (`import { Route } from lib.routes;`, `import lib.routes.*;` or
  `@routes.Route` through an alias), and the use is validated against the
  provider's fields and defaults. `oskel --annotations-json <file>` (and the
  `oskelc` twin) writes the declarations and uses, with defaults and arguments
  folded and the declaring module of each imported use, for a processor to read
  (`docs/annotations.md`); there is no runtime reflection. A project declares
  its processors in `oskel.toml` (`[annotations] processors = [...]`), and
  `oskelp build`/`run`/`check`/`test`/`bench` run them over that model before
  compiling, with the modules they generate living under `src/` so the compiler
  imports them like any other (`docs/oskelp.md`).
  A top-level binding whose name starts with `_` is private to its
  module; `@Public` exports it.
- `@Deprecated` functions: every call or reference warns at its position, the flag follows the export across modules, and `@Deprecated(forRemoval = true)` says the function will be removed.
- Modules with Java-style `import`, and C interop via `extern "C"` / `native fn`.
- Built-in standard library: strings, arrays, maps, math, files, network address text, hosted POSIX TCP sockets (`std.internal.net`) and asynchronous socket reads (`std.internal.net_async`), the hosted C error surface (`std.clib`) and utilities.
- **Descriptive statistics (`std.stats`)**: `mean`, `median`, `mode`/`modes`,
  population and sample `variance`/`stddev`, quantiles, percentiles and
  quartiles, `span`, `frequency`/`histogram`, and `covariance`/`correlation`.
  It is pure Oskel over the portable primitive surface, so the VM,
  `oskel build` and WebAssembly produce the same numbers.
- **Randomness and sampling (`std.rand`)**: `uniform`, `chance`, `pick`/`pickOr`,
  `shuffle`, `sample` (without replacement), `sampleWithReplacement`, weighted
  choice and the `normal`/`exponential` distributions, all drawn from the
  `random()`/`seed()` generator so a seeded program is reproducible on the VM,
  under `oskel build` and on WebAssembly.
- **INI files (`std.ini`)**: `parse`/`tryParse` and `render` over the
  language's own maps, the typed `getInt`/`getDouble`/`getBool` families with
  their `...Or` forms, and text-preserving `setValue`/`removeKey` that keep
  comments, blank lines, indentation and line endings. It is plain Oskel over
  the portable primitive surface, so the VM, `oskel build` and WebAssembly
  agree.
- **Glob patterns (`std.glob`)**: `match`, `filter` and `hasMatch` over shell
  patterns with `*`, `?`, `[a-z]` classes, nested `{a,b}` alternatives and `**`
  for zero or more path segments, plus `compile`/`tryCompile`/`isValid`,
  `isPattern` and `escape`. It is a text matcher over the portable primitive
  surface -- no file system -- so the VM, `oskel build` and WebAssembly agree.
- **SQL text (`std.sql`)**: the portable half of SQL. `tokenize`/`tryTokenize`
  return one map per token with its decoded value and position,
  `splitStatements` splits a script on the `;` outside strings, identifiers and
  comments, `quoteIdent`/`quoteQualified`/`quoteLiteral`/`quoteValue` quote an
  identifier, a dotted name, a literal and a value, and
  `placeholder`/`placeholders`/`parameterCount`/`bindNamed`/`tryBindNamed`
  number the parameters and rewrite `:name`/`@name`/`$name`/`?N` to positional
  `?N` with the matching array. A statement is built from a fluent chain that
  reads as the SQL it writes --
  `table("people").select("id").where("active").eq(true).build()` -- with
  `insert`/`insertFrom`/`insertMany`/`upsert`/`update`/`delete` (with
  `doNothing` for `ON CONFLICT DO NOTHING`), the joins
  (`innerJoin`/`leftJoin`/`rightJoin`/`fullJoin`/`crossJoin` with `on`), the
  comparison terminals (`eq`, `ne`, `lt`, `le`, `gt`, `ge`, `like`, `between`,
  `inList`, `inQuery`, `isNull`, `eqColumn`, ...), `groupBy`/`having`,
  `orderBy`, `limit`/`offset`, `with` and `returning`; the same statements are
  available as an options map, which is what the builder produces. Every value
  is bound and every name quoted, a subquery renumbers its parameters to follow
  the ones already bound, a select column may be a searched `CASE`
  (`case_("g").when("age").lt(18).then("minor")`), `union`/`unionAll` compose
  a statement with another, and `update`/`delete` take `orderBy`/`limit`
  (never with `returning`).
  `minify` collapses a statement to one line without comments and `format`
  lays it out clause per line, both on the token stream. It opens no database
  and imports no driver; `std.database` is the driver layer, and the two
  compose. See [SQL text](docs/sql.md).
- **Database API (`std.database`)**: the JDBC-style standard layer. A
  `Driver` registers itself for a URL scheme; a program uses `Connection`,
  `Statement` (always prepared) and a forward-only `ResultSet`, with
  `try*` forms, `DbError` (driver code + SQLSTATE), transactions,
  savepoints, autocommit, batching, generated keys and column metadata.
  Two drivers ship: `import std.database.sqlite;` for
  `connect("sqlite:...")` with `?` parameters and a full SQLite-to-SQLSTATE
  error map, and `import std.database.postgres;` for
  `connect("postgres://...")` with `?` or `$1` parameters and the server's
  SQLSTATE. `std.database` itself is portable (VM, `oskel build` and
  WebAssembly); only a driver is hosted (SQLite3 or libpq). See
  [Database](docs/database.md).
- **SQLite3 (`std.sqlite`)**: a `Database`/`Statement` wrapper over
  `bindgen`-generated C declarations, with positional parameters,
  transactions and TEXT/BLOB round trips. It is a host binding: the VM links
  SQLite3 when CMake finds it, a native binary uses
  `oskel build --mode hosted --link-lib sqlite3`, and a freestanding image
  rejects the used symbols with exit 65. See [SQLite](docs/sqlite.md).
- Interactive REPL with session state, commands and expression evaluation.
- **Ahead-of-time native compilation**: `oskel build file.oskl` emits a
  self-contained static executable (no libc, no runtime to install; `ldd`
  reports *"not a dynamic executable"*). The AOT backend covers the language
  core and the portable standard library; target-specific facilities such as
  FFI, files and the UI backend have their own conditions. The same backend
  cross-compiles: `--target windows-x64`, `macos-x64` or `wasm32` from any
  host, with no C compiler or SDK. See
  [What runs where](#what-runs-where-vm-vs-aot),
  [Cross-compilation](#cross-compilation) and the
  [CLI tutorial](docs/tutorial-cli.md).
- **Bare-metal target (experimental)**: `oskel build --target
  x86_64-freestanding-sysv` emits a multiboot kernel that boots with no
  operating system underneath, printing to a serial port. It runs under
  `qemu-system-x86_64 -kernel`, GRUB or Limine; see
  [Bare metal](#bare-metal-experimental).
- **WebAssembly target (experimental)**: `oskel build --target
  wasm32-freestanding-wasm` emits a `.wasm` module that runs in a browser, an
  edge runtime or Node. The module imports the `oskel` host namespace
  (`write`, `exit`, `fail`, `time`, `clock`, `input`, `argc`, `arg`, `pcall`
  and the transcendentals);
  see [WebAssembly](#webassembly-experimental).
- Diagnostics with file, line, column, code snippet and stack trace.

## Status

Version **0.7.0**. The language is functional and covered by a test suite, but it is not yet considered stable or complete. See the [limitations](#limitations-and-roadmap) section and the [changelog](CHANGELOG.md) for what each release contains.

If you are here to change the engine rather than use it, start with
[docs/architecture.md](docs/architecture.md): the value model, the runtime
contract, the module ABI and the portability strategy in one place, plus a map
of which file owns which decision.

## Requirements

- A C++17 compiler: `g++`, `clang++` or MSVC.
- `cmake` 3.15 or newer (optional, only if you prefer building with CMake).
- On Windows it has been tested with **llvm-mingw** (clang 21 with the `g++` interface).

## Building

### Windows (script)

```bat
build.bat
build\oskel.exe examples\hello.oskl
```

### Linux, macOS or MSYS2 (script)

```sh
chmod +x build.sh tests/run.sh
./build.sh
./build/oskel examples/hello.oskl
```

You can choose the compiler and its options:

```sh
CXX=clang++ CXXFLAGS="-O0 -g" ./build.sh
```

### CMake

Ninja is the recommended generator; the presets in `CMakePresets.json` pin it
for a Release build in `build/`:

```sh
cmake --preset ninja
cmake --build --preset ninja
ctest --preset ninja
./build/oskel examples/hello.oskl
```

Without presets, pass `-G Ninja` explicitly (or use CMake's default generator):

```sh
cmake -S . -B build-cmake -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake
./build-cmake/oskel examples/hello.oskl
```

The released SDK bundles SDL3 and Skia, so `std.ui` needs no separate install.
A source build that wants the window backend can fetch the same pair with
`python3 tools/prepare_ui_deps.py`; CMake then finds both through
`CMAKE_PREFIX_PATH`.

### Manual build

The sources split in three, and the directory a file lives in is its
classification: **core** (`Value`, the cycle collector, the platform layer),
**front end** (lexer, parser, bytecode compiler, AOT backend) and **runtime**
(VM, JIT, builtins, FFI marshalling). `oskel` needs all three; `oskelc` needs
core plus the front end.

```sh
# the development engine (VM + REPL + AOT)
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc -o build/oskel \
    src/main.cpp src/core/*.cpp src/frontend/*.cpp src/frontend/native/*.cpp \
    src/runtime/*.cpp src/runtime/jit/*.cpp

# the host compiler (AOT only, no interpreter)
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc -o build/oskelc \
    src/oskelc.cpp src/core/*.cpp src/frontend/*.cpp src/frontend/native/*.cpp

# the project's own linker (front end only, no interpreter)
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc -o build/oskelld \
    src/oskelld.cpp src/core/*.cpp src/frontend/*.cpp src/frontend/native/*.cpp

# the project and package manager (a launcher for the Oskel implementation)
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc -o build/oskelp \
    tools/oskelp_launcher.cpp

# the documentation generator (a launcher for the Oskel implementation)
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc -o build/oskeldoc \
    tools/oskeldoc_launcher.cpp

# the formatter (front end only, no interpreter)
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc -o build/oskel-fmt \
    tools/oskel_fmt_main.cpp src/core/*.cpp src/frontend/*.cpp src/frontend/native/*.cpp

# the language server (front end only, no interpreter)
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc -o build/oskel-lsp \
    tools/oskel_lsp_main.cpp tools/lsp_json.cpp \
    src/core/*.cpp src/frontend/*.cpp src/frontend/native/*.cpp
```

`./build.sh` and `build.bat` run these commands for you, and `CMakeLists.txt`
builds the same nine targets (`oskel`, `oskelc`, `oskelld`, `bindgen`, `oskelp`,
`oskeldoc`, `oskelint`, `oskel-fmt`, `oskel-lsp`).

### oskelc (the host compiler)

`oskelc` is the compiler. It links the front end only, so the shipped compiler
carries no VM, no JIT and no builtins:

```sh
./build/oskelc examples/hello.oskl -o hello
./hello
```

`oskel build` is the same command through the engine: it starts `oskelc` with
the arguments it was given and returns its exit status, so the flags, the
defaults, the diagnostics and the codes are the compiler's and the emitted image
is byte for byte the same. `$OSKELC` names the compiler when it is not the one
installed beside `oskel`. `oskelc -c` writes a portable `.oskc` image;
`oskelc app.oskc -o app` lowers it. `-pkg` (a `.oskpkg`) is still refused by
name with exit 64.

### oskelld (the project's own linker)

`oskelld` closes the hosted relocatable object(s) without a C toolchain. It is
the standalone entry point over the same core `oskel build --linker own` and
`oskelc --linker own` call:

```sh
./build/oskel build examples/hello.oskl --mode hosted --emit-object -o hello.o
./build/oskelld hello.o -o hello
./hello

# several objects and a System V/GNU ar archive
./build/oskelld hello.o libhelpers.a -o hello

# combine objects into a new relocatable object
./build/oskelld -r hello.o other.o -o combined.o
```

The image is a dynamically linked x86-64 Linux ELF (`libc.so.6`, plus
`libm.so.6` when a symbol needs it). It loads `.text`, `.rodata`, `.data` and
`.bss` from GCC/Clang objects (including the `.text.*`/`.rodata.*`/`.data.*`/
`.bss.*` variants), resolves section symbols and the common x86-64 relocations,
and ignores `.eh_frame`, TLS and the C++ runtime sections. An archive member is
pulled in only when it defines a still-undefined symbol. `-L` and `--link-lib`
select a third-party library (`--link-lib SDL3`); the binary records the
library's SONAME. On Windows the same `--linker own` path parses COFF objects
and emits a non-PIE PE32+ image, with the runtime's UCRT calls imported from
`ucrtbase.dll` and the Windows API from `kernel32.dll`; a generated `_start`
calls `main` and `ExitProcess`.
`oskel build --linker own --link-object helper.o` is the same capability
through the build command. The linker is opt-in (PHASE 10.1/10.2) and closes
hosted images for `x86_64-linux-sysv`, `x86_64-windows-win64` and
`x86_64-macos-sysv` (the aliases `linux-x64`, `windows-x64` and `macos-x64`
work too). The linker core is host-independent, so a Linux host can emit all
three; a hosted Linux link still reads the target libc's symbols to verify
them. `--linker host` keeps the `$CC` path. See
[docs/language.md](docs/language.md) for the flags and `DEVELOPMENT.md`
PHASE 10 for the design.

### bindgen (the C binding generator)

A full `build.sh` or CMake build also produces `bindgen` (`bindgen.exe` on
Windows) next to the engine. It reads a C header and writes an Oskel `extern "C"` module, so a C
library can be called from Oskel without writing the signatures by hand:

```sh
./build/bindgen mylib.h -o mylib.oskl
```

With CMake it is built as `build-cmake/bindgen`, and with the manual build it is
a second command:

```sh
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Isrc -o build/bindgen \
    tools/bindgen.cpp tools/cxxbind.cpp tools/bindgen_main.cpp
```

See [docs/bindgen.md](docs/bindgen.md) for the C → Oskel type mapping and what is
skipped.

### oskelp (the project and package manager)

`oskelp` is the Cargo-style project layer: a manifest (`oskel.toml`), a
lockfile, dependency resolution (path and local-registry) and the
`new`/`init`/`add`/`remove`/`publish`/`yank`/`update`/`outdated`/`build`/
`run`/`check`/`test`/`bench`/`metadata` workflow. The implementation is the
Oskel program in `tools/oskelp/src`; the `oskelp` executable is a small launcher
that runs it on the VM, and the installed package ships the source under
`share/oskelp/src`. It drives `oskel` and `oskelc` as child processes, so the
engine carries no project or dependency policy:

```sh
./build/oskelp new hello
cd hello
../build/oskelp add utils --path ../utils  # ../utils is another package
../build/oskelp add text                    # the latest registry release
../build/oskelp add json --version "^1.0.0"  # an explicit requirement
../build/oskelp run          # the VM, for the fast development loop
../build/oskelp build        # target/hello, the native binary
../build/oskelp test         # @Test functions or std.test suites under tests/
../build/oskelp test greets  # only tests whose file or @Test name matches
../build/oskelp bench        # time the programs under benches/
../build/oskelp bench arrays --iterations 5  # best of five runs
../build/oskelp metadata     # the project graph as JSON, for tooling
../build/oskelp outdated     # registry updates available to the lockfile
../build/oskelp update       # move registry pins to newer versions
../build/oskelp update text --precise 1.0.2  # pin one registry version
../build/oskelp yank text --version 1.0.1   # hide a broken release
```

`oskelp publish --registry <dir>` copies the current package into a local
registry, so another project can depend on its version; `oskelp yank` hides a
published version without deleting it (an existing lockfile pin keeps working,
and `--undo` restores it). A `[workspace]` manifest in the project root shares
one `oskel.lock`, one `.oskel/deps` and one `target/` across its members;
`oskelp build`, `check` and `test` cover every member at the root, and
`--package`/`-p <name>` selects one. See
[docs/oskelp.md](docs/oskelp.md) for the project layout, the manifest, the
dependency model, workspaces, the registry layout and every command.

Tests can use the built-in `@Test` attribute, which `oskelp test` runs one
function per process, or the `std.test` explicit runner (`run`, nested
`suite`, `beforeAll`/`afterAll`, `beforeEach`/`afterEach` and assertions). The
runner is pure Oskel, so it needs no annotation processor; a file that uses it
is an ordinary program and `oskelp test` uses its exit code.

### oskeldoc (the documentation generator)

`oskeldoc` renders the documentation comments of Oskel modules to Markdown, or
to the JSON model the compiler produces. The implementation is the Oskel
program in `tools/oskeldoc/src`; the executable is a small launcher that runs
it on the VM, and the installed package ships the source under
`share/oskeldoc/src`. The compiler stays the only parser: the tool asks
`oskel --docs-json` for each module and renders the model.

A `/** ... */` or `///` comment documents the declaration that follows it. The
body is Markdown with JavaDoc tags (`@param`, `@return`, `@raises`, `@since`,
`@deprecated`, `@see`, `@example`) and inline `{@link X}`/`{@code X}`:

```sh
./build/oskeldoc std/math.oskl                 # one page on stdout
./build/oskeldoc --out docs/std std            # a tree, one page per module
./build/oskeldoc --format json std/math.oskl   # the model, for tooling
./build/oskeldoc --format html --out docs/std std  # a semantic HTML tree
./build/oskeldoc --strict --out docs/std std   # fail on a mismatched @param
```

The text is compile-time metadata: it is not stored in the bytecode, so a
program with or without doc comments produces the same image. See
[docs/oskeldoc.md](docs/oskeldoc.md) for the tags, the JSON schema and the
warnings.

### oskelint (the linter)

`oskelint` reports suspicious but legal code. The first rule, `builtin-shadow`,
warns when a declaration replaces a builtin — legal, and the standard library
relies on it, which is why the check lives in a tool instead of the compiler:

```sh
./build/oskelint mylib.oskl      # report the diagnostics on stdout
./build/oskelint --list-rules    # the rule names
```

A lint warning exits 0; it never fails a build. See
[docs/oskelint.md](docs/oskelint.md) for the rule and where the builtin names
come from.

### oskel-fmt (the formatter)

`oskel-fmt` rewrites a source into one canonical layout. It uses the
compiler's own token stream, so it changes whitespace only: strings, escapes,
interpolations and comments survive byte for byte, and the formatted file
compiles to the same token stream as the original. The same command line is
reachable as `oskel fmt`:

```sh
./build/oskel-fmt mylib.oskl          # rewrite in place
./build/oskel-fmt --check mylib.oskl  # report the files that would change
./build/oskel-fmt - < mylib.oskl      # standard input to standard output
./build/oskel fmt mylib.oskl          # the same through the engine
```

`--check` exits `1` when a file would change, so it can gate a CI job. The
layout is idempotent; spacing around `<`/`>` and `?`/`:` is preserved because
only a parser can tell a generic call from a comparison and a ternary from an
optional type. See [docs/oskel-fmt.md](docs/oskel-fmt.md).

### oskel-lsp (the language server)

`oskel-lsp` speaks the Language Server Protocol over stdin/stdout. It publishes
the front-end compiler's parse errors, compile errors and warnings, and formats
through the same core as `oskel-fmt`, so an editor sees what the CLI sees:

```sh
oskel-lsp --stdio
```

It links no VM, no JIT and no AOT backend. Completion, hover and go-to-definition
are not implemented yet; the lifecycle, diagnostics and formatting are. See
[docs/oskel-lsp.md](docs/oskel-lsp.md) for the capability table and the Neovim
and VS Code setup.

## Usage

```text
oskel                      starts the REPL
oskel <file.oskl>          runs a script
oskel -e "<code>"          runs code from the command line
oskel -c <file.oskl>       compiles the script without running it
oskel build <file.oskl>    compiles the script to a native binary (AOT)
oskelc <file.oskl>         the same compiler without the interpreter
oskelc --list-tests <f>    lists the file's top-level @Test functions
oskel --annotations-json <f>  user annotations (declarations + uses) as JSON
oskel-fmt <file.oskl>      rewrites the file into the canonical layout
oskel-fmt --check <file>   reports the files that would change (exit 1)
oskel fmt <file.oskl>      the same formatter through the engine
oskel-lsp --stdio          starts the language server on stdin/stdout
oskelp new <dir>           creates a project (oskel.toml, src/<name>/...)
oskelp add <name> --path <dir>  adds a path dependency to oskel.toml
oskelp add <name>          adds the latest registry release (OSKEL_REGISTRY)
oskelp add <name> --version <req>  adds an explicit registry requirement
oskelp remove <name>       removes a dependency from oskel.toml
oskelp publish             publishes the package into a local registry
oskelp yank <name>         hides a published version from new selections
oskelp update [<name>]     moves registry pins to newer versions
oskelp update <name> --precise <version>  pins one registry version
oskelp outdated            shows registry updates available to the lockfile
oskelp build               builds the project to target/<name>
oskelp build -p <member>   builds one member of a [workspace]
oskelp run                 runs the project (--native for the AOT binary)
oskelp check               compiles without running
oskelp test [<filter>]     runs the tests under tests/
oskelp metadata            prints the workspace, packages and targets as JSON
oskelp clean               removes target/ and .oskel/
oskelp tree                prints the dependency tree
```

Options:

| Option | Description |
| --- | --- |
| `-h`, `--help` | Shows the help. |
| `-v`, `--version` | Shows the version. |
| `-e`, `--eval <code>` | Runs the given code. |
| `-c`, `--check` | Compiles without running; reports syntax, type and import errors. |
| `--list-tests` | Prints the top-level `@Test` function names, one per line. |
| `-o`, `--output <file>` | Output path for `build`/`oskelc`/`--list-tests` (default: the script's base name, or stdout for `--list-tests`). |
| `--target <name>` | Build target for `build`/`oskelc` (default: the host). |
| `--mode <name>` | Link mode for `build`/`oskelc` (default: `freestanding`). |
| `--link-lib <name>` | Library for the hosted link (repeatable), e.g. `SDL3`. |
| `-L`, `--library-path <dir>` | Where the hosted link finds `lib<name>.so` (repeatable). |
| `--link-object <file>` | Extra object or `ar` archive for the hosted link (repeatable). |
| `--linker <name>` | Closes a hosted build with `host` (default, `$CC`) or `own`. |
| `--emit-object` | Writes the hosted relocatable object instead of an executable. |
| `--no-jit` | Disables the JIT (development engine only). |
| `--strict-types` | Ignores a `// oskel: loose-types` marker, so CI fails on a file that still skips the signature rule (see `docs/language.md` §4.5). |
| `--loose-types` | Accepts unannotated signatures for this run, the same as the marker. |
| `--` | Marks the end of the options; the next argument is the file. |

Arguments that follow the file (or the `-e` code) are passed to the script and can be read with `args()`:

```sh
oskel greet.oskl Ada Grace
```

```oskel
for name in args() {
  print("Hello, ${name}");
}
```

### Exit codes

| Code | Meaning |
| --- | --- |
| `0` | Successful execution. |
| `64` | Command-line usage error. |
| `65` | Compile, type-check or lowering error (lexer, parser, compiler, AOT backend). |
| `66` | The file could not be read. |
| `70` | Runtime error. |
| other | Value given to `exit(code)`. |

### REPL

Running `oskel` with no arguments opens the REPL:

```text
Oskel 0.7.0 - a small scripting language written in C++
Type :help for help, :quit to exit.
oskel> let x = 21
oskel> x * 2
42
oskel> let double = n => n * 2
oskel> double(x)
42
```

- Expressions print their result in `repr` format.
- `_` holds the last evaluated value.
- The `...>` prompt means the input continues on the next line.
- A blank line cancels an incomplete input.
- The trailing `;` of each REPL entry may be omitted.
- Definitions stay in the session until `:clear` is used.

Available commands:

| Command | Description |
| --- | --- |
| `:help`, `:?` | Shows the REPL help. |
| `:quit`, `:q`, `:exit` | Leaves the REPL. |
| `:clear` | Forgets all user definitions. |
| `:load <file>` | Runs a script inside the current session. |
| `:vars` | Lists the user-defined global variables. |

## Examples

In the `examples/` directory (see `examples/README.md` for details):

| File | Contents |
| --- | --- |
| `calc.oskl` | An arithmetic expression evaluator: lexer, parser and evaluator. Builds with `oskel build`. |
| `ledger/` | A complete double-entry accounting project built with `oskelp new`: chart of accounts, journal, reports, JSON/CSV and a CLI. |
| `osklog/` | A static log/JSON/CSV query CLI: `--where`, `--select`, `--stats`, regex, globs and colored tables. |
| `mandelbrot.oskl` | The Mandelbrot set rendered as ASCII art. Builds with `oskel build`. |
| `tui_editor.oskl` | A minimal terminal text editor (interactive; hosted AOT capable on a POSIX host). |
| `ui/todo.oskl` | A polished desktop task list built with `std.ui` and `std.ui.window`; needs the bundled SDL3 and Skia bridge. |
| `hello.oskl` | Greeting and string interpolation. |
| `fizzbuzz.oskl` | Loops, conditionals and modulo. |
| `fibonacci.oskl` | Recursion and an iterative version. |
| `closures.oskl` | Closures and functions that remember state. |
| `collections.oskl` | Arrays, maps, filtering, reduction and sorting. |

```sh
oskel examples/fizzbuzz.oskl
oskel build examples/calc.oskl -o calc && ./calc
```

## The language in a minute

```oskel
// Variables: var is mutable, let is immutable, const is a compile-time constant
let name = "world";
const VERSION = "0.7.0";

// Functions and closures
fn makeCounter(): fn(): int {
  var n = 0;
  return () => {
    n += 1;
    return n;
  };
}

let counter = makeCounter();
print(counter()); // 1
print(counter()); // 2

// Conditionals and loops
if (counter() > 2) {
  print("going fast");
} else {
  print("going slow");
}

for i in 1..=3 {
  print("i = ${i}");
}

// Collections
let numbers = [1, 2, 3, 4, 5];
let evenSquares = numbers
  .filter(n => n % 2 == 0)
  .map(n => n * n);
print(evenSquares); // [4, 16]

let person = {name: "Ada", age: 36};
person.age += 1;
print("${person.name} is ${person.age} years old");
```

The full reference is in **[docs/language.md](docs/language.md)**.

## What runs where (VM vs AOT)

Oskel has two execution paths: the register-based **VM** (used by `oskel`,
`oskel -e` and the REPL) and the **AOT backend** (used by `oskel build`).
The AOT backend covers the language core and the portable standard library on
every target it emits. What varies is a property of the *target*, not of the
language: FFI needs a host, file builtins need a filesystem, and the UI backend
needs the bundled SDL3 and Skia libraries.

**Available in both:**

- Arithmetic, comparisons, logical and bitwise operators, control flow
  (`if`/`while`/`for`/`for-in`/`switch`), functions, closures, `defer`,
  `struct`, generic functions and structs, `class`, `interface`/`trait`, `enum`,
  `async fn`/`await`
  (`spawn`/`yield` scheduler, real suspension at `await`/`yield`), ranges,
  slicing and string interpolation.
- Arrays and maps (literals, indexing, `in`, `for-in`, printing, and `+` to
  concatenate two arrays), including every bound collection method: the array
  methods `push`, `pop`, `shift`, `unshift`, `insert`, `removeAt`, `slice`,
  `concat`, `join`, `contains`, `indexOf`, `map`, `filter`, `each`, `find`,
  `any`, `all`, `reduce`, `sum`, `reversed`, `clone`, `clear`, `sort` and
  `sorted`; the map methods `keys`, `values`, `entries`, `has`, `get`, `set`,
  `delete`, `clear`, `merge` and `clone`; the range methods `toArray` and
  `contains`; and all string methods.
- Every builtin `registerBuiltins` installs, including the string, array, map,
  math, error, random, pointer and file families. A builtin a target cannot
  back is rejected by name with a dedicated message and exit 65, never lowered
  into code that faults.

**Target-specific facilities:**

- `extern "C"` and `native fn` need a host, so they work with
  `oskel build --mode hosted`; a freestanding image reports the unresolved
  symbol and exits 65.
- The streaming and directory file builtins need a filesystem. They are seeded
  on Linux freestanding, Windows freestanding and hosted builds; bare metal
  rejects a use by name.
- `args()` is available where the entry point receives an argument vector:
  Linux freestanding and hosted, and Windows hosted. The freestanding Windows
  image has no command line. `memSize()` is bare-metal only.
- `std.ui` is pure Oskel and portable. `std.ui.window` needs the bundled SDL3
  and Skia bridge and therefore a hosted build.
- `std.database` is pure Oskel and portable; its drivers are host bindings.
  `std.database.sqlite` uses SQLite3 and `std.database.postgres` uses libpq:
  the VM links each library when CMake finds it, a native binary needs
  `--mode hosted --link-lib sqlite3` (or `pq`), and a freestanding image
  rejects the used symbols with exit 65. WASM has no binding for either
  driver, but the core module runs there.
- `std.sqlite` is a host binding over SQLite3: the VM links the library when
  CMake finds it, a native binary needs `--mode hosted --link-lib sqlite3`, and
  a freestanding image rejects the used symbols with exit 65. WASM has no
  binding.
- WASM imports the `oskel` host namespace (`write`, `exit`, `fail`, `time`,
  `clock`, `pcall`, `pow`, `sin`, `cos`, `tan`, `log`, `exp`); a WASM host
  supplies them. `hosts/wasm/oskel_host.mjs` is the portable host.

**Parity:**

The AOT map uses a lazy hash index, so `map.get` is O(1) like the VM. Every
VM/AOT parity fixture under `tests/native_build_*.oskl` compares the two
outputs byte for byte; remaining divergences are tracked in `docs/BACKLOG.md`.

## Cross-compilation

One host builds every AOT container. The backend and the own linker are
host-independent, so a Linux machine can emit a Windows `.exe` or a macOS
Mach-O without a C compiler, an SDK or a target sysroot:

```sh
oskel build app.oskl --target linux-x64                 # static ELF, no libc
oskel build app.oskl --target windows-x64               # PE32+, kernel32 only
oskel build app.oskl --target macos-x64 --linker own    # hosted Mach-O
oskel build app.oskl --target wasm32                    # .wasm module
```

The canonical names (`x86_64-linux-sysv`, `x86_64-windows-win64`,
`x86_64-macos-sysv`, `wasm32-freestanding-wasm`) stay accepted; the short
aliases name the same targets. `linux-x64` and `windows-x64` default to the
freestanding image: no libc, no dynamic loader, and `ldd` reports *not a
dynamic executable*. macOS has no freestanding image, so it is hosted against
libSystem; `--linker own` closes it without `$CC` and the resulting binary
carries its own ad-hoc signature. A build is deterministic: two runs over the
same source are byte-identical, which is what makes the release matrix
reproducible.

The freestanding path is fully host-independent. A *hosted* Linux link still
reads the target libc's symbols to verify them, so cross-linking a hosted Linux
image from a host without that libc is the remaining limitation; a portable CLI
does not need it.

## Bare metal (experimental)

`oskel build --target x86_64-freestanding-sysv file.oskl -o kernel.elf` emits a
**multiboot 1 kernel**: a 32-bit ELF image that a boot loader loads at 1 MiB
and enters directly, with no operating system underneath. The image opens with
a small 32-bit trampoline that builds an identity page table, turns on long
mode and installs its own 64-bit GDT, then jumps into the same 64-bit runtime
the Linux target uses — so the compiled program is byte-for-byte identical; only
the prelude differs, because a kernel has no system calls.

The bare-metal prelude reaches the outside world through the hardware:

- `oskel_write` drives the 16550 UART at COM1 directly (polling the
  line-status register), so `print` shows up on the serial line.
- `oskel_exit` masks interrupts and halts the CPU in a loop (`cli`; `hlt`).
  Under QEMU it also publishes the exit code on the `isa-debug-exit` port so a
  test can observe it; on real hardware that port write is ignored.
- `oskel_init_arena` points the bump allocator at a `.bss` region the loader
  zeroes, instead of calling `mmap`.

Run it under QEMU:

```sh
oskel build --target x86_64-freestanding-sysv hello.oskl -o hello.elf
qemu-system-x86_64 -kernel hello.elf -serial stdio -display none
```

A complete project, [`examples/baremetal-hello`](examples/baremetal-hello/README.md),
goes further: it is scaffolded with `oskelp`, reads the multiboot memory map,
CPUID, the TSC and the CMOS RTC through `asm fn` port I/O, waits for the PIT
interrupt and prints a boot report over COM1.

The same image boots from GRUB or Limine with a multiboot entry. The whole
language core that builds for Linux builds here too — the two share the
lowering and the embedded runtime; the divergences in
[What runs where](#what-runs-where-vm-vs-aot) apply unchanged. The end-to-end
boot is exercised by `tests/bare_metal_test.cpp` when `qemu-system-x86_64` is on
`PATH`.

The prelude reports CPU *exceptions* (it installs an IDT and prints a trace
before halting) and now *services* the timer: it remaps the 8259 PIC onto
vectors 0x20-0x2F, programs the 8254 PIT at 100 Hz, unmasks only IRQ0 and
enables interrupts (`sti`) once the IDT and the PIC are ready. The timer
handler acknowledges the PIC and returns with `iretq` — a real interrupt
service loop, kept separate from the fatal fault handler. The tick count is
kernel state (the handler is silent per tick); after 500 ticks a program that
never returns gets one `tick limit` line and a dedicated exit code. The design
lives in
[docs/bare-metal-interrupts-design.md](docs/bare-metal-interrupts-design.md).

## WebAssembly (experimental)

`oskel build --target wasm32-freestanding-wasm file.oskl -o app.wasm` emits a
**WebAssembly module** from the same bytecode the VM and the x86-64 backend
consume. It is a new backend behind the `Target` descriptor
(`Target::wasm32()`), not a different compiler: the language, the type checker
and the lowering pipeline are shared, and only the emitter differs.

The module imports one host namespace, `oskel`:

```wat
(import "oskel" "write" (func (param i32 i32 i32) (result i32)))  ;; fd, ptr, len
(import "oskel" "exit"  (func (param i32)))                       ;; exit code
(import "oskel" "fail"  (func (param i32 i32)))                   ;; runtime error
(import "oskel" "time"  (func (result i64)))                      ;; epoch second
(import "oskel" "clock" (func (result f64)))                      ;; monotonic second
(import "oskel" "input" (func (param i32 i32) (result i32)))     ;; prompt, line
(import "oskel" "argc"  (func (result i32)))                     ;; argument count
(import "oskel" "arg"   (func (param i32) (result i32)))         ;; argument string
(import "oskel" "pcall" (func (param i32 i32 i32 i32 i32 i32) (result i32)))
(import "oskel" "pow"   (func (param f64 f64) (result f64)))
;; sin, cos, tan, log and exp have the same (f64) -> f64 shape.
(export "_start" (func))
```

A host supplies them. `hosts/wasm/oskel_host.mjs` is the portable reference
host; `tests/run_wasm.cjs` is its Node CLI:

```sh
oskel build --target wasm32-freestanding-wasm hello.oskl -o hello.wasm
node tests/run_wasm.cjs hello.wasm
```

`hosts/wasm/browser.html` runs the same module in a browser, and
`hosts/wasm/wasi.mjs` implements the streams and clocks through
`wasi_snapshot_preview1`. `input` and `args` are host imports too: the host
returns a string block allocated through `__oskel_alloc`, and `readLine`
reports end of input as `nil`; the WASI adapter reads stdin with `fd_read`.
`pcall` is a host trampoline: the host calls the exported `__oskel_invoke`
inside a `try`, and `fail` throws the runtime error back to it, so only the
tried call unwinds.

The value model is the AOT one — a `(tag, payload)` pair of `i64` per register —
so tags, string layout, closure layout and the semantics of every operator
match the x86-64 backend. Strings, ranges, closures/upvalues, error values,
arrays and maps (indexing, iteration, structural equality, `str`/`repr`),
slicing, variadic functions, control flow, the portable builtins and the
array/map/string *methods* (`.push`, `.map`, `.split`, ...) work;
`std/json`, `std/datetime`, `std/collections`, `std/path`, `std/csv`,
`std/hash`, `std/glob`, `std/uuid`, `std/url`, `std/cli`, `std/log`,
`std/semver`, `std/toml`, `std/terminal`, `std/mem`, `std/math`, `std/sql`,
`std/database` and `std/regex` build and agree with the VM byte for byte
(`std/thread` is VM-only
under WASM), and `double` printing is the same shortest round-trip form. A
builtin with no WASM body is seeded as a closure that raises a clear runtime
error when called. The remaining gaps are listed in
[DEVELOPMENT.md](DEVELOPMENT.md) PHASE 9 and `docs/BACKLOG.md` §6.

## Tests

The simplest way to run everything (all `.oskl` scripts, the error cases, the
examples and both C++ suites) is CTest:

```sh
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake
ctest --test-dir build-cmake --output-on-failure
```

With a multi-config generator (for example Visual Studio) add
`-C Release` to the `ctest` invocation. The same tests are available through
the helper scripts below.

Windows:

```bat
powershell -ExecutionPolicy Bypass -File tests\run.ps1
powershell -ExecutionPolicy Bypass -File tests\run_compiler.ps1
powershell -ExecutionPolicy Bypass -File tests\run_vm.ps1
powershell -ExecutionPolicy Bypass -File tests\run_gc.ps1
```

Linux, macOS or MSYS2:

```sh
./tests/run.sh
./tests/run_compiler.sh
./tests/run_vm.sh
./tests/run_gc.sh
```

The positive tests use `assert` and `assertEq`; a script exits with a non-zero code if any assertion fails. The tests in `tests/errors/` check compile-time and runtime errors: they declare the expected exit code on their first line with `// expect-exit: N`. The bytecode compiler tests (`compiler_test.cpp`) verify the instruction sequence, the constant pools, the `nil`/boolean literals, the unary, increment/decrement and compound operators, the comparisons, the `if`/`while`/`for` jumps with backpatching, the local slots and the rejection of assignments to immutable `let` bindings. The VM tests (`vm_test.cpp`) compile snippets to bytecode and check the execution of integer and float arithmetic, `%`, `**`, comparisons, unary operators, globals, strings, compound assignment, `if`/`else`, loops, `break`/`continue`, block shadowing, bitwise operators, `&&`/`||` short-circuiting, the ternary operator and runtime errors.

## Benchmarks

`benchmarks/` holds a small suite -- recursion, array growth and string
building -- written once per language, compared against the VM's output before
anything is timed, and run against C, CPython, Node, Lua and LuaJIT:

```sh
python3 benchmarks/run.py
```

It measures Oskel four ways: the VM with and without its JIT, the native binary
`oskel build` emits and the WebAssembly module. The last recorded run and the
method are in **[docs/benchmarks.md](docs/benchmarks.md)**; the harness details
are in [benchmarks/README.md](benchmarks/README.md). It is a developer tool, not
a CI gate.

## Limitations and roadmap


Current limitations:

- Dynamic typing. The product model is Lua's: source code is always compiled to bytecode and run on the VM. The CLI and the REPL both compile to bytecode and run on the register-based VM; the AST is never executed.
- The development engine (`oskel`) also ships an **experimental JIT** for a narrow integer subset: a *leaf* function whose body only manipulates `nil`/`bool`/`int` is compiled to native x86-64 the first time it is called. A compile-time optimizer folds constants and applies them as machine immediates (`i * 2` becomes one `shl`), a comparison that only feeds the branch after it becomes `cmp; jcc`, and a web-based register allocator with copy coalescing gives each value its own register (a copy whose ends do not interfere disappears, and a slot only keeps its stack slot when the seven-register pool runs out), so a tight integer loop runs about 420x faster than the interpreter and within ~1.08x of a hand-written `-O2` C++ loop. Everything else keeps running on the interpreter, so results never change. It is a development-engine feature only: `oskel build` and the generated binary never contain it (`oskel --no-jit` disables it).
- A class may extend one parent (`extends`) and call it with `super(...)`/`super.method(...)`; multiple inheritance is not supported, and composition remains the alternative. A `struct` (data only, no methods) is a named map shape checked at compile time. A `class` (fields plus methods, PHASE 6.8) is the method-carrying form: it is parser sugar over a map plus closures capturing an explicit `self`, instantiated by calling the class name (no `new`). Inheritance (PHASE 12.3) is compile-time metadata over the same map shape, so it needs no new opcode and works on the VM, the AOT backend and WASM. An `interface` or `trait` (PHASE 12.1) declares a compile-time contract, with optional default method bodies, and `class ... implements ...` validates it; there is no runtime interface value. An interface can be imported like an enum (PHASE 12.2): selective and wildcard imports expose its name, a qualified import exposes `alias.Interface`.
- There is no `try`/`catch` *statement* or catchable exceptions. Errors are values: `error(message, code?)` builds a first-class error value and `isError(value)` detects it. `pcall(fn, ...)` turns a raised runtime error into a `{ok, value, error}` map instead of aborting. Two operators work on error values: `try expr` propagates one to the caller (Rust's `?`) and `expr catch default` recovers locally (Zig's `catch`). `panic()` is for unrecoverable errors.
- Modules use Java-style `import` (`import std.math;`, `import std.math.*;`, `import std.math as m;`, `import { sqrt } from std.math;`) with compile-time conflict detection for `.*` and a reserved `std.` prefix. There is no `require`; modules are loaded eagerly and a cyclic import is a compile error.
- There are no default parameters. `switch` on literals and integer ranges is supported, with no fallthrough, and so is the post-test loop `do { ... } while (cond);`.
- `defer { ... }` runs a block when its scope exits, in LIFO order, on fall-through, `return` and `break`/`continue` alike; it compiles to no new opcode.
- Optional types and nullability are compile-time only and are erased before the bytecode; a union (`T | E`) has no C representation, so it is rejected in `extern "C"`/`native fn` signatures and struct fields.
- FFI **callbacks** use a small x86-64 closure stub in the development engine and in the hosted AOT backend, available on both x86-64 ABIs (System V on Linux and x86-64 macOS, Microsoft x64 on Windows). On arm64 a callback declaration is rejected with a clear compile-time message.
- Map keys are always strings. Map literals accept identifier, string, scalar (`int`, `true`, `false`, `nil`) and computed `[expr]` keys; non-string keys are canonicalized to their string form.
- The body of `if`, `while`, `for` and `for-in` may be a block or a single statement without braces; a brace-less body is wrapped in a block, so its bytecode and scoping match the brace form. `switch` arms always require braces.
- Slicing syntax works for strings and arrays (`s[1:3]`, `a[2:]`, `a[:-1]`), with negative bounds counted from the end and an optional step (`a[::2]`, `a[::-1]` reverses); `substr`/`slice` remain available.
- `upper` and `lower` apply the Unicode simple case mapping; `trim*` and word splitting still treat ASCII whitespace as whitespace.
- The maximum call depth is 100000; interpreted frames live on the heap, so the guard is a runaway-recursion backstop rather than a small fixed stack limit.
- Memory is managed with reference counting plus a cycle collector (`src/core/gc.h`) that reclaims unreachable cycles, including a bound native method stored in its own receiver (`a.f = a.push`).

Ideas for future versions:

- Completing the remaining AOT targets and container work (PHASE 7/10):
  the portable language and library surface already compiles to native code.
- User-defined methods on structs.
- Better Unicode support (grapheme clusters and locale-aware case mapping).
- More tooling: a debugger.

Editor support: a VS Code extension lives in [`editors/vscode`](editors/vscode)
and a NetBeans module in [`editors/netbeans`](editors/netbeans). Both use the
same TextMate grammar, so the two editors highlight the language identically,
both run `oskel-lsp` for completion, live diagnostics and navigation, both
format with the engine's own `oskel fmt` rather than with a formatter of their
own, and both run the focused program in the editor and show what it prints.

## Releases

**0.7.0 is the current release.** Prebuilt packages are published on the
[releases page](https://github.com/yasmramos/Oskel/releases):

| Platform | Asset |
| --- | --- |
| Linux | `oskel-linux-x64.tar.gz`, `.deb`, `.rpm` |
| Windows | `oskel-windows-x64.zip`, `oskel-windows-x64-setup.exe` |
| macOS | `oskel-macos-arm64.tar.gz`, `.pkg`, `.dmg` |
| Editor | `oskel-vscode.vsix` |
| Editor (NetBeans) | `org-netbeans-modules-oskel.nbm` |

The Windows setup defaults to a machine-wide install under Program Files and
offers a per-user install that needs no elevation. It can add Oskel to the
chosen PATH, associate `.oskl` files and add a desktop shortcut.

Every release also ships a `SHA256SUMS` file; verify a download with
`sha256sum -c SHA256SUMS`. The changelog for each version is in
[`CHANGELOG.md`](CHANGELOG.md), and the maintainer checklist is in
[`docs/RELEASING.md`](docs/RELEASING.md).

`oskel build` is the AOT entry point. A separate host compiler, `oskelc`,
ships beside it: it links the front end and the AOT backend without the VM or
the JIT, so a compiled program carries no interpreter. Both call the same
`buildBinary` pipeline, so they emit the same image.

## Contributing

The build, test and builtin-addition workflow lives in
[`CONTRIBUTING.md`](CONTRIBUTING.md). The language specification and the
development phases are in [`DEVELOPMENT.md`](DEVELOPMENT.md), and the git
workflow and commit format are in [`CONVENTIONS.md`](CONVENTIONS.md).

## License

Distributed under the **MIT** license. See [LICENSE](LICENSE).

---

Made with C++17, with no external dependencies.
