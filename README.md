[![Ask DeepWiki](https://deepwiki.com/badge.svg)](https://deepwiki.com/yasmramos/Oskel)

# Oskel Programming Language

Oskel is a small, dynamically typed language that runs the same source on a
bytecode VM, as a freestanding native binary, as a WebAssembly module and on
bare metal -- no runtime to install. It ships a real declarative UI toolkit
(`std.ui`, drawn through SDL3 and Skia), real OS threads, `async`/`await`, a
package manager and a language server, so a desktop app, a command-line tool
and a browser demo are one language and one toolchain instead of four.

![The std.ui widget gallery running natively](examples/ui/screenshots/gallery.png)

*`examples/ui/gallery.oskl`, a `std.ui` widget gallery running natively.*

![The same widget tree in a browser](examples/ui/browser/screenshots/gallery.png)

*The same widget tree through WebAssembly in Chromium
(`examples/ui/browser/gallery.oskl`). One source, two hosts: SDL3 and Skia on
the desktop, the DOM and Canvas 2D in the browser.*

## Install and run

**Try it first, without installing anything** — the gallery above compiled to
WebAssembly, in the browser: <https://yasmramos.github.io/Oskel/>.

Linux: `.deb`/`.rpm` · Windows: `.zip`, or the setup `.exe` · macOS: the
`.pkg` — all on the [releases page](https://github.com/yasmramos/Oskel/releases).

```sh
oskel examples/hello.oskl                  # run a script on the VM
oskel -e 'print("Hello, world!")'          # or a one-liner
oskel build examples/hello.oskl -o hello   # a standalone static binary
./hello                                    # no runtime, no libc
```

From a checkout, `./build.sh` (`build.bat` on Windows) builds the engine and
the eight tools that ship beside it:

```sh
./build.sh && ./build/oskel examples/hello.oskl
```

Building, the REPL, the command line, exit codes, a first project with
`oskelp` and the examples are in **[Getting started](docs/getting-started.md)**.
The executables are in [docs/tools.md](docs/tools.md).

## Why Oskel

One source, four destinations, with the compiled output checked byte for byte
against the VM on every target (`tests/native_build_*.oskl`). That is the whole
idea; the rest is what it buys you against the neighbours:

| Against | What is different |
| --- | --- |
| **Lua** | The same register-bytecode philosophy, but signatures are typed and checked at compile time, and the type information survives into the compiled artifact instead of being a comment. `enum`, `struct`, `class` and `interface` are compile-time metadata over the same map-and-closures runtime, so they cost no new opcode. |
| **Python** | `oskel build` emits a static binary, and the spread in [docs/benchmarks.md](docs/benchmarks.md) says where that pays: on a 20 000 000-iteration integer loop (`arith`) the image takes 6-12 ms against ~2.3 s for CPython 3.13, while `fib`, whose every step is a dynamic call, takes 16-38 ms against ~107 ms — a factor of a few, not of hundreds. Process startup is 0.3 ms against ~12 ms, both measured as a whole process. Nothing is installed on the target, and real OS threads have no GIL. |
| **JavaScript** | No runtime to ship and no `node_modules` to resolve: the standard library is part of the language, and the same module runs on Node, in a browser, as a native binary and on bare metal. Errors are values, not thrown exceptions. |
| **Zig** | Dynamic values with automatic memory — a bump arena plus a mark-and-sweep collector — while `oskel build` still emits a freestanding image, so there is no allocator to thread through your functions. `asm fn` is there for port I/O and bare-metal work. |
| **C** | A C library is callable without writing the signatures by hand (`bindgen` reads the header), and the engine writes its own ELF, PE and Mach-O (`oskelld`), so a static binary needs no build system at all. The engine is C++17 with no external dependencies. |

And what it is **not**: not a systems language replacing C or Rust (memory is
managed, every value is boxed), not stable yet (0.x, see [Status](#status)), and
not finished on every target (WebAssembly and bare metal are experimental; the
remaining gaps are in [docs/BACKLOG.md](docs/BACKLOG.md) §6).

## The language in a minute

```oskel
// Variables: var is mutable, let is immutable, const is a compile-time constant
let name = "world";
const VERSION = "0.8.0";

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

A `class` is the method-carrying form of the same value (a map plus closures),
instantiated by calling the name, and an `interface` is the contract it can be
checked against:

```oskel
interface Shape {
  fn area(): double;
}

class Circle implements Shape {
  var radius: double;

  fn init(radius: double) {
    self.radius = radius;
  }

  fn area(): double {
    return 3.14159 * self.radius * self.radius;
  }
}

let shapes: Shape[] = [Circle(1.0), Circle(2.0)];
for shape in shapes {
  print(shape.area());
}
```

The full reference is in **[docs/language.md](docs/language.md)**.

Two rules catch a Python or Lua programmer first, and both are compile-time
errors rather than surprises: only `nil` and `false` are falsy (`0`, `""` and
`[]` are truthy), and a `fn` must spell out its parameter and return types —
`any` is how you ask for a dynamic one.
[Coming from Python, Lua or JavaScript](docs/porting-from-python-lua-js.md)
covers those and the rest of the translation table.

## One source, four destinations

| Destination | Command | What you get |
| --- | --- | --- |
| **VM** | `oskel app.oskl` | The development loop, the REPL and the JIT; no build step. |
| **Native** | `oskel build app.oskl` | A static ELF/PE with no libc and no dynamic loader. `--target windows-x64`, `macos-x64`, `macos-arm64` or `linux-arm64` cross-compiles from any host, and `--mode hosted` links the C library and your own objects. |
| **WebAssembly** | `oskel build app.oskl --target wasm32` | A `.wasm` module from the same bytecode, with a host namespace for streams, clocks, input and the transcendentals; `hosts/wasm/` holds the Node, browser and WASI hosts. |
| **Bare metal** | `oskel build app.oskl --target x86_64-freestanding-sysv` | A multiboot kernel that boots with no operating system underneath and prints over COM1. |

A build is deterministic: two runs over the same source are byte-identical.
The full matrix — what each target can back, and why — is in
**[docs/portability.md](docs/portability.md)**.

## What you get

- **Typed, still dynamic.** Every `fn` spells out its parameter and return
  types, `any` is the one dynamic type, and locals are inferred; nullable
  `T?`, unions `T | E` and the null-safe `?.`, `??`, `!!` are checked at
  compile time. Nothing is erased from the artifact: the declared types ride on
  the compiled proto.
- **Declarations that cost no opcode.** `struct`, generic functions and structs
  (`fn identity<T>(x: T): T`), `class` with `extends`/`super`,
  `interface`/`trait` with default bodies, and `enum` — all compile-time
  metadata over maps and closures, so the VM, the AOT backend and WebAssembly
  agree by construction.
- **Errors as values.** `error(msg, code?)`, `isError`, `pcall`, `try expr`
  (Rust's `?`) and `expr catch default` (Zig's `catch`); `panic()` only for the
  unrecoverable.
- **Real concurrency.** `async`/`await` with `spawn`/`yield` and a scheduler
  written in Oskel, plus real OS threads (`std.thread`) with `Mutex`,
  `Channel`, `Atomic`, `Condition` and `RwLock` — the VM has no GIL.
- **A standard library that ships with the language**: `std.json`, `csv`,
  `toml`, `ini`, `xml`, `regex`, `glob`, `url`, `uuid`, `semver`, `datetime`,
  `decimal`, `bytes`, `encoding` (base32/85, punycode), `compress`/`zstd`/
  `tar`/`zip`, `mem`, `math`, `hash`, `strings`, `path`, `log`, `cli`,
  `terminal`, `net`, `http` (client, server, cookies, MIME, TLS), `sql`,
  `database` (SQLite and PostgreSQL drivers), `fs`, `io`, `os`, `collections`
  (the classic containers, ordered, concurrent and persistent), `stats`, `rand`
  and `test`.
- **A declarative UI toolkit.** `std.ui` builds a widget tree, lays it out and
  emits a display list; `std.ui.window` paints it through SDL3 and Skia, and
  the same tree renders through Canvas 2D in the browser.
- **C interop without hand-written signatures.** `bindgen` turns a header into
  an `extern "C"` module, `bindgen --cxx` generates a C++ bridge, `cfn` and
  `dlopen` bind a library at run time, and `oskelld` links the result.
- **Annotations with processors.** `@interface`/`@Route` are validated at
  compile time, exported as JSON, and a processor declared in `oskel.toml`
  generates the modules the compiler then imports.
- **Tooling in the box.** `oskelp` (manifest, lockfile, dependencies,
  workspaces, a content-checked build cache and `.oskpkg` packages),
  `oskeldoc` (renders `/** */` as Markdown, HTML or JSON), `oskelint`,
  `oskelv` (verifies a compiled image and checks it against a capability
  policy), `oskel-fmt`, `oskel-lsp` and `bindgen`.
- **Locatable failures.** Diagnostics carry file, line, column, the source
  snippet and a bounded stack trace — in the interpreter *and* in a compiled
  image, where the position is published into hidden globals before the
  instruction runs.

The full inventory, group by group, is in **[docs/features.md](docs/features.md)**.

## Examples

In the `examples/` directory (see [`examples/README.md`](examples/README.md) for
details):

| File | Contents |
| --- | --- |
| `hello.oskl` | Greeting and string interpolation. |
| `fizzbuzz.oskl` | Loops, conditionals and modulo. |
| `calc.oskl` | An arithmetic expression evaluator: lexer, parser and evaluator. Builds with `oskel build`. |
| `collections.oskl` | Arrays, maps, filtering, reduction and sorting. |
| `mandelbrot.oskl` | The Mandelbrot set rendered as ASCII art. Builds with `oskel build`. |
| `tui_editor.oskl` | A minimal terminal text editor (interactive; hosted AOT capable on a POSIX host). |
| `ui/todo.oskl` | A polished desktop task list built with `std.ui` and `std.ui.window`. |
| `ui/gallery.oskl` | The widget gallery in the screenshots above. |
| `ledger/` | A double-entry accounting project built with `oskelp new`: chart of accounts, journal, reports, JSON/CSV and a CLI. |
| `osklog/` | A static log/JSON/CSV query CLI: `--where`, `--select`, `--stats`, regex, globs and colored tables. |
| `baremetal-hello/` | A multiboot kernel: memory map, CPUID, TSC, the CMOS RTC and the PIT interrupt, reported over COM1. |

```sh
oskel examples/fizzbuzz.oskl
oskel build examples/calc.oskl -o calc && ./calc
```

## Limitations and roadmap

The numbered, item-level backlog is [`docs/BACKLOG.md`](docs/BACKLOG.md); this
is the shape of it.

Shipped:

- [x] One front end, three destinations: the register VM, the x86-64 AOT
  backend (freestanding, hosted and bare metal) and WebAssembly.
- [x] The declarative UI toolkit (`std.ui`) over SDL3 and Skia, and the same
  widget tree in a browser (see the two screenshots above).
- [x] Real OS threads with `Mutex` and `Channel`, and `async`/`await`.
- [x] The project's own linker (`--linker own`) for ELF, PE and Mach-O.
- [x] Package manager (`oskelp`), documentation generator (`oskeldoc`),
  linter (`oskelint`), image verifier (`oskelv`), formatter (`oskel fmt`) and
  language server.

Next:

- [ ] **Parity before new surface.** The VM and the x86-64 AOT backend define
  the language today. WebAssembly is closing the last host-backed gaps and
  arm64 is on the CLI now (`--target macos-arm64`, hosted) with the rest of the
  `Core` builtin catalogue, non-string map keys and source positions still to
  come. A feature that does not run on all three engines is unfinished.
- [ ] Completing the remaining AOT targets and container work (PHASE 7/10).
- [ ] User-defined methods on structs.
- [ ] Better Unicode support (grapheme clusters and locale-aware case mapping).
- [ ] More tooling: a debugger.

The runtime is a register VM with reference counting and a cycle collector; the
development engine also ships an experimental JIT for one narrow integer subset,
which never reaches a compiled binary. The full list of current limitations —
dynamic typing, no multiple inheritance, no default parameters, no catchable
exceptions, FFI callbacks on arm64 — is in
[docs/language.md](docs/language.md) §16.

## Status

Version **0.8.0**. The language is functional and covered by a test suite (VM
scripts, diagnostic fixtures, AOT/WASM parity fixtures, C++ unit tests and
FileCheck), but it is not yet considered stable or complete: the major version
is `0`, so the language surface and the bytecode contract may still change
between minor versions.

- The changelog per release is [CHANGELOG.md](CHANGELOG.md).
- If you are here to change the engine rather than use it, start with
  [docs/start-here.md](docs/start-here.md) and then
  [docs/architecture.md](docs/architecture.md): the value model, the runtime
  contract, the module ABI and the portability strategy in one place.

## Documentation

| Page | What it covers |
| --- | --- |
| [Getting started](docs/getting-started.md) | Install, build, run, the REPL, a first project. |
| [Language reference](docs/language.md) | Syntax and semantics implemented by the compiler and the VM. |
| [Oskel by Feature](docs/tutorial.html) | The language, example by example. |
| [Features](docs/features.md) | The whole surface, by area. |
| [Portability](docs/portability.md) | VM, native, WebAssembly and bare metal; what each target backs. |
| [Tools](docs/tools.md) | The nine shipped executables. |
| [Architecture](docs/architecture.md) | Value model, runtime contract, module ABI and portability strategy. |
| [Benchmarks](docs/benchmarks.md) | Median process times against C, Rust, Go, Java, Python, Node and Lua. |
| [Documentation index](docs/README.md) | Every page, grouped. |

## Releases

Prebuilt packages are on the
[releases page](https://github.com/yasmramos/Oskel/releases):
`oskel-linux-x64.tar.gz`, `.deb` and `.rpm`; `oskel-windows-x64.zip` and
`-setup.exe`; and `oskel-macos-arm64.tar.gz`, `.pkg` and `.dmg`. Every release
ships a `SHA256SUMS` file; verify a download with `sha256sum -c SHA256SUMS`. The
maintainer checklist is [docs/RELEASING.md](docs/RELEASING.md).

## Contributing

The build, test and builtin-addition workflow lives in
[`CONTRIBUTING.md`](CONTRIBUTING.md). The language specification and the
development phases are in [`DEVELOPMENT.md`](DEVELOPMENT.md), and the git
workflow and commit format are in [`CONVENTIONS.md`](CONVENTIONS.md). The test
layers and the command to run each are in [docs/testing.md](docs/testing.md).

## License

Distributed under the **MIT** license. See [LICENSE](LICENSE).

---

Made with C++17, with no external dependencies.
