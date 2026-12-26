# Getting started

From a release package or a fresh checkout to a running Oskel program, a
native binary and a REPL session. The reference material for the command line
is in [language.md](language.md) §15; the tools that ship beside the engine
are in [tools.md](tools.md).

## Requirements

- A C++17 compiler: `g++`, `clang++` or MSVC.
- `cmake` 3.15 or newer (optional, only if you prefer building with CMake).
- On Windows it has been tested with **llvm-mingw** (clang 21 with the `g++` interface).

A release package needs none of these: the engine ships compiled, and
`std.ui` needs no separate SDL3 or Skia install.

## Install a release

Prebuilt packages are on the
[releases page](https://github.com/yasmramos/Oskel/releases):

| Platform | Asset |
| --- | --- |
| Linux | `oskel-linux-x64.tar.gz`, `.deb`, `.rpm` |
| Windows | `oskel-windows-x64.zip`, `oskel-windows-x64-setup.exe` |
| macOS | `oskel-macos-arm64.tar.gz`, `.pkg`, `.dmg` |

The Windows setup defaults to a machine-wide install under Program Files and
offers a per-user install that needs no elevation. It can add Oskel to the
chosen PATH, associate `.oskl` files and add a desktop shortcut.

Every release also ships a `SHA256SUMS` file; verify a download with
`sha256sum -c SHA256SUMS`. The changelog for each version is in
[`CHANGELOG.md`](../CHANGELOG.md), and the maintainer checklist is in
[RELEASING.md](RELEASING.md).

The engine is `bin/oskel` plus `share/oskel/std/*.oskl`; the standard library
is found relative to the executable, so an unpacked archive works with no
environment variable.

## Build from source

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

`bindgen`, `oskelp` and `oskeldoc` are part of that build as hosted images
compiled by the engine. `-DOSKEL_NATIVE_TOOLS=OFF` selects the old VM
bootstrap instead; it exists for a host the hosted backend cannot emit for
(arm64 macOS today), and the rest of the suite does not depend on it.

The released SDK bundles SDL3 and Skia, so `std.ui` needs no separate install.
A source build that wants the window backend can fetch the same pair with
`cmake -P tools/prepare_ui_deps.cmake`; CMake then finds both through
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

# the Oskel tools, compiled to hosted images by the engine and the own linker
OSKEL_MODULE_ROOT="$PWD/tools/bindgen/src" ./build/oskel build \
    tools/bindgen/src/bindgen/main.oskl --mode hosted --linker own -o build/bindgen
OSKEL_MODULE_ROOT="$PWD/tools/oskelp/src" ./build/oskel build \
    tools/oskelp/src/oskelp/main.oskl --mode hosted --linker own -o build/oskelp
OSKEL_MODULE_ROOT="$PWD/tools/oskeldoc/src" ./build/oskel build \
    tools/oskeldoc/src/oskeldoc/main.oskl --mode hosted --linker own -o build/oskeldoc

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
`oskeldoc`, `oskelint`, `oskel-fmt`, `oskel-lsp`). The three Oskel tools are
images the engine compiles, not C++ bootstraps: they do not start the VM.

## Your first program

```oskel
fn greet(name: string): string {
  return "Hello, ${name}!";
}

for language in ["C++", "Oskel"] {
  print(greet(language));
}
```

```sh
./build/oskel hello.oskl          # run it on the VM
./build/oskel -e 'print(6 * 7)'   # or run a one-liner
./build/oskel build hello.oskl -o hello && ./hello
```

The file above is a script: it runs from top to bottom. The same program as a
`main` is called automatically, with no `main();` line:

```oskel
fn greet(name: string): string {
  return "Hello, ${name}!";
}

fn main(): void {
  for language in ["C++", "Oskel"] {
    print(greet(language));
  }
}
```

Both styles are valid: a file with a top-level `fn main` runs its top-level
statements first and then `main`; a file without one is a script
([language.md](language.md) §1.1).

`oskel build` emits a self-contained static executable: no libc, no runtime to
install, and `ldd` reports *"not a dynamic executable"*. A separate host
compiler, `oskelc`, ships beside it: it links the front end and the AOT backend
without the VM or the JIT, so a compiled program carries no interpreter. Both
call the same pipeline and emit the same image.

## The command line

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
oskel fmt <file.oskl>      the same formatter, to stdout (add -w to rewrite)
oskel-lsp --stdio          starts the language server on stdin/stdout
oskelp new <dir>           creates a project (oskel.toml, src/<name>/...)
oskelp add <name> --path <dir>  adds a path dependency to oskel.toml
oskelp add <name> --git <url>   adds a Git repository as a library
oskelp add <name>          adds the latest registry release (OSKEL_REGISTRY)
oskelp add <name> --version <req>  adds an explicit registry requirement
oskelp remove <name>       removes a dependency from oskel.toml
oskelp package             builds target/<name>-<version>.oskpkg (alias pkg)
oskelp publish             publishes the package into a local registry
oskelp yank <name>         hides a published version from new selections
oskelp update [<name>]     moves registry pins to newer versions
oskelp update <name> --precise <version>  pins one registry version
oskelp outdated            shows registry updates available to the lockfile
oskelp search [<text>]     lists registry packages (a Git URL is supported)
oskelp info <name>         lists a package's published versions
oskelp build               builds a hosted binary to target/<name>
oskelp build -p <member>   builds one member of a [workspace]
oskelp run                 runs the project (--native for the AOT binary)
oskelp check               compiles without running
oskelp test [<filter>]     runs the tests under tests/
oskelp metadata            prints the workspace, packages and targets as JSON
oskelp fmt [--check]       formats the package's .oskl sources (or reports them)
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
| `--` | Marks the end of the options; the next argument is the file. |

Arguments that follow the file (or the `-e` code) are passed to the script and
can be read with `args()`:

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

## The REPL

Running `oskel` with no arguments opens the REPL:

```text
Oskel 0.8.0 - a small scripting language written in C++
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

## A project with `oskelp`

`oskelp` is the Cargo-style project layer: a manifest (`oskel.toml`), a
lockfile, dependency resolution and `build`/`run`/`test`/`bench`. The
implementation is an Oskel program in `tools/oskelp/src`; the executable is
that program compiled to a hosted image. From a build tree where `build/` is
not on `PATH`, export the engine it drives first:

```sh
export OSKEL="$PWD/build/oskel" OSKELC="$PWD/build/oskelc"
./build/oskelp new hello
cd hello
../build/oskelp run            # the VM, for the fast development loop
../build/oskelp test           # the @Test functions under tests/
../build/oskelp build          # target/hello, the native binary
../build/oskelp add text       # the latest registry release
../build/oskelp add utils --git https://example.com/utils --tag v0.1.0
```

The whole workflow, the manifest, workspaces and the registry layout are in
[oskelp.md](oskelp.md).

## Examples to run

In the `examples/` directory (see [`examples/README.md`](../examples/README.md)
for details):

| File | Contents |
| --- | --- |
| `hello.oskl` | Greeting and string interpolation. |
| `fizzbuzz.oskl` | Loops, conditionals and modulo. |
| `calc.oskl` | An arithmetic expression evaluator: lexer, parser and evaluator. Builds with `oskel build`. |
| `collections.oskl` | Arrays, maps, filtering, reduction and sorting. |
| `ui/todo.oskl` | A polished desktop task list built with `std.ui` and `std.ui.window`; needs the bundled SDL3 and Skia bridge. |
| `ui/gallery.oskl` | The widget gallery in the screenshots on the front page. |
| `ledger/` | A complete double-entry accounting project built with `oskelp new`. |
| `osklog/` | A static log/JSON/CSV query CLI with `--where`, `--select`, `--stats`, regex and globs. |
| `baremetal-hello/` | A multiboot kernel that reads the memory map, CPUID and the RTC and prints a boot report over COM1. |

```sh
oskel examples/fizzbuzz.oskl
oskel build examples/calc.oskl -o calc && ./calc
```

## Next steps

- [Language reference](language.md) — syntax and semantics.
- [Oskel by Feature](tutorial.html) — the same language, example by example.
- [The language in a minute](../README.md#the-language-in-a-minute) — one page
  of syntax on the front page.
- [Native CLI tutorial](tutorial-cli.md) and [window tutorial](tutorial-ui.md).
- [What runs where](portability.md) — the VM, native, WebAssembly and bare
  metal, and what each target can back.
