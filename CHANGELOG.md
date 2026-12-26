# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).
While the major version is `0`, the language surface and the bytecode contract
may change between minor versions.

## [Unreleased]

## [0.8.0] - 2026-12-26

### Changed
- **A `WebView`'s sandbox is enforced instead of recorded.** `withSandbox(true)`
  was a field of the `webview` command that no backend read: the toolkit was
  created the same way with it on or off, so the default the widget advertises
  was a claim nothing checked. `oskel_webview_create` now takes the policy,
  because confinement is what the toolkit object is built for — WebKitGTK gets
  an ephemeral `WebKitWebContext` (and its file-access settings off), `WKWebView`
  a non-persistent `WKWebsiteDataStore` and a read access scoped to the source's
  own directory. The guarantee set is fixed and small (`script`, `ui`,
  `dialogs`, `files`, `storage`); `script` and `ui` are the core every backend
  enforces, and a backend that cannot express one of the rest reports it by name
  through the new `oskel_webview_sandbox_gaps` (Windows: `dialogs`, `files`,
  `storage`) instead of claiming it. `std.internal.webview.sandboxGaps()` wraps
  the probe and the native sink warns once on stderr, and a policy change on an
  entry now retires the view and creates a new one rather than reconfiguring a
  live page.
- **One hexadecimal table, not sixteen copies of it.** `std.bytes`,
  `std.net`, `std.uuid`, `std.regex`, `std.url`, `std.xml`, `std.json`,
  `std.http.client`, `std.http.server`, `std.http.message`,
  `std.database.postgres`, `std.toml`, `bindgen`'s lexer and text helpers and
  the LSP each spelled the same nibble decode out by hand — a string
  comparison, an `ord` comparison or `0x30`-style codes depending on the file,
  and two of them misnamed into the bargain (`_digitValue` in `std.toml` and in
  the bindgen lexer decoded hex, not decimal). They now ask
  `std.ctype.hexValue` for a character or `std.ctype.hexValueOf` for a code
  point, the shape the byte-oriented chunked framing needs; `std.xml` keeps its
  own panic message and `std.json` its `nil` guard, both over the shared table,
  and `bindgen`'s `text.oskl` keeps only the C-identifier shape while its
  character classes come from `std.ctype`. The one decimal `_digitValue`
  (`std.datetime`) and the base-aware one (`std.yaml`) stay: neither is this
  table.
- **Thirteen standard-library modules and `oskelp`'s manifest reader stop
  re-implementing the same character predicates.**
  `_isDigit` was written eleven times, `_isAlpha` five and `_isHexDigit` three,
  each as the same ASCII range comparison, and `_isTokenChar` three times as the
  RFC 9110 set. `std.fmt`, `std.ini`, `std.json`, `std.net`, `std.regex`,
  `std.semver`, `std.sql`, `std.time`, `std.toml`, `std.url`, `std.http.cookie`,
  `std.http.headers`, `std.http.mime` and `oskelp`'s manifest reader now call
  `std.ctype`, and `std.json` keeps only the `nil` guard a scanner needs with
  `_peek` at the end of the input. The `_isSpace` helpers are deliberately left
  alone: they hold four different sets on purpose (the Unicode White_Space
  property, JSON/XML's four characters, regex's six and SQL's five), so one
  shared `isSpace` would change what those grammars accept.
- **The AOT IR emitter keeps a loop's `int` locals in registers, and a
  comparison that only feeds a branch is the branch.** The two plans that
  decide a register now share one pool: the promotion slots `planSlotHomes`
  picks own `rbx`/`r12` (the value plan is told which registers are gone, so a
  body never puts a value on top of a slot's payload) and a load no `Call`
  reads keeps its slot (a load is never coalesced into the slot's register, and
  a slot an iteration writes is never homed). A proven `int` comparison
  whose only reader is the `CondBr` right after it emits `cmp; jcc` and no
  `bool` at all, where it used to materialize the value and let the branch
  re-derive truthiness from it. `benchmarks/arith.oskl`, best of eleven:
  **48.3 -> 35.8 ms** against the bytecode emitter's 12.2; `fib` 12.1 -> 11.7,
  `classes`/`arrays`/`strings` unchanged. Behaviour is identical, which is what
  the `fusedCompareBranches` counter, `lower_test`'s `testFusedCompareBranch`
  and the whole `ir_emitter` parity list check. The record is
  `docs/aot-ir.md` §12.5 and §12.8.
- **Folding text to lowercase is `lower()`, and classifying a letter is
  `std.ctype`.** `std.http.headers` and `std.net` each carried a private
  `_lowerChar` plus a `for c in s` loop that rebuilt the string one
  concatenation per character — quadratic in the length of a header name or a
  host — and the Oskel LSP a third copy in `_lowerAscii`. All three are
  `text.lower()` now, which is what `std.uuid`, `std.ui.MenuBar` and
  `std.ui.Combobox` already used for the same job. The hand-written class tests
  went with them: a drive letter in `std.path`, the word characters of
  `std.ui.TextField`, a conninfo keyword in `std.database.postgres` and the
  package name `oskelp add` derives from a directory are `isAsciiAlpha`,
  `isAsciiAlphaNum` and `isAsciiDigit` from `std.ctype`. `std.encoding`'s base32
  and punycode digit tables stay as they are: they map a character to a value
  and panic on a non-digit, which is a different job from classifying it.
- **The last hand-written digit tests ask `std.ctype` too.** Fourteen
  `c >= "0" && c <= "9"` / `c < "0" || c > "9"` comparisons survived the earlier
  sweeps -- four of them inside a private `_allDigits` copied into
  `std.http.message`, `std.http.client`, `std.http.server` and
  `std.http.cookie` -- and so did `std.xml`'s `_isNameChar`, which spelled its
  ASCII ranges as `code >= 0x30 && code <= 0x39`, and `std.regex`'s `_isSpace`,
  which was the C `isspace` set written out. They are `isAsciiDigit`,
  `isAsciiAlphaNum` and `isAsciiSpace` now. What stays is what is *not* this
  table: `std.regex`'s `"1"`-`"9"` first-digit test, bindgen's octal `0`-`7` and
  nonzero `1`-`9`, `oskelp`'s lowercase-hex check for a commit id,
  `std.encoding`'s base32/punycode values, `std.tar`'s octal header and
  `std.strings`' Unicode White_Space.

### Fixed
- **The macOS page-engine branch compiles again, and a Linux job can see it.**
  The WKWebView `file` branch called `stringByDeletingLastPathComponent` through
  the two-argument message send (`id_id`) although the selector takes none, so
  `webview_shim.c` failed to compile on macOS while every Linux and Windows job
  stayed green -- that branch is only compiled where the platform macro is
  defined. The call is the zero-argument `id` now, and the new
  `oskel.webview_platform_branches` test type-checks the branch on any POSIX
  host with `-D__APPLE__ -fsyntax-only`, because it is plain C over `dlfcn.h`
  and needs no Apple header. Planting the old call back fails the test.
- **A module the resolver never found is named instead of blamed on the type
  name.** The four declaration probes (enum, interface, class, annotation and
  struct) only recorded a failure when the module *parsed* and threw, so a
  `resolve` miss or a file that could not be read left the log empty and the
  importing file's diagnostic stopped at `unknown type name` -- a sentence that
  reads like a typo in the type rather than a module that is not there. The
  probe now records the resolver's own reason and the unreadable path, so the
  hint reads `probing the import failed at nowhere.Dog: module 'nowhere.Dog' not
  found`. `tests/run_import_diagnostic_case.cmake` pins the missing-module case
  beside the parse-failure one it already had.
- **The async splitter no longer spills registers no path wrote.** A suspension
  point saved every *allocated* register (`point.regCount = nextReg_`), the
  `yield` expression's own result register included, so it copied the frame's
  stale stack words into the task frame's `regs` array as if they were values:
  an `AotValue` the collector then scanned and a resume restored into a
  register. A register no instruction has written now travels as `nil`
  (`definite::everWritten`), and one that has been written keeps its slot even
  when the write was on another branch, because dropping a value a resumed body
  still reads is the worse failure. `tests/129_async_suspend.oskl` and
  `tests/130_async_suspend_b.oskl` cover both halves.
- **`std.os.process` and its fixtures name their temporary files without a
  collision.** `_pidFile` built its name from `clock()` and `random()`, and
  neither can be unique on its own: in a compiled image `clock()` is the time
  elapsed since the program started, so two processes started together read the
  same few microseconds, and `random()` is a fixed stream until `seed` is
  called. `oskel.build_process_spawn_hosted` failed on the clang runner because
  the same fixture is also an ordinary `tests/*.oskl` script, ctest ran the two
  together, both wrote the same path and one `rm -f` deleted the file under the
  other. The pid file now lives in a directory taken atomically (`mkdir` fails
  for the loser of a race, so the caller retries the next candidate) and the
  fixtures name their output after the child's own pid.
- **`tools/capture_ui_screenshots.cmake` passes every UI prefix to the engine
  configure.** The helper prints `CMAKE_PREFIX_PATH` in the host's environment
  form, the script turned it into a semicolon list, and the list was then
  expanded inside an unquoted `set(configure_args ...)` element, which splits
  on the separators: CMake kept the first prefix only, so a tree configured
  through the tool found SDL3 and never Skia and `ninja` then failed with
  `unknown target 'skia_shim'`. The separators are escaped now, which is what
  the release workflow never hit because it exports the variable instead of
  passing `-D`.

### Added
- **A binary channel between a program and the script in its `WebView`, with no
  JSON in it.** `std.internal.webview_wire` encodes one value as a version byte
  and one tag per value -- `nil`/`false`/`true` a tag alone, `int` eight bytes
  two's complement, `double` a binary64, `string` a `u32` byte length and its
  UTF-8, `array` a count, `map` a count and string-keyed pairs -- all
  big-endian, with a map's keys sorted so one value has exactly one encoding.
  The message travels in a `std.mem.Buffer` rather than as a runtime `Value`,
  which cannot cross an `extern "C"` boundary and has no representation the VM,
  the AOT backend and WebAssembly share. An `int` carries one of two tags: `3`
  when a JavaScript number holds it exactly (magnitude at most 2^53) and `8`
  when it does not, so the host presents the second as a `BigInt` instead of
  rounding it -- the payload is the same eight bytes and a reader accepts both
  under either tag, so the tag is advice and not a second encoding.
  `tryDecode` is total, checks every length against the bytes the buffer still
  holds before using it, and names the byte in every error; `decode` raises the
  same message. The module states what a round trip does not keep: a `float`
  arrives as a `double`, a class instance as a plain map, and a
  `function`/`ptr`/`cstring`/`range`/`error` is refused by name. It is pure Oskel over `std.bytes` and `std.mem`, so the
  three engines agree by construction; `tests/native_build_webview_wire.oskl`
  pins every tag byte for byte on the VM, a native image and a module.
- **`std.ctype` is the one home for ASCII character classification.**
  `isAsciiDigit`, `isAsciiUpper`, `isAsciiLower`, `isAsciiAlpha`,
  `isAsciiAlphaNum`, `isAsciiHexDigit`, `isAsciiSpace` (the C `isspace` set),
  `isAsciiBlank` (C `isblank`), `isTokenChar` (the RFC 9110 `tchar` set) and
  `hexValue` over a one-code-point `string`, plus `hexValueOf` over an `ord`
  value — the same table for a caller that already holds byte codes instead of
  boxing each byte into a string. It is the ASCII half of C's
  `<ctype.h>`, not a port: Oskel has no locale, and the `Ascii` in each name
  says so. A string of any other length answers `false` (`-1` from `hexValue`)
  instead of comparing as text — the hand-written `c >= "0" && c <= "9"`
  accepted `"1x"`, which sorts between `"0"` and `"9"`. Whitespace stays
  plural on purpose: JSON and XML accept exactly space, `\t`, `\n` and `\r`,
  so their readers keep their own four-character test rather than inheriting a
  `\v`/`\f` their grammar forbids. Pinned by `tests/native_build_ctype.oskl`
  (VM, AOT and WebAssembly) and documented in `docs/language.md` §12.13.1.
- **The compiler proves that every register and local cell is written before
  it is read.** `include/definite.h` + `src/frontend/definite.cpp` run a
  must-analysis over each proto at every compile entry point (the root chunk,
  every function, an imported module and a loaded `.oskc` image); a read that
  no path wrote is reported as
  `internal compiler error: register N is read before it is written` with the
  proto, the instruction and the source position, and an operand past the
  proto's own frame (`numRegisters`) is reported the same way. It is the first
  half of BACKLOG §6 item 72's unblocker: the answer for
  `170_std_http_server.oskl`, `oskeldoc` and `oskelp` is clean, so the stale
  value those programs read is created below the bytecode. Pinned by
  `tests/compiler_test.cpp::testDefiniteAssignment`.
- **The SDL3 window embeds a real page behind `std.ui.webview.WebView`
  (BACKLOG §20 item 74).** `std.internal.webview` is the window's page engine: it
  keeps one native view per visible `webview` command, in paint order, and the
  frame diff is the update -- a new entry creates a view and loads its source (a
  URL, a file path or an inline document), a changed source or policy reloads
  the page in the view it already has, a moved rectangle moves it, and an entry
  the list no longer carries is hidden and destroyed. A clipped view is cropped,
  not resized: the view is positioned from `ui.webviews`' visible rectangle and
  the page keeps the widget's own box, so a `Scroll` translates the document
  instead of reflowing it. The engine is a backend, so `std.ui` stays headless
  and portable and the display list does not change. **All three platforms have
  an engine**: WebKitGTK 4.1 on Linux, WebView2 on Windows (`ICoreWebView2`
  driven through COM, the SDK's interfaces declared in the bridge so building it
  needs no WebView2 development package, and the Evergreen runtime's loader found
  through the runtime's own client key) and `WKWebView` on macOS (the
  Objective-C runtime, so the bridge stays C and links neither AppKit nor
  WebKit). The page is laid out in the widget's own box on each of them and the
  visible rectangle crops it: a `GtkScrolledWindow` adjustment on Linux, a
  window region on the controller's child window on Windows, a clipping `NSView`
  container on macOS. `oskel_webview_window` reports the window's origin, client
  size and pixel ratio once per frame, because the placement call already
  carries the eight register-sized values the FFI accepts, and each backend
  applies the ratio where its toolkit needs it. The toolkit is optional at build
  and run time: the bundled `liboskel_webview` opens what it finds, answers
  "unavailable" with a reason when it finds nothing, and the widget keeps its
  frame and placeholder. The module is hosted-only by name: a freestanding,
  bare-metal or WebAssembly destination is refused with exit 65
  (`kOskcNeedsWebview` carries the requirement through a `.oskc`).
  `native_build_webview` is the VM/AOT parity fixture (a recording sink stands
  in for the bridge, so no window server is involved),
  `oskel.build_hosted_webview_window` is the toolkit half -- a real window, a
  real embedding, the VM and the hosted image compared line by line on Linux,
  Windows and Intel macOS, and the same "engine 0" everywhere when the machine
  has no display or no toolkit -- and `webview_shim_test`, the three refusals
  and the `.oskc` round trip have their own fixtures.
- **`std.ui.webview.WebView` embeds a page in the tree.** The widget is a hole
  in the display list, not a painter: it carries the source (a URL, a file path
  or an inline document), the box and the policy in one `webview` command, and
  the host fills it -- `hosts/wasm/oskel_ui.mjs` layers one sandboxed
  `<iframe>` per entry, positioned from the `@@webviews` line
  `std.ui.browser.frame` prints. `ui.webviews(commands, width, height)` answers
  the visible rectangle of each view, clipped by every `Scroll` and clamped to
  the viewport, and a view the clip hides entirely is absent from the answer,
  which is how a host learns to remove the frame it embedded. Each entry also
  carries the widget's own box, because a clipped view is cropped and not
  resized: the page keeps its layout and the host translates it inside the
  visible rectangle, so a scroll never reflows the document. The widget paints
  its own background, a one-pixel frame and an optional placeholder underneath,
  so a host with no page engine still shows a labelled box instead of an empty
  area, and it swallows the pointer without being activatable or focusable. It
  lives in its own module -- `import std.ui.webview.WebView;` -- outside
  `std.ui` and `std.ui.widgets`, because it is not a control the tree
  activates, and it is pure Oskel over the portable primitive surface, so the
  VM, `oskel build` and WebAssembly agree by construction
  (`native_build_ui_webview` runs on all three). The SDL3 window embeds the
  page in a native view on Linux and paints the frame and the placeholder
  elsewhere (BACKLOG §20 item 74).
- **`.oskpkg` packages.** `oskelc -pkg app.oskl -o app.oskpkg` writes a stored
  ZIP with `META-INF/MANIFEST.MF`, the compiled entry under `bin/main.oskc` and
  the optional `README.md`/`resources/` beside the source or at the project root; `oskel app.oskpkg`
  reads the archive and runs the entry chunk. The writer is deterministic and
  the reader validates the central directory, local headers and every CRC.
  `oskelp package` (alias `pkg`) builds the archive under `target/`, with
  `--output` for another path and `--package` for a workspace member.
- **`cstrSource` gives back the C allocation a returned `cstring` was copied
  from.** A C function that returns `char *` hands the caller storage it must
  release with the API's own allocator (`SDL_free`, `free`, ...), but the engine
  copies the text into the handle so the original address was lost. The pointer
  handle now records that address and `cstrSource(handle)` answers it as an
  opaque `ptr` (`nil` when the handle owns only its copy, such as a `cstring`
  built from Oskel text). The text stays readable after the source is released,
  because the handle owns its copy. `std.ffi.source` wraps it, and
  `std.internal.sdl.clipboardText` uses it to release SDL's allocation with
  `SDL_free`. Implemented in the VM, the x86-64 and arm64 AOT backends and
  WebAssembly; the new `oskel.build_hosted_cstring_source{,_windows,_macos}`
  tests compare the VM and the hosted image through a C helper, and
  `native_build_runtime_error_messages` pins the argument and use-after-free
  wording.
- **`std.os.process` starts and stops background children.** `spawnProcess` and
  `spawnArgs` start a program in its own process group (through `setsid -w`
  when the host provides it), `isAlive` distinguishes a running child from a
  zombie, `wait` waits with a timeout, and `terminate` signals the whole group.
  `std.fs.readBytes` reads a file without decoding it as UTF-8, so a `.wasm`
  module or a PNG can be served byte for byte. The last `tools/*.py`
  development script, `capture_browser_screenshot.py`, is now the
  `tools/capture_browser_screenshot` oskelp project: it builds the browser
  module, serves the repository through `std.http.server` and drives Xvfb,
  openbox, Chromium and ImageMagick through the new primitives. CTest
  `capture_browser_screenshot.plan` pins its command line.
- **`std.time`: durations and clocks.** `Duration` stores a signed span as
  whole milliseconds with `plus`/`minus`/`times`/`dividedBy`/`negated`/`abs`,
  `compare`/`equals`, conversions (`inSeconds`, `inMinutes`, `inHours`,
  `inDays`, `wholeSeconds`, ...), the compact human form (`1d 2h 3m 4s 5ms`)
  and the ISO 8601 form (`P1DT2H3M4.5S`). `parse`/`tryParse` accept both forms
  (`1h30m`, `2.5s`, `500ms`, `P2W`), `Stopwatch` measures monotonic elapsed
  time with laps, and `epochSeconds`/`epochMillis`/`monotonicSeconds`/`since`/
  `measure` cover the clock. It complements `std.datetime`, which keeps the
  calendar; sleeping stays in the hosted `std.thread.pause`.
- **Five standard-library modules: `std.fmt`, `std.yaml`, `std.iter`,
  `std.event` and `std.template`.** They are plain Oskel over the portable
  primitive surface, so the development VM, `oskel build` and WebAssembly agree
  by construction; each ships a VM test, a shared AOT/WebAssembly fixture and a
  generated `docs/std` page. `std.fmt` is `{}`/`{0}`/`{name}` formatting with
  fill/alignment/width/precision and `s`/`d`/`b`/`o`/`x`/`X`/`f`/`e`/`E`/`%`
  types plus `tryFormat`/`tryFormatNamed`. `std.yaml` parses and renders the
  YAML 1.2 core schema -- block and flow collections, quoted and block scalars,
  anchors/aliases, the core tags and multi-document streams -- with a
  non-raising `tryParse`. `std.iter` is a lazy, single-use `Iterator` with the
  usual stages, terminals and infinite sources (`countFrom`, `repeat`, `cycle`,
  `between`). `std.event` is an `Emitter` with `on`/`once`/`off`/`emit`,
  snapshot semantics and an unsubscribe function. `std.template` renders text
  templates with dotted paths, `if`/`unless`/`each`/`with` sections, `@index`
  metadata and `upper`/`lower`/`trim`/`html`/`len` filters.
- **A parameter's declared type is used where the chunk proves it.** A function
  whose signature is all `int`/`double` now has its parameters typed inside the
  body when a whole-chunk analysis can prove every call site passes that exact
  type: the function's global is written exactly once, every read of it is a
  `CALL` callee and each argument holds the declared type there (a greatest
  fixed point, so a recursive function proves itself and `fib(n - 1)` is an
  `int` once `n` is). The annotation alone proves nothing -- a call through a
  value is checked by no engine -- so a function read as a value or called with
  an `any` keeps the generic path, and the proof is per position: an `int`
  argument to a `double` parameter withdraws that position, because the scalar
  entry takes bare payloads and would read the integer as a bit pattern; the
  result keeps the tag its body produced, because a signature is a hint and not
  a conversion. The parameter proof is applied before the IR's own type proof,
  so an argument the body computes -- `fib(n - 1)`, `f(a * b)` -- reaches the
  scalar entry too: `fib(30)` 14.2 -> 12.0 ms in the same build. The
  AOT IR emitter, the default backend, takes the direct call and the scalar
  entry off that proof: `fib(30)` goes from 20.4 to 14.2 ms in the same build,
  ahead of the bytecode emitter's 15.9 ms for the first time. The program's
  behaviour is identical by construction, which is what `lower_test`'s counters
  and the `native_build_proven_params` fixture (VM, bytecode image and IR image
  compared) pin.
- **`oskelp` reads a public registry from a Git repository.** `OSKEL_REGISTRY`
  may name a Git URL; `oskelp` clones it under `.oskel/registry/<sha256>` and
  reads the same `<name>/<version>/` tree a local directory has. A normal
  build reuses the checkout, while `add`, `update`, `outdated`, `search` and
  `info` refresh it. `oskelp search [<text>]` lists packages and
  `oskelp info <name>` lists every version, yanked ones included. A Git
  registry is read-only: `publish` and `yank` name a local directory because
  publishing has no authentication model yet.
- **The dual entry point: a top-level `fn main` runs automatically.** A file
  that declares `fn main` calls it once at the end of its top level, after the
  global initialisers; a file without one is a script and runs from top to
  bottom as before, so both styles are valid. `main` takes no parameters or one
  `array` parameter, which receives `args()`. The call is ordinary `main()`
  bytecode, so the VM, the AOT backend and WebAssembly agree by construction.
  It is skipped when a top-level expression already reads or calls `main` (an
  explicit `main();` must not run twice), when a top-level binding shadows the
  name, when the file declares `@Test` functions, and in a library build
  (`--emit-object`/`--emit-shared`); an imported module's `fn main` is an
  ordinary function. `native fn main`/`asm fn main` are a compile error when
  the entry point would be emitted.
- **The declared type of an annotated local travels with the proto.** Every
  `let`/`var` that spells its type out records a `LocalTypeRange` -- the slot,
  the instruction that writes the binding and one past the last instruction of
  the owning scope -- in the new `Bytecode::localTypes` table, so a backend can
  ask what the author declared for a slot at a given instruction. The range,
  not the slot, names the binding: a slot is reused by sibling scopes with
  different types. An unannotated local records nothing, because its type is
  the compiler's inference rather than a contract. The table is a hint like
  `paramTypes` (the VM ignores it, the code is byte-identical) and it is
  written as `.oskc` v12; the reader validates every slot and span, so a
  hand-edited table is a clean error. This is the prerequisite of BACKLOG item
  42's consumer.
- **`oskelp` builds hosted programs with the own linker by default.** A build
  without an explicit `--target` is `--mode hosted`, and on x86-64 the default
  linker is `auto`: `oskelc --emit-object` writes a relocatable object and
  `oskelld` closes it, falling back to the host linker when the own linker
  cannot finish (the UI/TLS bundles need that fallback). `--linker host` skips
  the own attempt and `--linker own` reports its failure instead of falling
  back. `run` sends the build progress to stderr, so its stdout stays the
  program's. `--mode freestanding` and an explicit target keep the engine's own
  default.
- **`oskelp` consumes any Oskel Git repository as a library.** A dependency
  may be `{ git = "<url>", tag = "..." }` (or `branch`/`rev`), or a repository
  URL string, and `oskelp add <name> --git <url> [--tag|--branch|--rev]`
  writes it. The repository is cloned under `.oskel/git/<name>`, its root must
  carry `oskel.toml`, and `oskel.lock` pins the resolved commit as
  `git+<url>[?tag=...|?branch=...|?rev=...]#<commit>`. A normal build keeps
  that pin while a branch moves; `oskelp update` fetches the ref again and
  moves it, and `--locked` rejects a changed source. A failed clone, an
  unknown ref or a repository without a manifest leaves `oskel.toml`
  untouched. Git is the only network operation the tool performs; the registry
  remains local.
- **`oskelp fmt`.** The project manager now formats every `.oskl` source in a
  package -- `src/`, `tests/`, `benches/`, annotation processors and any other
  source directory -- with `oskel-fmt`, in place or with `--check` to report the
  files that would change and exit `1`. At a workspace root it covers every
  member, `--package` selects one, and `$OSKEL_FMT` overrides the formatter
  path; `target/`, `.oskel/` and `.git/` are never touched.
- **Shell completions for `oskel`, `oskelp` and `oskel-fmt`.** The Linux and
  macOS packages install static bash, zsh and fish completions; `oskel build`
  offers the compiler's options, `oskelp` its commands and workspace/registry
  options, and `oskel-fmt` the formatter's flags and `.oskl` files. They are
  static because `oskelp` is an Oskel program and a completion that ran it on
  every Tab would pay a VM start. CTest `completions` parses the bash files,
  registers them and reads the two package scripts.
- **`oskelp` locks the bytes of a registry dependency.** A `registry+` entry in
  `oskel.lock` now records `checksum = "sha256:..."` over the published
  manifest, `src/` and annotation processors. Every resolution compares the
  registry copy with the pin, so a directory edited after publication fails
  with the expected and actual hashes instead of silently changing the build;
  `--locked` also refuses an entry that has no checksum yet. An unlocked build
  upgrades an older lockfile and writes the field, and path dependencies stay
  unhashed because editing one is the change the next build must pick up.
- **`oskelp build` reports what it does and can drive the linker.** A build that
  runs prints `compiling <name> (target ..., mode ...)` before the compiler
  starts and `built <artifact> (<size>, <time>)` after it, instead of staying
  silent until it exits; `--verbose` adds the resolution steps, the exact
  compiler and linker command lines, each phase's time and the input count.
  `--linker own` emits a relocatable object with `oskelc --emit-object` and
  closes it with `oskelld`, reporting the link as its own phase, and
  `--emit-object` stops at `target/<name>.o` (`.obj` on Windows) for a C caller
  to link. `--emit-shared` closes the same object into `target/<name>.so`,
  `.dylib` or `.dll`, and `--emit-header <file>` writes the C header of the
  `export fn` list beside it. Both imply `--mode hosted` when no mode is named;
  `run --native` accepts the same `--linker`. The cache entry now records the
  linker, the emitted artifact kind and the header path, so changing any of
  them rebuilds (and a deleted header forces the compile). `oskelp` finds
  `oskelld` through `$OSKELLD`, beside `$OSKELC`/`$OSKEL`, then on `PATH`.
- **`oskelp test --native` and `oskelp bench --native` report every compile and
  can drive the own linker.** Each compile prints `compiling <file> (target
  ..., mode ...)` before it starts, and `--verbose` adds the exact command line
  and phase time. `--linker own` emits a relocatable object with
  `oskelc --emit-object` and closes it with `oskelld`, so a test or benchmark
  image uses the same two phases as `oskelp build`; `--linker` requires
  `--native`, and a freestanding mode is still refused. A test's compile line
  comes before its `test <name> ...` line, so the report stays readable.
- **The whole CTest suite runs on the AOT IR emitter.** `$OSKEL_IR_EMIT=1 ctest`
  passes every registered test (1625 today), the precondition for making the IR
  body the default. Six gaps
  closed with it: an IR body pushes and pops the inline-position shadow-stack
  record, so `--inline-source-positions` reports the same call chain the table
  encoding does; `Halt` publishes the chunk's result (R0) instead of `nil`,
  carried as an operand so it survives `mem2reg`; a `JMP` to exactly
  `code.size()` lowers to the VM's implicit `return nil`; the verifier rejects
  only a *negative* line, because line 0 is a synthetic row; an invalid `UNOP`
  selector reports the bytecode backend's own sentence; and the two
  `lower_test` counter checks name the emitter they measure through the new
  `irEmitterSelected()`. `docs/aot-ir.md` §13.9 records the slice.
- **The AOT IR emitter covers a Windows destination.** An IR body publishes its
  own `.pdata`/`.xdata` range now, so the row that had kept `$OSKEL_IR_EMIT=1`
  from building for `x86_64-windows-win64` is gone: the root chunk's record is
  emitted after the body branch (the two emitters call the same
  `emitRootPrologue`), and a function records the frame its own
  `emitFunctionPrologue` reserved. `ir_emitter.cmake` now asserts the opposite
  of the old refusal -- the IR image describes as many `RUNTIME_FUNCTION`
  entries as the bytecode one -- and `oskel.aot_unwind` runs its check once per
  emitter. On the reference fixture both images carry 133 entries.
- **`std.image` and the Oskel `capture_ui_screenshots`.** `std.image` encodes a
  bitmap map as a PNG (8-bit RGBA, colour type 6, `zlib` from `std.compress`)
  and a frame list as an animated GIF89a (per-frame median-cut palette over
  15-bit buckets, local colour tables, `NETSCAPE` loop), so the standard
  library can write the screenshots the repository commits. The display-list
  renderer of `tools/capture_ui_screenshots` is now an `oskelp` project that
  paints through `std.internal.skia_ui` and encodes through `std.image`, with a
  hosted `render_main` image for the GIF frames; `tools/capture_ui_screenshots.cmake`
  builds the UI bundle, the renderer and runs the tool. The Python script,
  `skia-python` and Pillow are gone. The committed images stay pixel-identical;
  the bytes differ because the PNG and GIF encoders are the standard library's,
  not Pillow's. `tests/173_std_image.oskl` pins the encoders (it decodes the
  not Pillow's. `tests/174_std_image.oskl` pins the encoders (it decodes the
  GIF back) and `tests/native_build_image.oskl` pins the VM/AOT/WASM parity.
- **arm64 Mach-O data references and the `-r` merge.** The arm64 object writer
  emits the writable block (`__data` and one local `oskel_data`) and describes
  a reference with `ARM64_RELOC_PAGE21`/`PAGEOFF12`, and the linker resolves
  the pair: the page delta for `adrp`, the offset inside the page for
  `add`/`ldr` (scaled by the access size of a load or store). `oskelld -r`
  merges two Mach-O objects that both carry a block by renaming each
  `oskel_data` to `oskel_data$<i>`, the way the COFF merge renames locals.
  `arm64_object_test` and `link_macho_arm64_test` pin both halves, and a
  non-zero field addend is refused rather than written into an `imm12` that
  does not hold it.
- **arm64 host builtins and page-aligned `.text`.** The arm64 lowering now
  binds `time()`, `platform()`, `args()`, `cErrno()`/`cSetErrno()` and
  `assertEq()`, and gives every `extern "C"` declaration its global slot, so
  the HTTP stack's socket and TLS calls resolve instead of failing as an
  undefined global. Every data reference is emitted through `adrLong`
  (`adrp` + `add`), so a TLS image larger than 1 MiB still resolves; it patches
  from section offsets and therefore requires the arm64 ELF `.text` to be
  page-aligned. The writer declares `sh_addralign` 4096, because GNU ld
  otherwise starts the section mid-page and every reference lands one page
  off. `arm64_clib.oskl`, `native_build_arm64.oskl` under `qemu-aarch64`, and
  both TLS fixtures compiled for arm64 pin the surface.
- **HTTPS servers in `std.http.server.tls`.** The serving twin of
  `std.http.tls`: `listen`, `accept`, `serveOnce`, `serveN`, `serveNTimeout`,
  `serve`, `serveTimeout`, `handleConnection` and `handleConnectionTimeout`
  wrap each accepted descriptor in the bundled OpenSSL bridge. A listener
  carries its PEM certificate and key; a connection is the same
  `{fd, tls, read, write, closeFn}` map the plaintext server accepts, so
  keep-alive, receive timeouts, chunked bodies and binary bodies share one
  implementation. `std.http.server` stays free of OpenSSL, and a failed
  handshake is an error value that closes the descriptor. The fixture
  `tests/tls/http_tls_server.oskl` drives two requests over one TLS connection
  on the VM and the hosted image.
- **HTTPS in `std.http.tls`.** `open`, `openWithCa`, `openInsecure`,
  `openTimeout`, `openTimeoutWithCa`, `request`, `requestLimited`,
  `requestWithCa`, `get`, `getWithCa` and `close` speak TLS through
  `std.internal.tls`, the `oskel_tls_*` bridge over OpenSSL. The certificate
  chain and the host name are verified by default, SNI is set, and a connection
  is a `{fd, tls, write, read, closeFn}` map the existing building blocks
  accept, so keep-alive TLS uses the same code as a plain connection. The
  module is separate so importing `std.http.client` alone keeps no OpenSSL
  dependency. OpenSSL is distributed with the engine under
  `lib/oskel/tls`, built by `cmake -P tools/prepare_ui_deps.cmake` as a static archive and
  linked into the bridge, so a user never installs OpenSSL or passes
  `--link-lib`. The requirement is recorded on the first `oskel_tls_*` use, so
  a freestanding or WebAssembly destination that uses TLS refuses
  `std.internal.tls` by name, and a `.oskc` carries the same bit. The
  fixture runs a real `openssl s_server` against the VM and the hosted image.
- **`$wait` with a descriptor set on WebAssembly.** The module now asks the
  host about each handle through the new `oskel.waitReady` import instead of
  failing with "waiting on file descriptors is not supported by the wasm
  target". WASM has no sockets, so a handle is a `std.fs` one and a regular
  file is always ready -- the answer the Windows backend gives a disk handle --
  a handle the host does not know is "nothing ready" like POSIX's `POLLNVAL`,
  and a host without a file system answers -1 so the module reports the VM's
  `wait() needs a file system`. `tests/native_build_wait_wasm.oskl` and its
  `_invalid` twin run the module and the VM over the same source.
- **Binary HTTP message bodies.** `Request`/`Response` gained `bodyBytes`,
  `setBodyBytes`, `bodyByteLength` and `bytes()`, and
  `tryParseRequestBytes`/`tryParseResponseBytes` parse a head and body that are
  already bytes. The server reads a request body as bytes and writes a response
  with `bytes()`, and the client sends and parses the same way, so a payload
  that is not valid UTF-8 round-trips in both directions. A parsed body that
  decodes fills `body` and clears `hasBinaryBody`; any other fills `bodyBytes`
  and sets it. `text()` refuses a binary body rather than corrupting it, and
  `head()` renders the head without the body. `tests/170_std_http_server.oskl`
  echoes a binary payload and a multibyte text payload through a loopback
  server on the VM and the hosted image.
- **`std.http.server`: the serving half of HTTP.** `listen`, `accept`,
  `readRequest`, `sendResponse` and `handleConnection` are the building blocks;
  `serveOnce`, `serveN` and `serve` are the accept loop. A handler is
  `fn(request: Request): Response`; a malformed request answers `400`, a
  timeout `408`, an oversized head `431`, an oversized body `413`, an
  unsupported transfer coding `501`, and a handler that raises or does not
  return a `Response` `500`, without aborting the process. Bodies are framed by
  `Content-Length` or `Transfer-Encoding: chunked`, `Expect: 100-continue` is
  answered before the body is read, `HEAD` omits the body, and every response
  carries a byte-accurate `Content-Length`. A connection serves requests until
  the peer closes, a request asks for `Connection: close`, or 100 requests
  have been answered, and a pipelined request stays buffered between them;
  `serveNTimeout`/`serveTimeout` add a receive timeout and
  `handleConnectionTimeout` is the per-connection form. The module is
  hosted-only (it imports `std.internal.net`) and single-threaded; `std.thread`
  composes concurrency. `tests/170_std_http_server.oskl` covers the VM and the
  hosted image, including pipelined keep-alive and the timeout, and the
  freestanding/WebAssembly refusal plus the `.oskc` requirement are pinned too.
- **`std.http.client`: framed replies and keep-alive.** `readResponse` now
  frames a reply by `Content-Length` or `Transfer-Encoding: chunked` instead of
  reading until the peer closes; `readResponseFrom` returns the bytes of the
  next reply and whether the connection stays open, and `readResponseNoBody`
  handles a `HEAD` reply. `openTimeout`/`setTimeout` apply a receive timeout,
  `requestOn` sends and reads on an open connection, and
  `open` + `sendRequest` + `readResponse` can be repeated on one socket with
  `Connection: keep-alive`. A reply with neither framing is still read until
  the peer closes, which is also the only case that ends the connection.
- **`array.reverse()` and a variadic `array.unshift(...)`.** `reverse()` is the
  in-place pair of `reversed()`: it reverses the receiver's own block and
  answers that same array, so it allocates nothing and can be chained like the
  other mutators. `unshift` now accepts any number of values, like `push`, and
  keeps their order -- `xs.unshift(a, b)` answers `[a, b, ...xs]` -- with an
  empty call a no-op that returns the receiver, which is what `push()` already
  did. Both are bound methods on every engine (VM, x86-64, WebAssembly and the
  arm64 lowering), documented in `docs/language.md` §8.3 and pinned by
  `tests/169_array_reverse_unshift.oskl` on the VM, the native image and the
  module.
- **`std.bytes`: 64-bit and IEEE-754 codecs.** The fixed-width family now
  covers 64-bit integers (`readU64LE`/`readU64BE`, `readI64LE`/`readI64BE`,
  `writeU64LE`/`writeU64BE`, `writeI64LE`/`writeI64BE`) and IEEE-754
  `binary32`/`binary64` values (`readF32LE`/`readF32BE`, `readF64LE`/
  `readF64BE`, `writeF32LE`/`writeF32BE`, `writeF64LE`/`writeF64BE`). A 64-bit
  pattern above `2^63-1` is read as the corresponding negative `int`, the same
  representation `std.mem` uses, and a negative value is written as its two's
  complement; the floating-point pair goes through the bit-cast builtins, so
  the host's byte order never reaches the value. `tests/67_std_bytes.oskl` and
  `tests/native_build_bytes.oskl` pin the VM, native and WebAssembly output.
- **`asm fn` may call an external C symbol.** A bare name that is not a
  register (`call abs`) is an undefined symbol, and the body carries the same
  `callExternal` relocation the `extern "C"` thunk does, so the host linker
  fills the displacement. It is a hosted-only shape: a freestanding image has
  no linker, so `oskel build` refuses the body by name with exit 65 instead of
  emitting a call to nothing. `tests/asm_call_symbol.oskl` runs the golden
  output through `oskel build --mode hosted`, and
  `tests/asm_call_symbol_freestanding.oskl` pins the refusal.
- **`std.ui`: pointer feedback.** `ui.cursorAt(root, x, y)` answers the cursor
  kind for a point -- `pointer` over anything that can be activated, `text`
  over a text entry, `not-allowed` over a disabled control and `default`
  elsewhere -- from the widget's accessibility role, so a program that
  overrides `withAccessibility` keeps the pointer consistent.
  `Component.withCursor(kind)` sets it explicitly and wins over the role. The
  native window creates one SDL system cursor per kind, applies it on every
  mouse move and resets it when the pointer leaves. The kinds are portable
  strings, so a program that owns its event loop maps them to its own cursor.
  A widget that draws rows answers per row through `Component.cursorAt`, so a
  `List`, `Menu`, `Table`, `TreeView` or `Tabs` shows the hand over a row it
  can activate and the arrow over its padding, an unselectable row or a
  separator.
- **`std.ui`: group opacity.** `Component.withOpacity(value)` paints a whole
  subtree at an alpha, the way CSS `opacity` works on an element: fills, text,
  gradients and shadows all fade, a nested group multiplies and a group at `0`
  keeps its frame so the siblings do not move. The display list carries no
  layer command — the colours are scaled as the subtree is collected — so the
  VM, a compiled image, WebAssembly and every renderer agree by construction,
  and `damage` repaints only the group's area.
- **`std.ui`: row hover fades.** A widget that paints rows fades them the way
  a control fades its own background: the row under the pointer fades in over
  `Component.transitionMs` while the row it left fades out, so sweeping across
  a `List`, `Menu`, `Table`, `TreeView`, `Tabs`, `Select`, `Breadcrumb`,
  `Pagination`, `Stepper`, `Accordion`, `ColorPicker`, `FilePicker` or
  `MenuBar` does not blink. The row is a translucent hover rect, so it blends
  over whatever the row already has, and a tree nobody ticks keeps the settled
  colour, so a headless render is unchanged.
- **`std.ui`: hover and press transitions.** A control fades between its
  resting, hover and pressed colours over `Component.transitionMs` (120 ms by
  default) instead of jumping: `Button`, `IconButton`, `Chip`,
  `ToggleButton`, `Checkbox`, `Expander`, `Input`, `TextField`, `Slider` and
  the `Alert` close button blend through `internal.stateFill`. The window's
  `ui.tickAnimations` advances the fades and keeps the frame alive while one
  is in flight; a disabled control still switches at once, and a tree nobody
  ticks snaps, so a headless render stays deterministic.
- **`std.collections` gains `Table`, `TrieSet` and `SortedMultiSet`.**
  `Table` indexes cells by a row and a column key, keeps both key orders and
  answers rows, columns, cell sets, counts and `transpose()`. `TrieSet` is the
  conventional set spelling of `Trie`, and `SortedMultiSet` the conventional
  spelling of `TreeBag`; both delegate to the existing implementation.
  `tests/167_std_table_trie_set.oskl` pins the VM, native and WebAssembly
  output.
- **`--subsystem console|windows` on `oskel build`, `oskelc` and `oskelld`.**
  The flag sets the PE32+ subsystem of a hosted Windows image: `windows` (2) is
  the GUI subsystem, whose loader creates no console, and `console` (3) is the
  default. `oskel build`/`oskelc` derive the value from the program -- a
  `std.ui.window` import means a GUI image -- and the flag overrides it;
  `oskelld` has no program to inspect and takes the flag directly. The window
  requirement travels in the `.oskc` header (`kOskcNeedsWindow`), so a build
  from an image makes the same decision the source does.
- **arm64: classes, inheritance and `map.clone()`.** The class builder's
  `$setClass` writes the class name and the method table into the instance
  header, a member call binds the receiver into the body's `self` cell, and a
  member read decides a field by *presence*, so a field holding `nil` still
  shadows a method of the same name (`oskel_map_has`, a `mapGet` value test was
  not enough). An unknown field write raises the VM's
  `class 'X' has no field 'y'`, and a callee that is not a function reports the
  VM's `cannot call a value of type '<t>'` instead of the backend's own
  sentence. `map.clone()` is lowered because the desugaring needs it: a child's
  method table is a clone of its parent's, so `extends`, `super(...)` and
  `super.m()` now run in an arm64 image. `tests/native_build_arm64.oskl` covers
  the surface, and its arena-mark line no longer prints a mark, which is not
  comparable across engines.
- **arm64: the Mach-O relocatable link (`-r`).** `linkRelocatableMachO` takes
  `aarch64-macos-aapcs64`: the merge is arch-agnostic (it copies each object's
  text and rodata, renumbers the symbols and re-emits every relocation with the
  type, the pcrel bit and the length the input carried), so only the header's
  CPU fields name the arch. `link_macho_test` merges two arm64 objects and
  follows the cross-object `BRANCH26` and the import branch through the
  executable.
- **arm64: a runtime error names its source position.** `oskel build --target
  macos-arm64` now prints `oskel: FILE:LINE:COL: ` before a runtime error (and
  before an arity error), the prefix the x86-64 image and the VM already
  produce. The lowering publishes the position into two hidden globals before
  an instruction whose position changed and at every jump target, and the one
  `emitFailPrefix` formats it from them; the blobs exist only when the image
  carries a path, so `--no-source-positions` keeps the image byte for byte. The
  snippet and the bounded `stack trace:` remain x86-64-only. Fixture:
  `arm64_runtime_test` (structural on every host, the rendered prefix on an
  Apple Silicon runner).
- **`std.collections` gains `Bimap`, `TrieMap`, `Multiset` and
  `TreeMultiSet`.** `Bimap` keeps a map bijective on both sides (`getKey`,
  `forcePut`, `inverse`); `TrieMap` stores arbitrary values under string keys
  and answers prefix queries (`keysWithPrefix`, `longestPrefixOf`);
  `Multiset` and `TreeMultiSet` are the conventional spellings of `Bag` and
  `TreeBag`. `tests/166_std_collection_extras.oskl` pins the VM, native and
  WebAssembly output.
- **`std.ui`: typed `Table` columns sort by value.** `withColumnTypes(types)`
  marks a column `"number"`; the table parses one stable key per row instead of
  comparing the formatted text, so `2` comes before `10` in both the array and
  virtualized forms. A cell that is not a number sorts after the numeric cells
  in either direction. Fixture: `tests/native_build_ui_virtual_views.oskl` (VM,
  AOT and WASM); example: `examples/ui/table_typed_sort.oskl`.
- **`std.collections` gains `TreeMultiMap`.** `TreeMultiMap(less)` stores one
  value array per key in a `TreeMap`, so its distinct keys stay in comparator
  order while values under one key keep insertion order. It implements
  `NavigableMap`, so `floorKey`/`ceilingKey`, `floorEntry`, `rangeEntries` and
  the `poll*` forms work on the keys; `entries()` follows the map shape
  (`[key, values]`) and `pairs()` returns the flattened `[key, value]` pairs.
  `tests/165_std_tree_multimap.oskl` pins the VM, native and WebAssembly
  output, including a descending comparator.
- **`std.collections` gains navigation contracts.** `std.collections.contracts`
  declares the compile-time `NavigableSet` and `NavigableMap` interfaces, and
  `SortedSet`, `TreeSet`, `SkipListSet`, `SortedMap`, `TreeMap` and
  `SkipListMap` implement them. The contracts add `floor`, `ceiling`, `lower`,
  `higher`, `pollFirst`/`pollLast` and the inclusive `range` for sets, plus the
  key/entry forms and `rangeEntries` for maps; an interface emits no runtime
  table entry, so the concrete class still owns `type(instance)` and the
  add/put surface. `tests/164_std_navigable.oskl` pins the VM, native and
  WebAssembly output, including a descending comparator.
- **`std.collections` gains skip lists and the remaining blocking queues.**
  `SkipListSet` and `SkipListMap` keep comparator order in a skip list, so
  search, insertion and removal are `O(log n)` on average; the node level comes
  from an insertion counter, not a random source, so the structure is
  reproducible. `std.collections.concurrent` adds `LinkedBlockingQueue` (linked
  nodes, optional capacity), `PriorityBlockingQueue` (unbounded, comparator
  ordered), `SynchronousQueue` (zero-capacity rendezvous) and `DelayQueue`
  (per-element deadlines; `time()` is the portable wall clock, so a delay is
  rounded up to the next whole second). All are plain Oskel over `std.thread`,
  so the blocking classes run on the VM and a hosted AOT image and a
  freestanding/WebAssembly destination refuses them with the thread module's
  error. `tests/163_std_skip_list.oskl` is the portable VM/AOT parity fixture;
  `tests/native_build_blocking_collections.oskl` covers the blocking classes on
  both engines.
- **`std.collections.concurrent` gains copy-on-write and linked queues.**
  `CopyOnWriteArrayList` and `CopyOnWriteArraySet` publish a fresh snapshot on
  every mutation under one mutex, so a reader that took `snapshot()` never sees
  a half-written change. `ConcurrentLinkedQueue` and `ConcurrentLinkedDeque`
  are mutex-protected, unbounded FIFO/deque structures; `ArrayBlockingQueue`
  is the conventional bounded spelling over `BlockingQueue`, and
  `LinkedBlockingDeque` is a bounded or unbounded blocking deque. All are plain
  Oskel over `std.thread`, so they run on the VM and a hosted AOT image and a
  freestanding/WebAssembly destination refuses them with the thread module's
  error. `tests/native_build_concurrent_collections.oskl` covers the new
  surface on both engines, including four workers appending to one list and
  one queue.
- **`std.http` gains media types and RFC 6265 cookies.** `std.http.mime` maps
  file names and URL paths to media types (`typeFor`), does the reverse
  (`extensionFor`), parses and formats `type/subtype; parameter=value`
  (`parseType`/`formatType`), reads `charsetOf` and classifies textual types
  with `isTextual`. `std.http.cookie` parses the request `Cookie` field and a
  response `Set-Cookie` with `Expires`, `Max-Age`, `Path`, `Domain`, `Secure`,
  `HttpOnly` and `SameSite`, and writes both back; `std.http.CookieJar` stores
  the cookies per domain and path and builds the request header, with the
  `Expires` HTTP-date forms and the `Max-Age` deletion rule. Both modules are
  plain Oskel over the portable primitive surface, so the VM, the AOT backend
  and WebAssembly agree; fixtures `tests/162_std_http_cookie_mime.oskl` and
  `tests/native_build_http_cookie_mime.oskl` pin the behavior.
- **The arm64 backend lowers the value and error builtins.** `bool()` applies
  the VM's truthiness, `isError`/`$isError` read the error tag, `$nonNull` (the
  `!!` operator) raises the hosted sentence on nil, `$range`/`range(start, end)`
  build the `AotRange` with the literal's inclusive flag, `len()` counts a
  range, `error(message[, code])` builds the error header with the message
  rendered by `str()`, and `assert(cond[, message])` raises the message or
  `assertion failed`. A `for-in` over a range now keeps its cursor inline in
  either direction, and a key/value loop over an array, a string or a range
  raises the VM's `key/value iteration ('for k, v in ...') requires a map, got
  '<type>'` instead of iterating with a nil value. `arm64_runtime_test` pins the
  success and failure paths on an Apple Silicon host.
- **The arm64 backend lowers `type`, `len`, `ord` and `chr`.** `type()`
  answers the VM's own type names from an interned table, and a class instance
  answers its class name, read from the map's `className`; `len()` counts a
  string's code points, an array's items and a map's fields; `ord()` decodes
  the single code point of a one-character string, over one to four bytes, and
  `chr()` encodes a Unicode scalar value after rejecting the surrogate range,
  so `chr(ord(c)) == c` holds for every code point. A wrong argument type now
  builds the VM's full sentence (`ord() expects a string argument, got
  'int'`, `len() is not defined for values of type 'int'`) by concatenating a
  prefix, the type name and the quote, which is the first arm64 message that
  quotes a type. The bodies are emitted only for a program that reads the
  names, so `hello` keeps its twenty-nine libSystem imports and its bytes.
  `arm64_runtime_test` pins the values and the failure texts on an Apple
  Silicon host, and `tests/native_build_arm64.oskl` (on the x86-64 parity
  list) carries the same shapes.
- **The arm64 backend lowers `std.math`.** `sqrt` is `fsqrt` (exactly
  rounded), `floor`/`ceil`/`round` are `frintm`/`frintp`/`frinta` with an `int`
  argument answered unchanged rather than converted, and `pow`, `log`, `exp`,
  `sin`, `cos` and `tan` resolve from libSystem. `double()` converts an `int`,
  a `bool`, a `float` or a `double`, and parses a string by trimming it into a
  dynamically sized stack buffer, calling `strtod` and requiring the whole
  trimmed text to be consumed -- `inf`/`infinity`/`nan` in any case and with a
  sign, and the VM's `(use inf, -inf or nan)` error for an infinity the text
  did not spell. `panic()`/`panic(value)` raise the value's text, or the word
  `panic`, over the existing fail helper. With them the Oskel layer in
  `std/math.oskl` -- `abs`, `min`, `max`, `clamp`, `sign`, `log2`, `log10`,
  `hypot`, `lerp`, `approxEqual`, `isNaN`, `isFinite`, `isInfinite`, `roundTo`,
  `gcd`, `lcm` -- runs in an arm64 image, and every failure quotes the VM's
  wording. The dynamic buffer needed `add sp, sp, xN`, which is the
  *extended*-register form: the shifted form reads register 31 as `XZR`, so the
  stack pointer was never reserved until `addSpReg`/`subSpReg`/`addSpToReg`
  encoded the option field. `arm64_runtime_test` pins the values, the imports
  and the failure texts.
- **A builtin owner's members are checked.** `string`, `array`, `range` and
  `error` answer a fixed set of names, so a member read, call or write outside
  it is now a compile error (`type 'string' has no member 'uppr'`, exit 65)
  instead of a runtime failure -- or, in a native build, a build-time one. The
  collection names are the shared `native::methods::kEntries` table, so a name
  the VM accepts and a backend lacks cannot slip through; a nullable receiver is
  checked against the type its name carries, so `s?.uppr()` on a `string?` is
  rejected too. A `map`, a class, a struct and `any` stay open: a `map` stores
  any key and a class instance answers an undeclared read with `nil`, so the
  checker does not guess. Fixture: `tests/member_builtin_surface.oskl` (VM/AOT
  parity); refusals in `tests/errors/member_unknown_*.oskl`.
- **`std.collections` gains the Java-style `Map` update surface and conventional
  collection spellings.** `HashMap` and `LinkedHashMap` add `getOrDefault`,
  `computeIfAbsent`, `computeIfPresent`, `compute`, `merge`, `replaceAll`,
  `keySet`, `entrySet` and `forEach`; the compute/merge forms treat a `nil`
  callback result as a removal, while `put` still stores an explicit `nil`.
  `ArrayList` adds `containsAll`, `removeIf`, `retainAll`, `removeAll` and
  `equals`. `ArrayDeque`, `LinkedQueue` and `LinkedStack` are conventional
  spellings that delegate to `Deque`, `Queue` and `Stack`, and
  `ConcurrentHashMap` does the same for `ConcurrentMap`. The portable classes
  are plain Oskel over the existing primitive surface, so the VM, the AOT
  backend and WebAssembly agree by construction; fixtures
  `tests/161_std_collection_aliases.oskl`,
  `tests/native_build_collection_aliases.oskl` and the extended
  `tests/native_build_concurrent_collections.oskl` pin the behavior.
- **The arm64 backend lowers the whole string-method surface.** `upper`/`lower`
  map each code point through the VM's own `kUnicodeUpperRuns`/
  `kUnicodeLowerRuns`, emitted as a 24-byte `{first, last, delta}` table only
  when a program's string constants mention the method; a measure pass and a
  write pass re-encode the mapped code point, so a mapping that changes the
  byte length (`\u0131` -> `I`, `\u01c6` -> `\u01c4`) is exact. `split` covers
  the VM's three shapes (whitespace runs with no leading or trailing empty
  field, an exact separator keeping its empty fields, an empty separator as
  `chars()`), `lines` drops one trailing `\r` per line and no trailing empty
  line, `replace`/`replaceFirst` scan with the VM's own advance, and
  `padStart`/`padEnd` cycle the fill's code points under the 64 MiB ceiling.
  Each method checks its arity before reading an argument, and the failure
  messages (`replace() search text cannot be empty`, `padStart() fill cannot
  be empty`, `split() expects between 0 and 1 arguments, got 2`) match the VM
  word for word. `arm64_runtime_test` carries the VM's own output as the
  expectation and runs it on an Apple Silicon host.
- **The arm64 backend lowers the numeric conversions.** `int`, `float` and
  `bool` take an `int`, a `bool`, a `float`/`double` or a string, and the string
  forms follow the VM's own parse rather than the C library's, so `int(" 42 ")`
  and `int("4.0")` answer what the interpreter answers; `isError`/`$isError`
  read the error tag. The failure texts are the VM's word for word (`cannot
  convert '<text>' to int`, `float is out of the integer range`, `cannot
  convert an empty string to float`), and `arm64_runtime_test`'s
  `runImageFailure` pins them on an Apple Silicon host.
- **The arm64 backend lowers ranges and the error surface.** `..`/`..=` build
  the 16-byte `AotRange` (`$range`/`range()`), `for-in` walks one in either
  direction, `len`/`length` answer the saturated distance, `==` compares the
  bounds (a fresh header per `..` makes identity useless) and
  `str`/`print`/`repr` render `a..b`/`a..=b` through one helper. The error
  surface lands with it: `error(message[, code])` builds the 16-byte
  `AotError`, `isError`/`$isError` read its tag, `$nonNull` (`a!!`) answers its
  argument or raises the VM's sentence, `.message`/`.code` are the two members,
  `assert` reports its string argument (or `assertion failed`) and `panic`
  reports `str(value)` through `oskel_fail` with exit 70 -- the VM's wording in
  every case. `tests/native_build_arm64.oskl` carries the shapes on the x86-64
  parity list, and `arm64_runtime_test` runs the same program and the failure
  texts on an Apple Silicon host.
- **`std.ui`: `TreeView` builds only the visible rows.** The tree used to
  flatten every expanded node into a row list before painting; it now walks the
  hierarchy to the viewport's row range, so a 100 000-node tree allocates only
  the rows it paints. Selection, expansion, lazy loading, drag and rename keep
  reading a row by index without materializing the rows above it. Fixture:
  `tests/native_build_ui_virtual_views.oskl` (VM, AOT and WASM).
- **`std.ui`: a `Table` header can stay pinned while the rows scroll.**
  `withStickyHeader(true)` draws the header at the top of the enclosing
  `Scroll` viewport, after the rows, so a sort click and a divider drag remain
  reachable without scrolling back. The header starts at the table's top edge,
  so the first scroll step does not move it. The option is off by default and
  leaves the display list of a table that does not use it unchanged. Fixture:
  `tests/native_build_ui_virtual_views.oskl` (VM, AOT and WASM); example:
  `examples/ui/table_sticky.oskl`.
- **`std.ui`: a virtualized `Table` sorts and edits.** `withRowBuilder` no
  longer disables `withSortable` or `withEditable`. Sorting reads each row once,
  keeps one column key per row and a stable source-index order, so the table
  never materializes its 100 000 row arrays; the painted order follows that
  index without touching the builder's backing store. Editing a virtual row
  reports its **source** index to `onEdit(row, column, value)`, so the owner
  updates the builder and the next paint shows the new value; the order stays
  until the next sort. `withRowBuilder` resets the order and the sort state. Fixture:
  `tests/native_build_ui_virtual_views.oskl` (VM, AOT and WASM); example:
  `examples/ui/table_virtual_sort.oskl`.

- **The VM's bound-method vocabulary is the shared catalogue.** `bindArray`,
  `bindString`, `bindMap` and `bindRange` answer a name only when
  `native/methods.h` carries it, so the table a member is checked against at
  compile time and the table the VM binds from are the same one in both
  directions: a method the catalogue drops stops binding, and
  a name it never carried cannot bind. `vm_test`'s
  `testBoundMethodVocabularyIsTheSharedCatalogue` binds every catalogue entry on
  the VM and asserts the name a bound method reports, which is the check that
  was missing when `parseIntAt`/`parseDoubleAt` shipped in one engine's string
  binder and not the other's.

### Changed
- **The IR emitter lowers the class fast paths, closing the regression the flip
  introduced.** The flip made the IR the default while the IR still called
  `member.get`/`member.set` for every field and `bound_call` without a cache for
  every method, so `classes` fell from 17.5 ms to 64.7 ms (3.7x) with every
  parity fixture still green, because they compare output and the output was
  right. Four rows of the bytecode body emitter now have an IR counterpart, each
  driven by the same emitter-independent analysis and found by the bytecode
  position the IR instruction was lifted from: the field inline cache (PHASE
  14.14), the dispatch inline cache (PHASE 14.13), the in-place field-builder
  fill (14.15) and the constructor prologue (14.17/14.21 -- `$setClass` as two
  header stores and a trivial `init` written out as its stores).
  `emitFieldBuilderBody` takes the destination store as a callable so both
  emitters share one body. `classes` is 17.5 ms and `classes-shared` 17.1 ms
  against the bytecode image's 17.2/16.8, so phase 2's "no benchmark
  regression" gate holds for the class row; `docs/aot-ir.md` §13.11 records the
  measurements and the fast paths still to port before the bytecode emitter can
  be deleted. `lower_test` asserts `instanceBuilds`/`initInlines` in both
  emitters now instead of skipping under the IR, and a pinned twin clears the
  other emitter's variable, so `OSKEL_BYTECODE_EMIT=1 ctest` no longer fails
  the IR twins.
- **The signature rule is unconditional: every `fn` must spell out its types.**
  `--strict-types`, `--loose-types` and the per-file `// oskel: loose-types`
  marker are removed from every driver (`oskel`, `oskelc`, `oskelld` and the
  LSP), and `Compiler::setStrictTypes` no longer has a user-facing switch: the
  rule runs on every compile, an imported module is compiled under the same
  rule as the file that imports it (`ImportedSource` lost its `looseTypes`
  field), and the error still names `any` as the escape. The standard library
  and the test corpus already spelled their signatures out, so the only files
  that changed were the 33 fixtures that carried the marker; the two tests that
  existed to pin the escape (`oskelc.strict_types`, `oskel.type_rule`) are
  gone with it. `--strict-types` on a command line is now an unknown option.
  `tests/errors/fn_arrow_missing_semicolon.oskl` was removed with the escape:
  it asserted an error design decision D17 does not define (the `;` after an
  expression body is optional) and only passed because the unannotated parameter
  was rejected first; `tests/filecheck/bare_bodies.oskl` is the D17 coverage.
- **`bindgen`, `oskelp` and `oskeldoc` are native images, not VM launchers.**
  CMake and the direct `build.sh`/`build.bat` build each tool with this build's
  `oskel build <main.oskl> --mode hosted --linker own`, so the installed
  executable carries the implementation, starts no interpreter and reads no
  source tree. The image keeps the old build path (`build/<tool>`), and the
  CTest commands plus the end-to-end scripts name `$OSKEL`/`$OSKELC` explicitly
  instead of relying on `build/` being on `PATH`. `tools/tool_main.cpp` is now
  only the fallback for arm64 macOS, where the hosted backend still has no
  `std.fs`/`std.os.process` surface; BACKLOG §20 item 56 records that gap. The
  tool sources and the project suites still ship under `share/*/src`.
- **`oskeldoc --out` writes each page as it renders it** instead of holding
  every page until the last module, which kept the whole tree live in the arena
  while the next model was parsed.
- **`std.json` parses and quotes in linear time on the AOT backend.**
  The parser indexes a per-parse array of code points built with `for ... in`
  instead of `text.chars()`, which the AOT string method implements by indexing
  from the start per character, and `_quote` assembles its parts once and
  joins them. A 48 KB model went from 2.3 s to 0.12 s, and `std_docs` through
  the native `oskeldoc` from 347 s to 14 s. `native_build_json` and
  `json_large` keep the two engines byte-identical.
- **The AOT IR emitter is the default body emitter for `oskel build`.**
  `emitBodies` builds every body from the IR unless `$OSKEL_BYTECODE_EMIT=1`
  (or `$OSKEL_IR_EMIT=0`) selects the bytecode emitter, which stays shipped as
  the escape hatch until phase 2 of `docs/aot-ir.md` §13.2 deletes it. The
  output of a program is the same as before -- the VM's -- but the *bytes* of a
  newly built image are the IR lowering's, so the frozen-image contract is now
  `--no-source-positions` *plus* the escape. Nothing else about a build
  changes: same CLI, same link modes, same targets.

  The gates moved with the flip instead of losing coverage. Every entry of
  `oskel_aot_parity_fixtures` keeps two runs: `oskel.build_binary_<f>` is the
  default (the IR) and `oskel.build_binary_bytecode_<f>` is the same harness
  with the escape, and `tests/build_binary.cmake` now asserts on stderr which
  emitter ran, in both directions, so neither twin can quietly become a copy of
  the other. `tests/ir_emitter.cmake` and `check_aot_unwind.cmake` name the
  escape for their bytecode half, and `lower_test`/`freestanding_test` run once
  per emitter (`lower_test.bytecode`, `freestanding_test.bytecode`) because the
  counters they assert on are the bytecode emitter's own fast paths.
  `docs/aot-ir.md` §13.10 records the change.
- **Loop-invariant hoisting in the IR.** `optimize` now moves the operand-free
  pure instructions of a natural loop -- its constants, and a global read when
  nothing in the loop can write a global -- into the loop's preheader
  (`docs/aot-ir.md` §12.3). `arith` goes from 132.8 ms to 97.1 ms (1.37x) for
  three hoisted constants; the rest of the benchmark suite stays inside the
  noise. An invariant *computation* needs its operands hoisted first, which is
  the next round, and `ir_test` pins both halves: the constants leave the loop
  and a global read stays when the body calls.
- **The AOT IR emitter lowers the optimized form.** `ProgramImage::irFunctionOf`
  now builds, promotes, *optimizes* and demotes before a function reaches the
  emitter, so a value the bytecode produced with a `MOVE` is no longer a slot
  the image stores and reloads: `arith` goes from 201.7 ms to 132.8 ms (1.52x),
  `arrays` 13.8 -> 11.7 and `classes-shared` 51.1 -> 48.7, with image sizes
  within 1 KiB. The remaining gap to the bytecode image is the 1:1 frame
  traffic, which is the allocator's job (`docs/aot-ir.md` §12.2, §15), so this
  is the pipeline every later optimization attaches to rather than the payoff.
  All 155 `oskel.build_binary_ir_<fixture>` twins are green with the pass in it.
- **The backlog checks and the Unicode case-table generator are Oskel
  programs.** `tools/backlog_numbers.py`, `tools/backlog_dashboard.py` and
  `tools/gen_unicode_case.py` moved to oskelp projects under
  `tools/<name>/src/`, and CTest drives them through the engine
  (`-DOSKEL_EXE`). The reports, exit codes and generated
  `include/unicode_case.h`/`src/core/unicode_case.cpp` are byte-identical to
  the Python versions; `unicode_case_tables` re-renders the tables and
  compares them, and the generator reads the vendored Unicode Character
  Database (`data/UnicodeData-15.1.0.txt` and `SpecialCasing-15.1.0.txt`).
- **The bundled UI/TLS dependency installer is Oskel too.**
  `tools/prepare_ui_deps.py` became `tools/prepare_ui_deps`, and
  `tools/prepare_ui_deps.cmake` is the command the docs and the release
  workflow use: it configures the tree, builds the `oskel` target without the
  bundle and then runs the tool, which keeps the pinned vcpkg checkout, the
  per-host triplets, the binary cache and the `CMAKE_PREFIX_PATH`/
  `OPENSSL_ROOT_DIR` export unchanged. CTest `prepare_ui_deps.plan` pins
  everything except the network clone and the vcpkg build.
- **`bindgen` is written in Oskel.** The C parser, the C header generator and
  the C++ bridge generator moved from `tools/bindgen.cpp`/`tools/cxxbind.cpp`
  to `tools/bindgen/src/bindgen/*.oskl`; the `bindgen` executable is now the
  same bootstrap `oskelp` and `oskeldoc` use, and the installed package ships
  the source under `share/bindgen/src`. The output is byte-identical to the C++
  implementation for every fixture (`bindgen.end_to_end`, `bindgen.target`,
  `cxxbind.generate`, `cxxbind.end_to_end`, `sdl.bindgen`, `sqlite.bindgen`,
  `postgres.bindgen`), and `bindgen.unit` replaces the C++ unit test. The C++
  API headers `include/bindgen.h` and `include/cxxbind.h` are gone with the
  implementation, so no second binding generator can be built. The engine
  gained `--binary-stdio`, which `bindgen` passes so its stdout is LF on
  Windows; the VM's own console output keeps the CRT's text mode.
- **One bootstrap for the Oskel tools.** `oskelp`, `oskeldoc` and `bindgen`
  are now the same `tools/tool_main.cpp`, compiled once per tool with
  `OSKEL_TOOL_<NAME>`; the three per-tool launchers are gone. Each tool's C++
  surface is that one entry point and its implementation stays Oskel, so a
  launcher fix reaches the three at once.
- **A `switch` clause and a `match` arm accept a single statement.** The block
  was mandatory; `if`, `while`, `for` and `defer` already accepted either, so
  `case 0: return "zero";` now compiles. The bare form is wrapped in a block,
  so its scope and its bytecode are the same as the brace form, and the
  formatter still writes the block when the body has more than one statement.
  The `match` statement form's "a match statement takes a '{ ... }' block per
  arm" error goes with it; the `match` *expression* form is untouched.
- **The `;` after an expression-bodied `fn` is optional.** `fn f(n: int): int
  => n * 2` and the same declaration with a trailing `;` are both accepted, for
  a function and for a class method. Nothing but the `;` ends an expression, so
  a program whose next line starts with `(`, `[` or an operator keeps it; the
  formatter always writes it.
- **An annotation argument accepts `:` as well as `=`.** `@Route(path: "/x")`
  parses like `@Route(path = "/x")`, matching map literals; `=` stays
  canonical, and both build the same annotation model.
- **The AOT IR emitter lowers closures and the cells a captured local lives
  in**, which is the callback surface: a lambda that reads (or mutates) an
  enclosing binding, two closures over one binding, a re-declaration inside a
  loop body, a nested re-export and the `map`/`each`/`filter`/`sort` callbacks.
  `$OSKEL_IR_EMIT=1` now prints the same bytes as the VM and as the
  bytecode-emitted image for 213 of the corpus's fixtures (109 before), with
  none diverging and every unlowered row still refused by name with exit 65.
  No user-visible change: the flag is internal and off by default, so every
  image is byte-identical.
- **The AOT IR emitter lowers a variadic proto**, the last row a container
  program needs, and it adds no IR instruction: a `rest...` parameter is an
  ordinary array, so the packing stays in the shared entry (`packRest` writes
  the array into the last parameter slot) and the emitter only has to word the
  arity guard `fixed or more` and stop the window copy at the fixed
  parameters. `$OSKEL_IR_EMIT=1` prints the same bytes as the VM and as the
  bytecode-emitted image for 288 of the corpus's fixtures (213 before), with
  none diverging and every unlowered row still refused by name with exit 65.
  Still no user-visible change: the flag is internal and off by default.
- **The AOT IR emitter is gated on the whole parity corpus.** Every entry of
  `oskel_aot_parity_fixtures` now registers a second test,
  `oskel.build_binary_ir_<fixture>`, which is the same harness with
  `OSKEL_IR_EMIT=1`: the image built from the IR has to print what the VM
  prints and exit as it exits, with the same stdin, arguments, run limits and
  link mode. `tests/build_binary.cmake` also fails when the build does not
  report the IR path on stderr, so the gate cannot become a second bytecode
  run if the env plumbing breaks. 155 twins, green.

### Deprecated
- **`trait` in favour of `interface`, and `extern "C" fn` in favour of
  `extern fn`.** Both spellings still compile to the declaration they always
  did, and both now report a warning that names the replacement:
  `'trait' is deprecated; write 'interface'` and `'extern "C" fn' is
  deprecated; write 'extern fn' or an 'extern "C" { }' block`. The keywords are
  expected to go in the next major version, which frees `trait`. `std/mem.oskl`
  and the fixtures moved to `interface`; `tests/69_interfaces.oskl` keeps one
  live `trait` so the alias is still exercised, and
  `tests/filecheck/{trait,extern_c_fn}_deprecated.oskl` pin the two warnings.

- **The builtin spellings `loadByte`, `storeByte`, `doubleBits`, `bitsDouble`,
  `floatBits` and `bitsFloat`, and the string methods `parseIntAt` and
  `parseDoubleAt`.** The naming convention (`docs/design-decisions.md` D7, D8)
  is `byte*` for a byte offset and `XtoY` for a conversion, so the canonical
  spellings are `byteLoad`, `byteStore`, `doubleToBits`, `bitsToDouble`,
  `floatToBits`, `bitsToFloat`, `parseIntAtByte` and `parseDoubleAtByte`. Both
  spellings compile and run identically on the VM, a native image and a
  WebAssembly module; the deprecated one reports a `deprecated` warning naming
  its replacement. `include/builtin_aliases.h` is the one table and the front
  end resolves it, so the builtin catalogue keeps one entry per builtin and no
  engine needs a second name. `byteLen` keeps its name on purpose: it counts the
  bytes a *pointer handle* owns, while `byteLength` is the *string* property.
  Fixture: `tests/168_builtin_aliases.oskl`.
- **`allFutures`.** `joinAll` names the operation; `allFutures` is now a
  front-end alias that warns and resolves to `joinAll`.

### Added
- **arm64 unwind and function-start tables.** `Arm64Image` records every lowered
  function, and the Mach-O object turns each into a local `__text` symbol plus a
  `__LD,__compact_unwind` entry, so `oskelld` and `ld64` close the image with a
  real `LC_FUNCTION_STARTS` and a `__TEXT,__unwind_info`. The prologue every
  proto shares (`stp x29, x30, [sp, #-16]!; mov x29, sp`, then the x19/x20 pair)
  is `UNWIND_ARM64_MODE_FRAME`, and the unwinder's `sp = x29` rule means the
  encoding needs no stack size, so a frame of any size is described exactly. The
  x86-64 object and image stay byte for byte.

### Fixed
- **A fused method call names the member's own position.** `xs.nope()` lowered
  to a fused member read plus a call, and the runtime error named the position
  of the `CALL`, one column past the member the VM reports. The fused site
  hands the member's line and column to `oskel_bound_call`, which publishes
  them (through a hidden flag global) only on the member-refusal path, so the
  sink skips its PC lookup for that one failure. The not-callable path keeps
  the call's position, and a program without a fused call keeps its image byte
  for byte. `tests/aot_member_refusal.oskl` pins the message and the position
  against the VM.
- **`....` is rejected by the lexer with a message that names the real
  operators.** The lexer matched `...` and left a stray `.`, so the parser
  reported a token the program never wrote. A run of four or more dots is now
  `'....' is not an operator; use '...' for a variadic parameter and '..'/'..='
  for a range`, pinned by `tests/errors/four_dots.oskl`.
- **`freestanding_test` and its `.bytecode` twin no longer share `/tmp` names.**
  Both CTest entries run the same binary and `ctest --parallel` can overlap
  them, so an image one process wrote was the one the other ran: two
  assertions failed at random while the binary passed alone. Every
  `/tmp/oskel_*` artefact is now mapped into a directory `mkdtemp` creates for
  the process.
- **The AOT IR's copy propagation invalidated the definition sites it moved.**
  `propagateCopies` erased every `Move` and returned without reindexing, so a
  fold in the next round of `optimize`'s fixed-point loop read a value's
  definition out of whatever instruction had slid into its index: in
  `native_build_field_ic` a `"inherit " + ""` folded into the `const.int`
  assembled from the constants that followed each string, and the image printed
  `7` where the VM printed the text. `OptimizeReindexesAfterDroppingACopy` pins
  the shape.
- **`for k, v in xs` lost its key/value form when an optimizer removed an unused
  `v`.** `ITER` carries the paired value in its own register (`-1` is the
  value-only form) and the runtime answers a non-map iterable with
  `key/value iteration ('for k, v in ...') requires a map`; the IR lift dropped
  the flag and the emitter inferred it from "is the paired value read", so a
  `for k, v in 0..2`, which must raise, iterated instead. The lift records it in
  the instruction's immediate now (`IterCarriesTheKeyValueForm`).
- **An arm64 Mach-O image read every global one page off.** `adrLong`
  (`adrp` + `add`) patches both immediates from section offsets, so the
  section has to start on a 4 KiB boundary; the ELF object has declared
  `sh_addralign` 4096 since the builtins landed, and the Mach-O halves had
  stayed at 16 -- the object's `__text` offset and `section_64.align`, the
  executable's `__text` file offset, and each input's offset in
  `linkRelocatableMachO`. An arm64 macOS image therefore computed every
  string/global address up to 4095 bytes away and died with signal 11 on the
  first `print` (`arm64_runtime_test`), while the Linux arm64 image under
  qemu stayed green. All three are page-aligned on arm64 now, x86-64 is
  untouched, and `link_macho_arm64_test`/`link_macho_test` pin the offsets and
  the alignment field on every host, since both build the image on Linux too.
- **A canonical member spelling compiled as a call and was rejected as a
  value.** `"12".parseIntAtByte(0)` resolved the alias, but
  `let f = "12".parseIntAtByte` was reported as `type 'string' has no member
  'parseIntAtByte'`, because type inference checked the raw name against the
  builtin vocabulary. It resolves the alias first now.
- **The x86-64 bound-method table bound the wrong body for a string method.**
  The binder's string list carried 22 of `include/native/methods.h`'s 24 names,
  and the selector fallthrough answered `parseIntAt` and `parseDoubleAt` with
  the last entry's body, so `"12".parseIntAt(0)` ran `byteSlice` and every
  program that read one failed with `method is not available in this image` --
  in the interpreter and in a compiled image alike. `method_parity` now reads
  the four x86-64 tables as well as the VM's binders and compares them with the
  vocabulary.
- **The sanitizer job runs the suite in the time it has, and `std_docs` is out of
  the GC-stress run.** A sanitized Debug build needs minutes for one `ui` AOT
  fixture (35 s of pure lowering in Release) and `oskelp.end_to_end` spawns
  dozens of compilations, so the four ASan/UBSan shards spent 1500 s per fixture
  and failed on twenty-eight timeouts with nothing else red; those fixtures now
  carry `asan-slow` and the job filters with `-LE "gc-stress-slow|asan-slow"`.
  `std_docs` joins `gc-stress-slow`: `oskeldoc` over `std` is quadratic under a
  collection per safe point, which is what the GC job reported. The Release
  matrix still builds and runs every excluded fixture on three platforms, and
  the reason each label exists is written down in `AGENTS.md` so the next
  fixture is added to a list instead of to a skip.
- **A Windows shared library initializes its C runtime.**
  `oskel build --mode hosted --emit-shared` linked the DLL with `cl /LD` and
  `/NOENTRY`, which is the resource-only shape: no `_DllMainCRTStartup`, so
  `_CRT_INIT` never ran and the tables `_setmode` and `malloc` read were
  uninitialized. The caller died with an access violation before the module body
  ran, which is what `oskel.build_library_shared_windows` reported. The link now
  keeps the CRT entry point; the POSIX and macOS halves were already correct.
- **An invalid descriptor is a runtime error on Windows, not a process kill.**
  `Platform::waitReadable` maps each CRT descriptor with `_get_osfhandle`, and
  the UCRT's invalid-parameter handler is a fast fail, so `awaitReady(999999, 0)`
  ended the VM with `0xc0000409` instead of raising `wait() needs a file system`
  -- `oskel.build_runtime_error_wait_invalid` failed on every Windows runner
  because the harness could not even capture the VM's reference message. Both
  halves now reject a descriptor outside the CRT table before the call: the
  interpreter bounds it with `_getmaxstdio` (`src/core/platform_posix.cpp`),
  and the x86-64 image emits the same two compares in `emitWindowsWaitHelper`,
  whose `-1` reaches `$wait` as the runtime error. `_getmaxstdio` joins the own
  linker's UCRT imports. The fixture became
  `tests/native_build_wait_invalid_windows.oskl`, a VM/image parity run
  (`oskel.build_binary_native_build_wait_invalid_windows`) that prints the
  awaited error value instead of exiting 70: an async body reports a raise as
  the error it settles its future with, which is the only way both engines can
  be compared on that path.
- **The GC stress job runs the fixtures that are quadratic under a collection
  per safe point.** `142_std_compress`, `144_std_zstd` and the three
  `ui_virtual_views` variants build their structures one object at a time, so
  the stress run spent its 1500 s CTest timeout on them (and the WebAssembly
  variant failed at the 60 s the harness gives the VM reference run). They carry
  the `gc-stress-slow` label the job already filters on, so the rest of the
  suite still runs under `OSKEL_GC_STRESS`.
- **A WASI host that cannot list a directory no longer looks like an empty
  one.** uvwasi compiles `fd_readdir` out on Windows, and
  `hosts/wasm/wasi.mjs` answered `[]`, which made `std.fs.dir.removeTree` leave
  a non-empty directory behind and `listDir` report nothing. The adapter answers
  `null` -- the "cannot list" answer -- so the module raises
  `cannot list directory '<path>'`. `oskel.build_wasm_fs_wasi` is registered on
  POSIX only for that reason; `oskel.build_wasm_fs` covers the same module code
  through `node:fs` on every platform (BACKLOG §6 item 67).
- **An empty class instance prints `Empty {}` on every engine.** The VM
  produced `Empty {}}` (a doubled closing brace) and the x86-64 and
  WebAssembly printers produced `Empty {  }` (the empty-map padding), while a
  plain `{}` was already correct. The three printers now agree, and
  `tests/native_build_ctor.oskl` (VM/AOT) and
  `tests/native_build_wasm_classes.oskl` (VM/WASM) pin the empty instance.
- **A worker VM starts with the parent's shared class method tables.**
  `prepareSharedMethodTables` writes each builder's slot on the shared proto and
  sizes the parent's cache, but `VM::fork()` left the child's vector empty, so
  the first class construction in a `std.thread` worker after the main thread
  had constructed one indexed out of bounds and crashed. The child now copies
  the vector, which keeps the slots aligned;
  `tests/171_std_thread_classes.oskl` pins a class and a `std.http.Request`
  built in both threads.
- **The arm64 runtime fixtures and the macOS arm64 build tests match the
  current runtime.** `assert(false, value)` renders a non-string message
  through `str()` on arm64, as the VM does, instead of always reporting
  `assertion failed`. The hello image's import set is the one it needs, so
  `pow` is imported only by a program that uses `**`, the
  multi-character `ord()` failure uses the VM's wording, the UTF-8 index
  expectation is the real `é` (not its double-encoded spelling), and the
  pointer fixture writes every buffer byte before `cstr()`, so it no longer
  compares against a truncated string. `oskel.build_arm64` and
  `oskel.build_arm64_own` pass `--mode hosted` explicitly, and
  `build_binary.cmake` skips its `ldd` assertion on macOS, which has neither a
  freestanding image nor `ldd`.
- **A Windows UI program no longer gets a console window behind the frame.** The
  image of a program that imports `std.ui.window` is written with the PE GUI
  subsystem (`/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup` through `cl`,
  `--subsystem,windows` plus the console CRT entry for mingw, and the same
  field in the own PE linker), so the loader creates no `cmd` window. The
  handles the process inherits from the terminal it was started from stay
  valid, so `print` still reaches that terminal; started from Explorer the
  image has no console at all, as in any GUI program. Every other program keeps
  the console subsystem.
- **arm64: the Mach-O deployment target.** The object writer and the linked
  executable tagged every image `minos 10.15`, and 11 is the first macOS release
  that runs arm64, so the loader refuses an arm64 image built below it. An
  arm64 image now names 11.0 and an x86-64 one keeps 10.15.
- **`extends`/`implements` name the modules the file imports when the parent is
  unknown.** A plain `import modules.animals;` binds `animals.Animal`, so
  `class Dog extends Animal` failed with `class 'Dog' extends unknown class
  'Animal'` and nothing else, which reads like a typo in the parent's name. The
  diagnostic now appends the `(this file imports: ...)` hint `unknown type name`
  already carried, on both the `extends` and the `implements` path, and
  `docs/language.md` §4.7.1 says which import form binds the plain name.
  Fixtures: `tests/errors/extends_unqualified_import.oskl` and
  `tests/errors/implements_unqualified_import.oskl`.
- **`type()` answered `nil` for every value on arm64, and the type-quoting
  failure messages were malformed.** `emitTypeNameOf` compared a tag and bound
  its branch target on the very next instruction, so the chain fell through
  into the first entry and `type(1)` printed `nil`; the loop now jumps over the
  entry it did not match. The four message prefixes and the closing-quote tail
  that `emitTypeFail` concatenates were raw `addMessage` blobs read as
  `AotString` headers, and the closing quote was concatenated *before* the
  prefix, so `ord(1)` printed `'ord() expects ... got 'int`; the prefixes now
  come from `addStringMessage` and the tail is the second operand. `ord()` and
  `chr()` also read their argument's payload before loading it, so the failure
  path quoted an uninitialised register. The string methods' argument errors
  now carry the VM's full wording (`contains() expects a string text, got
  'int'`, `substr() expects an integer length, got 'string'`) instead of the
  shared `string method argument must be a string`, and every method checks
  its arity before reading an argument (`chars() expects 0 arguments, got 1`,
  `substr() expects between 1 and 2 arguments, got 0`). `arm64_runtime_test`
  carries the VM's text for all of them.
- **`bindgen --cxx` no longer ends the generated module with a blank line.**
  The trailing separator after the last function failed `oskel-fmt --check`
  and was only invisible because the checked-in `std/internal/skia.oskl` had
  been trimmed by hand. The generator now trims it, `cxxbind.generate` asserts
  the generated file ends on its closing brace, and `std/internal/skia.oskl`
  is regenerated from the descriptor.
- **`std/ui.oskl` is formatted again.** The wrapped `if` that dispatches
  typeahead to `Menu`/`ContextMenu`/`MenuBar` landed with a hand-indented
  continuation line, so `oskel.fmt_corpus` failed on `main`; the corpus style
  puts the continuation at the statement's own indentation (`std/ini.oskl`
  and `std/sql.oskl` show the same shape).
- **One method that never mentions `self` no longer costs a class its shared
  method table.** `analyzeMethodBuilder` required every method body to carry
  exactly one upvalue (the receiver), so a single factory method
  (`fn make(): P { return P(); }`) -- or any method that only uses its
  parameters -- sent the class back to a per-instance table and every
  construction rebuilt the N method closures. A body that captures nothing is
  now accepted: it is stored as-is, and the receiver the unbound call appends
  is a slot it never reads. 200 000 constructions of a two-field class with one
  self-less method went from 37.8 ms to 13.9 ms, and a six-method class from
  53.0 ms to 13.0 ms, with identical output. Fixtures:
  `tests/102_shared_method_table.oskl` (`Constant`, `Factory`) and
  `lower_test`'s `testSelfLessMethodKeepsTheTableShareable`.

### Added
- **The arm64 macOS target is on the CLI.** `oskel build --target macos-arm64`
  lowers through `arm64::lowerArm64Program`, writes the Mach-O object and closes
  it with the host C compiler (`-arch arm64`, the destination's architecture, so
  either Mac cross-links the other) or with `--linker own`, which needs no C
  toolchain and emits the image's ad-hoc signature. The destination is
  hosted-only: macOS has no freestanding image, so `--mode freestanding` is
  reported rather than silently replaced. An `export fn` is refused with the
  same "no C entry point yet" message a freestanding x86-64 build gives, and
  `oskelld -r` still rejects an arm64 object. The fixture
  `tests/native_build_arm64.oskl` covers the surface the lowering binds today
  (scalars, arithmetic and comparison, closures and upvalues, variadics,
  arrays, maps, strings and their methods, slicing, `str` and interpolation) and
  runs on the VM, on the x86-64 AOT backend and, on an Apple Silicon runner, on
  the arm64 image itself. `oskelc.parity_arm64` pins the two entry points to the
  same bytes on every host.
- **Vector icons in the UI widgets.** The widgets no longer paint `>`, `v`,
  `+`, `-`, `✓` or `x` as text: `std.ui.widgets.internal` owns an `icon(name)`
  renderer that draws stroked `line` commands for `chevron-left`,
  `chevron-right`, `chevron-down`, `chevron-up`, `chevrons-left`,
  `chevrons-right`, `arrow-left`, `arrow-right`, `plus`, `minus`, `check`,
  `x` and `file`. `Button.withIcon(name)` draws one instead of its label,
  `Icon` and `IconButton` accept a name as well as a text glyph, and
  `Accordion`, `Expander`, `SplitButton`, `NumberField`, `Stepper`,
  `FilePicker`, `Calendar`, `Checkbox`, `Table`, `Pagination`, `Carousel`,
  `TransferList`, `Alert`, `Modal`, `SearchField` and `Menu` use it. The
  display list stays portable: an icon is a set of `line` commands, so the VM,
  the AOT binary and WebAssembly render the same pixels, and the headless
  screenshot renderer and `hosts/wasm/oskel_ui.mjs` paint the same stroke.
  Fixtures:
  `tests/native_build_ui.oskl`, `tests/native_build_ui_tree.oskl`,
  `tests/native_build_ui_controls.oskl`, `tests/native_build_ui_batch1.oskl`,
  `tests/run_wasm_ui_host.cjs` and the regenerated
  `examples/ui/screenshots/` images.

- **A union member needs every alternative.** A member read, call or write on a
  union is now checked statically: it is accepted only when every alternative
  answers it, because the value narrows to one of them at run time and the
  others would raise. `string | array` keeps `length` and `error | map` keeps
  `message` (typed as the alternatives' common type), while `r.upper()` on
  `int | string` is `type 'int | string' has no member 'upper'` with exit 65
  instead of a runtime failure on the int half. An open type stays exempt (a
  `map` stores any key, `any` is dynamic, a type the module does not declare is
  not guessed at), the check is compile-time only -- the bytecode and the
  runtime are unchanged, so the VM, `oskel build` and WASM agree by
  construction -- and `if (isError(v))`, `match` or `v as error` is how the
  member of a single alternative is reached. Fixture:
  `tests/union_member_common.oskl` (VM, AOT and WASM); rejections in
  `tests/errors/union_member_{missing,error,assign}.oskl`.
- **`@Override`.** A class method marked `@Override` asserts that it overrides
  a method the parent class declares (inherited from an ancestor or injected
  from an interface included) or one an implemented interface requires; a
  method that overrides nothing is a compile error, so a renamed parent method
  no longer turns the child's method into a silent addition. `init` cannot be
  marked, the annotation takes no arguments and is not repeated, and `Override`
  is a reserved annotation name. It is compile-time metadata and emits no
  bytecode, so the VM, the AOT backend and WASM agree by construction.
  Fixture: `tests/159_override.oskl` (VM/AOT parity) plus the
  `tests/errors/override_*.oskl` refusals.
- **`MenuItem` for `Menu`.** A menu row can now be a `MenuItem` with a
  right-aligned shortcut, an icon glyph, a disabled flag and a check box;
  strings and `MenuItem` values mix in one menu. `Menu.isItemDisabled`,
  `isItemCheckable` and `isItemChecked` read the item's own state, and
  activation toggles it. Fixture: `tests/native_build_ui_application.oskl`.
- **A class's field map is filled in place by a native build.** The
  `$class$fields$Name` builder inserted one constant per field with a
  `SETTABLE` call each -- a helper call, a name scan and a growth check per
  field, on the one code path that runs per instance. `analyzeFieldBuilder`
  matches that fixed shape and the backend writes the entries itself, so the
  map is indistinguishable (same keys, same values, same order) while the calls
  disappear. A field whose initializer is an expression and a class with a
  parent keep their builder. Two million constructions of a two-field class went
  from 18.9 ms to 12.9 ms and the same class with an `init` from 109.7 ms to
  65.9 ms, while an empty class is unmoved; `classes-shared` 40.7 ms to
  38.0 ms. Fixture: `tests/native_build_ctor.oskl`.
- **A UI tutorial, and the gate that keeps its example compiling.**
  `docs/tutorial-ui.md` builds `examples/ui/hello.oskl` -- a 42-line window with
  a heading, two lines of text and a button that counts its clicks -- line by
  line, the way `docs/tutorial-cli.md` does for the CLI: the three layers
  (`std.ui` portable, `std.ui.window` presentation, the SDL3/Skia bindings
  internal), why a handler rebuilds `root.child` and when `ui.bind` is the
  better answer, how to run it on an installed SDK and as a native binary, and
  how `--dump` renders the display list with no display -- the path
  `tools/capture_ui_screenshots.py --only hello` paints into the screenshot the
  page opens with. The programs under `examples/ui/` are outside the
  `examples/*.oskl` glob (they need SDL3 to run and cannot be built
  freestanding), so nothing compiled them; `oskel.check_ui_examples` now runs
  `oskel -c` over all of them on every platform.

- **arm64: `chars`.** `s.chars()` returns one single-character string per code
  point, so a multibyte character is one element. Pinned by `arm64_runtime_test`
  (the array is indexed, since the backend does not render an array of strings
  yet) and matched the VM under Unicorn.
- **arm64: `substr`.** `s.substr(start[, length])` slices by code point with the
  VM's negative-index and clamp rules, so a multibyte character is one unit. The
  byte range is found by walking code points; the result is a fresh string.
  Pinned by `arm64_runtime_test` and matched the VM under Unicorn.
- **arm64: `trim`, `trimStart` and `trimEnd`.** Strip Unicode White_Space
  (`kUnicodeSpaceRanges`) from the selected end(s) with a code-point decode, so
  a multibyte character and an ideographic space are handled like the VM. The
  trimming image is pinned by `arm64_runtime_test` and matched the VM under
  Unicorn.
- **Menu typeahead.** Typing a prefix in a focused `Menu` jumps to the next
  visible row that starts with it, case-insensitively, and an open popup
  forwards the prefix to its submenu. The buffer resets after 800 ms and a
  repeated prefix falls back to its last character so one key cycles through
  matches. Fixture: `tests/native_build_ui_application.oskl` (VM, AOT and WASM);
  `examples/ui/menu_typeahead.oskl` renders the jump as a GIF.
- **`MenuBar` typeahead.** Typing a prefix in a focused `MenuBar` opens the
  first top-level menu whose label starts with it, and once a menu is open the
  prefix searches that menu's rows. The buffer resets after 800 ms and a
  repeated prefix falls back to its last character. Fixture:
  `tests/native_build_ui_application.oskl` (VM, AOT and WASM);
  `examples/ui/menubar_typeahead.oskl` renders the jump as a GIF.
- **`ToastStack` pauses on hover.** A toast under the pointer stops its
  timeout and resumes with the remaining time when the pointer leaves, so a
  notification does not disappear while it is being read.
  `withPauseOnHover(false)` keeps the countdown running. Fixture:
  `tests/native_build_ui_application.oskl` (VM, AOT and WASM).
- **`ToastStack` notifications.** `ToastStack(maxVisible)` stacks `Toast`
  banners in one overlay layer, places them in a corner or centre, hides the
  oldest when the cap is reached and drops expired or closed toasts on the next
  tick or layout. Fixture: `tests/native_build_ui_application.oskl` (VM, AOT and
  WASM); `examples/ui/gallery.oskl` shows two stacked toasts.
- **A field access on a class instance is one load (PHASE 14.14).** A member
  read or write with a constant name now caches the entry the name resolved to
  -- the class name, the entry index and the canonical key stored at that index
  -- in three hidden globals, and validates all three inline before it touches
  the entry. `p.x` and `p.x = v` on an instance cost about 26 instructions
  instead of a `oskel_member_get`/`oskel_member_set` call that re-walks the
  entries by name, and a plain map, another class or a field the instance no
  longer has falls back to the helper and its diagnostics unchanged. The
  benchmark rows moved from 8.4 to 3.7 ms (`fields`), 47.0 to 30.3 ms
  (`classes`) and 41.2 to 27.2 ms (`classes-shared`), with identical checksums.
  Fixture: `tests/native_build_field_ic.oskl`.
- **`std.collections`: AVL trees, graphs and thread-safe collections.**
  `SortedSet`/`SortedMap` now use an AVL tree, so insertion, removal and lookup
  are `O(log n)`; `TreeSet`/`TreeMap` are their conventional spellings.
  `SortedBag`/`TreeBag` add an ordered multiset. `Graph`/`Digraph` cover
  adjacency, BFS, DFS, components, topological order and Dijkstra.
  `ConcurrentMap` and `BlockingQueue` live in `std.collections.concurrent` and
  are hosted-only because they use `std.thread`. Fixtures:
  `tests/158_std_collection_advanced.oskl`,
  `tests/native_build_concurrent_collections.oskl` and
  `examples/collections_stdlib.oskl`.
- **`std.collections`: array, hash-map and hash-set classes.**
  `ArrayList` adds indexed O(1) access with `get`/`set`/`insertAt`/`removeAt`/
  `slice`/`sort`/`reverse`; `HashMap` adds a type-tagged scalar-key map and
  `LinkedHashMap` guarantees insertion order. `HashSet` and `LinkedHashSet`
  are the conventional spellings of the existing insertion-ordered `Set`.
  Fixtures: `tests/160_std_collection_containers.oskl` and
  `tests/native_build_collection_containers.oskl`.
- **WebAssembly: the file surface.** `std.fs` and `std.fs.dir` now build and run
  on the WebAssembly backend: the 16 `readFile`/`writeFile`/`fileExists`/`fs*`
  builtins are lowered and reach the host through `oskel.fs*` imports. The Node
  runner backs them with `node:fs` (`hosts/wasm/node_fs.mjs`) and the WASI
  adapter with `path_open`/`fd_read`/`fd_seek`/`fd_readdir`/`path_filestat_get`
  over its preopens, so `tests/native_build_wasm_fs.oskl` produces the VM's
  output byte for byte on both (`oskel.build_wasm_fs` and
  `oskel.build_wasm_fs_wasi`). The builtin catalogue records the family as
  `Files`, `isCore` includes it, and `builtin_catalogue` now requires the module
  to implement those names, so a builtin added to the VM or the x86-64 backend
  without a WASM body fails the suite instead of trapping at run time.
- **Form-wide validation.** `FormField.withValidator(check)` installs a
  callback that receives the child and answers `""` when it passes or the
  message to show; `FormField.validate()` runs it and shows or clears the
  error. `ui.validate(root)` walks every `FormField`, runs each validator,
  focuses the first field that fails and returns whether the whole form
  passed. A field without a validator passes unless it already shows an error,
  so a program-set message survives the sweep. Fixture:
  `tests/native_build_ui_form_field.oskl` (VM, AOT and WASM).
- **`FormField` validation states.** `withRequired(true)` appends `*` to the
  label, `withHelp(text)` adds a hint below the child and `withError(text)`
  replaces it with a validation message; `clearError()` removes it and
  `hasError()` reports it. The label keeps its size and colour across the
  rebuild, and the hint and error use their own muted and red defaults. Fixture:
  `tests/native_build_ui_form_field.oskl` (VM, AOT and WASM).
- **Anchored tooltips.** `Tooltip.withAnchor(widgetOrRect, gap)` places the
  label centered above its anchor, flips it below when the top overflows and
  clamps it to the viewport; `withPlacement("bottom")` starts below. The
  position is recomputed on every layout, so a resize or a scroll keeps the
  tooltip attached. Fixture: `tests/native_build_ui_application.oskl` (VM, AOT
  and WASM); `examples/ui/gallery.oskl` anchors its tooltip to the dialog
  button.
- **The diagnostic `code` reaches the editor.** `oskel_frontend_check` now
  carries the file name and the diagnostic `code` in its JSON
  (`{ok, file, diagnostics:[{file, severity, line, col, code, message}]}`), and
  both language servers (`_diagnostic` in the Oskel server and `diagnostic` in
  the C++ one) set `Diagnostic.code`, so an editor on the LSP sees the same
  stable code an editor on `oskel -c --json` does.
- **arm64: `repeat` and `reversed`.** `s.repeat(n)` copies the text `n` times
  (a negative count and a result over 64 MiB fail like the VM; an empty receiver
  or a zero count is `""`), and `s.reversed()` reverses the code points, not the
  bytes, so a multibyte character stays whole. Both were verified against the VM
  under Unicorn and are pinned by `arm64_runtime_test`.
- **arm64: `contains`, `startsWith`, `endsWith` and `indexOf`.** A `s.method(arg)`
  call is lowered by fusing the `GETTABLE` with the `CALL` (the shared
  `fusedMemberCalls` analysis), so no bound-method closure is built; a method
  read as a value still fails cleanly. `contains`/`startsWith`/`endsWith` are
  byte comparisons and `indexOf` answers the code-point index of the first byte
  match, matching the VM (including a multibyte needle). A method the backend
  does not lower yet (any other string method, or an array/map method) exits 70
  with a dedicated message instead of mis-compiling. `arm64_runtime_test` runs
  the fixture on an arm64 macOS host; the image was also emulated under Unicorn
  and matches the VM byte for byte.

- **`std.zstd` compresses.** `encode` now writes compressed blocks: a block
  that is not one repeated byte is Huffman-coded as a literals section with
  `Number_of_Sequences = 0`, with the tree in the direct weight description
  and one stream for a small block or four for a large one. A block that does
  not shrink, a block whose highest byte is above 128 (the direct description
  names at most 129 symbols) and a code longer than 11 bits keep the raw or
  RLE form, so a frame never grows past its payload plus the framing.
  `tests/check_zstd_encoder_interop.py` decompresses every frame with Python's
  `zstandard`.

- **`oskel -c --json`, a structured check report.** `--check --json` prints one
  object to stdout -- `{ok, file, diagnostics:[{file, line, column, severity,
  code, message}]}` -- instead of the text report, with the same exit codes
  (0 clean, 65 compile error) and a usage error (64) when `--json` comes
  without `--check`. The column stays the compiler's UTF-8 byte column. The VS
  Code extension now runs `-c --json` and falls back to the stderr parser when
  the output is not the document (an engine that predates the flag), so the
  diagnostic carries `Diagnostic.code` and a tool can select it without
  matching its prose. `tests/run_check_json_case.cmake` pins the document.
- **Every diagnostic carries a stable code.** The `code` field of
  `CompileError` and `Warning` now comes from a closed vocabulary in
  `src/core/errors.h` (`diag::`): the errors are `syntax`, `lex`, `semantic`,
  `unknown-name`, `unknown-type`, `arity`, `not-assignable`,
  `duplicate-declaration`, `unsupported`, `constant`, `module` and `internal`,
  and the warnings `unused-must-use`, `deprecated`, `no-such-field`,
  `duplicate-case` and `int-overflow`. A `CompileError` raised without a
  code is `syntax`, because the parser owns most of the sites; `Compiler::fail`
  defaults to `semantic` and the lexer passes `lex`, and the actionable
  families are named where they are raised. The vocabulary is documented in
  `docs/language.md` beside the JSON report.

- **`std.ui` reactivity: signals, computed values and effects.** `ui.signal`
  holds mutable state, `ui.computed` a lazily memoized derived value and
  `ui.effect` a side effect; dependency tracking is automatic, `ui.flush` runs
  the queue once per frame and `ui.bind` updates a widget in place and marks
  the tree for a new layout. The window loop calls `ui.flush`, so a `set` from
  a callback repaints without rebuilding the tree. The layer is pure Oskel, so
  the VM, the compiled image and WebAssembly agree
  (`tests/native_build_ui_reactive.oskl`, `oskel.build_binary_ui_reactive`,
  `oskel.build_wasm_ui_reactive`); `examples/ui/reactive.oskl` is the counter
  reference.
- **`std.ui`: virtualized `List`.** `List.withRowBuilder(count, builder)`
  builds rows on demand instead of holding an array, and a `List` inside a
  `Scroll` (directly or through a plain container) now paints only the rows
  inside the visible viewport. A 100 000-row list costs the viewport, not the
  data, and `itemAt(index)` reads any row. A standalone list keeps painting
  every row. A `Scroll` nested inside another now intersects its child's
  visible range with the inherited one, so a list that an outer scroll has
  not reached builds no rows and one that is partly clipped builds only the
  intersection. Fixtures: `tests/native_build_ui_virtual_list.oskl`,
  `oskel.build_binary_ui_virtual_list` and
  `oskel.build_wasm_ui_virtual_list`.
- **`std.ui`: sibling z-order.** `Component.withZIndex(n)` orders a child
  inside its layout: a higher value paints later and wins the pointer, and equal
  values keep insertion order. It applies to `Overlay`, `StackLayout`, `Column`,
  `Row` and every `Layout` subclass, so a modal can sit above a toast without
  depending on insertion order. Fixture:
  `tests/native_build_ui_z_order.oskl` (VM, AOT and WASM).
- **`std.ui`: virtualized `Table` and culled `TreeView`.**
  `Table.withRowBuilder(count, builder)` builds one cell array per visible row,
  and both `Table` and `TreeView` paint only the rows inside their `Scroll`
  viewport; the tree still flattens its nodes, but its display list is bounded
  by the viewport. Sorting and editing stay on the array form of a table.
  Fixtures: `tests/native_build_ui_virtual_views.oskl`,
  `oskel.build_binary_ui_virtual_views` and
  `oskel.build_wasm_ui_virtual_views`.

- **`std.ui`: event routing and bubbling.** `Component.on(kind, fn)` installs a
  handler and `off` removes it; a pointer event captures from the root to the
  hit widget, runs the target, then bubbles back. `Event.stopPropagation()` ends
  the walk and `preventDefault()` marks it handled, and `ui.dispatch` routes a
  custom kind. `pointerdown`, `pointerup`, `pointermove`, `click` and `wheel`
  are dispatched automatically; `keyDown` routes a `keydown` from the focused
  widget to the root, and a handler's `preventDefault` suppresses the window's
  own action. Fixture: `tests/native_build_ui_events.oskl` (VM, AOT and WASM).

- **`std.xml`, the XML reader and writer.** A document is a tree of maps
  (`name`, `attrs`, `children`, `text`); `parse` accepts the XML declaration,
  comments, processing instructions, a `DOCTYPE` and `CDATA`, decodes the
  named and numeric entities and reports a malformed document with its line
  and column, while `tryParse` answers it as an `error` value. `child`,
  `children`, `findAll`, `attr`, `text` and `allText` walk the tree,
  `escape`/`unescape` handle the entities and `toText` writes it back.
  `tests/check_xml_interop.py` compares the tree and the serialisation with
  Python's `xml.etree`.

- **Widget queries and `scrollIntoView`.** `Component.withId(id)` names a
  widget, `ui.findById` reads it back, and `ui.find`/`ui.findAll` search the
  tree by predicate or `type()`. The walk covers `children`, `child`, `overlay`
  and `menuBar`, so a popup is part of the query. `ui.scrollIntoView(root,
  target)` moves every ancestor `Scroll`, inner first, until the widget is
  visible and reports whether an offset changed. Fixture:
  `tests/native_build_ui_query.oskl` (VM, AOT and WASM).

- **`codegen_test` executes the `ucomisd`, all-register `push`/`pop` and
  x87 paths.** The byte-exact encodings were already pinned; the new cases run
  the emitted code: `ucomisd` + `setp` reports a NaN through PF, `push`/`pop`
  of `rbx`, `rdi`, `rsi` and `r12`-`r15` writes and restores every saved
  register, and the `%` body for doubles (`fld`/`fprem`/`fnstsw`/`test ah, 4`/
  `jne`) matches `std::fmod` across one reduction, an exact multiple, a
  negative dividend, a multi-`fprem` pair and a 1e300 dividend (BACKLOG §19
  #15).

- **Accessibility semantics.** `ui.accessibility(root)` returns the semantic
  tree in paint order: one entry per meaningful widget with its role, label,
  current value, `disabled`/`focused` state and window-relative bounds. Standard
  widgets get their role automatically (`Button` is a `button`, `TextField` a
  `textbox`, `Slider` a `slider`, `Table` a `table`, ...), and
  `Component.withAccessibility(role, label)` overrides both fields. A widget
  with no role is decorative and stays out, so the tree carries only what a
  screen reader needs. Fixture: `tests/native_build_ui_accessibility.oskl` (VM,
  AOT and WASM).

- **`oskeldoc`: the generated `docs/std` tree, HTML tables and nested lists, and
  a `.oskc` mode (BACKLOG §20 #23).** The standard library is now documented by
  a checked-in, generated tree: `docs/std` is rendered from the modules' own doc
  comments, and the `std_docs` test re-renders it and compares every page, so a
  comment edited without regenerating fails the suite and so does a page no
  module produces any more. The HTML renderer converts a pipe table into
  `<table>`/`<thead>`/`<tbody>` and a deeper `-` item into a nested `<ul>`
  (a heading, a block quote or a numbered list still stays in its paragraph),
  and the index summary is the module doc's first sentence instead of its first
  wrapped line. `oskelc -c file.oskl --emit-docs` embeds the documentation model
  in the image (`.oskc` version 11), so `oskeldoc`/`--docs-json` render an
  installed `.oskc` whose source is gone; a plain image keeps the erasure
  contract and is refused by name with exit 65 instead of printing `{}`.
  `tests/run_oskeldoc_case.cmake` drives the blocks, the summary and the image
  round trip.

- **arm64: array and string slicing.** `$slice` lowers for both receivers: an
  array answers a fresh `AotArray` of the selected items and a string a fresh
  `AotString` of the selected code points, following Python's slice rule (a
  nil bound is absent, a negative bound counts from the end, the step defaults
  to 1 and a negative step reverses). A positive step walks the string's code
  points once; a negative step indexes with the existing `oskel_string_index`.
  The receiver, bound and zero-step errors carry the VM's wording
  (`cannot slice a value of type 'int'`, `slice start must be an integer`,
  `slice step must not be zero`). `arm64_runtime_test` runs the fixture on an
  arm64 macOS host; the image was also emulated under Unicorn and matches the
  VM byte for byte.
- **Annotation processing runs in rounds (BACKLOG §20 #24).** A processor may
  now consume another processor's output: each round re-collects the model, so
  a module generated in one round is an ordinary module of the next, and a
  processor never reads back its *own* output. The model carries a `generated`
  list (`{module, processor}`) naming who wrote each generated module, which is
  both what removes a processor's own output from the document it reads and how
  a processor can see that a module is generated. A round whose processors leave
  the output directory byte for byte unchanged ends the pass; a processor that
  keeps generating new modules is stopped after eight rounds with
  `annotation processing did not settle after 8 rounds: a processor keeps
  generating new modules` and exit 1 instead of looping forever.
  `tests/run_oskelp_case.cmake` drives a two-stage chain (a generated module's
  own annotation feeds a second processor) and the runaway case.
- **`std.collections`: seven more stateful classes.** `LinkedList` (doubly
  linked with recycled slots), `SortedSet`/`SortedMap` (comparator-ordered),
  `MultiMap` (key to many values), `Trie` (string prefix tree), `UnionFind`
  (union by size with path compression) and `BitSet` (32-bit words) join the
  existing collection classes. All are plain Oskel over arrays, maps and
  closures, so the VM, a native binary and WebAssembly print the same lines;
  `Set`-like keys stay type-tagged (`1` and `"1"` differ). Fixtures:
  `tests/153_std_collection_classes.oskl`,
  `tests/native_build_collection_classes.oskl` and
  `examples/collections_stdlib.oskl`.
- **`std.encoding`, the text encodings.** RFC 4648 base32 (padding accepted
  or omitted on read), Ascii85 with the `z` shortcut and the `<~`/`~>`
  delimiters, and RFC 3492 punycode over one label, which is what turns a
  non-ASCII host name into its `xn--` form. Every decoder refuses a character
  outside its alphabet by name.
- **`oskel fmt` walks a directory.** A directory argument now stands for every
  `.oskl` file below it, in sorted order, so `oskel-fmt --check std` is one
  command instead of a `find | xargs` pipeline. The walk skips `.git`,
  `.oskel`, `build`, `node_modules` and `target`: those hold generated or
  materialised trees, and rewriting a copy the next build discards is never
  what a caller wants. A directory with no `.oskl` file reports nothing and
  exits `0`; a path that does not exist is a usage error (exit `2`).
  `tests/run_fmt_case.cmake` covers the nested file, the skipped `build/`, the
  empty directory and the missing path.
- **arm64: `str()` and string interpolation.** The `str`/`$str` builtins
  render their argument exactly like `print` renders a value (a string is
  shared, an int/bool/nil/float/double/function is formatted into a fresh
  `AotString`), so `str(x)` and `${x}` work. `arm64_runtime_test` runs a
  fixture over every scalar type and a function on an arm64 macOS host; the
  images were also emulated under Unicorn and match the VM byte for byte.
- **`x as T`: a checked downcast (BACKLOG item 43d).** `any` is the only
  dynamic type, and `as` is the checked way back out of it: the compiler tests
  `type(v) == "T"` -- the same comparison a `match` type pattern builds -- and
  raises `cannot cast 'X' to 'T'` otherwise, naming both types. The target is
  one runtime type name (`int`, `float`, `double`, `bool`, `string`, `error`,
  `array`, `map`, `function`, `range`) or a class name; `T?` and `T | U` are
  rejected because `match` handles alternatives. A cast is a type test, not a
  conversion (`1 as double` fails; `double(1)` converts), and no test is
  emitted when the compiler already knows the type. Front-end only, so the VM,
  the compiled image and WebAssembly agree by construction
  (`tests/native_build_any_cast.oskl`, `oskel.build_binary_any_cast`,
  `oskel.build_wasm_any_cast`; `tests/errors/cast_*.oskl` pin the rejections).
- **arm64: string concatenation, indexing, iteration, `length` and ordering.**
  `a + b` on two strings allocates a fresh `AotString` (byte concatenation,
  valid UTF-8); `<`/`<=`/`>`/`>=` compare byte-wise lexicographically like the
  VM; `s.length` is the code-point count, `s.byteLength` the byte count;
  `s[i]` is the i-th code point as a one-code-point string (a negative index
  counts back, out of range fails with exit 70) and `for c in s` walks the
  code points. `arm64_runtime_test` runs a string fixture on an arm64 macOS
  host; the images were also emulated under Unicorn and match the VM byte for
  byte. Slicing and the string methods remain.
- **`trim*`, the no-separator `split()` and `std.strings` use Unicode
  whitespace.** The four string methods stripped and split on ASCII
  whitespace only, so a no-break space, an em space or an ideographic space
  was an ordinary character. They now use the Unicode White_Space property
  (U+0009..U+000D, U+0020, U+0085, U+00A0, U+1680, U+2000..U+200A,
  U+2028..U+2029, U+202F, U+205F, U+3000), which `include/unicode_space.h`
  owns and the VM, the x86-64 runtime and the WebAssembly module all read.
  `std.strings.words`, `isBlank` and `title` follow the same family. A code
  point that is not White_Space (a zero-width space, a byte-order mark) is
  still an ordinary character. `tests/154_unicode_whitespace.oskl` and the
  shared `tests/native_build_string_methods.oskl` pin the VM, the compiled
  image and the module.
- **`std.collections`: collection classes.** `Stack`, `Queue`, `Deque`, `Set`,
  `Bag`, `PriorityQueue`, `LruCache` and `RingBuffer` are class modules under
  `std/collections/`, so `import std.collections.Stack;` binds the class itself
  and the `std.collections` facade re-exports every one. The classes are plain
  Oskel over arrays, maps and closures, so the VM, the AOT backend and
  WebAssembly print the same lines. `Set`, `Bag` and `LruCache` index with a
  type-tagged key, so `1` and `"1"` are distinct; a container or class instance
  is rejected as a key (`tests/153_std_collection_classes.oskl`,
  `tests/native_build_collection_classes.oskl`).
- **arm64: map literals, keyed access, `for` key/value and growth.** `NEWTABLE`
  allocates an `AotMap` (a 56-byte header plus in-line 24-byte entries), a
  string key is compared byte for byte, `SETTABLE` updates a matching entry or
  appends one (growing the block by doubling), `GETTABLE` reads a string key
  or `length` (dynamic `m[k]` or constant `m.field`), and `ITER` walks a map
  yielding the key and the paired value. `arm64_runtime_test` runs a map
  fixture on an arm64 macOS host; the growth path and the non-string-key
  failure were checked against the VM under Unicorn. The string surface
  remains.
- **arm64: array literals, indexing, appends and `for-in`.** `NEWTABLE`
  allocates an `AotArray` with an in-line items block, `SETTABLE` normalizes a
  negative index and appends at `index == length` (growing the block by
  doubling), `GETTABLE` reads an index or `length`, and `ITER` walks an array
  with a `nil`-seeded cursor. `arm64_runtime_test` runs an array fixture (a
  literal, a negative index, an in-place store, an append and a `for`-in sum)
  on an arm64 macOS host; the growth path and the bounds/type failures were
  checked against the VM under Unicorn. Maps and the string surface remain.
- **`std.zip`, the ZIP archive layer.** `entries`, `names`, `has` and
  `extract` read an archive's central directory (stored and deflated entries,
  CRC-32 and size verified); `create` writes one from `name`/`data` maps.
  Encrypted entries, ZIP64 archives and other methods are refused by name.
  `std.compress.deflate` exposes the raw DEFLATE stream the entries use, and
  `tests/check_zip_interop.py` checks both directions against Python's
  `zipfile`.
- **arm64: variadic functions and the first half of the collection surface.**
  A trailing `rest...` parameter is packed into a fixed `AotArray` (a 24-byte
  header plus 16-byte items) by a runtime helper, and the body reads
  `rest.length` and indexes `rest[i]` through the array `GETTABLE`. A fixed
  parameter before the rest stays in the register window, which grows up like
  the rest of the arm64 register file, and the arity guard accepts `fixed` or
  more (`head() expects 1 argument or more, got 0`). `arm64_runtime_test`
  runs a `sum(rest...)` and a `head(first, rest...)` fixture on an arm64 macOS
  host.
- NetBeans: a Test run ends with a summary. The module reads `oskelp test`'s
  own output back, prints `N passed, M failed` and one clickable line per
  failure that opens the test at the line that raised -- naming the test's
  source rather than the runner the tool generates under `target/`.
- VS Code: **Oskel: Preview UI** runs a file with `--dump` and paints its
  display list as SVG in a webview, with the widget tree beside it and an
  inspector for the selected widget. A click on the canvas or a tree row
  answers the deepest widget under the point; the geometry is the program's
  own output, so the preview cannot disagree with the file.
- VS Code: **Oskel: Design UI** opens a designer in a webview -- a palette of
  seventeen leaves and four containers (`Column`, `Row`, `Card`, `Panel`), the
  canvas the design lays out, the widget tree, a `Label` field that renames the
  selected widget, `Duplicate` and Export to Oskel. A `Card` and a `Panel` hold
  one child (`Add` replaces it, `Delete` keeps it), and a click on a
  `Checkbox`/`Switch`/`Chip` toggles it while a click on a `Slider` sets its
  value from the pointer. Every edit writes the generated program, runs it with
  `--dump` and paints the dump, so the canvas and the exported `<name>-ui.oskl`
  are the same tree; the export carries the state in a `content()`/`rebuild()`
  pair, so a window loop re-renders when a callback runs.
- NetBeans: **Preview UI** selects and inspects as well as paints. A click on
  the canvas (or a row of the tree) answers the deepest widget under the point,
  outlines it and fills an inspector with its kind, frame, child count and the
  commands it paints -- the geometry is still the program's own display list.
- NetBeans: **Design UI** opens a visual designer. A palette of seventeen
  leaves and four containers (`Column`, `Row`, `Card`, `Panel`) adds widgets to
  the selected container, Delete/Up/Down/Duplicate edit the tree, a label field
  renames a text-bearing widget, and **Export to Oskel** writes
  `<name>-ui.oskl` beside the source without overwriting an existing file. A
  click on the canvas selects the widget and interacts with it (a toggle flips,
  a slider takes the pointer's position), and the export carries that state in a
  `content()`/`rebuild()` pair. Every edit writes the generated program, runs it
  with `--dump` and paints the dump, so the canvas is the real `std.ui` layout
  and the export builds the same tree.
- NetBeans: **Preview UI** runs an Oskel file with `--dump` and paints its
  display list (`std.ui.commands`) in a tab, with the widget tree
  (`std.ui.describe`) beside it. The dump is the program's own output, so the
  preview shows what the file lays out without the IDE re-implementing
  `std.ui`; `--dump` is the convention the UI examples follow.
- `std.ui.describe(root)` answers the laid-out widget tree as plain data --
  each node's kind, its frame and its children -- so a tool can show the
  structure the display list does not name. Every UI example now prints it
  beside its commands in the `--dump` document.
- **`memSize()` in every native image.** The builtin was bare-metal only, so a
  freestanding or hosted `oskel build` rejected it with a message naming the
  target. Every prelude now binds `entry.memSize` from its own source --
  `sysinfo(2)` (`totalram * mem_unit`) on Linux, `GlobalMemoryStatusEx` on
  Windows in both modes, `sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGE_SIZE)` in
  the hosted POSIX mode, the multiboot map on bare metal -- so the image
  answers the same number the VM's platform layer reports (16 767 217 664 bytes
  on the development host, identical in all three Linux engines). A failed
  query answers 0 instead of an invented value.
- **`std.tar`, the tar archive layer.** `entries`, `names`, `has` and
  `extract` read ustar archives (including the PAX extended header and the GNU
  long-name records), verifying every header checksum; `create` writes files,
  directories and symlinks, splitting a long path over the ustar prefix field
  and falling back to a PAX `path` record. `tests/check_tar_interop.py` checks
  both directions against Python's `tarfile`.
- NetBeans: a project answers *Rebuild* (`clean` then `build`) and the project
  menu has **Check Project**, which runs `oskelp check` over the whole project
  -- the one project command the platform has no standard action for.
- **`args()` in the freestanding Windows image.** The image's entry point used
  to reach the program with no arguments, so `oskel build` rejected `args()` by
  name there (only the hosted mode and freestanding Linux had a vector). The PE
  entry point now parses the process command line with `msvcrt.dll`'s
  `__getmainargs` -- the UCRT does not export it -- and hands `(argc, argv)` to
  the program in `rdi`/`rsi`, so a compiled Windows program sees the same
  arguments as the VM, with Windows' own quoting rules (`"two words"` is one
  element). The static `.idata` now carries one descriptor per DLL, each with
  its own terminated ILT/IAT run, because the loader resolves `__getmainargs`
  from `msvcrt.dll` and everything else from `kernel32.dll`. A bare-metal boot
  still has no command line and still rejects the name, and
  `oskel.build_examples` builds `full.oskl` on Windows instead of pinning its
  refusal.
- NetBeans: *New Project -> Oskel -> Oskel Application* creates a project. The
  wizard writes an `oskel.toml` whose entry is `src/main.oskl` and a program
  that prints a line, and the suite builds a project through the same code,
  compiles the entry and runs it with `oskelp`, so the manifest the IDE writes
  is one `oskelp` reads.
- NetBeans: the editor's own features are pinned as server-free. Only
  `OskelLanguageServerProvider` may import the IDE's LSP client; the check fails
  when any other source starts to, so completion, hover and go-to-definition
  stay the only things that need `oskel-lsp`.
- NetBeans: the installable `.nbm` is verified by the suite. The check builds
  it, unpacks it and asserts that its `Info/info.xml` names the module and
  declares the LSP client dependency, so a package that would not install fails
  before release instead of in a user's IDE.
- NetBeans: a directory with an `oskel.toml` is a project. The module declares
  the project type in its layer and registers a `ProjectFactory`, so *Open
  Project* gives a project node whose Build, Run, Clean and Test are `oskelp`'s
  own commands; nothing is written into the tree.
- **JIT: a function that reads a module-level scalar global is compiled.** A
  hot loop whose bound lives at module level (`const LIMIT = 20000000;` and
  `while (i < LIMIT)` inside the function) kept the whole function interpreted,
  which cost two orders of magnitude: the same loop with a local bound ran in
  10 ms against 2.4 s. The chunk's own writes decide the kind of each global
  (`LOADK` of a scalar immediately before the `SETGLOBAL`, never a jump target),
  the value is staged into the frame on entry, and the VM re-checks its tag on
  every call, so a REPL chunk that redefines the name falls back to the
  interpreter. A global the program assigns a computed value, or one that holds
  a string, keeps the proto interpreted. The loop above now runs in 16 ms.
- **NetBeans: New File and Check on the node.** `File -> New File -> Oskel ->
  Oskel File` starts a file from a template the compiler's own `-c` accepts, so
  a new file is checkable from the first keystroke. `Check File` is on the
  file's node in the project view as well as in the editor's context menu, so a
  file can be checked without opening it.
- **NetBeans: Toggle Block Comment.** The Source menu and the editor popup
  wrap the selection (or the caret's line) in `/* */` and remove the delimiters
  when they are already there, the extension's `comments.blockComment`.
- **NetBeans: a pair wraps the selection.** Typing `(`, `[`, `{` or `"` with
  text selected puts the text between the two characters, and typing the pair
  again removes it — the extension's `surroundingPairs`. The auto-closing rule
  also accepts `:` and `>` as the character after the caret, the extension's
  `autoCloseBefore`.
- **NetBeans: Enter continues a block comment.** Pressing Enter inside
  `/* ... */` starts the next line with ` * `, aligned under the opener, the
  way the extension's `onEnterRules` do, so a long comment no longer needs its
  stars typed by hand.
- **NetBeans: Run and Stop.** The module runs the focused program from the
  editor and streams what it prints into the Output window, one tab per file.
  The buffer is saved first, because the compiler reads the file, and a file
  under an `oskel.toml` goes through `oskelp run` so the project's own build and
  its `target/` binary are what run; a loose script goes through the
  interpreter. `Stop Program` ends it, and starting a second run stops the
  first, so the single tab always shows the program that is actually going. The
  shortcut is `Shift-Alt-F6` (plain `Shift-F6` is the project system's own
  "Run File"), and the action also sits in the *Run* menu and the editor popup.
  `netbeans_module` asserts the three registration paths and the shortcut;
  `OskelSelfTest` pins the runner — the command line, the working directory and
  the captured output — against the real compiler.
- **NetBeans: Format Document.** The module registers a `ReformatTask` for
  `text/x-oskel`, so `Alt-Shift-F` formats the buffer with the compiler's own
  `oskel fmt` instead of a second formatter written in Java. The text travels
  through stdin and comes back through stdout — nothing is written beside the
  user's tree, and the buffer is what gets formatted, so an unsaved edit is
  formatted as it is — and only the smallest replacement that turns the old text
  into the new one reaches the document, which keeps the caret, the selection and
  a single `Ctrl-Z`. The formatter is file-scoped, because the compiler re-emits
  the whole token stream, so a selection formats its file and the status bar says
  so. A buffer the compiler cannot read is left untouched and the reason appears
  in the status bar. `netbeans_module` asserts the `@MimeRegistration`, the
  `editor.indent` dependency, the stdin form of the command and the built jar's
  `ReformatTask.Factory` entry; `OskelSelfTest` pins the formatting, the
  idempotence, the error wording and the diff (including a change inside a
  surrogate pair).
- **`match` pattern matching (PHASE 6.10.1).** `match (value) { case ...: }`
  dispatches on the shape of a value: literals, `const`/enum values, integer
  ranges, type names, `error(e)`, struct/class destructuring, array
  destructuring with `...rest`, `let`/`_`, or-patterns and guards. A type
  pattern narrows the subject inside its arm, so a union becomes usable at a
  call site. The match is checked for exhaustiveness at compile time, and a
  pattern after a catch-all is rejected. Where a value is expected (`return`,
  a `let`, an argument) each arm is an expression instead of a block, so
  `return match (v) { case int: v + 1; ... };` answers a value. It is sugar over
  existing opcodes, so the VM, a compiled image and WebAssembly agree by
  construction.
  `std.glob.match` and `std.regex.match` are renamed to `matches`, because
  `match` is now a keyword.
- **arm64 top-level functions and closures (PHASE 10.3f.3d).**
  `arm64::lowerArm64Program` lowers a `CLOSURE`: the closure is the 32-byte
  `AotClosure` header (allocated on the heap), and the callee's prologue checks
  its arity, binds its parameters from the caller's argument window and returns
  through `x0`/`x1`. Recursion, mutual recursion, function values, early
  `return`s and `switch` all run; `==`/`!=` became total over int, bool, nil
  and string (a mismatched pair is false instead of a runtime error). A
  variadic function is rejected with `LoweringError`, never mis-compiled.
  `arm64_runtime_test` adds a functions fixture (parameters, recursion, a loop,
  a string return, string equality and nil) and a wrong-arity fixture.
- **arm64 closures with captures (PHASE 10.3f.3e).** A captured local lives in
  a shared 16-byte cell and the closure is a 32-byte `AotClosure` header plus
  one cell pointer per capture, allocated on the heap (`malloc`) so it can
  outlive the frame that built it. `GETUPVAL`/`SETUPVAL` read and write the
  cell through the closure, a nested function is lowered recursively, and a
  grandchild re-exports the parent's upvalue. `arm64_runtime_test` adds a
  captures fixture (a counter closure, two closures over one cell, and a
  closure that survives its frame); a variadic function and a boxed async
  upvalue are still rejected with `LoweringError`.
- **arm64 arity message carries the count (PHASE 10.3f.3f).** A wrong-arity
  call to an arm64 function now reports `name() expects N argument(s), got M`,
  like the VM and the x86-64 backend: the prologue's guard tail-calls
  `oskel_arity_fail`, which writes the fixed prefix, `, got ` and the count in
  decimal (a small stack buffer, no libSystem formatting), and exits 70.
- **`@Deprecated(forRemoval = true)`.** The built-in attribute takes Java's one
  field: `forRemoval` is a boolean, so a function that will disappear warns
  `function 'f' is deprecated and will be removed` instead of the plain
  wording. `forRemoval = false` and the empty argument list `@Deprecated()` are
  the bare form spelled out. It is still a warning, never an error, and adds no
  bytecode (the image is byte for byte the same), and the flag travels with a
  public export across a module boundary like the bare form. The field is
  validated: an unknown name, a duplicate field and a non-boolean value are
  compile errors, so a typo cannot silently drop the annotation. `--docs-json`
  and `--annotations-json` report `deprecatedForRemoval` beside `deprecated`, so
  a tool can tell the two apart. `36_deprecated` and `111_deprecated_modules`
  cover the shapes, four `tests/errors/deprecated_*` fixtures the rejections,
  and `compiler_test`, `docs_test` and `annotations_test` the wording and the
  model.
- **arm64 scalar lowering, globals, calls and `print` (PHASE 10.3f.3c).**
  `arm64::lowerArm64Program` emits a complete image: `oskel_fail`, the integer
  arithmetic and comparison helpers, `oskel_call`, a `print` over
  `str`/`int`/`bool`/`nil`, the globals table (seeded with `print`) and the
  locals area, plus a `main` that preserves the callee-saved `x22`. The
  lowering covers `LOADK` (nil/bool/int/float/double/string), `MOVE`, the
  integer arithmetic and comparison opcodes, `UNOP`, the branches,
  `GETGLOBAL`/`SETGLOBAL`, `DECLLOCAL`/`SETLOCAL`/`GETLOCAL`,
  `ARENA_MARK`/`ARENA_RELEASE`, `CALL`, `RETURN` and `HALT`; a shape it cannot
  lower still throws `LoweringError` instead of emitting a wrong image.
  `arm64_runtime_test` links a hello, an arithmetic, a loop and a
  bool/nil/branch fixture and runs them on an arm64 macOS host. The CLI still
  rejects `aarch64-macos-aapcs64` until closures, collections, float/double
  arithmetic and the rest of the runtime land.
- **NetBeans: the language server.** The module now starts `oskel-lsp` through
  the IDE's own `org.netbeans.modules.lsp.client`, so the editor gains
  completion (with the documentation pane), diagnostics that appear while the
  file is edited instead of only on save, structure breadcrumbs from the
  server's document symbols, and `Ctrl`-hover links to a definition. The module
  contributes only the process: `OskelLanguageServer` resolves the binary from
  the new options field, from the configured compiler's directory or from
  `PATH`, and `OskelLanguageServerProvider` is `@MimeRegistration`-registered
  for `text/x-oskel`. Nothing is lost without the server — the grammar,
  indentation, templates, folding, toggle comment and the `oskel -c` on-save
  check are the module's own code. `netbeans_module` now asserts the provider
  registration and the `lsp.client`/`projectapi` dependencies, and
  `OskelSelfTest` pins the resolver's rules (an absolute path is kept, a
  relative one resolves against the file's directory, a bare name is `PATH`'s,
  and an unconfigured server prefers the compiler's directory when the binary is
  there).
- **Flow-sensitive union narrowing.** A union now has a consumer: the type
  checker narrows a value in the branch that proves an alternative, so
  `if (type(x) == "int")` makes `x` an `int` for the checker and `isError(x)`,
  `!isError(x)` and `x != nil` narrow the same way. The `else` branch gets the
  union with the checked member removed (`int | string` becomes `string`),
  `&&`/`||` narrow both operands in the branch that proves them, and a `then`
  branch that cannot fall through (`return`/`break`/`continue`) keeps its
  negation in force on the code after the `if`, so the guard-clause idiom works.
  The narrowing is compile-time metadata, erased like every annotation, so the
  bytecode is unchanged and the VM, AOT and WASM engines agree by construction.
  It covers simple variables in the current function; an assignment replaces
  the narrowed type. `docs/language.md` §4.5 documents the rules,
  `tests/110_union_narrowing.oskl` is the VM/AOT fixture and
  `tests/compiler_test.cpp::testUnionNarrowing` pins the checker.
- **`@Public` exports a private name.** A top-level binding whose name starts
  with `_` is private to its module, and `@Public` is the one way to export it:
  the module table, the symbol list a selective import validates and the
  `@Deprecated` flag all honour the attribute. It applies to a top-level `fn`,
  `async fn`, `native fn`, `let`, `var` or `const`; `Public` is reserved, so it
  cannot be declared as an `@interface`. `docs/language.md` §7.7.2 documents it
  and `tests/147_module_public.oskl` is the VM/AOT fixture.
- **`oskelp` annotation processors.** A package declares
  `[annotations] processors = [...]` (and optionally `output`, default
  `src/generated`) in `oskel.toml`; before every command that compiles
  (`build`, `run`, `check`, `test`, `bench`) `oskelp` writes one
  `--annotations-json` model per module into `target/annotations/`, merges them
  into `target/annotations/annotations.json` and runs each processor over it.
  A processor is an ordinary Oskel program receiving the model and the output
  directory; the modules it writes land under `src/`, so the compiler imports
  them like any other module, and the directory is cleared on every run. A
  missing or failing processor fails the command by name (`70` for a runtime
  error), and an `output` outside `src/` is refused. `oskelp annotations` prints
  the merged document a processor reads, with `--output` and `--package`. A
  package another package imports must generate inside `src/<name>/` (a
  dependency exposes exactly that directory), and `oskelp publish` runs the
  processors before copying and ships them, so the published copy is current
  and still builds on its own. One round per invocation; a project without the
  section is untouched. The contract is in `docs/oskelp.md`, the schema in
  `docs/annotations.md`, and `oskelp.end_to_end` plus five `manifest` cases pin
  the workflow and the validation.
- **arm64 runtime prelude and entry (PHASE 10.3f.3b).** The arm64 slice gained
  the runtime half the scalar lowering will call into: `arm64::emitRuntimePrelude`
  emits `oskel_write`/`oskel_exit` over libSystem's `write`/`exit` (as
  `BRANCH26` relocations resolved by the Mach-O linker) and a `main` that writes
  a message embedded in `__text` with `adr`. The encoder grew `adr`, `adrp`,
  `ldr` (literal), `msub`, `cset`, `tst`, `neg`, `mvn`, `ldrb`/`strb`/`ldrsb`
  and an external `bl`, each pinned against an independent assembler in
  `arm64_codegen_test`. `arm64_runtime_test` checks the words, the object and
  the linked image on every host and runs the image on an arm64 macOS host; the
  CLI still rejects `aarch64-macos-aapcs64` until the lowering covers a real
  program.
- **`oskel --annotations-json` and `oskelc --annotations-json`.** A front-end
  query that writes the user annotations model as JSON (format version 1):
  every `@interface` the module declared, with each field's default folded to
  its constant value, and every use with the declaration it targets
  (`function` with its modifiers, `struct`, `class` or `enum`) and each
  argument's folded value and position. A processor reads what the parser
  validated instead of parsing Oskel again; a class reports its own name, never
  a hidden `$class$` builder. Like `--docs-json` it lowers nothing, writes no
  binary and leaves the bytecode unchanged. The schema is in
  `docs/annotations.md` and `docs/language.md` §7.8; `annotations_test` and
  `oskel.annotations_json` pin the model, the `-o` bytes and the `oskelc` twin.
- **Imported annotations.** An `@interface` declared in another module is a
  valid attribute through the selective (`import { Route } from lib.routes;`),
  wildcard (`import lib.routes.*;`) and qualified (`@routes.Route` through
  `import lib.routes as routes;`) forms, and the use is validated against the
  provider's fields, required fields and defaults. A local declaration owns its
  plain name; two imports binding one plain name to different modules report
  `ambiguous annotation '@X'` instead of picking one silently. A selective
  import of an annotation is accepted as a compile-time export with no table
  entry, and `--annotations-json` now tags every use with the declaring module
  (`"module"`), so a processor can find an imported declaration. Fixtures:
  `tests/109_annotations_import.oskl`, `tests/annotations/remote.oskl` and the
  `tests/errors/annotation_import_*.oskl` set.
- **Custom fonts and high-density UI windows.** `Window.withFontFamily(name)`
  selects an installed face and `Window.withFontFile(path)` loads a font file
  for every text command in the tree; a file wins over a family, and a missing
  face falls back to the backend default. The display list carries `family` and
  `fontFile`, `ui.damage` treats a font change as damage, and the Skia measurer
  reads the same selection so layout and drawing agree. The native window now
  uses `SDL_WINDOW_HIGH_PIXEL_DENSITY`: layout and damage stay in logical
  coordinates while the Skia surface, texture and pixel buffer follow
  `SDL_GetWindowSizeInPixels` and `Target.scale`. The browser host applies
  `family` as a CSS font family; `fontFile` is declared with `@font-face` there.
  `examples/ui/fonts.oskl` shows the serif face,
  `tests/native_build_ui_font.oskl` pins the display list on the VM,
  `oskel build` and WebAssembly.
- **`@Deprecated`.** A `fn` or `native fn` declared `@Deprecated` reports a
  warning (`function 'old' is deprecated`) with the position of every use of
  its name, not only of a call. It is compile-time metadata like `@MustUse`:
  no bytecode changes and the exit code is unchanged. A shadowing binding does
  not inherit the flag, reassigning the name drops it, recursion inside the
  deprecated function is silent, and a public deprecated export warns in the
  importing program through the namespace, alias, wildcard and selective forms.
  The name `Deprecated` is reserved, like `MustUse` and `Test`.
- **Documentation comments.** `/** ... */` and `///` document the declaration
  that follows: functions, classes (with their fields and methods), structs,
  enums, annotations, interfaces, variables, imports and `extern "C"` blocks.
  The body is Markdown with JavaDoc tags (`@param`, `@return`, `@raises`,
  `@since`, `@deprecated`, `@see`, `@example`) and inline `{@link X}`,
  `{@code X}` and `{@literal X}`. A doc comment at the top of the file,
  separated from the first declaration by a blank line, documents the module;
  one written directly above a declaration documents that declaration. The text is
  compile-time metadata: the bytecode does not carry it, so a program with or
  without doc comments produces the same image.
- **`oskel --docs-json` and `oskelc --docs-json`.** A front-end query that
  parses one module and writes its documentation model as JSON (format version
  1), with no lowering and no binary. `-o` writes it to a file.
- **Standard library documentation.** Every `std` module carries a module doc,
  every class a class doc, and the core modules (`math`, `strings`,
  `collections`, `bytes`, `json`, `datetime`, `regex`, `url`, `net`, `log`,
  `cli`, `test`, `fs`, `path`, `io`, `mem`, `thread`, `semver`, `uuid`,
  `rand`, `hash`, `stats`, `toml`, `sql`, `database`, `sqlite`, `http`, `csv`,
  `ini`, `decimal`, `ffi`, `glob`, `terminal`, `os.process`, `sys`)
  document each public function, method and field.
- **`oskeldoc`.** The documentation generator, written in Oskel and run on the
  VM by a small launcher, like `oskelp`. It renders the model to Markdown (the
  default), to a semantic HTML page (`--format html`: `<section>` per kind, the
  tags as `<dl>` lists, no frames or layout tables) or back to JSON, writes one
  page per module plus an `index.md`/`index.html` with `--out`, and reports a
  `@param` that names no parameter or a `@return` on a void function
  (`--strict` turns that into a failure). Private names (a leading `_`) stay
  out of the rendered page but remain in the JSON. It ships in every package
  beside `oskelp`.
- **The fourth widget batch example.** `examples/ui/widgets_batch4.oskl` closes
  the visual coverage of the widget set: a `MenuBar`, a `Slider` and a
  `DoubleSlider`, a `Rating`, a `Tabs` strip, a success `Alert`, a `Pagination`,
  a `RadioGroup`, a `Stepper`, an `Expander`, a `TreeView` and an `Image`
  placeholder share one dark surface. `tests/native_build_ui_batch4.oskl` drives
  the same widgets on the VM, `oskel build` and WebAssembly.
- **The layout gallery example.** `examples/ui/layouts.oskl` puts all six
  layout containers on one page: `FlexLayout` with grow, `GridLayout` with
  equal columns, `StackLayout` with a badge over a base layer, `CenterLayout`
  around a button, `SplitLayout` with a divider and `Overlay` with a fixed
  badge. `tests/native_build_ui_layout_gallery.oskl` pins their geometry,
  hit testing and click path on the VM, `oskel build` and WebAssembly.
- **Composition layout containers.** `std.ui.layout` adds `BorderLayout`
  (north/south/west/east/center), `DockLayout` (ordered `Edge` docking),
  `FlowLayout` (wrapping lines with a separate line gap) and
  `AspectRatioLayout` (one child locked to a width-to-height ratio). They are
  pure Oskel over the portable surface; `examples/ui/layout_containers.oskl`
  shows all four and `tests/native_build_ui_layout_containers.oskl` pins their
  geometry on the VM, `oskel build` and WebAssembly.
- **`JsonLines` in `std.json`.** A newline-framed reader over chunks:
  `feed(text)`, `hasNext()`, `next()`, `close()` and `eof()`, so JSON Lines
  (NDJSON) is parsed one value at a time; a chunk may split a line anywhere and
  blank lines are skipped.
- **`std.datetime` arithmetic and boundaries.** `addYears`, `addHours`,
  `addMinutes`, `startOfDay`/`endOfDay`, `startOfMonth`/`endOfMonth` and
  `compare`/`isBefore`/`isAfter`/`isSameDay`; `addYears` clamps Feb 29 to
  Feb 28 and the month helpers keep the time for a `DateTime`.

- **`std.url` form and query helpers.** `encodeForm`/`decodeForm`
  (`application/x-www-form-urlencoded`, `+` for a space), `buildQuery` accepts
  a map as well as `{name, value}` pairs, and `withQuery(url, pairs)` returns a
  copy with the query replaced.

- **Streaming readers for `std.csv` and `std.toml`.** `CsvReader(delimiter)`
  (`feed`/`hasNext`/`next`/`close`) parses records from chunks, including
  quoted fields split across chunks and quoted newlines; `TomlReader`
  (`feed`/`hasNext`/`next`/`close`) yields `{name, table}` per section block,
  so a large document is read one section at a time.

- **`std.io` text helpers.** `splitOnce` (`{found, head, tail}`),
  `indent`/`dedent` and `copy(reader, writer)`, plus
  `StringReader.readUntil(delimiter)`; all pure Oskel, so the VM, the AOT
  binary and WebAssembly agree.

- **`std.compress`, DEFLATE/zlib/gzip.** `inflate` reads every RFC 1951 block
  kind (stored, fixed and dynamic Huffman, with the LZ77 window);
  `zlibDecode`/`gzipDecode` verify the Adler-32 / CRC-32 and size trailers, and
  `zlibEncode`/`gzipEncode` compress with greedy LZ77 matches over the fixed
  Huffman tree (a 2 700-byte text becomes 87 bytes), falling back to stored
  blocks when that is smaller; `isZlib`, `isGzip` and `adler32` complete the
  module. `tests/check_compress_interop.py` decodes the output with Python's
  gzip/zlib, so the bitstream is checked against an independent implementation.

- **`std.http.client` decodes compressed replies.** A `Content-Encoding:
  gzip`/`x-gzip`/`deflate` body is decoded before the `Response` is returned
  (a chunked one is de-chunked as bytes first), and the field becomes
  `identity` with a rewritten `Content-Length`.
- **`std.date.Date`, the civil date as a class.** `Date(year, month, day)`
  with `iso`/`format`, `addDays`/`addMonths`/`addYears`,
  `weekday`/`weekdayName`/`monthName`/`dayOfYear`, `isoWeek`/`isoWeekYear`,
  `startOfMonth`/`endOfMonth`, `daysUntil`/`compare` and the ordering
  predicates; `toMap` bridges to the `std.datetime` struct and
  `std.date.today()`/`fromEpoch()` build one.

- **`std.zstd`, the Zstandard format.** `decode` reads a frame, concatenated
  frames and skippable frames, verifies the XXH64 content checksum and expands
  raw, RLE and compressed blocks: the Huffman literals (direct or
  FSE-compressed weights, 1 or 4 streams) and the FSE sequences (predefined,
  RLE, compressed or repeated tables, repeat offsets and match execution).
  `encode` writes a valid frame of raw/RLE blocks; `checksum` and `isZstd`
  complete the module, and `tests/check_zstd_interop.py` checks both
  directions against Python's `zstandard`.

- **Carousel.** `std.ui.Carousel` shows one slide at a time with `<`/`>`
  controls and an `n / total` label. `next()`, `previous()` and `goTo(i)` wrap
  in both directions, `current()`, `count()` and `index` read it, and
  `onChange(index)` runs after every move. It is plain Oskel over the portable
  surface; `examples/ui/carousel.oskl` and its screenshot show a small gallery.
- **One-time-code input.** `std.ui.OtpInput` draws a fixed-length numeric
  code as one box per digit. It stays a `TextField`, so focus, paste and undo
  keep working; `insert` drops non-digits and stops at the length,
  `withComplete(onComplete)` runs once the last box fills, and `code()`,
  `setCode()` and `clear()` read or replace it. It is plain Oskel over the
  portable surface; `examples/ui/otp_input.oskl` and its screenshot show a
  verification screen.
- **Search field.** `std.ui.SearchField` extends `TextField` with an `x`
  clear control and a `withSearch(onSearch)` callback that runs on Return and
  on clear. It is plain Oskel over the portable surface;
  `examples/ui/search_field.oskl` and its screenshot show a package search.
- **Password field.** `std.ui.PasswordField` is a `TextField` that masks one
  character per input and offers a `show`/`hide` control at its right edge.
  `reveal`/`withReveal(true)` toggle it, while `text()` keeps returning the
  real value. It is plain Oskel over the portable surface;
  `examples/ui/password_field.oskl` and its screenshot show a sign-in form.
- **Transfer list.** `std.ui.TransferList` shows two `List`s with move
  buttons between them. `items()` reads the picked column, the single and
  bulk moves keep both columns in sync, and `onChange` runs after every move.
  It is plain Oskel over the portable surface; `examples/ui/transfer_list.oskl`
  and its screenshot show a team roster.
- **Number field.** `std.ui.NumberField` is an integer `TextField` with
  minus/plus steppers. Free-form typing commits only when the text is a whole
  number, `adjust(delta)` applies the step, and `setNumber(n)` clamps to the
  range. It is plain Oskel over the portable surface;
  `examples/ui/number_field.oskl` and its screenshot show a ticket form.
- **Split button.** `std.ui.SplitButton` pairs a primary action with a
  chevron that opens a `Menu` of related actions. The menu flips and clamps
  to the viewport, closes on selection or an outside click, and keeps the
  menu's separators, checks, submenus and keyboard navigation. It is plain
  Oskel over the portable surface; `examples/ui/split_button.oskl` and its
  screenshot show a deployment menu.
- **Date range picker.** `std.ui.DateRangePicker` puts two inline
  `DatePicker`s side by side and keeps the range ordered: a start after the end
  moves the end with it, and the reverse. `range()`, `days()`, `text()` and
  `selectToday()` summarise the pair. It is plain Oskel over the portable
  surface; `examples/ui/date_range_picker.oskl` and its screenshot show a trip
  range.
- **Tag input.** `std.ui.TagInput` shows removable `Chip`s over a
  `TextField`. A comma or Return commits the current word, a chip click removes
  it, and blanks and duplicates are ignored. `addTag`, `removeTag`, `setTags`,
  `values()` and `text()` edit or read the list, and `onTags(tags)` receives a
  copy after every change. It is plain Oskel over the portable surface;
  `examples/ui/tag_input.oskl` and its screenshot show a language filter.

- **Home, temporary directory and user in `std.os.process`.** `homeDir()`,
  `tmpDir()` and `userName()` wrap `getenv` with the POSIX and Windows variable
  names, and `tmpDir()` falls back to `/tmp` or `.`.

- **The standard database API (`std.database`).** A JDBC-style, driver-based
  layer: `Driver`/`Connection`/`Statement`/`ResultSet`, a URL scheme registry,
  prepared statements with positional parameters, a forward-only cursor,
  `try*` forms and `DbError` with a driver code and SQLSTATE, transactions,
  savepoints, autocommit, batching, generated keys and column metadata. The
  module is pure Oskel and runs on the VM, `oskel build` and WebAssembly.
  `import std.database.sqlite;` is the first driver: `connect("sqlite:...")`,
  extended result codes mapped onto SQLSTATE (`23505` for a UNIQUE violation,
  `40001` for BUSY/LOCKED), and the same API for a future engine. The driver
  is hosted-only; a freestanding or WebAssembly build refuses it with exit 65.
  `std.sqlite` gains `Statement.set` and `Statement.declType`, and
  `bindings/sqlite/sqlite3_subset.h` gains `sqlite3_column_decltype` and the
  extended constraint codes. See [Database](docs/database.md).

- **The PostgreSQL driver (`std.database.postgres`).** The same JDBC-style API
  over `libpq`: `connect("postgres://user:password@host/database")`, `?` or
  `$1` parameters (a `?` outside a literal is rewritten to `$n`), the server's
  SQLSTATE on `DbError`, `bytea` as an array of bytes and `numeric`/date/UUID/
  JSON as text. It is hosted-only, like the SQLite driver; the declarations
  come from `bindings/postgres/libpq_subset.h` through `bindgen`, and a native
  binary links with `--link-lib pq`. A freestanding or WebAssembly build
  refuses a used `PQ*` symbol with exit 65. CI installs PostgreSQL on every
  matrix runner so `tests/108_std_postgres.oskl` runs instead of skipping.

- **More `std.math` helpers.** `sign`, `log2`, `log10`, `hypot`, `lerp`,
  `approxEqual`, `isNaN`, `isFinite`, `isInfinite`, `roundTo`, `gcd` and `lcm`,
  plus the `TAU`, `LN2`, `LN10`, `INFINITY` and `NAN` constants; `log2`/`log10`
  are `log` ratios, so they need no new host symbol.

- **Time picker.** `std.ui.TimePicker` is a `TextField` for `HH:MM`:
  `hour`/`minute`, `setTime`, `withStep` and Up/Down stepping that wraps at
  midnight. A partial edit stays in the field without raising, and
  `onChange(value)` runs only for a valid time. It is plain Oskel over the
  portable surface; `examples/ui/time_picker.oskl` and its screenshot show a
  scheduling form.

- **Sparklines.** `std.ui.Sparkline` scales a series into a small chart and
  draws a continuous line or a row of bars. `withRange` pins the vertical
  scale, `withStyle` sets the line and background, and `withGap`, `withPadding`,
  `withLineWidth` and `withLastPoint` tune the plot. It is plain Oskel over the
  portable display list, so the VM, `oskel build` and WebAssembly agree on
  every rect. `examples/ui/sparkline.oskl` and its screenshot show a trend
  dashboard.
- **Dialogs.** `std.ui.Dialog` wraps `Modal` with a wrapped message and a
  caller-supplied button row, and `std.ui.ConfirmDialog` is the Cancel/confirm
  helper over it. Both stay on the portable Oskel surface, so the VM,
  `oskel build` and WebAssembly share the layout, focus trap and close paths.
  `examples/ui/dialog.oskl` and its screenshot show the destructive
  confirmation case.
- **Lazy log messages.** A `std.log` message may be a `() -> string` producer,
  so `logger.info(() => "slow " + str(ms))` builds the text only when the
  level is enabled. A plain string keeps working, and the fields map is
  unchanged.

- **A module default sink in `std.log`.** `setDefaultSink(sink)` replaces the
  sink a logger without an explicit `sink` calls; the default is resolved when
  a record is emitted, so a logger created before the call follows it.
  `defaultSink()` reads it.

- **Appenders in `std.log`.** A logger takes an `appenders` array of sinks or
  `{name, level, append, close}` maps, fans a record out to every one above its
  level, and exposes `addAppender` and `close`. `consoleAppender` writes to
  stdout or stderr, and `std.log.file` adds `fileAppender` and
  `rollingFileAppender` (size-based rotation with `maxBytes`/`maxFiles`).
  `setDefaultAppenders`/`defaultAppenders` configure the module default.

- **Context menus.** `std.ui.ContextMenu` opens a `Menu` at a pointer
  position, clamps the panel to the viewport, closes on selection or an
  outside click, and keeps the menu's separators, checks, submenus and
  keyboard navigation. It is plain Oskel over the portable surface.
  `examples/ui/context_menu.oskl` and its screenshot show the project-row
  actions.

- **A NetBeans module.** `editors/netbeans` adds Oskel support to Apache
  NetBeans: the TextMate grammar the VS Code extension ships (byte for byte, so
  both editors highlight the same words), auto-closing pairs, Enter that indents
  after an unclosed bracket and splits a pair onto three lines, code templates
  mirroring the VS Code snippets, and `oskel -c` on save with the compiler's
  errors and warnings as editor annotations. CTest `netbeans_module` keeps it in
  step: the grammar copy, the MIME type across the annotations and the layer,
  every template compiled by the real compiler, and the module's NetBeans-free
  classes run against it (the diagnostic position is compared with the caret the
  compiler prints).
- **NetBeans: toggle comment and folding.** `Ctrl-/` comments the caret's line
  or the selection, after the indentation, and uncomments a selection that is
  already commented; it replaces the platform action, which stays disabled for
  a kit that declares no comment syntax. `{ … }` blocks, multi-line block
  comments and the `// region` … `// endregion` markers fold from the gutter,
  and the fold pass is a diff, so an expanded block stays expanded while the
  text around it is edited. The grammar copy is untouched: the markers are the
  ones the VS Code extension's `folding` entry already declares.

- **Labeled loops.** `label: for`/`while`/`do` names a loop, and
  `break label;`/`continue label;` leave or re-test that loop instead of the
  innermost one. A label may precede only a loop, is visible only inside its
  body, and the innermost loop with a name wins when a nested loop reuses it.
  The compiler resolves the label to a jump, so the VM, `oskel build` and
  WebAssembly agree by construction.

- **Popovers.** `std.ui.Popover` anchors a content surface to a widget or
  rectangle, flips to the opposite side when the preferred placement does not
  fit, clamps to the viewport and dismisses on an outside click. It is plain
  Oskel over the portable surface, so the VM, `oskel build` and WebAssembly
  share the placement, hit testing and focus paths. `examples/ui/popover.oskl`
  and its screenshot show a filter panel.
- **The third application-widget batch.** `std.ui` now exports `Accordion`,
  `Timeline`, `Drawer` and `CommandPalette`. `Accordion` reports its open
  sections and supports multiple expansion; `Timeline` renders status events;
  `Drawer` is a dismissible side sheet over the window; `CommandPalette`
  filters commands with text input and runs the highlighted one. They are plain
  Oskel over the portable surface, so the VM, `oskel build` and WebAssembly
  agree on layout, display list, focus and interaction.
  `examples/ui/widgets_batch3.oskl` and its screenshot show the batch.
- **Document highlights in the language server.** `textDocument/documentHighlight`
  returns every occurrence of the symbol under the cursor in the open document.
  It reuses the references resolver and marks the declaration and assignments
  as writes, other uses as reads. The ABI endpoint is
  `oskel_frontend_document_highlights`, shared by the C++ server and the Oskel
  image.
- **Folding ranges in the language server.** `textDocument/foldingRange`
  folds every multi-line brace block and each run of consecutive imports, with
  the closing brace left visible. It uses the lexer rather than the parser, so
  a document with a syntax error still folds. The ABI endpoint is
  `oskel_frontend_folding_ranges`, shared by the C++ server and the Oskel image.

- **Document symbols in the language server.** `textDocument/documentSymbol`
  returns the file outline: every top-level declaration, private names
  included, with class, struct and enum members as children. Each node carries
  the LSP `SymbolKind`, the declaration `range` and the name `selectionRange`,
  so "go to symbol in file" lands on the name. The ABI endpoint is
  `oskel_frontend_document_symbols`, shared by the C++ server and the Oskel
  image.

- **References in the language server.** `textDocument/references` finds every
  reference to a function, type, local, parameter, field, method or enum member
  in the open document and, for an imported export, in its defining module.
  `context.includeDeclaration` controls whether the declaration is listed. It
  shares the resolver and the conservative refusals of rename, and is the ABI
  endpoint `oskel_frontend_references_project`, shared by the C++ server and
  the Oskel image.

- **Workspace symbols in the language server.** `workspace/symbol` returns the
  public top-level declarations of every `.oskl` file under the workspace root,
  filtered by a case-insensitive substring, so a declaration is findable before
  any open document imports it. The scan skips VCS metadata, build output and
  dependency directories and caps the result at 200. It is the ABI endpoint
  `oskel_frontend_workspace_symbols`, shared by the C++ server and the Oskel
  image.

- **Workspace configuration in the language server.** `oskel-lsp` reads
  `rootUri`/`rootPath` and `initializationOptions` on `initialize`, and the same
  shape from `workspace/didChangeConfiguration`. `moduleRoot` and `packagesDir`
  (under an `oskel` object or at the top level) override the document directory,
  `$OSKEL_MODULE_ROOT` and `$OSKEL_PACKAGES`; an empty value clears the
  override. The setting is the ABI call
  `oskel_frontend_set_project_config`, shared by the C++ server and the Oskel
  image, and `tests/lsp_session.py` resolves an import through a configured
  root on both.

- **Incremental document sync in the language server.** `oskel-lsp` now
  advertises `textDocumentSync.change: 2` and applies every `contentChanges`
  entry, not only the last one. A range edit is converted from LSP's UTF-16
  columns to a byte offset in the UTF-8 buffer, so an emoji or an accent before
  the edit does not move it; a change without a range still replaces the whole
  document. Both the C++ server and the Oskel image implement it, and
  `tests/lsp_session.py` covers a range replacement and an insertion after an
  emoji.

- **The second application-widget batch.** `std.ui` now exports `Combobox`,
  `Calendar`, `DatePicker`, `ColorPicker`, `FilePicker` and `CodeEditor`.
  `Combobox` is an editable `TextField` with a filtered in-place suggestion
  list; `Calendar`/`DatePicker` use `std.datetime` and report `Date` maps;
  `ColorPicker` and `FilePicker` are grids over caller data; `CodeEditor` adds
  a line-number gutter and tab insertion to `Input`. They are plain Oskel over
  the portable surface, so the VM, `oskel build` and WebAssembly agree on
  layout, display list, focus and interaction. `examples/ui/widgets_batch2.oskl`
  and its screenshot show the batch on the dark theme.

- **Cross-file navigation in the language server.** `textDocument/definition`
  and `textDocument/hover` now resolve through the document's imports: a
  qualified module member (`helper.greet`), a selective import
  (`import { greet } from helper`), an alias and a wildcard. The project index
  uses the compiler's `ModuleResolver`, so `$OSKEL_MODULE_ROOT`, the standard
  library and installed packages resolve exactly as in `oskel --check`.
  `textDocument/rename` renames an imported export in its defining module and
  in every reference in the open document, and refuses when another loaded
  module imports the same module. New ABI endpoints are
  `oskel_frontend_definition_project`, `oskel_frontend_hover_project`,
  `oskel_frontend_prepare_rename_project` and
  `oskel_frontend_rename_project`; `tests/lsp_session.py` covers both servers.

- **The first application-widget batch.** `std.ui` now exports `Icon`,
  `IconButton`, `Link`, `Avatar`, `Skeleton`, `EmptyState`, `Toolbar`,
  `StatusBar`, `SegmentedControl` and `ToggleButton`. They are plain Oskel over
  the portable surface, so the VM, `oskel build` and WebAssembly agree on
  layout, display list, focus and interaction. `examples/ui/widgets_batch1.oskl`
  and its screenshot show the batch on the dark theme.

- **Signature help in the language server.** `textDocument/signatureHelp`
  resolves the call whose argument list contains the cursor, including a
  function, a class constructor and a method on a receiver with a known type.
  The active parameter comes from the top-level commas, so nested calls and
  literals do not advance it. The query is ABI endpoint
  `oskel_frontend_signature_help`; the C++ server and the Oskel image answer
  the same shape, and `tests/lsp_session.py` covers both.

- **The Oskel language server.** `tools/lsp/src/oskel_lsp/main.oskl` implements
  JSON-RPC framing, the document store, capabilities, diagnostics, formatting
  and the dispatch of completion, signature help, hover, definition and rename in Oskel. The compiler
  and symbol index stay in C++ behind ABI version 2 of the
  `oskel-frontend` library (`liboskel-frontend.so`/`.dylib`,
  `oskel-frontend.dll`), which now also exposes the navigation queries and an
  exact `read_stdin`; CMake builds the image as `oskel-lsp-oskl` on x86-64 and
  `oskel.lsp_oskl` runs the same `tests/lsp_session.py` as the C++ server. On
  those platforms `oskel-lsp` is installed as the Oskel image beside its
  private `oskel-frontend` (rpath `$ORIGIN`/`@loader_path`), and
  `oskel.lsp_install` drives the staged binary with no library path. The C++
  server remains the fallback on arm64.

- **`Input` soft-wraps.** A long multi-line row now wraps at its last space,
  or at a character boundary for a single word wider than the field. The
  wrapped rows keep source indices, so caret movement, selection, composition,
  pointer hit testing and vertical scrolling follow the visual rows.

- **`Input` scrolls with the mouse wheel without moving the caret.** The
  viewport stays where the wheel left it across a relayout, and the next edit
  or caret move brings the caret back into view. When the field has nothing to
  scroll, the wheel reaches the enclosing `Scroll`; `scrollBy(delta)` is the
  programmatic form. `examples/ui/input_scroll.oskl` shows the top and scrolled
  states.

- **A fluent builder for `std.sql`.** A statement now reads as the SQL it
  writes: `table("people").select(["id", "name"]).where("active").eq(true)
  .where("age").ge(18).or("role").eq("admin").orderDesc("name").limit(10)
  .build()` answers `{sql, params}`. The verb (`select`, `insert`,
  `insertMany`, `upsert`, `update`, `delete`) starts the statement and a table
  is a prototype, so one `table()` starts several; `where`/`and`/`or` start a
  condition on a column and a terminal finishes it (`eq`, `ne`, `lt`, `le`,
  `gt`, `ge`, `like`, `notLike`, `inList`, `notInList`, `inQuery`,
  `notInQuery`, `between`, `isNull`, `notNull`, `eqColumn`, `neColumn`), with
  `whereRaw`/`whereExists`/`whereNotExists` for the shapes without a column on
  the left; `innerJoin`/`leftJoin`/`rightJoin`/`fullJoin`/`crossJoin` take the
  kind as the method name and `on` starts a condition on the join. The rest of
  the clauses are `alias`, `distinct`, `groupBy`, `having`/`havingOr`,
  `orderBy`/`orderAsc`/`orderDesc`, `limit`, `offset`, `with`, `returning` and
  `updateColumns`; a select column may be a searched `CASE` built by
  `case_(alias).when(column).lt(18).then("minor").otherwise("adult")`, with
  `whenRaw`/`whenExists`/`whenNotExists` for a branch without a column. An `or`
  groups with the condition before it, so the precedence is explicit in the
  SQL, and a condition or a `CASE` branch left half written is a clear error.
  An order entry is a column name, a `{sql}` expression or a `case_()` column,
  and its parameters bind after the ones the `WHERE` used; `havingRaw(sql)`
  covers an aggregate no column names; and `union(query)`/`unionAll(query)`
  append a member and answer a compound with `with`/`orderBy`/`limit`/`offset`,
  so every statement the module builds has a fluent form. The insert side is
  complete too: `insertFrom(query)` writes `INSERT INTO t SELECT ...` and
  `doNothing()` writes `ON CONFLICT DO NOTHING` on an insert, an insertMany or
  an upsert (the map layer's `insertSelect` and `nothing: true`), and
  `groupBy` takes the same expressions as `orderBy`. Every argument that holds
  a statement -- `with`, `inQuery`/`notInQuery`, `whereExists`/`whereNotExists`,
  `whenExists`/`whenNotExists`, `union`/`unionAll`, `insertFrom` -- takes a
  builder or a built map, so an inner statement never needs `build()`. The
  column methods are variadic -- `select("id")`, `select("id", "name")` --
  and an array argument is flattened, so `select(["id", "name"])` still works.
  `whereExpr`/`andExpr`/`orExpr`/`havingExpr`/`onExpr`/`whenExpr` start a
  condition on an expression (`lower(name) = ?1`) so the value is still bound. The options-map functions stay public as the low-level
  layer the builder produces, so an existing program is unchanged.
  `tests/104_std_sql_builder.oskl` and `oskel.build_binary_104_std_sql_builder`
  pin it on the VM and in a compiled binary.

- **Compound statements, `CASE` and write limits in `std.sql`.**
  `union({queries, all?, orderBy?, limit?, offset?})` composes two or more
  statements with `UNION`/`UNION ALL`, renumbering each query's parameters and
  applying the ordering and the limit to the whole compound. A select column
  may be a searched `CASE` (`{cases: [{when, then}], otherwise, as}`), where
  each `when` is an ordinary condition and each `then`/`otherwise` a bound
  value. `update`/`deleteFrom` take `orderBy`/`limit`/`offset` (SQLite's
  `SQLITE_ENABLE_UPDATE_DELETE_LIMIT` form); SQLite's grammar rejects
  `RETURNING` on that form, so the builder reports the pair instead of emitting
  SQL the engine refuses. Covered by `tests/101_std_sql.oskl`,
  `tests/native_build_sql.oskl`, `oskel.build_binary_101_std_sql` and
  `oskel.build_wasm_sql`.

- **`JsonReader` in `std.json`.** A forward-only reader over a string of JSON
  values (JSON Lines or whitespace-separated): `next()`, `eof()` and
  `position()`, so a stream is parsed one value at a time without an
  intermediate array.

- **JSON Patch in `std.json`.** `setPointer`, `addPointer`, `removePointer` and
  `applyPatch`/`tryApplyPatch` (RFC 6902: `add`, `remove`, `replace`, `test`,
  `copy`, `move`) work on a deep copy, so the input is never mutated and a
  failed patch leaves it untouched.

- **OS separators in `std.os`.** `pathSeparator()`, `lineSeparator()` and
  `envSeparator()` answer the platform's separators from `platform()`, so they
  are identical on the VM and in a binary and need no host.

- **JSON Pointer in `std.json`.** `pointer(document, path)`,
  `tryPointer(document, path)` and `hasPointer(document, path)` resolve RFC 6901
  pointers over a parsed document, with `~0`/`~1` escaping and the array-index
  rules; a present `null` is a value, not a missing member.

- **Text, collection and byte helpers.** `std.strings` adds `stripPrefix`,
  `stripSuffix`, `capitalize`, `title`, `commonPrefix`, `commonSuffix` and the
  `trimChars`/`trimStartChars`/`trimEndChars` cutset trimmers; `std.collections`
  adds `unzip` and `indexBy`; `std.bytes` adds `zero`.

- **Path helpers in `std.fs.dir`.** `makePath` creates a directory and every
  missing parent (idempotent, and a lost race with another process is not an
  error), `abspath` resolves a path against the current directory, `files`
  lists the regular files below a tree and `find(path, pattern)` filters them
  by basename with the glob syntax of `std.glob` (`*`, `?`, `[...]`, `{a,b}`).
  `removeTree` removes a tree recursively without following a symbolic link,
  `copyTree` copies one, `readLines`/`writeLines` read and write a file as an
  array of lines, `std.path.toSlashes` is public now and `split` uses `push`,
  and the path header no longer claims the AOT backend lacks the collection
  methods.

- **arm64 functions print their display (PHASE 10.3f.3g).** A function value
  renders `<fn name>` in `print`, like the VM: `oskel_closure` now takes the
  display string the lowering builds per proto and stores it at `+24`, and the
  print helper reads it (falling back to `<fn>` for the seeded `print`).
- **arm64 float/double arithmetic (PHASE 10.3f.4a).** `+ - * / %`, the
  comparisons and unary `-` accept `float` and `double`: an `int` widens with
  `scvtf`, a `Float`/`Double` already carries the binary64 payload, a `Float`
  result rounds back through `fcvt s0, d0`/`fcvt d0, s0`, and `%` calls
  libSystem's `fmod`. `==`/`!=` compare numerically across `int`/`float`/
  `double`, and the comparisons follow the VM's `lessThan` rules (`<=`/`>=`
  answer true for an unordered pair, as the x86-64 backend does). The print
  helper still cannot render a float/double; that half is the next slice.

- **arm64 float/double printing (PHASE 10.3f.4b).** `print` of a `Float` or a
  `Double` renders the shortest round-trip text like the VM: libSystem's
  correctly rounded `%.*g` supplies the significant digits at increasing
  precision until the text parses back to the same bits (`strtof` for a Float,
  `strtod` for a Double), and the fixed and scientific forms are rebuilt so the
  presentation follows `std::to_chars` (the shorter form, fixed on a tie).
  `inf`/`-inf`/`nan` and the signed zero have their own paths.

### Fixed
- **The front-end C ABI answers paths with forward slashes, so `frontend_c_test`
  passes on Windows.** A Windows path reaches the ABI as
  `C:\Users\x\AppData\Local\Temp/oskel-frontend-c-project/helper.oskl`: the
  caller's directory keeps backslashes and the module resolver joins the leaf
  with `/`. `jsonPath` in the test built the expectation from the raw path and
  the comparison could never match, so the assertion aborted the binary on every
  Windows run. `frontend_c.cpp` now normalizes every `file` it emits
  (`slashedPath`), which is the spelling the two consumers already produce --
  the C++ `pathToUri` and the Oskel `_pathToUri` both turn `\` into `/` before
  they build a `file://` URI -- and the test normalizes its expectation the same
  way.

### Changed
- **A `for-in` over a range steps the cursor inline.** The array walk (14.7) had
  no range sibling, so `for i in 0..n` -- the loop a program actually writes --
  called `oskel_iter_next` on every turn, and the helper recomputed the
  direction, the bound, the inclusiveness and the step behind that call. The
  ITER site now steps a range itself, following the helper's own rules: the
  cursor is the current value, `start <= end` decides the direction, an
  exclusive range stops before its bound and an inclusive one after it, and a
  `for k, v in range` or a cursor of any other type still takes the helper and
  its diagnostics. A loop that reads its variable goes 7.9 -> 5.0 ns per turn
  and one that does not 6.5 -> 4.3, a nested pair 4.4 -> 3.2 (median of nine,
  2 000 000 iterations, the compiler rebuilt with only this change swapped);
  the equivalent `while` is 0.7, unmoved, so what is left is the slot traffic,
  not the dispatch. Fixture: `tests/native_build_range_iter.oskl`.
- **A range loop normalizes its header on the first turn.** 14.19 still
  re-read the iterable's tag, its three header words and the inclusive flag on
  every turn, about thirty-five instructions where the equivalent `while` pays
  six. `slotTypes` now proves `Range` -- a range literal is a `CALL` of the
  `$range` builtin, recognized exactly by the last write to the callee register
  before the call -- and the first turn stores the normalized header (the step
  and the last value the loop must visit) in the loop's own flag slot, which the
  fast path then jumps over: no iterable read, no tag check, no header load, no
  flag test. 5.05 -> 4.32 ns per turn for a loop that reads its variable and
  4.37 -> 3.67 for one that does not (median of eleven, 2 000 000 turns). The
  gain is smaller than the instruction count because the loop is now
  latency-bound on the cursor's store-to-load round trip; keeping it in a
  register is the promoted-loop path and the next step. A range whose last
  value is the end of the `int` range still never terminates, in either engine
  (BACKLOG §6 item 64). Fixture: `tests/native_build_range_iter.oskl`.
- **A construction reads the shared method table instead of calling for it.**
  The constructor fusion (14.17) removed the field-builder and `$setClass`
  calls and left `$class$methods$Name(self)` standing, a cache hit after the
  first instance: the builder stores its table in a hidden slot and every later
  call returns it. The site now reads that slot and calls the builder only while
  it is empty, which takes a call, an arity check and a dispatch out of every
  construction: a one-field instance 28.4 -> 26.6 ns, with an empty map, a
  map literal and the field and method inline caches unmoved. A class whose
  builder is not shareable keeps its old code.
- **A constructor writes out an `init` that only stores.** The last call in a
  constructor's prologue was `init`, and before it the method-table lookup that
  found it. When the body is only `self.<field> = <parameter or constant>` over
  the fields the builder created, the backend stores those values itself: a
  one-field class whose `init` stores its parameter costs 48.0 -> 36.8 ns
  (2 000 000 iterations, median of five), the same as the same construction with
  no `init` at all (37.6 -> 37.1, unmoved), so the layer is free. Any other
  body -- an expression, a member read,
  an undeclared field, a call, a `string` constant, a class with a parent --
  keeps the call. Fixture: `tests/native_build_ctor_init_inline.oskl`.
- **A method call reaches the body itself.** The inline cache already
  validated the class's method table and the body at the call site, and the
  site still called a helper that copied the argument window and appended the
  receiver. The receiver now travels in registers and the site calls the body
  with the caller's own window: a 0-argument method 19.6 -> 16.8 ns and a
  one-argument one 20.5 -> 16.7 ns (2 000 000 iterations, median of five),
  against 12.5 ns for a plain call in both trees, so a dispatch now costs the
  tag check, the table read, one pointer compare and the call. Fixture:
  `tests/native_build_method_window.oskl`.
- **One allocation per instance.** `oskel_table_new` allocated a map's header
  and its entries block in two arena calls, so a one-field instance cost 38 ns
  of which only 10 were the map itself. A literal already knows how many slots
  it will store, so the block now rides in the header's allocation and
  `oskel_block_ensure` copies it out when the collection grows. A one-field
  instance 38.2 -> 31.6 ns and a one-entry map literal 32.3 -> 24.9 ns, with an
  empty map, an empty instance and the inline caches unmoved. Fixture:
  `tests/native_build_ctor.oskl`.
- **A class constructor no longer calls its field builder or `$setClass`.**
  Both are boilerplate the parser emitted: the field map is a list of constant
  pairs the backend can fill in place, and `$setClass` is an arity check and two
  stores. The constructor's map is built in the register the builder's `CALL`
  would have written and the class identity is written directly, so a one-field
  instance costs 32.1 -> 28.3 ns and a two-field class with `init` and two
  methods 24.9 -> 22.5 ns, with the inline caches, an empty class and a direct
  call unmoved. A class with a parent keeps the old path, because its builder
  calls the parent's. Fixture: `tests/native_build_ctor.oskl`.
- **`oskel-fmt` writes to standard output unless `-w` is given.** The
  default used to rewrite the file in place, so the two shapes a caller
  writes by reflex -- `oskel-fmt f.oskl > g.oskl` and `oskel-fmt f.oskl |
  diff f.oskl -` -- silently rewrote `f.oskl` and printed nothing. Now
  `oskel-fmt f.oskl` is a filter (formatted text on stdout, file untouched),
  `-w`/`--write` is the one mutating mode, and `--check` is unchanged. A
  directory, or a list of several files, needs `-w` or `--check`: a usage
  error (exit 2) instead of a guess. `-w --check` and `-w -` are refused the
  same way. `oskel fmt` is the same command line, so it follows.
- **The §6 design diaries moved to `docs/`.** `docs/BACKLOG.md` §6 mixed
  measurements, reverted experiments and future work with actionable entries, so
  the arena and collector record became `docs/phase14-arena-design.md` and the
  library build `docs/phase10-library-design.md`; §6 keeps atomic items with
  closure criteria, `§6 #49` closed with the split (its two "still open" cases
  no longer reproduce: `tests/118_std_fs.oskl` prints `std.fs ok` as an image,
  and a 20 000-part interpolation inside `mem.scoped` agrees with the VM), and
  the async and arm64 records now open with an **Atomic follow-ups** list. Three
  documents that had drifted were corrected on the way: `AGENTS.md` still said
  the arena had no reclamation, `docs/architecture.md` still pointed at `§6 #49`
  for a disagreement that is gone, and the arm64 essay still called the scalar
  lowering "the next piece" after it had landed.
- **`oskelp` states that there is one build profile.** A Cargo user looks for
  `--release` by habit, and the flag is deliberately absent: the AOT backend has
  no optimization level to select, so `target/<name>` is the same image either
  way and a no-op flag would be a cosmetic lie. `oskelp --help` now says so
  outright, `docs/oskelp.md` gained a **Build profiles** section (linked from
  `oskelp build` and from *Current limitations*), and
  `tests/run_oskelp_case.cmake` pins the wording, so the explanation cannot
  disappear while the flag stays absent.

- **The Oskel corpus is formatted, and the suite enforces it.** `std`,
  `examples` and `tools/oskelp/src` were reformatted with `oskel-fmt` in one
  whitespace-only commit, and CTest `oskel.fmt_corpus` now runs
  `oskel-fmt --check` over the three trees from the source root, so every job of
  the CI matrix fails on an unformatted file instead of leaving it to review.
  `.gitattributes` pins `*.oskl` to `eol=lf`: `--check` compares bytes, and a
  checkout that materialises CRLF would report every file as unformatted. The
  full suite is green over the reformatted tree, which is what proves the layout
  rules change no program.

- **`pe_test` prints nothing when it passes.** `check()` printed `ok: <name>` for every passing assertion, so a green run buried a failure among forty-four lines of noise; it now prints only the failure and still names the check it broke. `vm_test.cpp`'s `testRegisterCount` and `compiler_test.cpp`'s `testLeftAssociativePrecedence` had already lost their debug output (BACKLOG §19 #16).

- **The loop register promotion covers an `int` global.** A loop whose body
  keeps its accumulator in a top-level `var` -- the shape every script has --
  now holds the value in a register for the whole body and publishes the global
  table once, at the exit label, instead of a load and a store per turn. The
  gate is a proof over the whole chunk: every `SETGLOBAL` of the name must store
  a slot the type analysis proves is an `int` (a greatest fixed point, so
  `acc = acc + i` grounds itself in its own initialiser and one non-int write
  anywhere disqualifies the name everywhere), and the loop's own read must be
  one the compiler proved assigned, because an unset global is `nil`, not `0`.
  A loop with a `CALL` in it stays on the table, and so does a global a closure
  writes with a non-int. The 10 000 000-iteration `acc = acc * 2 + 1` benchmark
  measures 41.6 ms with the global against 42.2 ms with the local (it was
  69.8 ms against 12.3 ms), and a 20 000 000-iteration accumulator goes from
  155.0 ms to 18.1 ms. The VM and WebAssembly are untouched, and
  `tests/native_build_loop_globals.oskl` compares the three byte for byte.

- **The proven-int fast path also covers `&`, `|` and `^`.** The three are
  int-only and never fail, so for a pair the analysis proved the inline body
  *is* the helper: the payloads combine and the tag stays `Int`. 8 bytes per
  site, 136 over the corpus. A shift keeps its call on purpose -- its range
  check costs four instructions, which makes an inline two bytes longer than
  `mov r8, selector; call`.

- **The arithmetic and comparison fast paths skip the tag checks when the
  analysis proved both operands are ints.** `ADD`/`SUB`/`MUL` and the six
  comparisons already inlined the int case and jumped to the helper for
  everything else; a proven pair now goes straight to that body, without the two
  tag compares, the jump around the helper and the helper's own copy of it. Over
  the corpus 196 objects shrink and none grows, by 440 592 bytes in total; a
  `while (i < 100) { s = s + i; i = i + 1; }` loop loses 144.

- **A loop condition narrows its body.** `while (type(x) == "int") { ... }` and
  the same condition in a `for` narrow `x` inside the body exactly as `if`
  does, so a union (or a nullable) can be used where one type is required
  without repeating the check. The narrowing ends with the loop — a `break`
  leaves with the condition still true — and a `do { ... } while` narrows
  nothing, because its first pass runs before the test. Compile-time only: the
  bytecode is unchanged, so the VM, a compiled image and a WebAssembly module
  still agree.
- **One builtin vocabulary for every engine.** `include/native/builtin_catalogue.h` lists
  the 91 builtins and the family each one belongs to (`Core`, `Files`,
  `Threads`, `Loader`, `Errno`, `HostAddress`), which is what decides whether
  the WebAssembly backend has it. The x86-64 backend's bare-metal and
  freestanding rejection loops take their names from the table, and the new
  `builtin_catalogue` check verifies the VM, the x86-64 backend and the
  WebAssembly backend against it in both directions. No program-visible change.
- **A `;` after a `}` is a syntax error.** The parser used to accept a
  terminator after the closing brace of a declaration (`struct`, `class`,
  `enum`, `interface`, `@interface`, `asm fn`, `fn`) and of a block statement
  (`if`, `while`, `for`, `switch`, `match`, `defer`), and its statement loops
  skipped a stray `;` altogether. The brace already ends the statement, so the
  optional semicolon was a second spelling for the same program: it is gone and
  `if (c) { };` now fails with `';' is not allowed after '}'; a declaration or a
  block ends at its closing brace`. An expression that ends in `}` keeps its
  `;` (`let p = Point { x: 1 };`, `let f = () => { 0 };`), because there the
  brace closes a value, not the statement. No file in the standard library, the
  tests, the examples or the tools used the removed form.
- **One spelling for the runtime's messages.** `include/native/messages.h` owns
  the 143 sentences and fragments the VM, the x86-64 backend and the WebAssembly
  backend word for the same failure (`array index must be an integer`,
  `() expects `, `cannot convert '`, ...). Each engine references the constant,
  so a reworded message cannot land on one engine only, and the new
  `message_parity` check fails when a quoted copy comes back. No
  program-visible change: the text is byte for byte the same.
- **One method vocabulary for every engine.** `include/native/methods.h` now
  lists the 60 `(name, owner, selector)` pairs an array, a map, a string and a
  range answer. The x86-64 backend generates its method gates and `repr` display
  names from it (the string family used to omit `parseIntAt`/`parseDoubleAt`
  from its gate while its display table carried them), the WebAssembly table is
  pinned to it at compile time, and a new `method_parity` check keeps the VM's
  four binders in step. No program-visible change.
- **One layout for the boxed value.** The x86-64 lowering and runtime, the
  arm64 lowering and the WebAssembly backend now derive every field offset and
  header size from `include/native/value.h` (and the JIT from `src/core/value.h`)
  instead of repeating the numbers, and the header's `static_assert`s pin the
  ABI. The WebAssembly map header becomes the x86-64 one (56 bytes, class name
  at 40, methods at 48); it never builds the lazy hash index, so those two words
  stay zero. No program observes the change — the three engines still agree
  byte for byte.
- **`std.log` renders Logback's default pattern.** `format` prints
  `HH:mm:ss.SSS [thread] LEVEL logger - message` with UTC time (second
  resolution), the level padded to five characters, the logger name
  abbreviated to 36 characters and the fields appended as `key=value`. The
  record gains `thread`, `create` accepts `thread` (`"main"` by default) and
  the default logger name is `root`; a hand-built record falls back to
  `main`/`root`. `tests/native_build_log.oskl` pins the exact text on the VM,
  the AOT backend and WebAssembly.

- **A lambda no longer needs a type annotation.** The strict signature rule
  (BACKLOG item 43) rejected any `fn` or lambda that left a parameter or return
  type out. A lambda is an expression whose parameter types come from context,
  so it is now exempt: `xs.filter(n => n % 2 == 0)`, `let f = n => n * 2`,
  `[n => n]` and `(n => n)(5)` compile, with the parameter dynamic when no
  context supplies it (an explicit `(n: int)` is still checked against its
  type). A named `fn` keeps the rule. The annotation is erased before the
  bytecode, so the VM, AOT and WebAssembly stay identical;
  `tests/103_lambda_inference.oskl` covers the shapes on all three engines.

- **The standard library exercises `switch` and `??` where they read better.**
  `std.http.status.statusText`, `std.log.levelOf`/`levelName` and
  `std.terminal.code` dispatch one subject through a `switch` instead of an
  `if`/`else if` chain, and `std.url`, `std.cli`, `std.log`, `std.semver` and
  `std.http.Response` use `??` for a nil fallback instead of a ternary that
  repeats its left side. Behaviour is unchanged, the modules stay on the
  portable surface, and the VM, AOT and WebAssembly fixtures still agree.

### Fixed
- **`std.zstd.decode` reads a Huffman table whose shortest code is longer than
  one bit.** The table log was taken from the largest weight instead of the
  smallest power of two that holds the described weights, so a frame `zstd`
  itself writes for four equally frequent symbols (every weight 1) was
  rejected as `corrupt huffman tree`. The regression is pinned by the
  equal-frequency case in `tests/144_std_zstd.oskl`.

- **The Windows CI job no longer fails on line endings.** Every text file is
  checked out with LF (`.gitattributes`), because `oskel fmt --check` treats a
  CRLF file as one it would rewrite and `std_docs` compares the committed
  `docs/std` pages byte for byte; `.bat`/`.cmd` keep CRLF for cmd.exe.
- **The NetBeans self test accepts `oskelp.exe` and the engine's startup
  advisory**, and the NetBeans CI job builds `oskelp` beside `oskel`, so the
  project cases run instead of falling back to a bare `oskelp` on `PATH`.
- **`oskel-fmt <directory>` aborted instead of reporting an error.** An
  `ifstream` on a directory opens on Linux and throws
  `std::ios_base::failure` on the first read, which reached `main` as an
  uncaught exception: `terminate called ... basic_filebuf::underflow error
  reading the file: Is a directory`. The reader catches it and answers the
  ordinary `cannot read '<path>'` message with exit `2`.

- **`len(s)` and `s[i]` are linear again.** Both rescanned the whole string on
  every call -- `len` through `utf8Chars`/`utf8Len`, an index through
  `utf8Chars` rebuilt per access -- so every scanner written as
  `while (i < len(s))` was O(n^2): `oskeldoc` took 44 s on one standard-library
  module and over three minutes to parse its own 43 KB JSON model. The string
  body is immutable, so it now caches the code-point count and, on the first
  index, the byte offset of every code point
  (`StringObj::length`/`charAt`, published with a compare-and-swap because
  `std.thread` workers share a string). The same 43 KB parse is 0.14 s and the
  whole `std` tree renders in 8.6 s. `tests/json_large.oskl` parses a ~17 KB
  document under a 30 s cap, and `tests/22_slicing.oskl` pins multibyte `len`
  and indexing on the VM and in a compiled image; the AOT and WebAssembly
  backends still rescan (BACKLOG §6 #51).
- **A callback's returned struct names the missing field in a native image.**
  The hosted AOT backend used to stop at `the struct returned by a callback is
  missing field`, while the VM appends the field name and, for a nested struct,
  its whole path (`the struct returned by a callback, field 'p' is missing
  field 'y'`). The per-field sentences are interned in the image, and the
  callback-struct parity fixture covers the top-level, nested and shape-mismatch
  cases on the VM and the binary.

- **A parameter annotation is not a type proof.** `slotTypes` seeded every
  parameter declared `int` as provably an integer, and the promoted loop reads a
  proven slot as an unboxed int without its tag. A call through a value is
  checked by neither engine against the declared type, so `let g = f; g("s")`
  reached the body with a string and the promoted loop printed a number where
  the VM reports `unsupported operand types for '+': 'string' and 'int'`. Every
  parameter now starts unknown, and only an operation the analysis models can
  make a slot an int. `tests/aot_param_annotation.oskl` pins the VM's exit code,
  message and trace, and `oskel.build_runtime_error_param_annotation` builds
  the image.
- **A `;` inside a string interpolation is rejected.** A `${...}` holds an
  expression, not a statement, but `parseFullExpression` consumed an optional
  `;` for every caller, so `"${1;}"` compiled and printed `1`. The terminator
  is now the caller's decision (`parseFullExpression(bool allowTerminator)`):
  the REPL asks for it, so an entry typed with its `;` (`x + 1;`) still prints
  its value instead of running as a statement that prints nothing, and
  interpolation leaves it off, which makes the `;` an error at its own position.
  `tests/filecheck/interp_semicolon.oskl` and `tests/repl/entries.in` pin both
  halves.

- **Three UI examples fit their content.** `sparkline.oskl` grows to 480
  pixels so the P95 panel is no longer cut at the window edge,
  `widgets_batch2.oskl` grows to 840 so the line-numbered editor and the
  combobox end inside the window, and `password_field.oskl` gives its card 240
  pixels so the Continue button keeps the card's bottom padding. The three
  screenshots are regenerated.

- **`SearchField` centres its clear glyph.** The `x` was drawn at the left
  edge of its 30-pixel hit box, leaving 23 pixels of dead space before the
  field's right border. It is now centred in the box, so the glyph sits at the
  same 12-pixel inset as the field's text. `ui_search_field` pins the position.

- **A zero-width child in a `Row` fills only the remaining width.** `Row`
  measured every child against the full row width, so a `Skeleton(0, h)` after
  two avatars claimed the whole width and pushed the row 80 pixels past its
  container. Each child now measures against the width left by its siblings,
  and `place` clamps a child that no longer fits. `ui_extra` pins the fill
  geometry and `widgets_batch1.png` shows the skeleton ending at the row's
  right edge.

- **`Dialog` places its actions at the bottom-right.** The message and button
  row shared a `Column`, so the buttons followed the message and stayed at the
  top of the card; the close glyph was also drawn against the top of its hit
  box instead of its centre. `Dialog` now re-places the action row against the
  inner bottom-right corner, and `Modal` centres the close glyph vertically.
  `ui_dialog` pins both positions.

- **The NetBeans options panel is reachable.** The module declared the "Oskel"
  category in the Options dialog with `@ContainerRegistration` and never
  registered the panel inside it, so the category opened on an empty page and
  the compiler path and the two check switches could not be set. A
  `@OptionsPanelController.SubRegistration(location = "Oskel")` on
  `OskelOptionsPanelController` fills it, and `netbeans_module` now compares the
  container's id with the controller's location. Found in a real IDE: the
  headless checks compile the annotations but cannot see an empty panel.

- **The grammar's type-annotation rule is a regex Oniguruma can compile.**
  `editors/vscode/syntaxes/oskel.tmLanguage.json` matched a capitalised user
  type after a colon with `(?<=:\s*)[A-Z][A-Za-z0-9_]*\b`, a look-behind that
  can match more than one length; Oniguruma — the tokenizer of both VS Code and
  NetBeans — rejects it. VS Code dropped the rule silently, so the annotation
  was never highlighted, and the NetBeans module threw while it rebuilt the
  token hierarchy, which left an `.oskl` file impossible to type into. The colon
  is now part of the match and only the identifier is captured, and
  `check_vscode_grammar.cmake` fails on any variable-length look-behind.

- **Asynchronous socket reads decode a multibyte character split across two
  reads.** `std.internal.net_async.recvExact` decoded each `recvSome` result on
  its own and compared `len` (code points) with the requested byte count, so a
  UTF-8 sequence whose bytes arrived in two reads failed with "the bytes are not
  valid UTF-8" instead of decoding whole. It now accumulates the raw bytes and
  decodes once at the end. `std.internal.net` gains `recvSomeBytes` and
  `sendAllBytes`, the raw-byte pair the sync and async readers share, and
  `tests/134_net_async.oskl` sends the two bytes of `é` in separate writes to pin
  the split.

- **`std.url` keeps an empty port, so `format(parse(text))` round-trips.**
  `parse("http://x:/")` dropped the `:`, while the module promises that
  `format(parse(text))` is the input again. The parser now records the port as
  `""` when the colon is present but empty, `format` writes the delimiter back,
  and `defaultPort`/`hostPort`/`origin` treat it as no explicit port (so
  `hostPort("http://x:/")` is `"x:80"`). `std.http`'s authority handling treats
  an empty port the same way.

### Fixed
- **`clone()` of a class instance answers a plain map in an image too.** The VM
  and the WebAssembly backend copy the entries and nothing else, while the AOT
  backend reused the copy-on-write helper that *must* keep the class name and
  the method table, so `type(p.clone())` answered `"Point"` in a compiled
  binary and `"map"` on the VM. The clone now drops both, which is what makes
  `tests/native_build_field_ic.oskl`'s clone case agree with the VM.

### Changed
- **The backlog's `§N #M` numbering is unambiguous.** `docs/BACKLOG.md` still
  answers 27, 28, 42, 43, 50 and 51 and the closed index used the same six for
  the stored callback, the callback struct return, the register file, the
  thread-handle value, `std.zstd` and the PostgreSQL driver, so a reference was
  ambiguous; §20 collided on 19 and carried two items numbered 18 and two
  numbered 32. The closed side moved to §6 57-63 and §20 51-53 (56 went to an
  active item that landed while the sweep was in review), every reference
  that meant a closed item was repointed (`AGENTS.md`, `DEVELOPMENT.md`,
  `docs/`, the source comments and the fixtures) and the hundred-odd
  `BACKLOG item 43` markers, which mean the signature rule, were left alone.
  `CHANGELOG.md` keeps its historical references. `tools/backlog_numbers.py`
  and CTest `backlog_numbers` now fail on a number both files answer, on a
  number repeated inside one section, and on a `§N #M` reference naming an item
  neither file has -- which found two dangling `§12 #3` references and three
  references pointing at the wrong item on the way.

### Changed
- **The `std.ui` display list carries typography, elevation and per-corner
  radii.** A command's `style` map now holds `corners` (a four-bit mask for a
  `rect`, `focus` or `clip`), `weight`, `letterSpacing`, `align` and
  `lineHeight` for `text`, and `shadowColor`/`shadowBlur`/`shadowDy` and
  `gradientTo`/`gradientDir` for a `rect`. `measureText` takes the weight as an
  optional fifth argument (a variadic tail, so the four-argument form keeps
  working), `Text` gained `withWeight`, `withAlign`, `withLetterSpacing` and
  `withLineHeight`, `Button` gained `withGradient` and `withShadow`, and
  `Image` clips to `withRadius`. The Skia, skia-python and Canvas 2D renderers
  draw all of it: per-corner `SkRRect`, a blurred mask-filter shadow, a
  `SkGradientShader` fill and a weighted, letter-spaced, aligned `SkFont`.
  `ui.damage` now answers the smallest differing rectangle -- the union of the
  old and new bounds for a command that changed, the union of the old and new
  clip rectangle for a clip -- instead of repainting the whole viewport on a
  clip change, and a text command's bounds reach above its baseline. The
  `applyTheme` pass records the value it wrote, so a second call switches the
  theme while a style the program set itself keeps its value; `Menu`,
  `ContextMenu`, `Modal`, `Tooltip`, `Drawer`, `Popover`, `Card`, `Alert` and
  `Toast` emit their elevation, and `Tabs`/`Accordion`/`Drawer` square the
  corners that meet their edge.

### Changed
- **The editor extensions moved to their own repositories.** The VS Code
  extension now lives in
  [oskel-lang/oskel-vscode](https://github.com/oskel-lang/oskel-vscode) and the
  NetBeans module in
  [oskel-lang/oskel-netbeans](https://github.com/oskel-lang/oskel-netbeans), so
  `editors/` is gone from this tree and the `.vsix`/`.nbm` are no longer
  published with an engine release. Their checks went with them --
  `vscode_grammar`, `vscode_snippets`, `vscode_diagnostics` and
  `netbeans_module` left CTest, and the `netbeans` job left
  `cmake-multi-platform.yml` -- and now run in each repository against a
  checkout of this one, on every push and once a night, so a keyword, a type or
  a builtin that neither grammar learned turns red where the editor is changed
  instead of on all eight engine runners. `assets/make-icons.py` keeps the one
  source of the mark and grew `--only`/`--vscode-dir`/`--netbeans-dir` so each
  editor repository checks its own copy against it; CTest `icons` now checks
  `assets/` alone.

## [0.7.0] - 2026-12-09

### Fixed

- **The emitted AOT collector runs on Windows again.** `oskel_alloc` wrote a
  block's header before checking that the block fit, so a request that outgrew
  the chunk left a phantom header the collector later scanned past the end of
  the segment. The Linux `mmap` slack hid the overrun; the Windows
  `VirtualAlloc` prelude maps exactly the requested size, so
  `build_binary_arena_release` and its siblings faulted with an access
  violation. The header is now written only after the block is committed, and
  `x86_64-windows-win64` enables the collector instead of falling back to a
  growing arena.

- **The Windows arena grow keeps its saved length out of the shadow space.**
  Both grow preludes stored the new chunk's length at `[rbp-40]`, inside the
  32-byte shadow space the callee owns; a `VirtualAlloc` or `malloc` that reused
  the slot sized the chunk wrong. The length now lives in the frame's own spare
  bytes (`[rbp-8]`).

- **Windows Skia links again.** `libskia_shim` did not link `usp10`, so the
  Uniscribe entry points (`ScriptFreeCache`, `ScriptItemize`, `ScriptShape`)
  were unresolved (`LNK2019`) and the Windows artifacts could not build.

- **`oskel.126_async_sleep` is no longer flaky.** The fixture asserted on the
  sleeper's log before the scheduler drained, so the count raced between 3 and
  4; it now drains before asserting.

### Changed

- **A class builds its method table once, not once per instance.** `Point(1, 2)`
  used to allocate a fresh `methods` map plus one closure and one captured cell
  per method, and the instance became a garbage cycle the collector had to
  reclaim. The table is now shared by the whole class: the stored bodies are
  unbound, a read binds the receiver it was read from, and the frame
  substitutes that receiver for the captured `self` slot, so a reentrant call on
  another instance still sees its own. A reassigned method copies the table
  first, so the class's other instances keep the original. Reading the same
  method twice from one instance still answers the same value, and a method
  that never mentions `self` keeps the old per-instance representation.

### Performance

- **The JIT compiles an integer `%`.** A function whose only obstacle was a
  remainder stayed interpreted, so `i % 2` in a loop paid the interpreter for
  every iteration. `MOD` now lowers to a mask when the divisor is a power of
  two and to `idiv` otherwise. The divisor has to be a known constant: a zero
  divisor raises in the interpreter and `INT64_MIN % -1` traps in `idiv` where
  the interpreter answers 0, so both keep the proto on the interpreter. A
  20 000 000-iteration loop over `i % 2`: 3.16 s -> 21 ms.

- **A native call no longer builds a vector.** Every `CALL` to a builtin
  allocated a fresh `std::vector<Value>` for its arguments; the VM now keeps one
  vector per native call depth and refills it, so a builtin in a loop allocates
  nothing. A builtin that re-enters the VM (`map`, `filter`, a comparator) runs
  one depth deeper and takes the next vector, which is what keeps the arguments
  its caller is still reading intact. `len()` 5M times: 1.29 s -> 1.22 s
  (82 -> 67 ns per call), a mixed loop of 4M builtin calls 0.71 s -> 0.66 s.

### Added

- **SQL text (`std.sql`).** A portable module for the text half of SQL:
  `tokenize`/`tryTokenize` (one map per token with its decoded value, code-point
  offsets and line/column), `splitStatements` (splits a script on the `;`
  outside strings, identifiers and comments), `quoteIdent`/`quoteQualified`/
  `quoteLiteral`/`quoteValue`, `placeholder`/`placeholders`/`parameterCount`
  and `bindNamed`/`tryBindNamed` (SQLite's numbering, with `:name`/`@name`/
  `$name` and `?N` rewritten to positional `?N`). A query builder turns an
  options map into `{sql, params}`: `select` (`alias`, `join`, `columns`,
  `where`, `groupBy`, `having`, `orderBy`, `limit`, `offset`, `distinct`),
  `insert`, `insertMany`, `upsert` (`ON CONFLICT ... DO UPDATE` reading
  `excluded."column"`), `update` and `deleteFrom`, over a condition tree
  (`eq`/`ne`/`lt`/`le`/`gt`/`ge`, `in`/`notIn`, `between`, `like`/`notLike`,
  `isNull`/`isNotNull`, `exists`/`notExists`, `and`/`or`/`not`, `column`,
  `raw`), with every value bound as `?N` and every name quoted;
  `splitQualified`/`quoteName` handle dotted names. `with` prefixes any
  statement with `{name, query, columns}` CTE entries (a query's parameters are
  renumbered to follow the earlier ones, `recursive: true` writes
  `WITH RECURSIVE`) and `returning` appends a `RETURNING` clause to a write;
  `in`/`notIn` and `exists`/`notExists` take a `query` instead of values.
  `minify` puts a statement on one line without comments and
  `format` lays it out one clause per line, both on the token stream. It opens
  no database and imports no driver, so it runs on the VM, under `oskel build`
  and on WebAssembly; `std.sqlite` remains the driver.
  `tests/101_std_sql.oskl`, `tests/native_build_sql.oskl`,
  `oskel.build_binary_sql` and `oskel.build_wasm_sql` pin it.

- **`std.ui` runs in the browser.** A `std.ui` program now builds for
  `wasm32-freestanding-wasm` and renders in a Canvas 2D page with no SDL3 or
  Skia. `export fn` emits scalar WASM exports (`int`/`bool` as `i32`, `double`
  as `f64`, `void` as no result), `std.ui.browser` maps stable integer event
  codes to the same pointer, wheel, focus, text-editing and keyboard calls the
  native window loop uses, and `hosts/wasm/oskel_ui.mjs` draws the
  `ui.commands` display list and forwards DOM events. Multi-code-point text
  uses a buffered `EVENT_TEXT_BEGIN`/`EVENT_TEXT_CHAR`/`EVENT_TEXT_END`
  protocol, IME composition has a preview (`EVENT_COMPOSE_*`) and commits
  through the text path, and Ctrl+C/Ctrl+X/Ctrl+V use the clipboard through a
  `@@clipboard` line and the text protocol. `browser.frame` publishes the
  focused field's `@@ime` caret area, the host moves a hidden input there for
  the IME candidate window, and it repaints only the `ui.damage` rectangle; an
  unchanged frame paints nothing. `browser_ui.html` and
  `examples/ui/browser/main.oskl` are the runnable demo. The browser bridge and
  the export wrappers are pinned on the VM, `oskel build` and WebAssembly by
  `tests/native_build_ui_browser.oskl`, `tests/native_build_ui_clipboard.oskl`,
  `tests/native_build_wasm_exports.oskl` and their CTest entries.

- **`examples/osklog`, a static log/JSON/CSV query CLI.** A complete `oskelp`
  project that builds to one dependency-free executable: `--regex`, repeatable
  `--where FIELD OP VALUE` (numeric, text, `contains` and `~` conditions),
  `--select` with dotted paths, `--stats` (count, mean, median, stddev, min,
  max, p95, p99) and table/JSON/CSV/raw output. It reads files, directories,
  globs and standard input, auto-detects JSON lines, JSON documents, CSV and
  text, and streams a JSON-lines source in 64 KiB chunks. The scanner reads
  only the queried fields instead of building a map per line. The `--count`
  path takes an explicit arena scope around each chunk and line, so a 1M-record
  stream holds near 14 MB instead of growing with the input (the VM was already
  flat); the table and `--stats` paths keep what they emit. The
  `oskelp.example_osklog` CTest runs the unit tests, builds the binary and
  compares the native queries with the VM's.

- **Application widgets and an overlay container.** `std.ui` gains `Select`,
  `TabView`, `Spinner`, `Modal`, `Toast` and `Tooltip`, plus a viewport-filling
  `Overlay` container. `Select` expands its option list in place and supports
  pointer and keyboard selection, an optional multi-select checkbox list and a
  case-insensitive search filter driven by `ui.insertText`/`ui.backspaceFocused`;
  `TabView` swaps the body of the active tab; `Spinner` is a three-dot loading
  indicator advanced by `ui.tickAnimations(root)` from the window loop; `Modal`
  fills the viewport, centers its card, traps focus and closes from its button,
  the scrim or Escape; `Toast` and `Tooltip` are overlay primitives with
  explicit `show`/`hide` and optional `withTimeout`/`showFor` expiry. `Window`
  keeps one overlay slot, and `withOverlay` accepts an array (or `withOverlays`)
  to compose several layers into an `Overlay`; `Overlay.add(child, x, y)`
  positions a layer that should not fill the viewport. The
  widgets are pure Oskel over the portable surface, so the VM, `oskel build`
  and WebAssembly agree; `tests/native_build_ui_application.oskl`,
  `oskel.build_binary_ui_application` and
  `oskel.build_wasm_ui_application` pin them.

- **Editable tables, draggable trees and richer navigation.** `Table.withEditable(onEdit)` starts a cell editor from Return or a click on the selected cell, edits through `ui.insertText`/`ui.backspaceFocused`/`ui.deleteFocused`, commits through `onEdit(row, column, value)` and exposes `beginEdit`, `commitEdit`, `cancelEdit` and `editArea`. `TreeView.withDraggable(onMove)` moves a node after a leaf or into a branch and reports the new parent and index, while `withRenamable(onRename)` edits the selected label in place. `Breadcrumb.withOverflow(maxItems)` collapses a long trail to the root, an ellipsis and the last labels, and the ellipsis opens a menu of the hidden entries; the menu flips above the trail when it would leave the viewport. `Menu` popups cap their width and height to the window, scroll their rows to keep the highlight visible and paint a scrollbar. `Image.withPlaceholder` paints a background and label before the image, so a decode failure still shows a box. The fixtures cover the VM, `oskel build` and WebAssembly.

- **Resizable tables and lazy tree branches.** `Table.withResizable(true)` drags a header divider, `withColumnWidths(widths)` pins explicit widths, and the last column keeps the remaining space. `TreeView.withLazy(onLoad)` loads a branch's `children` on first expansion and runs the callback once per node. The VM, AOT and WebAssembly fixtures cover both.

- **Themes, rounded corners and a real check mark.** `std.ui.theme` introduces
  `Theme`, `light()` and `dark()` design tokens (palette, radius, spacing and
  type scales), re-exported as `ui.Theme`, `ui.lightTheme()` and
  `ui.darkTheme()`. `ui.applyTheme(root, theme)` copies the palette and radii
  onto a widget tree, replacing a field only while it still holds the widget's
  built-in default, so `.withColor()` and `.withStyle()` keep winning. Every
  widget gains `withRadius(px)` and the display list carries a `radius` on each
  rectangle; the Skia backend draws a rounded rectangle from bands and corner
  circles, so no new shim binding is needed. A checked `Checkbox` now paints a
  `✓` glyph over its filled box (`withMark(glyph, size, color)` overrides it),
  and `examples/ui/window.oskl` switches between the light and dark palettes at
  run time. The application widgets (`Select`, `Modal`, `Toast`, `Tooltip`,
  `Spinner`, `TabView`) follow the same pass: their modal card, tooltip,
  spinner dots and collapsed select use the radius scale, and the
  Table/TreeView edit and drop states and the Menu scrollbar follow the accent
  and muted tokens.
  `tests/native_build_ui.oskl` and `tests/native_build_ui_widgets.oskl` pin the
  radius, the theme and the mark on the VM and `oskel build`,
  `tests/native_build_ui_extra.oskl` adds the WebAssembly run, and
  `tests/native_build_ui_application.oskl` covers the application widgets.

- **UI screenshots are generated, not captured by hand.**
  `tools/capture_ui_screenshots.py` regenerates
  `examples/ui/screenshots/{todo,window,gallery}.png`. The gallery example
  (`examples/ui/gallery.oskl`) puts the application widgets on a dark page,
  groups the tabs and table in a rounded panel, adds a progress/switch/checkbox
  footer and opens its modal from a button, so the screenshot stays readable
  while the live demo covers the overlay too. The default display-list
  renderer runs the example with `--dump` and paints the JSON with
  `skia-python` (installed into `.tools/screenshot-venv`), so it needs no SDL3
  or Skia build; `--renderer native` builds the vcpkg bundle, runs the example
  under Xvfb and captures the real window. All three examples keep the
  headless `--dump` mode.

- **The gallery runs in the browser too.** `examples/ui/browser/gallery.oskl`
  is the browser counterpart of the native application-widget gallery: the
  same dark page, rounded panel, footer and `Toast`/`Tooltip` overlays, with
  `Open dialog` opening the themed `Modal` through `std.ui.browser`. It builds
  with `--target wasm32-freestanding-wasm` and needs no SDL3 or Skia;
  `oskel.build_wasm_ui_gallery_host` drives it through the Canvas 2D host with
  a fake context and checks the display list and the dialog. Its checked-in
  screenshot, `examples/ui/browser/screenshots/gallery.png`, is generated by
  `tools/capture_browser_screenshot.py` from a real Chromium window (Xvfb,
  openbox and ImageMagick); the page's `?embed=1` mode hides the chrome so the
  canvas fills the viewport, and `?fps=30` animates the spinner. The script's
  `--headless` mode captures the canvas without browser chrome.

- **`std.ui.DoubleSlider` and sortable tables.** The widget layer gains a
  floating-point slider and header sorting for `Table`. `DoubleSlider(min, max,
  value, onChange)` maps a fixed internal grid to the requested range, so it
  reuses the integer `Slider` drawing, pointer hit testing and focus ring while
  exposing `double` values; `withStep` snaps to a decimal grid, `withVertical`
  swaps the axes, and `withTicks`/`withTickColor`/`withStyle` configure the
  track. `Table.withSortable(onSort)` sorts on a header click, flips the
  direction on a second click and marks the active header with `^`/`v`;
  `withSortColumn(column, ascending)` and `sortBy(column, ascending)` sort
  directly, and sorting resets the row selection. Both are pure Oskel over the
  portable surface, so the VM, `oskel build` and WebAssembly agree;
  `tests/native_build_ui_controls.oskl`,
  `oskel.build_binary_ui_controls` and `oskel.build_wasm_ui_controls` pin them.

- **`std.ui.TreeView`.** The widget layer gains a hierarchical list over nested
  node maps with a `label`, an optional `children` array and an optional
  `expanded` flag. A branch shows a `+`/`-` arrow, a label click selects the
  row and calls `onSelect(node)`, and the arrow keys move the selection; Right
  expands the selected branch and Left collapses it, while Home/End and
  PageUp/PageDown page the visible rows. `select`, `expand`, `collapse`,
  `selectFirst`, `selectLast`, `visibleCount` and `selectedNode` are the
  programmatic surface, and `withRowHeight`/`withIndent`/`withSize`/
  `withPreferredWidth`/`withStyle`/`withDisabled` configure it. It is pure
  Oskel over the portable surface, so the VM, `oskel build` and WebAssembly
  agree; `tests/native_build_ui_tree.oskl`, `oskel.build_binary_ui_tree` and
  `oskel.build_wasm_ui_tree` pin them.

- **`std.ui.Breadcrumb`.** The widget layer gains a horizontal navigation
  trail over string labels. A click selects a label and calls `onSelect(index)`,
  Left/Right move the selection while focused, Home/End jump to the ends, and
  `select`, `selectFirst`, `selectLast` and `isItemDisabled` are the
  programmatic surface. `withSize`/`withGap`/`withSeparator`/
  `withSeparatorColor`/`withStyle`/`withDisabledItem`/`withDisabledItems`/
  `withDisabled` configure it. It is pure Oskel over the portable surface, so
  the VM, `oskel build` and WebAssembly agree;
  `tests/native_build_ui_breadcrumb.oskl`, `oskel.build_binary_ui_breadcrumb`
  and `oskel.build_wasm_ui_breadcrumb` pin them.

- **`std.ui.layout.GridLayout` and `StackLayout`.** The layout layer gains a
  fixed-column grid and an overlay stack over a shared `Layout` base.
  `GridLayout(columns, children)` shares the inner width across the columns,
  sizes each row to its tallest child and wraps children left to right with
  `withColumns`, `withGap` and `withPadding`. `StackLayout(children)` puts every
  child in the same box, paints later children on top and hit-tests in reverse
  paint order; `withAlign` selects `START`, `CENTER`, `END` or `STRETCH`, and
  `withPadding` insets the box. Both walk like a `Column` for focus, pointer
  state and scrolling, and disabling either disables its children. They are
  pure Oskel over the portable surface, so the VM, `oskel build` and
  WebAssembly agree; `tests/native_build_ui_layout.oskl`,
  `oskel.build_binary_ui_layout` and `oskel.build_wasm_ui_layout` pin them.

- **A `classes-shared` benchmark and per-language sources.** The `classes`
  workload over a class with no `init` is the only shape the AOT backend gives
  a shared method table (PHASE 6.8), so the pair of rows separates what the
  per-instance table costs in time (about 10% on the recorded machine) from
  what it costs in memory. The row is Oskel-only, and the runner now knows
  which source suffix each column needs: a benchmark a language does not have
  reports `n/a` with the missing file named, instead of the `fail` a missing
  file used to produce. `docs/benchmarks.md` is regenerated.

- **`oskel-fmt`, the formatter.** A new front-end executable rewrites a source
  into a canonical layout: two-space indentation, one space around the
  unambiguous operators, one space after `,`/`;`, no space before `)`/`]`/`.`,
  collapsed blank lines and a single trailing newline. It consumes the
  compiler's own token stream (`lexWithTrivia`, which now carries each token's
  leading trivia and raw byte range), re-emits every token from its source
  range, and therefore changes whitespace only: strings, escapes,
  interpolations, numbers and comments survive byte for byte, and
  `lex(output)` equals `lex(input)` token for token. Spacing around `<`/`>` and
  `?`/`:` is preserved, because only a parser can tell a generic call from a
  comparison and a ternary from an optional type. `oskel-fmt --check` exits 1
  on a file that would change, and the same command line is reachable as
  `oskel fmt`. The layout is idempotent; `tests/format_test.cpp`
  and `tests/run_fmt_case.cmake` pin the rules and the CLI, and the corpus
  (`tests/*.oskl`, `examples/*.oskl`, `std/**` and `tools/oskelp/src/**`) was
  formatted and recompiled with zero divergences. See `docs/oskel-fmt.md`.

- **`oskel-lsp`, the language server.** A front-end executable that speaks
  JSON-RPC/LSP over stdin/stdout. It publishes the compiler's parse errors,
  compile errors and warnings (`checkProgram`, the same compile half
  `oskel --check` now uses) and answers `textDocument/formatting` with the
  `oskel-fmt` core, so the editor and the CLI cannot disagree. Diagnostics
  convert the compiler's UTF-8 byte column to LSP's UTF-16 code units, and a
  module error whose line falls past the open buffer is clamped to its last
  line. `tests/lsp_json_test.cpp` covers the JSON reader/writer and
  `tests/lsp_session.py` drives the real executable through `initialize`, a
  parse error, a clean buffer, a `@MustUse` warning, a formatting edit,
  `shutdown` and `exit`. See `docs/oskel-lsp.md`.

- **Front end C ABI for Oskel tooling.** `include/oskel_frontend_c.h` exposes
  `check` and `format` as versioned opaque-handle JSON results, so an Oskel
  program can use the compiler front end without a C++ type crossing the
  boundary. `oskel-frontend` links the static front end, and
  `tools/lsp/spike/check.oskl` proves the hosted path end to end. This is the
  first step of the tooling migration in `docs/tooling-migration.md`; the
  compiler, VM and AOT backend stay in C++.

- **`oskel-lsp` hover, definition and rename.** `textDocument/hover` shows the
  signature or type under the cursor, `textDocument/definition` jumps to the
  declaration, and `textDocument/prepareRename`/`rename` renames a function,
  type, local, parameter, field, method or enum member across the document,
  including the field names of struct literals. A builtin, keyword, `self`, a
  shadowed local or a receiver whose type is unknown is refused rather than
  partially renamed. The VS Code client registers the three providers. See
  `docs/oskel-lsp.md`.

- **`oskel-lsp` completion.** `textDocument/completion` offers the document's
  top-level declarations, the locals and parameters in scope, the members of a
  typed receiver after `.` (struct, class, enum, `array`, `string`, `map` and
  `range`), the lexer's keyword table, a curated builtin list, and
  `@MustUse`/`@Test` plus user annotations after `@`. It parses with the
  compiler's own `Parser` and still answers keywords and builtins while the
  buffer is half written. The keyword list comes from `keywords()` in the
  lexer, so a new keyword reaches the editor without a second table. The VS
  Code client registers the provider with the same two triggers.

- **`asm fn` aggregate and variadic parameters (PHASE 13.8).** A struct
  parameter now arrives as a pointer to a private frame copy and a struct
  return is written through `r10` (or the hidden `sret` pointer), so a body can
  use the aggregate classes the AOT thunk already marshals. A callback
  parameter is a C function pointer in a GPR and the new `call <reg>` mnemonic
  invokes it. A C variadic exposes its promoted tail as 8-byte slots through
  `r11`, with the element count in `r12`; the fixed prefix keeps the ordinary
  body contract. The `.oskc` image carries the variadic flag, the body frame is
  aligned before a callback call, and a freestanding image builds callback
  stubs with the Linux `mmap`/`mprotect` syscalls instead of unresolved libc
  calls. `tests/native_build_asm_aggregates.oskl` pins the register and
  class-MEMORY structs, both struct-return paths, a callback and the integer
  and double tails, from source and through `.oskc`.

- **`std.ui.layout.FlexLayout`.** The UI layer gains a general-purpose flex
  container next to `Column` and `Row`. `Direction`, `Justify`, `Align` and
  `AlignContent` are enums, so a direction or a distribution mode cannot be
  misspelled; children opt into `withFlex(grow, shrink, basis)`, and
  `withGap`, `withJustify`, `withAlign`, `withWrap`, `withAlignContent` and
  `withPadding` configure the container. Rows and columns share the same
  measure/place contract, wrapping packs children into lines by their base
  sizes, grow and shrink resolve the free space with exact integer remainders,
  and the container walks like a `Column` for focus, hit testing, pointer
  state and scrolling. It is pure Oskel over the portable surface, so the VM,
  `oskel build` and WebAssembly agree; `tests/native_build_ui_layout.oskl` and
  `oskel.build_binary_ui_layout` pin the behaviour.

- **A generated priority dashboard opens `docs/BACKLOG.md`.**
  `tools/backlog_dashboard.py` counts the active items per priority and per area
  from the file itself, and `tests/check_backlog_dashboard.cmake` fails the
  suite when the table is stale or an active item carries no `[P0]`..`[P3]` tag,
  so the counts cannot drift from the list they describe.

- **A `classes` benchmark and a C++ column.** `benchmarks/classes.oskl` builds a
  `Point`, adds it to another and accumulates the sum's dot product over
  200 000 iterations -- the first row that measures what a class costs
  (construction, method dispatch, field access) rather than arrays or strings.
  `benchmarks/classes.cpp` is its zero-overhead reference, and the runner grows
  a `cpp` column (`$CXX`, `-O2 -std=c++17`) with a `.cpp` per benchmark, so
  every row is read against a class-based compiled language. On the recorded
  machine the AOT image takes 87.9 ms against 0.6 ms in C++, 78.8 ms in Java
  and 105.9 ms in CPython; the README explains the gap (a map plus a
  per-instance method table, a call through `oskel_bound_call`, an arena that
  never reclaims) and the `arith` bullet is corrected: the 12.7 ms is the AOT,
  not the VM, because the tiered JIT compiles a called proto and the top-level
  chunk runs once.

- **Classic widgets in `std.ui`.** `Divider`, `Badge`, `ProgressBar`, `Switch`,
  `Radio`, `RadioGroup`, `Tabs`, `Expander`, `Rating`, `Card` and `FormField`
  join the widget layer as class modules under `std/ui/widgets/` and are
  re-exported by `std.ui`. They are pure Oskel over the portable surface, so the
  VM, `oskel build` and WebAssembly agree. Pointer, focus, Home/End, disabled
  state and the container traversal (`Card`/`FormField` inside focus, scrolling
  and popup dismissal) are wired into the shared layer, and
  `tests/native_build_ui_widgets.oskl` with `oskel.build_binary_ui_widgets`
  pins the behaviour. `RadioGroup` and `Tabs` expose the per-item disabled API
  (`withDisabledItem`, `withDisabledItems` and `isItemDisabled`), and a disabled
  tab is skipped by clicks, hover, selection and arrow movement.

- **Chunked HTTP bodies are decoded, and socket text is UTF-8.** `std.http`
  decodes a `Transfer-Encoding` whose final coding is `chunked` while it parses
  a message: the hexadecimal byte-counted chunks, the `;extension`, the trailers
  (folded into the ordinary fields) and the removal of `Trailer` and any
  `Content-Length`; a `gzip, chunked` body is de-chunked and still
  gzip-encoded, and a malformed size, a truncated chunk, a missing CRLF or an
  invalid trailer is an error the `try` forms return. `Request.text()` and
  `Response.text()` now frame a body from its **byte** length
  (`std.bytes.byteLength`) instead of its code-point count. `std.internal.net`
  works in bytes too: `sendAll` walks a `std.mem.Buffer` and the receive
  helpers decode the bytes as UTF-8, so a multibyte payload round-trips through
  `std.http.client` (the old `chr`-per-byte build turned `C3 A9` into `"Ã©"`).
- **`asm fn` floating-point parameters and returns.** A `float`/`double`
  parameter now arrives in `xmm0`, `xmm1`, ... in declaration order and a
  `float`/`double` result returns in `xmm0`; integer and pointer parameters
  keep the System V GPRs. A Microsoft x64 build remaps its positional GPR and
  XMM argument registers into the same contract, so one body is correct on
  Linux, macOS and Windows. A floating-point argument the target passes on the
  stack (the fifth Win64 argument or the ninth System V SSE argument) is a
  lowering error rather than a silent misread. Struct/callback parameters and a
  C variadic remain rejected.

- **`truthy-condition` lint and a "Coming from Python" guide.** Oskel's
  truthiness (`0`, `""`, `[]` and `{}` are truthy; only `false` and `nil` are
  falsy) is deliberate but surprising, and `if (items)` is not an emptiness
  test. The README now opens with a "Coming from Python, Lua or JavaScript"
  section that spells the decision out, `docs/language.md` §3.1 covers the
  `??`/`==` interaction, and the new **opt-in** `truthy-condition` lint reports
  an `if`/`while`/`for`/ternary/`!` condition whose value is a known non-bool
  (`if (items)` → use `len(items) > 0`, `if (n)` → use `n != 0`,
  `if (e)` → use `isError(e)`). It is silent unless named in
  `[lint] enabled = ["truthy-condition"]` or on `--enable truthy-condition`, so
  the idiomatic `if (x)` nil check stays quiet.
- **DNS in `std.internal.net`.** `resolveIPv4(host)` calls `getaddrinfo` and
  returns the `std.net` address; `connectAddress`/`connectHost` connect a
  resolved value, and `std.http.client` accepts a host name. The `addrinfo` and
  `sockaddr_in` bytes are copied into a `buffer` and read with the pointer
  builtins, so no C struct crosses the FFI; the `ai_addr` offset follows the
  platform (24 on Linux, 32 on macOS and Windows). The own PE linker imports
  `getaddrinfo`/`freeaddrinfo` from `ws2_32.dll` and `memcpy` from the UCRT.
  Freestanding and WebAssembly stay refused by the socket gate.

- **`std.internal.net_async` on Windows.** The async wait hook parks in
  `WSAPoll` when the descriptor set is sockets and falls back to
  `WaitForMultipleObjects` for CRT files; the descriptor interface now carries
  the 64-bit `SOCKET` handle instead of truncating it to `int`. The hosted AOT
  image imports `WSAPoll` from `ws2_32.dll` (the own PE linker included), and
  the async fixture runs on all three hosted platforms.

- **`oskelp build` is cached.** A build whose inputs did not change is not run
  again: it prints `up to date target/<name>` instead of `built target/<name>`.
  The compiler now writes the files it read (`oskelc --deps-file <file>`, one
  absolute path per line, the root source first, `std` modules included) and
  `oskelp` keeps a copy of each of them under `target/.oskelp/<name>/`
  alongside the entry that describes the build: the compiler, its size and
  modification time, the target, the mode, the entry and output paths and the
  size of the binary. An edit to any of those files, a different target or
  mode, a newer compiler, a missing binary or an `oskelp clean` rebuilds. The
  comparison is on contents rather than timestamps, so an edit that keeps a
  file's size and lands in the same second is still noticed, while a touch or a
  checkout that rewrites the same bytes stays a cache hit. `run --native` goes
  through the same path.

- `std.internal.net` works on Windows: the module resolver selects a
  `<module>.<platform>.oskl` variant (the host for the VM, the target for
  `oskel build`), `net.windows.oskl` starts Winsock and uses the 64-bit
  `SOCKET`, and the hosted/own links reach `ws2_32`. `std.internal.net_async`
  stays POSIX and a Windows destination refuses it by name.

- **`float` and `double` in the development JIT.** A leaf proto may now take
  `float`/`double` parameters and lower `ADD`/`SUB`/`MUL`/`DIV` to
  `addsd`/`subsd`/`mulsd`/`divsd`, widening an integer operand and rounding a
  binary32 result back to binary32. Comparisons reproduce the interpreter's NaN
  rules, constant propagation folds float expressions, and unary `-` flips the
  sign bit. The VM only enters the compiled body when every argument has the
  tag its parameter annotation declares, so a widening call stays interpreted.
  `DIV` is accepted only with a known non-zero constant divisor, because the
  leaf body has no error path; a variable divisor keeps running on the VM. The
  same bytecode runs either way, so no program result changes.

- **Hosted link probes the host compiler.** Without `$CC`, a hosted build no
  longer assumes `cl` on Windows (or `cc` elsewhere). It resolves the first
  available driver from `$PATH`: `clang-cl`, `cl`, `clang`, `gcc`, `cc` on
  Windows and `cc`, `clang`, `gcc` on POSIX. `$CC` still wins, and
  `$OSKEL_CC_KIND` still selects the command-line dialect when the driver name
  does not say it.

- **JIT hot-call tiering.** The development VM no longer compiles a proto on
  its first eligible call. `Jit::getHot` keeps the first three matching calls on
  the interpreter, compiles at the fourth and runs every later call natively; a
  proto outside the subset is analyzed once and cached as a miss. The direct
  `Jit::get` still compiles immediately for tools and tests. The first calls are
  ordinary interpreter executions, so results are unchanged.

- **`oskelint` project configuration.** The nearest `oskel.toml` may carry a
  `[lint]` table with `disabled = ["rule", ...]`; the linter walks up from each
  file, so a nested package can differ from its parent, and a file outside a
  project keeps every rule on. `--disable <rule>` adds to that set for one run
  and `--enable <rule>` overrides it. An unknown rule, a malformed `[lint]`
  table or a manifest the TOML subset rejects is exit 64, never a silent run
  with the default rules. The TOML subset lives in `tools/toml.cpp`.

- **Two new `oskelint` rules and `--fix`.** `unused-declaration` reports a
  local `let`/`var`/`const` that is never read (a name starting with `_` and a
  module global are skipped), and `var-never-reassigned` reports a local `var`
  that is read but never written after its declaration, where `let` says the
  same thing. `oskelint --fix` rewrites that declaration as `let` and then
  re-lints the file; `--list-rules` names all three rules. The walker now also
  descends into `await` and `spawn`, which the shadow rule had skipped.

- **`examples/baremetal-hello`, a real multiboot kernel project.** A complete
  `oskelp` project for `x86_64-freestanding-sysv` that boots with no operating
  system underneath. Its Oskel code reads the multiboot memory map, the CPU
  vendor through `cpuid`, the time-stamp counter through `rdtsc` and the CMOS
  real-time clock through port I/O written as `asm fn`; it waits for the PIT
  interrupt to advance `clock()` and prints a boot report over COM1. The
  project has a QEMU launcher, a pure formatting test that runs on the VM, and
  the `oskelp.example_baremetal` CTest builds the image and boots it when
  `qemu-system-x86_64` is available.

- **Explicit memory widths in `asm fn`.** A memory operand may now carry
  `byte`, `word`, `dword` or `qword` before the bracket, so
  `mov byte [mem], 0x12` states the store size that the immediate alone
  cannot. The x86-64 backend emits `C6 /0 ib`, `66 C7 /0 iw`, `C7 /0 id`
  and the sign-extended `C7 /0 id` form; a width on a register form must
  match the register, and a width on `lea` is rejected. The `.oskc` image
  carries the width (format version 9; an older image is rejected rather
  than decoded without the field). `tests/native_build_asm.oskl` pins
  byte/word/dword/qword immediate stores and an indexed sized store through
  the source and image paths; three rejection fixtures pin the diagnostics.

- **XMM registers and scalar double arithmetic in `asm fn`.** A body may now
  name `xmm0`..`xmm15` and use `movsd` (xmm/xmm, xmm/[base+disp] including the
  indexed form, and [base+disp]/xmm), `movq` (xmm<->r64), `addsd`, `subsd`,
  `mulsd`, `divsd`, `sqrtsd`, `ucomisd`, `xorps`, `cvtsi2sd`, `cvttsd2si`,
  `cvtsd2ss` and `cvtss2sd`. `jp`/`jnp` (and `jpe`/`jpo`) expose the parity
  flag so an unordered `ucomisd` is distinguishable from equality. A `float`
  or `double` parameter/return is still rejected, so a body exchanges a double
  as a 64-bit payload through `movq`. XMM names serialize through `.oskc`
  without a format change. `tests/native_build_asm.oskl` covers arithmetic,
  memory and indexed moves, conversions, comparisons and extended registers;
  `tests/asm_sse_*.oskl` pin the XMM/GPR boundary errors.

- **Indexed memory operands in `asm fn`.** A body may now spell
  `[base+index*scale+disp]` (and `[base+index]`, `[base+index*scale-disp]`)
  in `mov` and `lea`, with scale 1, 2, 4 or 8. The parser keeps the operand
  target-neutral, the x86-64 backend emits the SIB byte, and the `.oskc` image
  carries the index and scale (format version 8; an older image is rejected
  rather than decoded without the fields). `rsp`/`r12` are rejected as
  indexes because the SIB field uses that encoding for "no index"; a 32-bit
  index and any other scale are rejected with the instruction's position.
  `tests/native_build_asm.oskl` pins 8-, 32- and 64-bit loads and stores plus
  `lea` through the source and image paths; the three new rejection fixtures
  pin the diagnostics.

- **High-byte registers in `asm fn`.** `ah`, `ch`, `dh` and `bh` are now
  accepted in `mov`, the ALU ops, `shl`/`shr`, `test` and the register/memory
  forms. Their ModRM codes 4-7 are encoded without a REX prefix, so they can
  share an instruction only with `al`/`cl`/`dl`/`bl`, another high-byte
  register, or a memory operand whose base and index need no REX. Mixing one
  with `r8`-`r15`, `spl`/`bpl`/`sil`/`dil`, or a REX-requiring base/index is
  rejected with the instruction's position rather than silently selecting a
  different register. `tests/native_build_asm.oskl` pins the executed forms
  (register moves, ALU, shifts, `test`, stack and indexed memory), and five
  rejection fixtures pin the REX diagnostics.

- **`std.stats`.** Descriptive statistics over arrays of numbers, in pure Oskel
  over the portable primitive surface (so the VM, `oskel build` and WebAssembly
  produce identical numbers). Centre: `mean`, `median`, `mode`/`modes` (the
  latter two compare structurally and keep first-seen order). Spread:
  population `variance`/`stddev` and sample `varianceSample`/`stddevSample`,
  `span` (the range, renamed because `range` is a language builtin) and `iqr`.
  Position: `quantile`/`percentile` with linear interpolation between the
  closest ranks (NumPy's default, Excel's `PERCENTILE.INC`), plus `quartiles`.
  Distribution: `frequency` and `histogram`. Two samples: `covariance` and
  Pearson `correlation`. Every numeric entry point validates its input and
  raises a runtime error naming the function rather than failing inside an
  operator, and the sorting entry points never reorder the caller's array.
  `tests/95_std_stats.oskl` is the VM fixture (including the error messages
  through `pcall`); `tests/native_build_stats.oskl` pins the native build and
  the WebAssembly module.

- **`oskelp bench` in the Oskel implementation.** The Oskel `oskelp`
  (`tools/oskelp`) now runs the programs under `benches/`, reporting the best
  wall-clock time of `--iterations` runs (default `1`), with the same filter,
  `--native` and `--iterations` surface as the C++ reference. A benchmark is a
  whole file, so the reported time includes interpreter or binary startup; a
  benchmark that exits non-zero is `FAILED (exit <code>)` and the command exits
  `101`; a missing `benches/` prints `no benchmarks found under benches` and
  succeeds. The time comes from `clock()`, which is monotonic in both engines,
  so the tool times the child identically under the VM and as a native binary.
  `oskelp.oskl_parity` gains five `bench` steps and normalises the timing line,
  which is the only non-deterministic part of the record.

- **`[workspace]` in the Oskel `oskelp`.** The Oskel implementation
  (`tools/oskelp`) now loads a root `oskel.toml` that declares
  `[workspace] members = [...]`, so the whole CLI is ported and the two binaries
  are interchangeable for every command (BACKLOG §20 #17). The root owns one
  `oskel.lock`, one `.oskel/deps` and one `target/`; a member keeps its own
  manifest and `src/<member>/`. `build`, `check`, `test` and `bench` cover every
  member at a virtual root, the member the command was invoked from, or the one
  `--package`/`-p` names; `run`, `add`, `remove` and `publish` need exactly one
  member and refuse an ambiguous root instead of picking one; `update` and
  `outdated` always work on the whole graph; `metadata` lists every member and
  narrows to the dependency closure under `--package`; `tree` prints a
  `workspace <dir>` header; `clean` removes the root `target/` and `.oskel/`.
  A member cannot itself be a workspace, a registry requirement that names a
  member is rejected, and the members stay out of `oskel.lock` while still being
  materialised for the compiler. `add`/`remove` now resolve the edited manifest
  before writing it (so a rejected edit leaves the file untouched) and validate
  `--path` and the requirement the way the reference does, and `-p` is accepted
  as the short form of `--package`; the usage text is byte-identical.
  `tools/oskelp/tests/workspace.oskl` pins the loader and the selection, and
  `oskelp.oskl_parity` replays a two-member workspace, its error paths, `-p` and
  `--help`.

- **`std.rand`: randomness and sampling.** A pure-Oskel layer over the
  `random()`/`seed()` generator: `uniform(low, high)` (half-open `[low, high)`)
  and `chance(p)` for single draws; `pick`/`pickOr`, `shuffle` (a Fisher-Yates
  **copy**, never mutating the input), `sample` without replacement and
  `sampleWithReplacement` for arrays; `weighted` for proportional choice; and
  the `normal` (Box-Muller) and `exponential` distributions. The module is named
  `rand`, not `random`, so a qualified import does not shadow the `random()`
  builtin. Everything draws from the same stream, so a `seed(n)` call makes a
  program reproducible across the VM, `oskel build` and WebAssembly; only
  `normal` and `exponential` depend on `libm` (`sqrt`/`log`/`cos`). Each entry
  point that can refuse names itself in the message (`rand.pick: the array is
  empty`). `tests/96_std_rand.oskl` is the VM fixture and
  `tests/native_build_rand.oskl` pins the three engines.

- **`std.ini`.** INI parsing and rendering over the language's own maps: a
  section is a map of key to `string`, the file is a map of section name to that
  table, and the keys written before the first header live under
  `GLOBAL_SECTION` (`""`). `parse` and `tryParse` accept `[section]` headers, an
  `=` or `:` separator, `;` and `#` comments (a whole line or a trailing one),
  unquoted values that run to the end of the line and quoted values with either
  quote character, where a doubled quote is the quote itself and a backslash is
  literal so a Windows path survives. `render` sorts sections and keys, quotes
  only what would not read back unchanged and puts a blank line between blocks.
  `get`/`getOr` and the typed `getInt`/`getDouble`/`getBool` families read a
  value, and `setValue`/`removeKey` edit the **text**, so comments, blank lines,
  indentation and line endings survive an edit. A malformed document is a
  runtime error `std.ini: line:column: reason`. It is plain Oskel over the
  portable primitive surface, so the VM, `oskel build` and WebAssembly agree;
  `tests/97_std_ini.oskl` is the VM fixture and `tests/native_build_ini.oskl`
  pins the three engines.

- **`std.glob`.** Shell-style path patterns, matched segment by segment: `*`
  inside one segment, `?` for one character, `[a-z]`/`[!abc]` classes, nested
  `{a,b}` alternatives and `**` as a whole segment for zero or more segments.
  `compile` builds a reusable map and `tryCompile`/`isValid` report a malformed
  pattern as a value; `match`, `filter` and `hasMatch` accept either a compiled
  glob or a pattern string, and `isPattern`/`escape` handle text that must be
  treated literally. A brace pattern expands to one alternative per combination
  with a cap of 256, so a pathological pattern is an error instead of an
  allocation that never ends. The matcher reads no file system, so it adds no
  runtime type, opcode or builtin and the VM, `oskel build` and WebAssembly
  agree; `tests/98_std_glob.oskl` is the VM fixture and
  `tests/native_build_glob.oskl` pins the three engines.

- **`std.regex`.** A pure-Oskel backtracking regular-expression engine: literals,
  classes and ranges, `\d`/`\w`/`\s`, anchors, word boundaries, capturing and
  named groups, backreferences, alternation, greedy and lazy quantifiers, and
  the `i`/`m`/`s` flags. `compile`/`compileWith` build a reusable map;
  `tryCompile` and `isValid` report a malformed pattern as a value. The module
  exposes `test`, `find`/`search`, `match`, `fullMatch`, `findAll`, `replace`,
  `replaceAll`, `split` and `escape`, with `$0`/`$1`/`${name}` replacement
  templates. It adds no runtime type, opcode or builtin, so the VM, the
  native build and WebAssembly agree; `tests/93_std_regex.oskl` and
  `tests/native_build_regex.oskl` pin the three engines.
- **AOT runtime errors carry the column and the call chain (PHASE 7g.3).** A
  compiled binary now reports `oskel: FILE:LINE:COL: <message>` and, when the
  error escapes a function, the same `stack trace:` the VM prints, with one
  `at fn (line:col)` line per active call. The column rides in a second hidden
  global next to the line. The chain is a shadow stack of 20 records: ten
  outermost frames plus a ring of the innermost ten, so a deep trace prints the
  VM's innermost ten, `... N more ...`, and outermost ten instead of growing
  without bound. Every lowered function pushes on entry and pops in its
  epilogue; `pcall` rewinds the depth and ring cursor when it catches an error,
  so frames the error abandoned do not leak into a later report.
  The source snippet completes the VM's report: the sink quotes the failing
  line with a `|` gutter and a caret at the VM's display column. The source
  text is embedded once when positions are enabled; an `.oskc` image names its
  original `.oskl`, which `oskel build` reads, and a missing file loses only the
  snippet. The caret counts UTF-8 code points, not bytes.
  `--no-source-positions` still emits none of this and reproduces the frozen
  image byte for byte. `tests/aot_runtime_error.cmake` now compares the full
  `LINE:COL`, the whole trace and the whole snippet against the VM's stderr;
  `tests/native_build_stack_trace.oskl` pins a three-frame trace after a caught
  error, `tests/native_build_stack_trace_deep.oskl` pins the elided form, and
  `tests/native_build_source_snippet.oskl` puts a two-byte character before the
  failing token to pin the caret's display column.

- **`export fn`: Oskel produces libraries (PHASE 10.4/10.5).** A module-level
  `export fn` marks a function a C caller reaches, and
  `oskel build --mode hosted --emit-object` turns the module into a library
  object: one C entry point per export under the function's own name,
  `oskel_module_init` (idempotent; every entry point runs it on the first call),
  and no `main`. The program state -- the global table and the arena cursor and
  end -- lives in a 48-byte block in `.data`, so a module-level `var` advances
  across calls exactly as in the VM, and the argument window and return
  conversion are the callback body, not a second implementation. The signature
  surface is `int`, `double`, `bool`, `cstring` and `ptr` as a parameter, and
  the first four as a return: a `ptr` return would hand the caller an arena
  handle instead of its own address, and a `string`, an array, a map, a struct
  or a class has no C representation this ABI defines, so the compiler rejects
  it by name. A freestanding build still refuses an `export fn` with a dedicated
  message and exit 65 -- that image has no host and no linker -- instead of
  exporting the internal calling convention. `tests/hosted/export_fn_caller.c`
  calls every class against the library `tests/export_fn_library.oskl` builds
  (`oskel.build_library`, plus the macOS and Windows registrations), and the VM
  runs the same fixture.

- **Row selection in `std.ui.Table`.** `withSelectable(onSelect)` turns a table
  into a focusable widget: a click, the arrow keys, Home/End and PageUp/PageDown
  move the selection, `select(index)` sets it directly, and `withSelectable(nil)`
  returns it to display-only mode. A disabled row is skipped. The default
  `Table(columns, rows)` stays non-interactive. `tests/native_build_ui.oskl`
  pins the VM/AOT parity and `tests/cxxbind/skia_ui_test.oskl` checks the
  selected-row pixels.

- **Vertical `Slider` in `std.ui`.** `withVertical(true)` turns a slider
  vertical: it fills upward from the bottom, maps a click or drag to the
  pointer's y, swaps its preferred dimensions to 24 × 160, and makes Up
  increase while Down decreases. The default stays horizontal.
  `tests/native_build_ui.oskl` pins the VM/AOT parity and
  `tests/cxxbind/skia_ui_test.oskl` checks the pixels.

- **Tick marks on `std.ui.Slider`.** `withTicks(step)` draws a mark every
  `step` values on the track, in both orientations, and always marks the
  maximum even when the step does not land on it; `withTicks(0)` hides them.
  `withTickColor(color)` sets their colour and a disabled slider paints them
  muted. `tests/native_build_ui.oskl` pins the VM/AOT parity and
  `tests/cxxbind/skia_ui_test.oskl` checks the endpoint pixels.

### Changed
- **Short `--target` aliases and honest cross-compilation docs.** `oskel build`
  and `oskelc` accept `linux-x64`, `windows-x64`, `macos-x64`, `baremetal-x64`
  and `wasm32` beside the canonical names, so a cross-build stays readable.
  The `--linker own` help and the README no longer claim Linux-only: the own
  linker closes hosted images for Linux, Windows and macOS, and one host can
  emit all three. `tests/cross_targets.cmake` builds the same program for
  Linux, Windows, macOS and WebAssembly from one host, pins each alias to its
  canonical image byte for byte, checks determinism and the static Linux
  image, runs the host's own image against the VM, and pins the clean
  freestanding-macOS refusal.
- **Small maps scan instead of indexing.** A `Map` kept a `std::unordered_map`
  from key to position, so a record, a config table or a class instance paid a
  hash node per key. A map with at most eight entries now scans its `entries`
  and builds the index on the way past eight, which keeps a large map's lookup
  O(1) and makes a small one allocate only its entries. A two-field map costs
  233 ns -> 174 ns, class construction 3843 ns -> 3390 ns, `classes` 994 ms ->
  904 ms.
- **Bound collection methods without a per-call allocation.** `xs.push(i)`
  bound a fresh `Function` on every call, so the binding was most of the call.
  The compiler marks a member access that is only a call callee, and the VM
  answers a marked one from a small cache keyed by receiver and method name; a
  member read as a value still binds a fresh closure, so `xs.push == xs.push`
  stays `false`. A push costs ~296 ns -> ~69 ns, a `for-in` step over a built
  array ~120 ns -> ~75 ns; `arrays` 122 ms -> 85 ms, `strings` 24 ms -> 20 ms.
- **Recycled local cells.** Every parameter and local of an interpreted call
  allocated a `Cell`. A finished frame now returns the cells no closure captured
  to a pool that `DECLLOCAL` reuses. A call with no parameters ~96 ns -> ~80 ns,
  a four-parameter call ~332 ns -> ~260 ns; `classes` 1057 ms -> 991 ms,
  `arrays` 120 ms -> 104 ms, `strings` 25 ms -> 23 ms, `fib` 559 ms -> 493 ms.
- **Globals without a lock when no worker exists.** `GETGLOBAL`/`SETGLOBAL`
  took the shared-table mutex on every access; it is now taken only while
  `runtimeThreadCount() > 0`, which is the only case in which another thread can
  reach the table. A global read and write pair costs ~104 ns -> ~67 ns per
  iteration.
- **The ledger dashboard reflows on resize.** `Window.withResponsive()` makes a
  top-level window follow the viewport passed to `ui.layoutWith`, and
  `Scroll.withAutoViewport()` takes the height its parent assigns, so a
  `FlexLayout` column can resize the visible page. The ledger shell uses a flex
  row for the sidebar and content, wraps its KPI, balance-sheet and report
  cards, gives the page body an auto-viewport `Scroll`, and resets the scroll
  when the page changes. `tests/native_build_ui.oskl` pins the responsive
  window and auto scroll on the VM and under `oskel build`;
  `examples/ledger/tests/ui_test.oskl` lays out every page at 480 and 1440
  pixels wide.
- **The interpreter caches the current frame.** `runFrames` re-read the
  frame's chunk, its instruction count and its register window once per
  instruction, and every register access paid a bounds check that built its
  failure message in line. The frame's chunk and windows are now cached and
  refreshed when the frame count or a shared-stack data pointer changes, the
  opcodes that cannot call back into the VM index the window directly (a debug
  `assert` re-checks it), and the checked accessor's failure path moved out of
  line. The `int`/`int` case of `+ - * / %` and of the four comparisons is
  inlined over `ops::binary`/`ops::lessThan`, which still own the promotions,
  the messages and the `INT64_MIN / -1` guards. `classes` 1219 ms -> 1047 ms,
  `arrays` 142 ms -> 122 ms, `strings` 27 ms -> 24 ms, and a 20M-iteration `%`
  loop, which the JIT rejects, 4573 ms -> 2429 ms.

- **`CALL` no longer allocates an argument vector per call.** The arguments
  travel as the caller's own register window `R[a+1 .. a+argc]`:
  `pushOskelFrameFromWindow` copies them into the callee's window and the JIT
  takes a borrowed `const Value*`, so only a native -- which owns its arguments
  across a re-entry -- still builds a vector. `fib` (2.7M JIT calls) goes from
  847 ms to 771 ms and `classes` (600k interpreted calls) from 1261 ms to
  1249 ms. The arguments are still copied, so a string or array argument stays
  valid in the caller after the call.
- **The tiered JIT compiles a proto that contains a loop on its first call.**
  Compilation was tiered on a proto's *calls*, so a leaf function called once
  that loops for millions of iterations -- `fn arith()` in the benchmark suite
  -- never reached the threshold and ran interpreted. `Jit::getHot` now checks
  for a backward branch (`protoHasLoop`) and compiles immediately; a leaf
  without a loop still waits for `kHotThreshold` calls. `arith` on the VM goes
  from 4445 ms to 14.4 ms, and `jit_test` pins that a loop proto compiles on its
  first call and computes the interpreter's result.

- **Map literals and class instances allocate their entry block once.** The
  compiler passes a map or struct literal's entry count as `NEWTABLE`'s `b`,
  and the AOT runtime pre-sizes the block instead of growing it on the first
  insert (the VM and WebAssembly keep ignoring the hint, so the bytecode and
  the observable behaviour are unchanged). A class instance map is now a
  literal with one entry per field, and the append path checks the capacity and
  the hash index inline, so `blockEnsure` and `mapIndexInsert` are reached only
  when they have work. The `classes` benchmark's AOT image goes from 87.9 ms to
  70.8 ms and a two-entry map literal from 37 ms to 18 ms per 200 000, with the
  same checksum on all three engines.

- **`std.ui` is split into widget class modules.** `std/ui.oskl` is now the
  facade: each widget lives in `std/ui/widgets/<Name>.oskl` (a class module),
  the contracts in `std/ui/widgets/contracts.oskl` and the shared primitives
  and tree traversal in `std/ui/widgets/internal.oskl`. `import std.ui as ui;`
  and the widget constructors are unchanged. Extending the base needs
  `import std.ui.widgets.Component as Component;`, because a class re-exported
  through the facade is a value, not a parser-visible class; `ui.Component()`
  still constructs one.

- **Class instances compare structurally.** `Point(1, 2) == Point(1, 2)` is now
  `true`: `==` compares the declared fields and ignores the method table, which
  lives outside the map entries. The class name remains part of the identity, so
  an instance never equals a plain map (the `struct Point` distinction) or an
  instance of another class, including a subclass instance against its parent.
  The VM, the AOT backend and WebAssembly implement the same rule;
  `tests/58_classes.oskl`, `tests/84_class_inheritance.oskl`,
  `tests/43_cyclic_equality.oskl` and the new `tests/native_build_wasm_classes.oskl`
  pin it.

- **The UI stack is fully typed.** `std.ui`, `std.internal.skia_ui`,
  `std.internal.skia_window` and the three UI examples drop the
  `// oskel: loose-types` marker, so every top-level `fn` and lambda spells out
  its parameter and return types. The widget tree, display list and pointer
  helpers use `any` where a node or an optional widget is dynamic, and the Skia
  helpers name the generated `skia.Canvas`/`skia.Paint` classes.
  `oskel --strict-types` compiles the whole UI stack, and the VM/AOT parity
  fixture and `oskel.build_examples` are unchanged.

- **`std.clib` constants follow the target's C library.** `EAGAIN`, the socket
  errors and the name errors used to keep the Linux numbers on every platform,
  so a macOS or Windows program that compared `errno()` against them could be
  off. The module resolves the ones that differ when it loads, and
  `tests/native_build_clib.oskl` pins all 50 constants on Linux, macOS and
  Windows.

- **`oskelint --fix` removes a provably unused declaration.** A local whose
  initializer is a literal, an array/map/struct literal of those values, a
  lambda or absent has no observable effect, so the declaration is deleted
  when it occupies its line alone. A call, an index or a member read stays a
  diagnostic, and a trailing comment or a multi-line initializer is never
  touched. The rule reports `fixable` per diagnostic, so the tool never
  guesses.

- **`oskelp` now has a single implementation, written in Oskel.**
  `tools/oskelp.cpp`, `tools/oskelp_main.cpp`, `include/oskelp.h` and
  `tests/oskelp_test.cpp` are gone. The `oskelp` executable is a small launcher
  (`tools/oskelp_launcher.cpp`) that finds `oskel` and the Oskel package in
  `tools/oskelp/src`, runs it on the VM, and forwards the arguments and exit
  code. Installed packages ship that source under `share/oskelp/src`. The
  `oskelp.oskl_parity` test is replaced by `oskelp.oskl_suite` (the suite through
  the launcher), `oskelp.oskl_native` (the suite through a hosted AOT image when
  the host can run one) and the existing `oskelp.end_to_end` workflow.

- **AST teardown has one source of truth.** `collectNodeChildren` now names the
  children of every expression and statement node, and both destructors and the
  iterative worklist reach it through `collectChildren`. A new `ExprNode` or
  `StmtNode` alternative without a branch now fails the build instead of
  silently leaking its subtree; `YieldExpr` became an explicit leaf while doing
  so. `testDeepAstDestructionDoesNotRecurse` drops a 100k-node chain to pin the
  iterative path.

### Fixed

- **`Card` keeps its title inside the border.** The heading is painted and
  placed independently of the content padding, so `Card.withPadding(0)` — as
  `examples/ui/todo.oskl` uses for full-width rows — no longer puts the title on
  the border. `titleInset` and `titleSize` configure it, and the content starts
  below `titleHeight`.

- **The reference and the development notes no longer contradict the
  compiler on `let` and class equality.** `docs/language.md` §4.3 assigned to a
  `let` binding and §4.5 used `try` at the top level, both of which the compiler
  rejects; the examples now use `var` and a function body. `DEVELOPMENT.md`
  PHASE 6.8 said two class instances compare unequal, while the implemented rule
  (and §3.2) is structural over the declared fields with the class name in the
  identity; the note is corrected and the decision is recorded there.

- **Invalid UTF-8 source is rejected at the first bad byte.** The lexer
  validates the whole source before tokenizing, so an invalid lead byte, an
  overlong form, a surrogate half, a code point above U+10FFFF or a truncated
  sequence reports `source is not valid UTF-8` with the byte's line and column
  instead of reaching a string literal and splitting into non-characters later.
  An escaped `\xFF` stays valid, because it is not a source byte.
  `tests/lexer_test.cpp` pins every shape and the reported position.

- **Disabling a container disables its contents.** `Expander.withDisabled(true)`
  now disables its child, so the whole section is inert, and a disabled
  `Rating` no longer previews a hovered star.

- **`std.http.client.open` releases a failed connection portably.** The error
  path called the POSIX-only `close`, so a Windows connect failure tried to call
  `nil` instead of returning `{fd: -1, error: ...}`. It now uses `closeSocket`,
  which both bindings provide.

- **`PlatformFreestanding::waitReadable` compiles under stricter narrowing
  diagnostics.** The descriptor is cast to `int` explicitly when the `pollfd`
  is built, so a compiler that widens the element before the aggregate
  initialization does not reject the conversion.

- `measureText` on Windows falls back to the GDI font manager when
  DirectWrite is unavailable, so text advances are no longer zero.
- The hosted thread records are 16-byte aligned: Darwin clears a
  `pthread_mutex_t`/`pthread_cond_t` with aligned stores, and the 8-byte-aligned
  storage made the macOS x86-64 thread fixtures die with `SIGBUS` at exit.
- `input()` works in hosted and freestanding images now: every AOT prelude
  binds a line reader over standard input, and end of input answers `nil` like
  the VM and WebAssembly.
- **`PlatformFreestanding::alloc` rejects an invalid alignment.** A zero or
  non-power-of-two alignment rounded to a wrong address instead of failing.
  `Platform::open` also takes the creation mode (default `0644`) instead of
  hardcoding it, and the Windows implementation maps its write bit.

- **`oskelp` forwards arguments with spaces on Windows.** The launcher used
  `_spawnvp`, whose argument vector is joined without quoting, so
  `oskelp run -- account add 1300 "Prepaid Rent" asset` reached the program as
  two arguments. It now starts `oskel` through `CreateProcess` with the same
  quoting the C runtime parses, and `oskelp.example_ledger` keeps the
  regression.

- **A named target decides the executable suffix.** On Windows,
  `oskelp build --target x86_64-freestanding-sysv` wrote
  `target/baremetal_hello.exe`, so `oskelp.example_baremetal` could not find the
  ELF image. The host suffix is the fallback only when no target is named.

- **`oskelp check`, `clean`, `tree` and `metadata` take a shared command line.**
  They accepted `--target` and `--mode` (and `clean` `--package`) without
  listing them as valued, so `oskelp clean --mode hosted` consumed no value and
  failed with `unexpected argument 'hosted'` where the reference accepted and
  ignored it. The four commands now list the project options as valued, as the
  reference's single project parser did, and `oskelp.end_to_end` runs one shared
  command line through each of them.

- **`oskelp` rejects a dependency cycle again.** The Oskel resolver added a
  package to its memo before checking the active path, so a back edge looked
  like an already-resolved package and `oskelp add` wrote the cycle. The active
  path is checked first now, and `oskelp.end_to_end` keeps the regression.

- **`oskelp metadata` no longer creates `.oskel/deps`.** It resolves and writes
  `oskel.lock`, but the dependency tree is materialised only by commands that
  compile or run a project.

- **`oskelp new`/`init` validate the package name and `--vcs` again.** A
  digit-leading directory or `--name` exits 1 with `not a valid package name`,
  `--vcs` accepts only `none` and `git`, `init` refuses a non-directory or an
  existing `oskel.toml`, and a directory name is derived the same way as before
  (`my-app` becomes `my_app`).

- **`std.path` treats a Windows drive path as absolute.** `isAbsolute("C:/a")`
  was false everywhere because only a leading separator counted, so a Windows
  program that re-resolved an already absolute path joined it onto the current
  directory and produced `C:/x/C:/x/y`. `isAbsolute`, `dirname` (`dirname("C:/a")`
  is `C:/`, and `C:/` is its own parent), `normalize` (which keeps the drive
  prefix) and `basename` now share one notion of a root, and `relative` reports
  no relative path between two drives. The rule is Windows-only: elsewhere `C:`
  stays an ordinary relative name, so the same source keeps the same results on
  every platform. `tests/57_std_path.oskl` and `tests/native_build_path.oskl`
  cover both sides of the branch.

- **Transient vcpkg network failures no longer abort the UI build.** `tools/prepare_ui_deps.py`
  retries the vcpkg clone, fetch and bootstrap with a short backoff, so a runner
  that cannot resolve `github.com` for a moment does not fail the release job.

- **`oskelp` rejects an unknown option.** The Oskel implementation of the
  package manager treated every `--name` it did not know as a boolean flag, so
  a typo (`oskelp build --native`, `oskelp add --bogus`) ran the command with
  the option silently ignored. `arguments.parse` now takes the valued options
  and the flags a command declares, and answers `ok`/`error`; every command
  reports the reference's `oskelp <command>: unknown option '<arg>'` and exit
  64 (`outdated`, whose reference has no unknown-option branch, keeps its
  "unexpected argument" wording). The accepted sets match the C++ parser,
  including the shared `--locked`, `--target`, `--mode` and `-p/--package` for
  the project commands, so an option that belongs to another command is
  rejected too. The shapes around the options match as well: a valued option
  with no value is `oskelp: option '--target' needs an argument`, a positional
  argument a command does not take is an unexpected argument, a second name or
  filter is rejected (`a single dependency name is expected`, `a single filter
  is expected`), and `--` is an unknown option to the hand-written commands, an
  unexpected argument to the project ones and forwarded by `run`. `-h`/`--help`
  prints the help and stops in both binaries; the reference's project commands
  printed it and then ran the command. `tools/oskelp/tests/arguments.oskl`
  covers the parser and `oskelp.oskl_parity` replays one rejection per command,
  the shapes above and the help of every command.

- **`oskelp` matches the reference on the manifest surface.** The Oskel
  implementation dropped the reference's manifest warnings, so a typo in
  `[package]`, a dependency table or a top-level section went unreported. The
  loader now collects `[package] unknown key`, `dependency '<n>' unknown key`
  and `unknown section` in the reference's sorted order, and every command that
  reads the workspace prints them (`tree` and `clean` stay silent, as in the
  reference). The rest of the manifest validation follows: `authors` is
  validated and kept, a package or dependency name must be an Oskel identifier,
  `entry` defaults to `src/<name>/main.oskl`, a path dependency's `version` is
  validated and compared, a dependency is read from `<dir>/oskel.toml` exactly
  (with the `dependency '<n>':` prefix, its name check and its version check),
  a missing manifest reports `cannot read '<file>'`, and a missing
  `[package]` section reports `'<file>' has no [package] section`. A dependency
  whose `src/<name>/` is absent now reports the reference's
  `cannot read '<dir>': No such file or directory` and exit 1 instead of the
  loader's own message and exit 66. `tools/oskelp/tests/manifest.oskl` covers
  the loader and `oskelp.oskl_parity` replays one fixture per message.

### Changed

- **`oskel` no longer carries the AOT backend.** The engine runs the VM; the
  compiler produces the artifact. `oskel build <file> ...` now starts `oskelc`
  with the same arguments and returns its exit status unchanged (64, 65 and 74
  reach the caller as before), so the flags and the diagnostics are the
  compiler's alone. The artifact path -- `runBuildCommand`, the lowering
  driver, the object writers, the host link and the linkers -- moved to
  `src/frontend/cli_emit.cpp`, which only `oskelc` links: the engine binary
  drops about 2.2 MB and every AOT symbol. `$OSKELC` names the compiler when it
  is not the `oskelc` installed beside the engine; a missing one is reported
  with exit 69 instead of silently building in-process.
  `oskel_has_no_aot_backend` pins the split by symbol and
  `oskel.build_forwards` pins the forwarding.

### Fixed

- **The `.oskc` loader rejected the two arena-scope opcodes at compile time.**
  `validateInstruction` switches over `OpCode` with no `default`, so a new
  enumerator that it does not name is a `-Werror=switch` error -- and `main`
  stopped building on gcc the moment `ARENA_MARK`/`ARENA_RELEASE` landed
  (PHASE 14.1). Both name one register, which is what the loader now checks;
  the exhaustive switch is the guard, so an opcode added without a validation
  rule fails the build rather than reaching the VM unvalidated.

## [0.6.0] - 2026-12-03

### Added

- **Generic functions and generic structs (post-1.0).** A `fn` or `struct`
  declares type parameters with `fn identity<T>(x: T): T` and
  `struct Box<T> { value: T }`. A call infers the arguments from the annotated
  parameters (`identity(1)`) or takes them explicitly (`identity<int>(1)`), and
  a struct literal does the same (`Box { value: 1 }`, `Box<int> { value: 1 }`).
  The compiler substitutes the type parameters, checks the substituted
  signature, rejects a wrong type-argument count, a conflicting inference and a
  missing inference, and flows the instantiated type into member access and
  return-type checking. This is type erasure: the value is still a plain map or
  closure, so the VM and the AOT backend need no new opcode. `tests/92_generics.oskl`
  pins the VM/AOT parity.

- **Read-only `Table` widget in `std.ui`.** `Table(columns, rows)` paints a
  header row and one string cell per column, shares the available width equally
  between columns and clips each cell to its column. It is deliberately
  non-interactive, so a click falls through, and it is meant to sit inside a
  `Scroll` when the rows overflow. `tests/native_build_ui.oskl` pins the VM/AOT
  parity and `tests/cxxbind/skia_ui_test.oskl` checks the pixels.

- **Multi-line `Input` widget in `std.ui`.** `Input` extends `TextField` with
  hard newlines, `withRows(n)`, `withPreferredWidth(px)` and vertical scrolling
  that keeps the caret visible; a row wider than the field scrolls
  horizontally. A click places the caret, a drag selects across rows, Home/End
  stay on the caret's row, Up/Down move by row and PageUp/PageDown move by one
  viewport. Editing, selection, clipboard and IME composition are inherited
  from `TextField`; Return inserts a newline unless `withSubmit` installed
  `onSubmit`. `tests/native_build_ui.oskl` pins the VM/AOT parity.

- **Horizontal menu bars in `std.ui`.** `MenuBar(labels, menus)` places
  top-level menus in a bar attached with `Window.withMenuBar(bar)`. The bar
  takes its `height` from the top of the window and the content is placed below
  it; the open popup is painted after both the content and the overlay, so it
  never disappears behind a sibling. A click opens or toggles a header, hovering
  another header switches the open menu, Left/Right switch menus from the
  keyboard, Up/Down move inside the open menu, Enter activates the active row
  and selecting any item closes the bar. `tests/native_build_ui.oskl` pins the
  VM/AOT parity.

- **Collapsible inline submenus in `std.ui`.** `Menu` gains
  `withSubmenuExpanded(index, expanded)`, `withSubmenuCollapsed(index)`,
  `isSubmenuExpanded(index)` and `toggleSubmenu(index)`. Clicking a submenu
  header toggles it; a collapsed submenu's rows leave the layout and the
  display list, so the menu's measured height shrinks, and the header arrow
  changes from `v` to `>`. The submenu stays inline. `tests/native_build_ui.oskl`
  pins the VM/AOT parity.

- **Menu separators, checked items and inline submenus in `std.ui`.** `Menu`
  gains `withSeparator`/`withSeparators`, `withCheckedItem`/`withCheckedItems`,
  `isItemChecked`, `withSubmenu`, `hasSubmenu` and `submenuAt`. A separator is
  not selectable; a checkable row paints `[x]` or `[ ]` and toggles on
  activation before `onSelect`; a submenu renders inline with indented child
  rows and calls the child menu's `onSelect`. Navigation skips separators and
  headers, and disabling a parent hides its child rows.
  `tests/native_build_ui.oskl` pins the VM/AOT parity.

- **Menu popups and overlays in `std.ui`.** `Menu` gains `withPopup(true)`,
  `openSubmenu(index)`, `closePopup()`, `dismissPopups()`, `popupChild()` and
  `isPopup()`. A popup submenu renders as a floating panel beside its header,
  and a child menu can itself be a popup, so nested popups work.
  `Window.withOverlay(child, x, y)` adds a layer painted above the content,
  hit-tested first and clipped to the window, which is what makes a popup
  escape the content tree. Right/Left open, enter and close the popup; a click
  outside it, or Escape, closes it. Moving the pointer across the top-level
  headers of an open popup switches the open submenu, and the previous child's
  nested popups close. Headers stay non-selectable: a click toggles
  an inline header, and `expandFocused`/`collapseFocused` handle the keyboard.
  A popup flips to the header's left when the right edge would overflow and the
  left side fits, and shifts up at the bottom edge; a popup larger than the
  window is clipped at the edge. `tests/native_build_ui.oskl` pins the VM/AOT
  parity.

- **Per-item disabled rows in `std.ui`.** `List` and `Menu` gain
  `withDisabledItem(index, disabled)`, `withDisabledItems(indexes)` and
  `isItemDisabled(index)`. A disabled row paints `disabledColor`, takes no
  hover or selection background, and is skipped by clicks, the arrow keys,
  Home/End/PageUp/PageDown and `selectFirst`/`selectLast`; a disabled `Menu`
  row cannot be highlighted or activated. A whole widget disabled with
  `withDisabled(true)` still makes every row inert.
  `tests/native_build_ui.oskl` pins the VM/AOT parity.

- **Borrowed pointers for C writes (PHASE 14.3).** `std.mem` gains
  `Buffer.ptrAt(i)` and `Span.ptr()`, a bounds-checked `ptr` to storage the
  program already owns, so a C function such as `memset` writes a subrange in
  place without a copy. The new `bufferPtrAt(handle, offset)` builtin is
  lowered on the VM, the x86-64 AOT backend and WebAssembly; the returned
  handle owns nothing, so `free` on it only retires that handle. This is the
  explicit unsafe boundary: the caller owns the C-side bounds and must not use
  the pointer after the buffer closes.

- **Memory cursors and float accessors (PHASE 14.2).** `std.mem` now has
  `Reader(view)` and `Writer(view)` cursors over any `Buffer` or `Span`, with
  `position`, `remaining`, `isAtEnd`, `seek`, `skip`, the `read*`/`write*`
  integer and float families, `readBytes`/`readString`/`readRemaining` and
  `writeBytes`/`writeString`. `ByteView` also gains `f32LE`/`f32BE`/`f64LE`/
  `f64BE` and their `set` forms. Four new builtins back them:
  `doubleBits`/`bitsDouble` and `floatBits`/`bitsFloat`, lowered on the VM,
  the x86-64 AOT backend and WebAssembly. A failed cursor operation checks the
  range before it moves, so `position` stays unchanged.

- **Thread synchronization primitives (PHASE 15.3).** `std.thread` now exports
  `Atomic` (`load`/`store`/`exchange`/`compareExchange`/`add`/`sub`/
  `increment`/`decrement`), `Condition` (`wait`/`signal`/`broadcast`), `RwLock`
  (`readLock`/`readUnlock`/`writeLock`/`writeUnlock` plus `withRead`/
  `withWrite`) and `thread.scope`, which joins a thread array when its block
  exits. They are plain Oskel over the existing mutex and channel surface, so
  the VM and a hosted native image agree; `Atomic` serializes its
  read-modify-write operations with a mutex, and `Condition` parks on a channel
  and reacquires the caller's mutex. Covered by `tests/88_std_thread_sync.oskl`
  (VM) and `tests/native_build_thread_sync.oskl` (hosted AOT parity).

- **`asm fn` bodies run on Windows.** The prologue now moves the Microsoft x64
  argument registers (`rcx`, `rdx`, `r8`, `r9`) into the System V ones, so a
  body that reads `rdi` or `rsi` sees its arguments there instead of whatever
  the thunk left behind. The first body to execute on Windows is
  `tests/native_build_asm_branches.oskl`, which pins a four-argument call.

- **Labels and branches in `asm fn` (PHASE 16.1).** A body may define branch
  targets with `@name:` and jump to them with `jmp` or any of `je`/`jz`,
  `jne`/`jnz`, `jl`, `jle`, `jg`, `jge`, `jb`, `jbe`, `ja`, `jae`, so a poll
  loop or a conditional tail is written in the body itself. Every label is
  bound before the first instruction is emitted, so a forward jump resolves.
  An unknown label, a duplicate definition and a label used as a data operand
  are compile errors that name the offending label. The new `test` forms
  (`test al, imm8`, `test r64, imm`, `test r64, r64`) set the flags without
  destroying the value under test. Labels survive an `.oskc` round trip
  (format version 7). The VM still reports that an `asm fn` needs a native
  build, and WebAssembly still rejects a used declaration.

- **Disabled UI widgets.** `Component.withDisabled(true)` now disables the six
  interactive widgets (`Button`, `Checkbox`, `Slider`, `List`, `Menu` and
  `TextField`). A disabled widget is not hit, takes no focus and turns every
  pointer, keyboard, drag and IME handler into a no-op; it paints its
  `disabledBackground`/`disabledColor` instead of the normal state colours and
  emits no `focus` command. `withDisabled(false)` restores it without changing
  the layout. `tests/native_build_ui.oskl` covers the visual and behavioural
  halves on the VM and under `oskel build`.

- **Horizontal `std.ui.Scroll`.** `Scroll(...).withHorizontal(true)` now keeps
  the child's measured width, translates it by `offsetX`, clips it to the
  viewport and draws a bottom scrollbar when the content is wider. The new
  `scrollByX`, `scrollToX`, `maxOffsetX`, `hTrackRect` and `hThumbRect` mirror
  the vertical API, `ui.wheelX` drives the horizontal offset, and the window
  loop forwards SDL's horizontal wheel delta. Vertical-only Scrolls keep their
  previous layout and display list unchanged.

### Changed

- **Windows installer.** The setup now offers a per-user install for accounts
  that cannot elevate, records whether it added the PATH entry and removes only
  that entry on uninstall, rebuilds PATH entry by entry instead of deleting a
  fixed slice (the old code could remove the preceding entry or leave a broken
  trailing entry), notifies the shell after changing the `.oskl` association,
  adds an optional desktop shortcut, ships every staged `bin\*.exe` and
  `bin\*.dll`, and sets the Product/Text version metadata.

## [0.5.0] - 2026-12-02

### Added

- **Horizontal scrolling for `std.ui.TextField`.** A value wider than the field
  now scrolls so the caret stays visible instead of being clamped at the right
  edge. The text, selection, IME composition underline and caret are clipped to
  the padding box, and a click maps to the nearest visible character. The VM and
  `oskel build` share the implementation, and `tests/native_build_ui.oskl` pins
  the scroll offset, clipping, caret bounds and hit testing.

- **`Channel` on the hosted AOT backend (PHASE 15.2c).** `import std.thread` now
  gives a compiled binary a real OS channel: `channelCreate` claims a slot in a
  64-entry handle table and returns a 1-based `int` id, and the record holds the
  host mutex and condition variable (`pthread_mutex_t`/`pthread_cond_t` on Linux
  and macOS, `SRWLOCK`/`CONDITION_VARIABLE` on Windows) around a FIFO of
  24-byte arena nodes recycled through a per-channel free-list. A capacity of
  `0` is unbounded and a positive one parks `send` while the queue is full;
  `receive` parks while it is empty. Every mutation broadcasts, so the opposite
  waiter wakes, and every wait is a predicate loop. `send` after `close` raises
  and `receive` returns an `error` value once the queue drains, matching the VM.
  The wrong-count and wrong-type messages word identically on both engines; a
  handle's numeric value is not comparable (the VM numbers three surfaces from
  one counter, the image from three tables), which is recorded in
  `docs/BACKLOG.md` §6. Covered by `tests/native_build_thread_channel.oskl`,
  which drains an unbounded channel, bounds one at two with a producer and a
  consumer, and checks the close and error paths on the VM and the hosted image.
- **Dynamic FFI in a hosted native image.** `dlopen` and `dlsym` are now AOT
  builtins in `oskel build --mode hosted` on Linux, macOS x86-64 and Windows, so
  `std.ffi`'s `open`/`symbol`/`has` and the `*OrNil` probes work in a binary.
  The failure text starts with the VM's (`dlopen() cannot open '<path>'`), the
  handle is boxed like `intToPtr` so `ptrToInt` and an `extern "C"` parameter
  accept it, and `dlopen(nil)` is the running process. `cfn` (and therefore
  `bind`/`bindNamed`/`resolve`) still refuses on every target, because the call
  thunk needs the prototype at compile time; a freestanding image and
  WebAssembly refuse the loader too (BACKLOG §6 item 46).

- **Inline array store and `push` (PHASE 14.8).** A `xs[i] = v` whose receiver
  is an array, whose index is an integer and whose array already has the
  capacity is written inline: the helper's job on that path is a capacity check
  and a length bump, but reaching it cost a call per element, which dominated an
  append loop. `xs.push(v)` is the same store, so it is written inline too, with
  the array as its return value. Growth, a negative index that stays negative
  after the adjustment, a non-integer index, a full array and every other
  receiver still take `oskel_table_set`/`oskel_bound_call`, so the bounds, the
  growth policy and the diagnostics are unchanged. The append benchmark drops
  from 11.5 ms to 9.5 ms, and the same store through an index from 10 ms to 7 ms.
  `tests/native_build_array_store.oskl` pins both halves against the VM,
  including the growth boundary, the negative index, the length bump and
  `push` returning its receiver.

- **`std.ffi` — the named dynamic-FFI layer.** `import std.ffi;` wraps the
  three builtins (`dlopen`, `dlsym`, `cfn`) in functions that say what they do:
  `process()` for the running process, `open`/`openOrNil` for a library,
  `symbol`/`symbolOrNil`/`has` for a name, `bind`/`bindNamed` for an address and
  `resolve(lib, name, signature)` for the whole two-step call. The plain forms
  raise the loader's runtime error naming the path, the symbol or the signature,
  and the `*OrNil` forms answer `nil`, so a version probe is a one-liner. The
  pointer helpers (`isNull`, `address`, `pointer`) round-trip a handle through
  an integer, with `pointer(0)` mapped to `nil` because `intToPtr(0)` is `nil`
  in this engine. The module is a **development-engine** tool like the builtins
  it wraps: `oskel build` rejects it on every target, hosted included, and a
  WASM module has no loader either — a binary declares its symbols in an
  `extern "C"` block instead (BACKLOG §6 item 46).
  `tests/140_std_ffi.oskl` is the VM fixture (calls, probes, both failure
  policies) and `tests/native_build_std_ffi.oskl` pins the refusal on the three
  destinations.

- **Nested struct fields across the FFI (PHASE 7f.18).** A struct field may now
  itself be a struct, in both directions and on both engines. The compiler
  resolves the field recursively, the bytecode serialises it (format version
  6), the VM flattens the nested map into the C bytes and rebuilds it on the
  way back, and the AOT backend does the same for arguments, returns and
  callbacks, including the class-MEMORY `sret` path. `bindgen` emits a nested
  field instead of skipping the declaration. `tests/native_build_extern_nested_struct.oskl`
  covers the register class (`Line`) and class MEMORY (`Record`), and
  `tests/native_build_extern_callback_nested_struct.oskl` covers a nested
  callback parameter and return. The AOT frame now reserves the scratch slots
  a recursive map needs, and the callback context slot sits below them.
- **Indexed `for-in` over an array (PHASE 14.7).** `for x in xs` used to call
  `oskel_iter_next` once per element. When the iterable's tag says array, the
  loop now walks it by index inline -- one compare per turn -- and reads the
  live length, so an array that grows inside the loop still terminates. Every
  other iterable (map, string, range, a `for k, v` over an array) keeps the
  generic helper and its diagnostics. The append-and-sum benchmark drops from
  11.5 ms to 10 ms, and the loop itself is now under 1 ms of that.

- **Dirty-region redraw for the Skia window backend.** `std.ui.damage(previous,
  current, width, height)` compares two display lists and returns the smallest
  changed `[x, y, w, h]` rectangle, padded by one pixel and clamped to the
  viewport, or `[]` when they paint the same pixels; a `nil` previous list and a
  changed `clip`/`clipEnd` force a full frame. `skia_ui.renderDamage` clears and
  redraws only that rectangle, `skia.readPixelsRect` reads it back, and the SDL
  texture is updated with a rectangle instead of the whole surface. A frame
  with no damage is not presented, `run` counts only presented frames, and a
  window expose forces a full repaint. `tests/native_build_ui.oskl` and
  `tests/cxxbind/skia_ui_test.oskl` pin the rectangle and the untouched pixels.
- **Scalar function entry (PHASE 14.5).** A function whose whole signature is
  `int` -- every parameter and the return value -- now has a second entry that
  takes the arguments in machine registers (`rdi`, `rsi`, `rdx`, `rcx`, `r8`,
  `r9`) and returns the payload in one, so the caller builds no 16-byte window
  and the callee copies no tagged pair. Both entries share one body: the scalar
  one binds its arguments and jumps into the ordinary one past its argument
  copy. The call site only uses it when `slotTypes` proves every argument is an
  `int` there, so a value of another type keeps the generic path. `fib` drops
  from 26 ms to 22 ms.
- **Redundant parameter reload (PHASE 14.5).** The compiler emits
  `DECLLOCAL L, R` followed by `GETLOCAL R, L` for every parameter, and the
  second instruction reloads what the first one left in `R`. It is skipped when
  it is not a jump target. `fib` drops from 26 ms to 23 ms.

- **`oskelp metadata`, a stable JSON view of the project.** The command prints
  the workspace root, target directory, workspace members, every package with
  its dependencies and `bin`/`test`/`bench` targets, and the resolved dependency
  graph. `--no-deps` stops at the manifests (no registry access, no lockfile
  change, no `.oskel/deps`), `--package` narrows the package list to one member
  and its closure, and `--format-version` accepts `1`. Paths use forward
  slashes on every platform, and the full form resolves dependencies and
  refreshes `oskel.lock` without materialising `.oskel/deps`. The schema is
  documented in `docs/oskelp.md`; `tests/run_oskelp_case.cmake` drives the
  workspace, `--package`, `--no-deps` and format-version cases.
- **Arity errors in the WebAssembly backend (PHASE 9.12).** Every builtin,
  bound collection/string/range method and user function now reports its own
  name, expected count and actual count instead of the generic "wrong number of
  arguments to a builtin": `<fn>() expects <n> argument(s)[ or more], got <m>`,
  with `needBetween`'s "between L and H" form. `unshift` now requires exactly
  one argument, as the VM does, while `push` stays variadic; `error()`'s second
  argument reports `error() expects an integer code, got '<type>'`. The arity
  prefixes are added only for methods the program can reach, so the WASM
  tree-shaking budget is unchanged. `tests/native_build_wasm_errors.oskl` pins
  the whole surface on the Node and WASI hosts.
- **Pointer builtin errors in the WebAssembly backend (PHASE 9.11).** The
  pointer builtins now report the VM's `want*` wording instead of a fixed
  sentence: a wrong type carries the actual type (`cstring() expects a string
  argument, got 'int'`, and the same shape for `buffer`, `cstr`, `byteLen`,
  `loadByte`, `storeByte`, `intToPtr`, `ptrToInt` and `free`), and an arity
  error carries the argument count the program passed (`storeByte() expects 3
  arguments, got 2`). The bounds and freed-handle messages keep their VM
  values. `tests/native_build_wasm_errors.oskl` pins every family on the Node
  and WASI hosts.
- **Windows descriptor wait (PHASE 11.2.6c parity).** A freestanding or hosted
  Windows image now waits on real file descriptors instead of rejecting them.
  `WaitForMultipleObjects` parks on the kernel handles, `GetFileType` answers a
  disk handle immediately (the API refuses one), and hosted mode maps the CRT
  descriptor with `_get_osfhandle` first. The timer half is `Sleep`, so a
  sleeping task no longer spins on the monotonic clock. `tests/native_build_async_event_loop.oskl`
  now runs its `awaitReady` file-handle check on Windows too, and
  `oskel.build_hosted_async_event_loop` covers the `_get_osfhandle` path.
- **`std.clib` on macOS and Windows, and the `cErrno()`/`cSetErrno()` builtins
  (PHASE 7f.17).** The C error surface used to declare `__errno_location`, the
  glibc and musl accessor, so `oskel build` refused macOS and Windows by name.
  The two new builtins read and write the C library's per-thread error slot and
  each backend binds the accessor its target's C library names --
  `__errno_location` on glibc and musl, `__error` on macOS, `_errno` on the
  UCRT -- so `std/clib.oskl` is a thin wrapper with no accessor declaration, no
  `buffer(4)`/`memcpy` marshalling and no Linux-only refusal. Freestanding
  images and WebAssembly still refuse the module: there is no C library to ask.
  `oskel.build_clib_hosted` runs the fixture on the VM and as a hosted image on
  the three hosted destinations, and `tests/native_build_clib.oskl` now uses
  `fopen`/`strlen`, which every one of them exports, instead of the POSIX
  `open`/`close`.

- **`std.ui.Panel` and the Ledger desktop dashboard.** `Panel(background,
  padding, child)` fills its frame and insets one child; `withSize(width,
  height)` pins either dimension (0 leaves it measured), so a row of cards can
  share one width. It forwards hit testing, hover/pressed state and focus
  traversal, and `std.ui` treats it as a container beside `Window` and
  `Padding`. `examples/ledger` gains a second, windowed entry point
  (`ui.oskl`, `ui_main.oskl`, `oskel.ui.toml`) with four pages: an overview of
  KPI cards, the trial balance, recent entries and the balance sheet; the
  journal; the chart of accounts; and the three text reports. The CLI stays
  freestanding and never imports SDL or Skia. `examples/ledger/screenshots/`
  holds the four pages, and `examples/ledger/tests/ui_test.oskl` lays all four
  out without a window.
- **Runtime error messages in the WebAssembly backend (PHASE 9.10).** The
  errors `pcall` makes observable now carry the same detail as the VM: a math
  argument of the wrong type reports `sin() expects a number argument, got
  'string'` (and the same shape for `floor`, `ceil`, `round`, `sqrt`, `pow`,
  `cos`, `tan`, `log` and `exp`), an out-of-range array index reports
  `array index <index> out of range (length <length>)`, and an unknown class
  field reports `class '<Type>' has no field '<name>'`. The module assembles
  each message at run time from `concat`, `fmtInt` and `typeName`, so it no
  longer falls back to the shorter static sentences. Covered by
  `tests/native_build_wasm_errors.oskl` on the Node and WASI hosts.
- **Direct calls (PHASE 14.4).** A `CALL` whose callee is a top-level function
  the chunk assigns exactly once no longer goes through `oskel_call`: the
  global holds a closure the chunk itself built, so the lowering calls the
  known entry with its own convention. The analysis counts `SETGLOBAL` writes
  across every proto, so a reassigned global, a function held in a local and a
  value that is not a function all keep the generic dispatch -- calling those
  directly would return the wrong answer, and
  `tests/native_build_direct_call.oskl` pins each one against the VM. `fib`
  drops from 29 ms to 26 ms and a 20M-call loop from 262 ms to 234 ms.
- **WASM timer park (PHASE 11.2.6c parity).** A WASM module now imports
  `oskel.sleep(ms)`, and the scheduler's `$wait` with an empty descriptor set
  blocks in it instead of spinning on `clock()`, so a sleeping task costs no
  CPU there either. Node blocks in `Atomics.wait`; a browser main thread, which
  refuses it, falls back to a clock loop. A descriptor set still fails cleanly
  because WASM has no descriptor binding. `tests/native_build_async_event_loop_wasm.oskl`
  pins the step count and the deadline order against the VM.
- **Dynamic FFI: `dlopen`, `dlsym` and `cfn` (BACKLOG §20 item 10).** A program
  can now bind a C symbol it only learns at run time. `dlopen(path)` opens a
  shared library and returns an opaque `ptr` handle (`dlopen()`/`dlopen(nil)` is
  C's `dlopen(NULL)`, the running process); `dlsym(handle, name)` resolves a
  symbol in it; and `cfn(address, "ret(params)", name?)` turns the address into
  an ordinary function value. The signature is the C prototype the compiler
  reads from an `extern "C"` declaration (`"double(double,double)"`, a trailing
  `...`, `"(int)"` for a `void` return, `"int(void)"` for no parameters), so a
  dynamic call is checked by `ffi::validateSignature` and marshalled by the same
  thunks a declared symbol uses instead of a second, weaker ABI. A missing
  library, a missing symbol, a malformed signature and a null address are
  runtime errors carrying the loader's own message, so `pcall` can recover. The
  loader lives behind two new `Platform` hooks (`openLibrary`,
  `lookupInLibrary`), and `oskel build` rejects the three builtins on every
  target with a message pointing at `extern "C"`, because a native image
  resolves its C symbols at link time. `tests/90_dyn_ffi.oskl` covers the calls,
  the variadic tail and every rejection.
- **Asynchronous socket reads (PHASE 11.2.6d).** `std.internal.net_async` adds
  `recvSome(fd, maxBytes, timeoutMs)` and `recvExact(fd, count, timeoutMs)`.
  Both are `async fn`s over `std.internal.net`: they await descriptor
  readiness through the PHASE 11.2.6c event loop, then call `recv`, so an idle
  socket parks the task instead of blocking the process. The result map is
  `{ok, data, error}` (`"timeout"` or `"closed"`), and a partial read is kept
  when a later wait fails. `$wait` now accepts a raw `int` descriptor as well
  as a file handle, so the socket and the file path share the same host hook on
  the VM and the hosted image. Covered by `tests/134_net_async.oskl`, which
  times out on an idle socket, collects a two-piece reply and checks EOF on the
  VM and as a hosted AOT binary.
- **Pooled FFI callback stubs (PHASE 7f.16).** A callback registration no
  longer maps a private page. The shared callback state now points at a page
  with eight 512-byte stub slots, and each registration copies its closure
  stub into the next slot. The page is writable only while that slot is copied
  and executable again immediately afterwards, so it stays W^X; a full page is
  kept because C may already store its callbacks, and the next registration
  gets a fresh page. The VM's `CallbackStubPool` and the AOT
  `oskel_callback_create` share the slot size from `include/ffi_types.h`.
  `tests/native_build_extern_callback_pool.oskl` registers twelve callbacks,
  checks that they occupy at most two pages, and invokes the first and last.
- **FFI callbacks on Windows and x86-64 macOS (PHASE 7f.15).** A callback
  (`fn(...): R` parameter) now crosses the C boundary on every hosted x86-64
  target, not only Linux. The Microsoft x64 closure stub saves the four integer
  and four SSE argument registers, reads a struct return's hidden `sret` pointer
  from `rcx`, passes a 1/2/4/8-byte struct in one GPR and a larger one by
  reference, and reserves the 32-byte shadow space. The POSIX stub maps its
  executable page with `MAP_ANON` (`0x1000`) on macOS instead of Linux's
  `MAP_ANONYMOUS` (`0x20`). The extern thunk also shifts a callback parameter
  past a by-reference return, so a callback that returns a class-MEMORY struct
  no longer lands in the `sret` slot. `oskel_add_hosted_callback_tests()` now
  registers the callback fixtures on Linux, Windows and Intel macOS; the
  Windows VM and AOT both pass the struct-parameter and struct-return fixtures
  under Wine, and the arm64 engine keeps rejecting the declaration.
- **`Mutex` on the hosted AOT backend (PHASE 15.2b).** `import std.thread` now
  gives a compiled binary a real OS mutex: `mutexCreate` claims a slot in a
  64-entry handle table and returns a 1-based `int` id, exactly like the VM's
  registry, and `mutexLock`/`mutexUnlock` validate the id (range, table, slot,
  magic word) before taking the host lock, so a forged id is a clean error
  rather than a wild read. The storage is a
  `pthread_mutex_t` on Linux and macOS and an `SRWLOCK` on Windows, both
  non-recursive like the VM's `std::mutex`, so `mutex.with(...)` serializes the
  same critical section on both engines and a body that raises still unlocks.
  `Channel` is PHASE 15.2c (above). Covered by
  `tests/native_build_thread_mutex.oskl`, which runs four workers over one
  critical section and asserts the exact total on the VM and the hosted image.
- **Register renaming inside a promoted loop (PHASE 14.3).** A body with no
  branch of its own now gives every write its own value, so a register the
  compiler reuses for two locals no longer forces a copy: `s = s + x` writes in
  the accumulator's own register and `i = i + 1` in the counter's, with no
  `mov` between a slot and the register file. A value that overwrites one
  already dead at that instruction takes its register, and the emit pass tracks
  the value each register holds at that point rather than the range's final
  state. `arith` drops from 14 ms to 8 ms, the same as C with a bound the
  compiler cannot fold, and the disassembly is six instructions. A range with an
  `if` or a nested loop in the body keeps the PHASE 14.2 emitter, because a
  merge point needs phis. `tests/native_build_loop_registers.oskl` gains a
  squared counter that reads the value the previous iteration left.

- **Register allocation for a promoted loop (PHASE 14.2).** A canonical
  integer loop now keeps every local and every live temporary in a physical
  register for the whole body, so an operand never touches its 16-byte slot. A
  constant the body defines is folded into the instruction that uses it, and a
  comparison that only feeds the branch right after it becomes one `cmp` plus
  one `jcc`. A forward dataflow over the proto proves each slot is `int` on
  entry (the JIT's rule), so a slot that starts as a `double`, is written with a
  non-int or is captured by a closure keeps the generic emitter -- no tag guard
  and no second copy of the body. `arith` drops from 173.8 ms to 14 ms, against
  16 ms for the VM's JIT and 8 ms for C with a bound the compiler cannot fold
  (`arith.c` at `-O2` is 2 ms only because GCC replaces the loop with its
  constant result). `tests/native_build_loop_registers.oskl` covers a mixed
  int/double body, a captured counter, `break`/`continue`, a nested loop, an
  `if` inside the body and two accumulators.

- **The macOS image carries `LC_FUNCTION_STARTS` (PHASE 10.3d.4).** Every
  lowered function becomes a local `__text` `N_SECT` symbol (`oskel_fnN`) in the
  object, `-r` keeps the locals ahead of the extdefs, and the executable
  rebuilds the ULEB128 start table and the `LC_DYSYMTAB` local/extdef/undef
  ranges from them. The table cannot live in the object: its `__text` `addr` is
  0, so the first function's delta would be 0, which is the terminator.
  `link_macho_test`'s `testFunctionStarts` decodes the table and checks the
  `LC_DYSYMTAB` shift; `oskelld` end to end emits three starts for a
  one-function program (the chunk, the function and the `main` wrapper).
- **`arith` joins the cross-language benchmark suite.** A 20 000 000-iteration
  integer loop with no allocation, written for Oskel, C, Rust, Go, Java,
  Python, Node and Lua, so the suite measures the cost of the loop itself
  rather than a call or an allocation. It is the one row where the JIT beats
  the freestanding image (13.9 ms against 173.8 ms), which
  `docs/BACKLOG.md` §6 item 42 records.

- **Callback struct parameters (PHASE 7f.13).** A callback may now take a
  struct by value, so `fn apply(cb: fn(Point): int32): int32` compiles and runs
  on both engines. The compiler resolves the parameter's fields and records
  them on the callback spec; the VM rebuilds the map from the C eightbytes or
  the incoming stack area (class MEMORY), and the AOT backend does the same in
  its generated callback body, including the `sret` register shift when the
  callback also returns a struct. `bindgen` now emits a callback that takes or
  returns a struct by value instead of skipping it. A nested struct parameter
  is still rejected with the compiler's layout message.
  `tests/native_build_extern_callback_struct_param.oskl` covers the INTEGER,
  INTEGER+SSE, MEMORY and `cstring`-field shapes with the VM and the hosted
  binary on the same helper.
- **`input()` and `args()` in the WebAssembly backend.** The module imports
  `oskel.input(promptPtr, promptLen)`, `oskel.argc()` and `oskel.arg(index)`, so
  a program compiled with `oskel build --target wasm32-freestanding-wasm` reads
  stdin and its argument vector like the VM. The portable JavaScript host
  allocates the returned strings through `__oskel_alloc`, the Node CLI feeds
  the same arguments and stdin to both engines, and the WASI adapter reads
  lines with `fd_read`. End of input is `nil`, an empty line is `""`. Covered
  by `tests/native_build_wasm_input.oskl` and
  `tests/native_build_wasm_args.oskl` on the Node and WASI hosts.
- **`memSize()` in the WebAssembly backend.** The module imports
  `oskel.memSize()`, so a program compiled with
  `oskel build --target wasm32-freestanding-wasm` reads the host's total
  physical memory like the VM. The Node runner reports `os.totalmem()`, the
  browser demo uses `navigator.deviceMemory`, and the WASI adapter reports 0
  because WASI has no physical-memory query, the same value the VM returns when
  the platform cannot see the machine. `tests/native_build_wasm_memsize.oskl`
  covers both hosts, `native_build_wasm_memsize_host.oskl` pins the positive
  Node value, and the shared fixture also covers the zero-argument arity.

- **`std.ui.Menu`.** A vertical action menu built on the shared `Component`
  base. `Menu(items, onSelect)` highlights the hovered row and moves the
  highlight with the arrow keys while focused; a click, Return or Space runs
  `onSelect(index)`. Unlike `List`, the highlight is not a persistent selection
  and only activation calls back. `withRowHeight`, `withSize` and
  `withMenuStyle` adjust the geometry and colours. It reuses `List`'s layout and
  hit testing, so it works inside a `Scroll` and runs unchanged on the VM,
  `oskel build` and WebAssembly; the window loop now maps Up/Down to
  `adjustFocused`, which also wires the keyboard path for `List`. Covered by
  `tests/native_build_ui.oskl` and `tests/cxxbind/skia_ui_test.oskl`.
- **`std.http.client`, the transport half of HTTP.** `std.http` builds and
  parses messages; this module moves them over a TCP connection:
  `open(host, port)` (a refused connection is a `{fd, error}` value, not a
  panic), `sendRequest`, `receive` (capped at a limit, so a peer that never
  closes cannot grow the arena), `readResponse` (`receive` plus
  `tryParseResponse`), `close`, and the composed `request`/`get` that fill in
  `Host` from the destination and `Connection: close`. Framing is
  `Connection: close` -- the reply is read until the peer closes -- so a body
  needs no length the client has to guess; a `Transfer-Encoding: chunked` body
  arrives undecoded, and there is still no DNS and no TLS (`host` is
  dotted-quad text). It is a separate module so `std.http` keeps opening no
  socket, and importing it loads `std.internal.net`, which means a freestanding,
  WebAssembly or Windows destination refuses the build by module name with exit
  65. The pieces exist because `request` blocks until the peer answers:
  `tests/132_http_client.oskl` interleaves both ends on the VM and the hosted
  AOT binary, and `tests/133_http_client_roundtrip.oskl` covers the composed path
  with the server in a `std.thread` worker.

- **The Windows AOT image carries its own `.pdata`/`.xdata` (PHASE 10.3b.4b).**
  `lowerToX64` records each lowered function's `.text` range, frame size and
  prologue size in `LoweredChunk::functions`; `buildStaticPe` turns them into a
  `.rdata` holding the `RUNTIME_FUNCTION` array and the `UNWIND_INFO`s, and
  points the optional header's exception directory (index 3) at it. Both
  prologue shapes (`push rbp, rbx, r12-r15; mov rbp, rsp; sub rsp, N` for the
  chunk, `push rbp; mov rbp, rsp; sub rsp, N` for a function) are encoded, so a
  Windows stack walk can cross the Oskel frames. The runtime helpers and the
  `main` wrapper is recorded too (its prologue has no `sub rsp`), and so is
  every runtime helper that uses the shared `prologue`/`epilogue`: the epilogue
  decodes the prologue, including the `push` chain after `mov rbp, rsp`, and the
  `UNWIND_INFO` codes are emitted in reverse prologue order. `link_pe_test` pins the
  directory, the `RUNTIME_FUNCTION`s and the `UNWIND_INFO` headers and codes,
  and `oskel.aot_unwind` checks that a one-function program still records the
  runtime helpers.
- **The signature rule is now the default (PHASE 7h).** The language is
  migrating to a strongly typed model where `any` is the only dynamic type, and
  the first step is a signature rule: a `fn` or lambda whose parameter or return
  type is not written out is now an error on every compile, and the message
  names `any` as the escape for a value that must stay dynamic. A file that
  predates the rule opts out once, in its leading comment block, with
  `// oskel: loose-types`; the marker is per file and the import path honors the
  module's own answer, so `std` and the test corpus migrate one file at a time
  (BACKLOG item 43). `--loose-types` compiles one run without the rule, and
  `--strict-types` (now accepted by `oskel` as well as `oskelc`/`oskel build`)
  ignores the marker so CI can count what is left.
- **The declared types travel with the proto (PHASE 7h).** The AOT backend and
  the JIT consume a `Bytecode`, never the AST, so an annotation the compiler
  erased was invisible to both: the JIT re-derives types with a dataflow pass
  and only reaches the leaf `nil`/`bool`/`int` subset, and the AOT backend had
  no type at all. A proto now carries `paramTypes`/`returnType` as `TypeDesc`
  (name, nullability, union alternatives) and `.oskc` v4 writes the table, so a
  backend can specialize on the contract the source declared. The code is
  unchanged -- the VM ignores the table, so VM/AOT/WASM parity is by
  construction -- an empty name means "unknown" rather than `any`, and the table
  is a hint a backend must still prove before specializing. Annotated locals and
  the first fast paths that consume the table are the next slice (BACKLOG item
  42).
- **`std.clib`: the C error surface (PHASE 7f.12).** `errno` is
  `#define errno (*__errno_location ())`, not a symbol, so no `extern "C"`
  declaration can reach it and a binding generator has nothing to emit.
  `std.clib` bridges it: `errno()` reads the calling thread's slot,
  `setErrno(code)` writes it (the direction an Oskel callback needs to report a
  failure to C), `errorText(code)` copies the host's `strerror` message into a
  string, and the Linux `E*` constants name the reason. The four bytes move
  through a `buffer(4)` with `memcpy`, because `loadByte`/`storeByte` never take
  an opaque `ptr`. The accessor is the Linux one (glibc and musl), so the module
  is a recorded host requirement: `oskel build` refuses freestanding,
  WebAssembly, macOS and Windows by name with exit 65 instead of an unresolved
  libc symbol, and `--mode hosted` links it. `tests/native_build_clib.oskl` runs
  on the VM and as a hosted binary and compares the two byte for byte; the four
  refusals are `build_clib_{freestanding,wasm,macos,windows}_error`. The
  macOS/Windows modules stay open (BACKLOG item 41).
- **The Windows own linker loads `.tls` (PHASE 10.3b.4b).** A C object compiled
  by MSVC carries its thread-local initial data in `.tls`; it now travels in the
  PE `.rdata`, and when the input defines `_tls_used` the optional header's TLS
  directory (index 9) points at that 40-byte `IMAGE_TLS_DIRECTORY`. `_tls_index`
  and the raw block come from the ordinary `ADDR64` relocations, so
  `oskelld`/`--link-object` accepts a thread-local C object. The `.CRT$XL*`
  callback sections are concatenated in name order and bounded by the
  linker-defined `__xl_a`/`__xl_z`, so `_tls_used`'s callbacks resolve.
  `link_pe_test` pins the directory, the `_tls_used` fields, the `.tls` bytes
  and the callback array.
- **WebAssembly host imports for the transcendentals and `pcall` (PHASE 9).**
  `pow`, `sin`, `cos`, `tan`, `log` and `exp` now bind to `oskel.*` imports, so
  `std.math` runs on WebAssembly instead of failing when the host has no
  transcendental instruction; the host's `Math` and the VM's libm agree to
  one ulp, so the fixture pins exact values and bounds the rest. `pcall` is a
  host trampoline: `oskel.fail`
  throws the runtime error to the host, which invokes the exported
  `__oskel_invoke` inside a `try` and rebuilds the error value, so only the
  tried call unwinds. The host surface is reusable: `hosts/wasm/oskel_host.mjs`
  runs in any JavaScript runtime, `hosts/wasm/browser.html` is a browser demo
  and `hosts/wasm/wasi.mjs` maps the streams and clocks onto
  `wasi_snapshot_preview1`. New fixtures: `build_wasm_math_builtins`,
  `build_wasm_pcall`, `build_wasm_pcall_fatal`, `build_wasm_wasi_host` and
  `build_wasm_pcall_wasi`.
- **`std.thread`: real OS threads (PHASE 15.1).** `thread.start` runs a
  closure on a new OS thread that shares the program's heap and global table;
  there is no global interpreter lock, so two workers execute in parallel.
  `Thread.join` returns the worker's value (or an `error` value when it raised),
  `Mutex` serializes a critical section, and `Channel` passes values between
  workers. The VM forks itself per worker so registers and frames are private,
  reference counts are atomic, deferred destruction is thread-local, and the
  cycle collector stays quiescent while workers run, reclaiming worker-created
  cycles after the last join. `tests/87_std_thread.oskl` covers captured
  locals, shared globals, nested workers, errors, bounded and unbounded
  channels. Freestanding and WASM still reject the module with a dedicated
  message and exit 65.
- **`std.thread` hosted AOT base (PHASE 15.2a).** `oskel build --mode hosted`
  seeds `threadStart`, `threadJoin`, `threadIsAlive`, `threadCurrentId`,
  `threadSleep` and `threadYield`. A worker gets its own arena, keeps the
  program's global table and returns its result through the thread record;
  POSIX uses `pthread_create` and Windows `CreateThread`. The argument array
  is snapshotted at start, a worker-created value survives the join, and a
  worker can start another worker. At that slice `Mutex` and `Channel` were
  explicit unsupported stubs (Mutex landed in 15.2b, Channel remains 15.2c), so
  importing the module built the base API without pretending the
  synchronization surface existed. Covered by `tests/native_build_thread.oskl`,
  which compares the hosted binary with the VM byte for byte.
- **`std.thread` hosted AOT `Mutex` (PHASE 15.2b).** `oskel build --mode
  hosted` now backs `mutexCreate`, `mutexLock` and `mutexUnlock` with a host
  primitive (`pthread_mutex_t` on POSIX, an `SRWLOCK` on Windows), so
  `Mutex.lock`, `unlock` and `with` serialize workers exactly as the VM does.
  Because `Mutex.with` catches a raised body through `pcall`, the hosted
  `pcall` handler moved from a shared hidden global to a thread-local key
  (`pthread_key_create`/`TlsAlloc`); two workers can catch errors concurrently
  without overwriting each other's handler. A forged mutex id is rejected
  against the record's magic word instead of dereferenced. `Channel` remains
  the PHASE 15.2c stub. Covered by `tests/native_build_thread_mutex.oskl`,
  which compares the hosted binary with the VM byte for byte, and by
  `tests/native_build_thread_pcall.oskl`, where four workers raise and catch at
  the same time.
- **Dedicated refusals for `std.internal.net`.** The socket binding is
  `extern "C"` over the host C library, so the compiler now records it as a
  *host requirement* (`HostRequirements::sockets`, and `kOskcNeedsSockets` in a
  `.oskc` header) and a destination that cannot carry it says so by module
  name: `--mode freestanding` reports "std.internal.net requires a hosted
  binary; add '--mode hosted'", WebAssembly reports "is unavailable on
  WebAssembly; sockets need a host", and Windows reports "has no Windows binding
  yet (Winsock is BACKLOG 6 item 40)". All three exit 65 and write no binary,
  where the build used to fail on whichever libc symbol the lowerer reached
  first ("symbol 'close' cannot be resolved"), which read like a typo. The mode
  is not switched automatically, and the `.oskc` path applies the same gate.
  Covered by `oskel.build_net_{freestanding,wasm,windows}_error` and
  `oskelc.oskc_net_requirement`.
- **`std.mem`: safe memory buffers (PHASE 14.1).** `Buffer(n)` owns a
  fixed-size byte allocation, `Span` is a non-owning view returned by
  `Buffer.slice`, and `CString` wraps a NUL-terminated value with a known
  length. A `ByteView` trait gives both `Buffer` and `Span` the typed
  `u8`/`i8`/`u16LE`/`u16BE`/.../`i64BE` accessors, `bytes`, `toString`, `copy`
  and `fill`; `Buffer` adds `copyFrom`. Every accessor names its endianness and
  every index is bounds-checked. `close` is idempotent and a byte access after
  close is a runtime error. There is no pointer arithmetic and no
  `Buffer.wrap(rawPtr)`: the opaque FFI handle stays the only way to reach C
  memory, so the VM, the AOT backend and WebAssembly keep the same semantics.
  The module is pure Oskel over `buffer`, `loadByte`, `storeByte`, `cstring`,
  `cstr`, `byteLen` and `free`; `tests/139_std_mem.oskl` covers the VM
  (including the error paths through `pcall`), and `tests/native_build_mem.oskl`
  is shared by the AOT and WASM parity tests.
- **The Windows own linker loads `.pdata`/`.xdata` (PHASE 10.3b.4b).** A C
  object compiled by MSVC carries its unwind tables as `.pdata`/`.xdata`; they
  now travel in the PE `.rdata` and the optional header's exception directory
  (index 3) points at the `.pdata` RVA and size, so `oskelld`/`--link-object`
  accepts such an object instead of rejecting it. A `.tls` input is still
  rejected; emitting the AOT's own unwind data and TLS is future work.
  `link_pe_test` pins the directory and the `.pdata` bytes.
- **`std.ui.List`.** A vertical string list built on the shared `Component`
  base. `List(items, selected, onSelect)` keeps a single selected index (`-1`
  for none), selects the row under a click and moves the selection with the
  arrow keys while focused, reporting every change through `onSelect(index)`.
  Selected and hovered rows paint a background rectangle, and `withRowHeight`,
  `withSize` and `withStyle` adjust the geometry and colours. It is pure Oskel
  over the portable surface, so it works inside a `Scroll` and runs unchanged on
  the VM, `oskel build` and WebAssembly; covered by `tests/native_build_ui.oskl`
  and `tests/cxxbind/skia_ui_test.oskl`.
- **`std.ui.Slider`.** A horizontal integer slider built on the shared
  `Component` base. `Slider(min, max, value, onChange)` clamps the initial value
  to the range, a click or drag maps the pointer to a value and calls
  `onChange(value)`, and the arrow keys adjust the focused slider through
  `adjustFocused`. `withStep(step)` snaps pointer positions and key adjustments
  to a grid while keeping both range ends reachable, and `withStyle` sets the
  track, filled-range and thumb colours. It emits track, fill and thumb `rect`
  commands plus the usual focus ring, so the VM, `oskel build` and the Skia
  backend run the same widget; covered by `tests/native_build_ui.oskl` and
  `tests/cxxbind/skia_ui_test.oskl`.
- **`std.http`, the HTTP/1.1 message module.** Building, parsing and
  serializing the text a request or a response is made of: `Request(method, url)`
  classifies an absolute URL, an origin-form target, `*` or an authority
  (`CONNECT`), keeps `scheme`/`host`/`port`/`target` and emits the wire form with
  `Host` and `Content-Length` added only when the message has no explicit one;
  `Response(status, body)` fills the reason phrase from
  `std.http.status.statusText`; `parseRequest`/`parseResponse` read a message
  split at the first blank line (CRLF or a bare LF) and keep the body verbatim,
  with `tryParse*` returning `{ok, value, error}`. Header lists are arrays of
  `{name, value}` compared case-insensitively, so `Set-Cookie` repeats survive
  and `setHeader` replaces in place. It is the message half of HTTP and opens no
  socket, so it runs identically on the VM, under `oskel build` and on
  WebAssembly (`tests/85_std_http.oskl`, `tests/native_build_http.oskl`); a
  transport and TLS stay in BACKLOG §6 item 40.

- **Hosted POSIX TCP sockets (`std.internal.net`).** The first socket slice is a
  thin `extern "C"` binding for IPv4 TCP: `tcpSocket`, `ipv4Address`,
  `addressPort`, `localPort`, `bindIPv4`, `connectIPv4`, `listenIPv4`,
  `sendAll`, `recvExact`, `shutdown` and `closeSocket`. The development VM
  resolves the symbols through libc and `oskel build --mode hosted` links them
  through the host C library; freestanding, WebAssembly and Windows remain
  unsupported and are documented as such. The loopback fixture
  `tests/131_net_sockets.oskl` runs on the VM and as a hosted AOT binary with no
  external network or thread.

- **The async event loop (PHASE 11.2.6c).** The scheduler no longer spins on
  `clock()`: a task publishes its deadline (`sleep`) or the descriptor it is
  waiting on before it yields, the drain loop parks the whole process in a host
  wait hook until the earliest deadline or the first readable descriptor, and
  then re-checks. A sleeping task therefore costs no CPU -- the step count
  `__oskel_async_steps` shows a handful of steps where a spinning loop ran tens
  of thousands. The hook is one compiler-private builtin, `$wait(fds,
  timeoutMs)`, so the timer and I/O readiness are the same call, and
  `awaitReady(f, timeoutMs)` exposes the I/O half: it waits until the descriptor
  behind a handle is readable and reports whether it became ready. The VM parks
  with `poll` on POSIX and `WaitForMultipleObjects` on Windows; a generated
  image parks with `poll(2)` on Linux in both the freestanding and the hosted
  mode, spins on its monotonic clock for the timer on Windows and bare metal
  (where a descriptor set is a dedicated runtime error), and a WebAssembly
  module keeps the previous `clock()` loop. Covered by
  `tests/73_async_event_loop.oskl` on the VM and
  `tests/native_build_async_event_loop.oskl` on the compiled binary, which also
  drives `awaitReady` through a real file handle.

- **Async lambdas, Future chaining and combinators (PHASE 11.2.6a).** `async`
  before a lambda (`async (x: int) => ...`) makes the body its own async
  context, so `await`, `spawn` and `yield` work inside it while a non-async
  lambda still rejects `await`. `future.then(cb)` and `future.catch(cb)` chain
  a synchronous or async callback, flatten a returned `Future`, and propagate
  or recover from an error value. `joinAll(futures)` awaits every future in
  order and returns its results, `allFutures` is the alias, and `race` returns
  the first settled value. The short names `join` and `all` stay available for
  `std.path` and `std.collections`. Covered by `tests/127_async_surface.oskl`
  on the VM, the AOT binary and the WASM module.

- **`oskelp test <filter>`.** A positional, case-sensitive substring selects
  tests by file path or `@Test` name; a filter that matches a file path selects
  every `@Test` in it, and a file without `@Test` is one whole-program test
  selected by its path. The summary reports `N filtered out`, a filter that
  matches nothing exits `0`, and `--native` filters the same way. Covered by
  `tests/run_oskelp_case.cmake`.
- **`oskelp bench [<filter>]`.** Runs the ordinary programs under `benches/`
  and reports the best wall-clock time of `--iterations` runs (default one),
  with the same case-sensitive path filter as `test`, `--native` timing the
  compiled binary and a non-zero exit reporting `FAILED` before the command
  exits `101`. There is no `@Bench` annotation and no compiler change; the
  harness times the process and a benchmark can use `clock()` for a tighter
  measurement. Covered by `tests/run_oskelp_case.cmake`, including the
  workspace and native paths.
- **`asm fn` inline assembly (PHASE 13).** A module-level declaration
  `asm fn name(params): ret { mnemonic operands; ... }` binds a native function
  whose body is a target-neutral list of x86-64 instructions, parsed by the
  front end and assembled by the AOT backend through the existing `CodeGen`
  primitives. The first slice is straight-line, GPR-only and supports `mov`,
  `add`/`sub`/`and`/`or`/`xor`/`cmp`, `shl`/`shr`, `lea`, `push`/`pop`,
  `syscall`, `nop`, `hlt`, `cli`/`sti`/`cld`, `iretq`, `int`, `in`/`out`,
  `cpuid` and `rdtsc`; the compiler rejects a floating-point/struct/callback
  parameter or return, and the assembler rejects an unknown mnemonic,
  register, operand shape or a displacement/immediate that does not fit its
  field with exit 65. The VM seeds a trap that reports the native-only
  limitation, and the WebAssembly backend rejects a used declaration; an unused
  one is harmless on both. `.oskc` is now version 3 and round-trips the bodies.
  `tests/native_build_asm.oskl`, `tests/asm_privileged.oskl`,
  `tests/asm_bad_mnemonic.oskl`, `tests/asm_vm_trap.cmake`,
  `tests/asm_wasm_reject.cmake` and the cross-platform
  `tests/check/asm_*.oskl` cover it.

- **`std.test`, an explicit test framework.** `run` registers a root suite,
  `suite` nests one, `test` declares a case, and
  `beforeAll`/`afterAll`/`beforeEach`/`afterEach` provide the lifecycle hooks.
  The assertions (`assertTrue`, `assertFalse`, `assertEqual`,
  `assertNotEqual`, `assertNil`, `assertNotNil`, `assertContains`,
  `assertNotContains`, `assertPanics` and `fail`) catch each case with `pcall`,
  so one failure does not stop the others; the runner prints
  `suite::case ... ok/FAILED` and exits `1` when anything failed. It is written
  in pure Oskel over the portable primitive surface, so it needs no annotation
  processor and behaves identically on the VM and under `oskel build`.
  Covered by `tests/std_test.oskl`, the expected-failure fixture
  `tests/std_test_failure.oskl` and the VM/AOT parity fixture
  `tests/native_build_std_test.oskl`.
- **The benchmark suite compares against Rust, Go and Java.** The four
  programs of `benchmarks/` existed for C, CPython, Node, Lua and LuaJIT; they
  now also exist as `*.rs` (`rustc -O`), `*.go` (`go build`) and `*.java`
  (`javac` + `java`), each printing the checksum the runner verifies against the
  VM before it times anything. A column whose toolchain is missing is absent
  from the table, like a missing `lua`, so the suite still runs with `cc` alone.
  `docs/benchmarks.md` is regenerated with the three columns.

- **`std.url.hostPort` and `std.url.defaultPort`.** A URL's `host:port` text
  with the scheme's default port applied (`https` 443, `ftp` 21, ...), so a
  client connects without repeating the table. Both take URL text or a map
  `parse` returned, the explicit port wins over the default, an IPv6 host is
  bracketed only when a port follows (so the text feeds
  `std.net.splitHostPort`) and a URL with no host yields `nil`. The table
  itself lives in `std.net.defaultPort`, so `std.url` imports `std.net` one way;
  `std.net` imports nothing, so the pair cannot cycle. Covered by
  `tests/75_std_url.oskl` and the VM/AOT/WASM fixture
  `tests/native_build_url.oskl`.
- **Async cancellation and a cooperative timer (PHASE 11.2.5b).** `cancel(f)` and
  `f.cancel()` retire a task and report whether it was still pending. A task can
  be cancelled while it has not started or while it is suspended on another
  future; the future then settles with `error("async task cancelled")`, so
  `await` observes the value and the cancellation is not reported as an
  unhandled rejection. `sleep(ms)` is an `async fn` that yields until `clock()`
  reaches its deadline, so it keeps the other ready tasks running (it burns CPU
  because there is no event loop yet). Both are ordinary Oskel in the generated
  scheduler prelude, so the VM, the AOT binary and the WASM module agree by
  construction. Covered by `tests/71_async_cancel.oskl`,
  `tests/126_async_sleep.oskl` and `tests/native_build_async_cancel.oskl`.
- **`std.net`, the network address module.** IPv4 as an `int` in
  `0..4294967295`, IPv6 as eight groups (RFC 5952 output, `::` and an embedded
  IPv4 tail on input), CIDR blocks (netmask, network/broadcast address,
  membership), `host:port` text with bracketed IPv6, canonical host names, the
  RFC 1918/4193 classification and the default port per scheme. It is the text
  half of networking and opens no socket: sockets, DNS and HTTP/TLS stay out and
  are recorded in BACKLOG §6 item 40. Pure Oskel over the portable primitive
  surface, so the VM, `oskel build` and WebAssembly agree byte for byte
  (`tests/138_std_net.oskl`, `tests/native_build_net.oskl`).
- **User-defined annotations.** `@interface Name { field: type = default; ... }`
  declares an annotation for the module; `@Name(field = value, ...)` before a
  top-level `fn`, `async fn`, `native fn`, `struct`, `class` or `enum` attaches
  it. The parser validates each use against the declaration: unknown field,
  duplicate field, missing required field, non-constant value and wrong type
  are compile errors. Both the declaration and its uses are compile-time
  metadata, so the bytecode is identical with and without annotations and the
  VM and the AOT backend agree. `@MustUse` keeps its built-in semantics and the name
  `MustUse` is reserved; `interface` is the keyword of the PHASE 12.1
  interface declaration. Covered by
  `tests/83_annotations.oskl` and `tests/compiler_test.cpp` (`testAnnotations`).
- **`@Test` and a Cargo-style test harness.** `@Test` marks a top-level function
  with no parameters and a `void` (or omitted) return type as a test entry
  point; `Test` is reserved like `MustUse`. `oskelc --list-tests` (and
  `oskel --list-tests`) exposes the names to tooling, and `oskelp test` runs
  each function in its own process, reports `file::test ... ok/FAILED`, and
  keeps the whole-file contract for files without `@Test`. The generated runner
  is ordinary Oskel, so the VM and `--native` compile the same call. Covered by
  `tests/compiler_test.cpp` (`testTestAttribute`) and the `oskelp.end_to_end`
  CTest.
- **UI scrolling and images.** `std.ui` adds `Scroll(viewport, child)`, a
  clipped vertical viewport with `offset`, `scrollBy`, `scrollTo` and a
  configurable wheel `step`, and `Image(source, width, height)`, a bitmap that
  the renderer loads and scales. The display list gains `clip`, `clipEnd` and
  `image` commands; the Skia backend saves and restores the canvas around a
  clip and caches decoded images by path. `std.ui.window` maps
  `SDL_EVENT_MOUSE_WHEEL` to the deepest `Scroll` under the pointer. The
  VM/AOT fixture covers scrolling, clipping and the image command, and
  `tests/cxxbind/skia_ui_test.oskl` checks the clipped pixels and a decoded
  `pixel.png`; `tests/sdl_bindings.oskl` pins the wheel event offsets.
- **UI scrollbars.** A `Scroll` whose content overflows now paints a vertical
  track and a proportional thumb as ordinary `rect` commands inside its clip.
  The thumb darkens on hover and while pressed, a track click pages towards the
  pointer, and dragging the thumb maps its travel onto the offset range; the
  drag continues after the pointer leaves the viewport. `withScrollbar(false)`
  hides the bar, and the new `pointerDrag(root, x, y)` helper lets the window
  loop lay the tree out while dragging. Pure Oskel over the portable surface,
  covered by `tests/native_build_ui.oskl` on the VM and AOT and by
  `tests/cxxbind/skia_ui_test.oskl` for the rendered track, thumb and pressed
  colours.
- **UI `Component` base class.** Every `std.ui` widget now extends
  `Component`, which owns the frame, the `hover`/`pressed`/`focus` state and
  the no-op layout, hit-test and pointer defaults. A subclass overrides only
  its measurement, drawing and child traversal, so a new widget no longer
  repeats the same fields and helpers. The base stays display-list only: it
  never paints, listens for events or knows a backend. `Widget` remains the
  compile-time contract and `Interactive` is unchanged. Covered by
  `tests/native_build_ui.oskl` on the VM and AOT.
- **UI interaction and layout.** `std.ui` now wraps text at word boundaries
  (`Text(...).withWrap()`), tracks keyboard focus (`focusNext`,
  `focusPrevious`, `clearFocus`, `activateFocused`) and ships a single-line
  `TextField` with a caret, `onChange`, `onSubmit`, Backspace/Delete and arrow
  editing. `std.ui.window` maps Tab, Return, Space, Backspace, Delete and the
  arrow keys to the focused widget, feeds SDL text input into the field, and
  recreates its raster surface, texture and pixel buffer together when
  `SDL_EVENT_WINDOW_RESIZED` changes the viewport. Focused buttons and
  checkboxes draw a border through the new `focus` display-list command. The
  VM/AOT fixture `tests/native_build_ui.oskl` covers wrapping, focus traversal
  and text editing, and `tests/cxxbind/skia_window_test.oskl` covers resizing
  the frame target.
- **`cstrAt(handle, offset)`.** Reads a C pointer stored in a `cstring`/buffer
  and copies the NUL-terminated string it names, so an SDL event's
  `SDL_TextInputEvent.text` reaches Oskel in both engines. The VM builtin and
  the x86-64 AOT emitter are covered by `tests/sdl_bindings.oskl`; the SDL text
  input bindings (`SDL_StartTextInput`, `SDL_StopTextInput`) are generated from
  `bindings/sdl/sdl3_subset.h`.
- **Prefix and postfix `++`/`--`.** Both forms work on variables, indexes and
  members, yield the old value for the postfix form and the new value for the
  prefix one, and respect `let`/`const` immutability. They lower to the existing
  `GET`, `ADD`/`SUB` and `SET` sequence, so the VM, AOT and WASM backends agree
  without a new opcode. Covered by `tests/81_incdec.oskl`, the error fixtures
  under `tests/errors/incdec_*.oskl`, the VM/AOT parity fixture
  `tests/native_build_compound_ops.oskl` and the WASM parity fixture
  `tests/native_build_wasm.oskl`.

### Changed

- **PHASE 7 (the AOT backend) is closed.** The `7f` entry of
  `DEVELOPMENT.md` still described the struct, callback and variadic shapes as
  pending, which 7f.7 through 7f.13 had already landed, and the phase summary
  still read "in progress". Both now say done, and the one shape that genuinely
  cannot cross the boundary -- a struct in the *fixed prefix* of a C variadic --
  is recorded as 7f.14 with a pinned refusal
  (`tests/errors/variadic_struct_prefix.oskl`), so the phase closes on a
  documented gap instead of an open question. Nothing the language could do
  before changed; the entry was wrong about what was left.
- **The examples and most of the test corpus now spell out their types.** The
  migration to the signature rule (BACKLOG §43) moved from `std` to the rest of
  the repo: the eleven runnable examples (`calc`, `full`, `tui_editor`, the
  closures/collections tours, `fibonacci`, `wordcount`, `mandelbrot`, the
  module and math-import demos) and the ledger project no longer carry a
  `// oskel: loose-types` marker, and neither do the suites whose signatures
  were already typed except for their callbacks -- `map`/`filter`/`sorted`
  lambdas now say `x: any`, which is what a generic callback takes. The marker
  count fell from 243 files to 115 in that pass and to 42 in the follow-up,
  which typed the rest of the corpus: the control-flow, error, class,
  interface, stdlib-wrapper and `native_build_*` parity suites, the
  namespace/package trees, and the fifteen core language suites
  (`functions`, `collections`, `operators`, `scope`, `constants`, `lambdas`,
  `closure_scopes`, `cycles`, `switch`, `defer`, `types`, `nullability`,
  `structs`, `native_fn`, `variadic`), whose signatures now say what their
  bodies prove -- `fact` and `fib` return `int`, `sign` and `classify` return
  `string`, a closure factory returns `function` or `map`, and a `void`
  helper says so. No suite of the legacy corpus carries a marker any more.
  What is left is the `tests/errors`, `tests/check` and `strict_types`
  fixtures (loose on purpose), and the UI stack, which needs the SDL3/Skia
  runtime to compile.
  `examples/calc.oskl` also gained a real fix on the way: `power` takes the `double` exponent the parser produces and
  `applyBinary` rejects a fractional one instead of truncating it silently.

- **The AOT arena is handed back when a frame cannot leak it.** The arena the
  native backend allocates from is a bump allocator that never reclaimed, so a
  long-running binary grew without bound: three million temporaries in a loop
  peaked at 114 MB against the VM's 10 MB. A proto now saves the arena cursor
  in a frame slot and rewinds it on return when nothing it allocates can
  outlive the frame -- it does not publish (`SETGLOBAL`, `SETUPVAL`, `CLOSURE`,
  `SETTABLE`) and every call targets a builtin that does not retain its
  arguments. The returned value is checked by tag at run time, so a string,
  array or map built in the frame is never freed. A handler that builds and
  discards temporaries drops from 35 MB to 10.6 MB for 400k strings; a proto
  that does not qualify emits the same code as before. A value that reaches a
  global or a caller still grows the arena, which is what a collector would
  reclaim and what BACKLOG §6 tracks.

- **The AOT backend inlines the hot integer operations.** Every `ADD`, `SUB`,
  `MUL` and comparison was a call into a runtime helper that dispatched on the
  operand tags, and every global read was a call too, so a `while` loop spent
  six calls per iteration on work that is one instruction each. The emitter now
  tests both tags inline and emits the wrapping `add`/`sub`/`imul` (or the
  signed `cmp` plus `setcc`) directly, falling back to the helper only for a
  pair that is not `int`/`int` -- floats, string and array concatenation, the
  mixed-type promotion and the operand-type message all still live there.
  `GETGLOBAL`/`SETGLOBAL` load and store the 16-byte slot off the global base
  instead of calling `oskel_global_get`/`_set` (a read that can observe an
  unset slot keeps the checked helper), and `JMP_IF_FALSE`/`JMP_IF_TRUE` inline
  the three-case truthiness rule. `benchmarks/fib.oskl` drops from 48.7 ms to
  27.8 ms and `arrays.oskl` from 12.1 ms to 9.0 ms against the same C baseline;
  `tests/native_build_int_fast_path.oskl` pins both halves against the VM,
  including the wrapping arithmetic and the pairs the helper still owns.

- **A bound method call allocates nothing in the WebAssembly backend.** The
  module bound a cell and a closure for `xs.push(i)` on every iteration, the
  shape the native binary stopped doing, so `benchmarks/arrays.oskl` spent about
  a third of its time on the binding. The method helpers now take the receiver
  as a parameter instead of reading it out of the closure's captured cell, and
  the same `fusedMemberCalls` analysis the AOT backend uses -- now shared
  through `include/native/lower.h` -- pairs the `GETTABLE` with the `CALL` that
  consumes it and hands the body `(window, argc, recvTag, recvPayload)`
  directly. A member that is not a method (`arr.length()`) still takes the
  ordinary call path with the same error, and a method read as a value
  (`var f = xs.push`) still binds a closure, so `xs.push == xs.push` stays
  `false`. `benchmarks/arrays.oskl` goes from 58.1 ms to 49.1 ms on the module
  against 12 ms for the binary and 115 ms for the VM, and a module using all
  four method families grows by 309 bytes.

- Raised the VM call-depth default from 2000 to 100000. Interpreted frames live
  on the heap, so the guard is a runaway-recursion backstop rather than a small
  fixed stack limit; `tests/82_deep_recursion.oskl` pins a 5000-deep call.
  Calls that re-enter the VM through C++ (`pcall`, a sort comparator or an FFI
  callback) keep a separate 1000-level guard so they cannot overflow the host
  stack.

- **The language has an icon, and every package ships it.** `assets/make-icons.py`
  (standard library only) renders one piece of geometry -- a white ring and an
  amber dot on a deep-blue badge -- into the PNG set, the Windows `.ico`, the
  macOS `.icns`, a vector mark and the editor's assets, and `--check` re-renders
  them so a hand-edited file fails the new `icons` CTest on every runner. On
  Windows, `packaging/windows/oskel.rc.in` embeds the `.ico` in all six
  executables (resource id 1) and CMake installs it to `bin`, so Explorer, the
  taskbar, the installer wizard, the uninstall entry and the `.oskl`
  association all show the mark. On Linux the `.deb` and `.rpm` install
  `oskel.png` and `text-x-oskel.png` at seven sizes under the hicolor theme plus
  `packaging/linux/oskel.xml`, which gives `.oskl` the `text/x-oskel` type (the
  `.deb` carries the `update-mime-database`/`gtk-update-icon-cache` triggers so
  a hand-built package refreshes both caches). macOS ships the `.icns` beside
  the standard library in the `.pkg` and the `.dmg`. The VS Code extension gains
  the marketplace icon, the language icon and a file icon theme, so a `.oskl`
  file carries the mark in the explorer. The setup wizard, the Start-menu
  entries, the uninstaller and `Software\Classes\Oskel.Source\DefaultIcon` now
  name the installed `bin\oskel.ico` instead of `oskel.exe,0` -- an executable
  that carried no icon resource, so Windows drew the generic application icon.

### Fixed

- **Windows hosted callbacks through the own linker.** The callback thunk
  allocates its executable page with `VirtualAlloc` and flips it with
  `VirtualProtect`/`FlushInstructionCache`, but `pe_link.cpp` did not map those
  three kernel32 imports, so `oskel build --mode hosted --linker own` failed with
  "undefined symbol 'VirtualProtect' has no known import DLL". They are in the
  kernel32 table now, and `oskel.build_hosted_own_windows_callback` builds and
  runs the nested-callback fixture through the own linker on Windows.
- **Skia text drew nothing on modern releases.** A default-constructed
  `SkFont` has no typeface, so every `std.ui` text command produced no pixels
  and `measureText` returned zero. `skia_facade.h` now installs the platform
  default family once (DirectWrite, CoreText or fontconfig/FreeType) on every
  `Font` and in `measureText`; `tests/cxxbind/skia_test.oskl` asserts a positive
  advance and dark pixels from `drawText`.
- **The GC stress job timed out on an AOT parity fixture.** `build_binary.cmake`
  runs the script in the VM first, to capture the output the native image must
  reproduce, so `oskel.build_binary_11_cycles` and
  `oskel.build_binary_47_deep_container_teardown` are as quadratic under
  `OSKEL_GC_STRESS` as the VM tests the label was added for. Only the VM
  variants carried `gc-stress-slow`, so the job ran the `47` build and stopped
  at its 1500 s timeout; both build variants now carry the label too.
- **A Windows image faulted instead of exiting 70 when `$wait` refused a
  descriptor set.** The builtin collects up to 64 descriptors in a stack frame
  before it calls the wait helper, and that frame was 536 bytes -- 8 mod 16 --
  so every call it made ran with `rsp` misaligned by 8 for the Win64 ABI. The
  refusal itself printed, then the fail sink's `ExitProcess` faulted inside
  kernel32 (`0xC0000005`, exit 1): an access violation where the documented
  runtime-error exit is 70. The frame is 528 bytes now, the smallest multiple of
  16 that holds the 512-byte buffer at its 8-byte offset. The same audit found
  `sbAppendEscaped` -- the helper `repr` uses for escapes -- with a 40-byte
  frame and the same defect; it is 48 bytes now. The descriptor gap itself is
  closed by the Windows wait binding above: `tests/73_async_event_loop.oskl`
  passes on Windows and is registered in `oskel_aot_parity_fixtures`.
- **The tree did not build with `OSKEL_WERROR=ON` after the unwind fields
  landed.** `FunctionUnwind` gained `pushed`/`pushOffsets`, but the three
  aggregate initializers in `lower.cpp` and the two link tests still supplied
  only five members, so GCC rejected them with
  `-Werror=missing-field-initializers`. They now initialize both vectors
  explicitly.
- **`len(range)` overflowed where `.length` saturated.** The AOT `len` builtin
  took the exclusive branch straight to the result, skipping the saturation
  check, so `len(-9223372036854775807..9223372036854775807)` returned `-2` in a
  compiled binary while the VM returned `INT64_MAX`. Both paths now share the
  unsigned saturation, and `tests/44_range_length.oskl` is registered as an AOT
  fixture, which is what would have caught it.
- **A class field error named no class and no field.** The AOT backend failed an
  unknown field assignment with a fixed `class instance has no such field`,
  while the VM words `class '<Type>' has no field '<name>'`; the message is
  observable through `pcall`, so `tests/58_classes.oskl` and
  `tests/61_class_field_typo.oskl` failed on the binary. The thunk now builds
  the message from the class name in the map header and the field name, so the
  two engines word it identically.
- **The AOT parity list covered a fraction of the suite.** A sweep of the 108
  scripts that no CMake target named found 96 that already agreed with the VM
  (and the three divergences above). 95 of them are now registered through
  `oskel_aot_parity_fixtures`, so every `tests/*.oskl` fixture that compiles is
  gated on both engines. The ninety-sixth, `73_async_event_loop`, agreed on
  Linux and not on Windows -- it waits on a descriptor set, which the Windows
  AOT runtime reports as unsupported because it binds the timer only -- so it
  stays a VM test until that half exists (a Windows image reaching the path now
  exits 70 and reports the gap instead of faulting, but it still cannot print
  the answer the VM prints: BACKLOG §6 item 44). The
  thirteen that are deliberately absent are named in `docs/BACKLOG.md` §19 #1.

- **A callback with a stack argument read its first eightbyte as a pointer.**
  The VM's callback stub copied the caller's stack argument area with
  `mov rsi, [rbp+16]`, which loads the first value rather than its address; a
  class-MEMORY struct whose first field was a small integer made the stub read
  from that integer and crash. It now uses `lea rsi, [rbp+16]`, so a MEMORY
  struct parameter and a spilled scalar both copy the real argument area.
- **`examples/full.oskl` builds for the native target again.** Its cycle
  section declared the two closures in the order that makes the first one read
  `b` before `b` exists as a local, so the compiler resolved the read to a
  global the chunk never assigns and `oskel build` refused the file with
  `global 'b' is read but never assigned` while the VM ran it (the closures were
  never called). Declaring `b` first and assigning the closure afterwards makes
  the capture a real upvalue cell, which is what the section claims to
  demonstrate -- a genuine `a -> b -> a` cycle for the collector. The new
  `oskel.build_examples` test builds every example for the native target, so an
  example the AOT backend cannot compile fails the suite instead of shipping.
  Where a target genuinely cannot build one -- the freestanding Windows image
  has no command line, so `args()` is refused there (PHASE 10.3b) -- the guard
  pins that refusal, message and exit code included, instead of skipping the
  example, and fails once the gap closes.

- **The `tui_editor` example no longer calls the language Jolt.** Two comments
  in `examples/tui_editor.oskl` still used the old name, so a reader of the
  example saw a language that does not exist; `grep -ri jolt` now finds nothing
  in the tree.

- **An unknown type name names the imports that should have provided it.** The
  parse-time annotation check runs before an `import` is resolved, so a type
  that a module was expected to declare was reported as
  `unknown type name, found 'Dog'` -- the symptom, not the cause -- even when
  the real error was `module 'mod.Dog' not found` or a syntax error in
  `broken.oskl`. The message now carries what the pre-scan probed
  (`this file imports: mod.Dog`) and, when a probe could not parse its module,
  that module's own file, line and reason (`probing the import failed at
  ./broken.oskl:2: expected ';' or '}' after the struct field, found ','`). The
  three probes keep the error they used to swallow for exactly this purpose;
  the compiler still reports it normally when it loads the module.
  `tests/run_import_diagnostic_case.cmake` pins both messages and the working
  import, which stays silent.
- **A typed single-parameter lambda did not parse.** `x => ...` and
  `(x: int) => ...` were lambdas, but `x: int => ...` -- the form the strict-mode
  error recommends when a parameter needs a type -- was read as an expression and
  rejected with `expected ')' after the arguments`. `atLambda` only looked for an
  identifier directly before `=>`, so the annotation hid the arrow. The single
  and parenthesized forms now share `skipLambdaAnnotation`, and the bare form
  accepts an annotation and a `rest...` marker. `tests/09_lambdas.oskl` covers
  both spellings.
- **The Windows clock had the system timer's resolution.** `clock()` and the
  async park read `GetTickCount64`, whose tick is 10..16 ms, so a park that was
  meant to wake at the nearest deadline woke late, several deadlines came due at
  once and the drain ran them in queue order: `oskel.build_binary_async_event_loop`
  printed `deadline order false` on Windows while the VM, parked in `poll(2)`,
  was exact. Both now read `QueryPerformanceCounter`, so the park and the
  deadline comparison share one high-resolution tick.

- **The async drain ran the head of the queue instead of the due task.** The
  loop asked whether *any* ready task had come due and then ran the first one,
  so with deadlines spawned in descending order every wake-up burned a step on
  a task that was still sleeping: four sleepers cost 39 steps against 19 in
  spawn order. The drain now picks the first task whose deadline has passed,
  and the running task's own deadline and descriptors reach the park window,
  so a `sleep` inside the running task parks instead of spinning.
  `tests/73_async_event_loop.oskl` and
  `tests/native_build_async_event_loop.oskl` assert both orders cost the same.

- **A C callback's returned pointer stays valid after the callback returns.** A
  `cstring`/`ptr` return (or a `cstring`/`ptr` field of a returned struct) stored
  a pointer into the temporary `Value` the callback produced. The development
  engine now retains that value in the `CallbackObj`, matching the AOT backend's
  arena copy, so C may keep the pointer.

- **`std.internal.net` builds the correct `sockaddr_in` on macOS.** BSD puts
  `sin_len` at byte 0 and `sin_family` at byte 1, while Linux puts the family at
  byte 0; the binding always wrote the Linux layout, so `bind` and `connect`
  failed on macOS. `ipv4Address` now selects the layout from `platform()`, and
  `tests/131_net_sockets.oskl` asserts the platform-specific family bytes.

- **A C function can no longer mutate an Oskel string through a `cstring`
  argument.** The VM passed `asStr().c_str()` directly, so a C callee that wrote
  through the pointer changed the Oskel string; the AOT thunk already
  materialised a NUL-terminated copy in the arena. The VM now copies each
  string into a per-call buffer, including a `cstring` field of a by-value
  struct and a string in a C variadic.
  `tests/vm_test.cpp::testExternMutatesAStringCopy` and
  `tests/native_build_extern_hosted.oskl` pin the behaviour.

- **`panic` reports its argument's text on every engine.** `panic` prints what
  the VM's `toString()` prints: a string is its bytes, an error value is its
  message, and any other value its `str` form. The AOT emitter converted only a
  string argument and fell back to the static word `panic` for everything else,
  so `panic(error("boom"))` printed `panic` in a native binary; the WASM emitter
  had the same gap. Both now convert through `str`/`toStr` before failing, so the
  compiled wording starts with the interpreter's.
  `tests/native_build_runtime_error_messages.oskl` pins the non-fatal shapes
  through `pcall` on the VM and the binary, and
  `tests/native_build_panic_message.oskl` pins the fatal wording on the VM, a
  native binary (`oskel.build_panic_message`) and a WASM module
  (`oskel.build_wasm_panic_message`, which needed `WASM_EXPECTED_EXIT` and
  `WASM_EXPECTED_MESSAGE` in `tests/wasm_case.cmake`).

## [0.4.0] - 2026-11-30

### Added

- **Real suspension at `await` (PHASE 11.2.3a/11.2.3b).** A body with `await`
  or `yield` is now split into a resumable state machine instead of one eager
  step: every local is boxed in a one-element array so a closure created before
  the `await` keeps sharing the binding, the step reserves an eight-register
  scratch window, and a pending `await` spills the live registers and the
  boxed locals into the task frame, publishes `pc` and returns a `suspended`
  status. The `pc` dispatch restores them, writes the settled value into the
  await's own result register and resumes. `yield` uses the same path and
  resumes with nil. No new opcode and no backend change, so the VM, the AOT
  binary and WASM share one implementation. Because the resume point is an
  instruction offset, loops (`while`/`for`/`for-in`), `switch`, `defer`, `try`
  and a ternary branch may all contain an `await`, with `break`, `continue` and
  `return` working across it; `try`'s error path wraps the error in a `done`
  status so the scheduler never reads it as a status map. Covered by
  `tests/129_async_suspend.oskl` (straight-line and `if`) and
  `tests/130_async_suspend_b.oskl` (loops, `switch`, `defer`, `try`, ternary,
  captures) on the VM and by
  `oskel.build_binary_async_suspend{,_b}`/`oskel.build_wasm_async_suspend{,_b}`.
  The 11.2.2 scheduler fixture's interleaving order changes to FIFO
  (`start 1,start 2,end 1,end 2`).

- **Top-level `await` (PHASE 11.2.4a).** A script or module may await directly
  at its top level; the chunk is not an `async fn`, but the scheduler helpers
  are globals, so the same drain applies. A non-async function or lambda nested
  in an async function now correctly rejects `await` (the async context no
  longer leaks into a nested body). `tests/72_async_top_level.oskl`,
  `tests/native_build_async_top_level.oskl` (VM/AOT/WASM) and
  `tests/errors/async_await_nested_fn.oskl` pin it. See `docs/language.md` §4.9.
- **Deadlock and unhandled-rejection diagnostics (PHASE 11.2.4b).** The
  generated scheduler now tracks live tasks and rejected futures. When the
  ready queue empties, `__oskel_async_finish` scans the task registry: a task
  still waiting on a pending future reports `async deadlock: task '<name>' is
  waiting on a pending Future that cannot run` instead of hanging, and a future
  that settled with an error and was never awaited reports
  `async: unhandled rejection: <err>`. `await` marks a future handled before it
  reads the payload, so a handled rejection stays quiet. Covered by
  `tests/errors/async_deadlock.oskl`,
  `tests/errors/async_unhandled_rejection.oskl` and
  `tests/124_async_errors.oskl`.

- **Runtime `Future` tag (PHASE 11.2.5).** The future factory tags the map as
  class `Future`, so `type(f)` is `"Future"` even after the static type is
  erased to `any`. The protocol fields moved to private `$state`/`$value`/
  `$error`/`$task`/`$waiters`/`$handled` keys; the scheduler reaches them
  through `__oskel_async_get`/`__oskel_async_set` and `compileAwait` uses the
  constant keys, while ordinary `state`/`value`/`error` members are absent.
  Indexing a tagged future is rejected as a class-instance error on the VM,
  the AOT binary and WASM; the AOT and WASM index helpers now check the
  class-name word, closing a parity gap for every class instance. Covered by
  `tests/124_async_errors.oskl`, the VM/AOT/WASM scheduler fixture and
  `tests/errors/async_future_any_index.oskl`.

- **SQLite3 (`std.sqlite`).** A `Database`/`Statement` wrapper over the C
  API: positional `?` parameters, `exec`/`run`/`query`, transactions,
  step-by-step statements, and TEXT/NULL/BLOB round trips. The C declarations
  are generated by `bindgen` from `bindings/sqlite/sqlite3_subset.h` into
  `std/internal/sqlite_bindings.oskl`; `sqlite.bindgen` compares the whole
  generated file. The VM links SQLite3 when CMake finds it
  (`find_package(SQLite3)`, `OSKEL_ENABLE_SQLITE`), a native binary uses
  `oskel build --mode hosted --link-lib sqlite3`, and the freestanding image
  rejects a used symbol with exit 65 and no binary. `tests/80_std_sqlite.oskl`
  is the VM/AOT-hosted fixture, `oskel.build_hosted_sqlite` compares both
  outputs and `oskel.build_sqlite_freestanding` pins the rejection. See
  `docs/sqlite.md`.
- **A complete accounting project: `examples/ledger`.** Scaffolded with
  `oskelp new` and built from the standard library alone, it posts balanced
  journal entries against a chart of accounts and prints a trial balance, an
  income statement and a balance sheet. Amounts are `std.decimal` values scaled
  to cents, the ledger persists as JSON and exchanges its journal as CSV, and
  the command line is `std.cli` with `std.log` diagnostics and optional
  `std.terminal` colour. `oskelp run`, `oskelp test` and `oskelp build` drive
  it; `oskelp.example_ledger` runs the VM and native trial balances byte for
  byte.
- **`std.csv`: RFC 4180 parsing and serialization.** `parse`/`parseWith` read
  records as arrays of field strings, with quoted fields, doubled quotes,
  embedded delimiters and newlines, and `\r\n`/`\n`/`\r` separators;
  `stringify`/`stringifyWith` write the same shape back with the quoting a
  round trip needs. `tryParse`/`tryParseWith`/`isValid` report malformed input
  (an unterminated quoted field, a character after a closing quote) as a value
  with its line and column instead of aborting, and `toMaps`/`fromMaps`
  convert between records and header-keyed maps. The module is pure Oskel over
  the portable primitive surface, and `stringify` assembles its output with
  `std.io.StringWriter` so a large table stays linear. The VM, `oskel build`
  and WebAssembly agree byte for byte; `tests/135_std_csv.oskl` and
  `tests/native_build_csv.oskl` are the fixtures. See `docs/language.md`
  §12.19.
- **A compiled binary names the position of a runtime error (PHASE 7g.3).**
  `oskel build app.oskl` now reports `oskel: app.oskl:12: <message>` instead of
  a bare `oskel: <message>`, so a failure in the generated program is locatable
  without a debugger — the last gap between the VM and the AOT backend on
  debuggability. The lowering publishes the source line into a hidden global
  before each instruction runs, deduplicated per line change and always
  republished at a jump target, because a fall-through path can skip the store
  that published and an `if` inside a loop would otherwise report a stale line.
  The source path travels in the `.oskc` chunk (image format v2), so a build
  from an image emits the same bytes as a build from the source and
  `oskc_parity` stays exact. `--no-source-positions` drops the store and the
  path and reproduces the pre-7g.3 freestanding image byte for byte.
- **Seven application modules in the standard library.** `std.hash` (SHA-256,
  SHA-1, HMAC-SHA256, CRC-32 and a constant-time comparison), `std.uuid`
  (v4/v5, parsing and formatting), `std.url` (RFC 3986 parsing, resolution,
  percent codecs and query strings), `std.cli` (flags, typed options, lists,
  positionals and help), `std.log` (levels, fields, child loggers and a sink),
  `std.semver` (SemVer precedence and npm-style ranges) and `std.terminal`
  (SGR/OSC 8 styling, stripping and visible length). Each is plain Oskel over
  the portable primitive surface, so the VM, `oskel build` and WebAssembly
  agree byte for byte; each has a VM test and a shared AOT/WASM fixture.
- **A benchmark suite in `benchmarks/`.** Four programs -- an empty one, naive
  `fib(30)`, an array of 200 000 integers and a 5 000-part `join`/`split` --
  written once per language and compared against the VM's output byte for byte
  before anything is timed. `python3 benchmarks/run.py` measures Oskel four ways
  (the VM with and without its JIT, the freestanding binary `oskel build` emits
  and the WebAssembly module) against C, CPython, Node, Lua 5.4 and LuaJIT, and
  writes a Markdown table with the median whole-process time, the environment
  and the runtimes. It found two real defects on the first run: the AOT and
  WASM `join` allocate quadratically (`docs/BACKLOG.md` §6 item 36) and the WASM
  host harness truncated an address above 2 GiB (item 37, fixed here).
  `docs/benchmarks.md` is the recorded run; the suite is not in CI, because it
  needs `cc`, `node`, `lua` and `luajit` and a timing test on a shared runner is
  a flaky test.
- **`std.ui` adds a checkbox widget.** `ui.Checkbox(label, checked, onChange)`
  measures as a 16 px box plus the label, paints the box in its normal, hover
  and pressed shades, fills an inner square when checked, and calls
  `onChange(checked)` after a click toggles the state. The widget is Oskel over
  the portable primitive surface, so the VM and `oskel build` share the same
  layout, display list and pointer behavior; `native_build_ui.oskl` and the
  Skia fixtures pin the toggle, the cancellation on an outside release and the
  checked/unchecked pixels.
- **A macOS image carries its own ad-hoc code signature (PHASE 10.3d.3).** The
  Mach-O linker now closes the executable with an `LC_CODE_SIGNATURE` over a
  `CS_SuperBlob` holding a SHA-256 CodeDirectory and an empty requirements blob,
  the pair `ld64.lld` writes when it signs off-macOS. An unsigned image cannot
  start on arm64 macOS, and on both architectures the signature is what lets
  the kernel map a page executable. The gap was hidden by the test suite: the
  macOS end-to-end case re-signed the image with `codesign --force --sign -`
  before running it, so the linker never had to sign. It now runs `codesign
  --verify --strict`, which recomputes every page hash and rejects one that does
  not match. `native/codesign.h` is standalone (no engine code), `sha256` is
  pinned against three FIPS 180-4 vectors, and `testCodeSignature` re-derives
  every page hash from the finished file on every host, since a hash taken over
  a stale buffer is invisible to a structural parse. ARM64 remains open.
- **The async scheduler (PHASE 11.2.2): pending futures, `spawn`, `yield`.**
  Calling an `async fn` now returns a pending `Future` and enqueues its task;
  `spawn f()` enqueues explicitly, `yield()` lets the other ready tasks run,
  and `await` drains the queue when the future is pending before reading the
  result. A script drains its queue before exiting, so `async fn main` runs
  without a top-level `await`. The factory/step split and the scheduler are
  ordinary Oskel over maps and arrays, so the VM, `oskel build` and WASM agree
  and no opcode or builtin is added. The body is still one eager step in
  11.2.2; the 11.2.3 entry above replaces it with real suspension for every
  construct that can contain an `await`, and top-level `await` is 11.2.4. Covered
  by `tests/125_async_scheduler.oskl`,
  `tests/native_build_async_scheduler.oskl` and the
  `tests/errors/async_{spawn_outside,yield_outside,spawn_non_future}.oskl`
  diagnostics.
- **The release SDK bundles SDL3 and Skia.** `std.ui` and `std.ui.window` no
  longer depend on libraries the user installs. The artifacts workflow builds a
  shared SDL3 and a static Skia with vcpkg, links the static archive into
  `libskia_shim`, and every archive, `.deb`/`.rpm`, `.pkg`/`.dmg` and Windows
  installer ships both under `lib/oskel/ui`. The installed engine finds them
  through its executable-relative lookup, so `import std.ui.window` works with
  no `OSKEL_UI_LIBDIR`, `LD_PRELOAD` or `--link-lib`. A source build gets the
  same pair with `tools/prepare_ui_deps.py`; the `install_stdlib` test runs the
  real shim from the installed tree. The Windows and macOS artifacts now build
  the UI backend instead of silently omitting it.
- **The Skia and SDL3 end-to-end tests run on Windows and macOS.** `cxxbind.skia`
  now registers wherever CMake finds Skia, not only on Linux: the VM half runs
  on every platform, and the hosted x86-64 half builds and runs on Linux,
  Windows and Intel macOS. `oskel.build_hosted_sdl` follows the same rule, so a
  Windows or macOS regression in the FFI or the UI linker no longer hides
  behind a Linux-only test. The harness passes `CC`, copies the Windows import
  libraries and uses the platform's executable suffix, `NUL` and `otool -L`
  instead of assuming POSIX. The artifacts matrix adds `oskel-macos-x64` on the
  Intel runner, so that hosted half runs in CI; the vcpkg cache key now includes
  the runner architecture, and only the arm64 job builds the macOS installers.
- **`oskelp` supports multi-member workspaces.** A root `oskel.toml` with a
  `[workspace] members = [...]` table shares one `oskel.lock`, one
  `.oskel/deps` and one `target/` across every member. `build`, `check` and
  `test` cover all members at the virtual root; `run`, `add`, `remove` and
  `publish` require one member and accept `--package`/`-p`, falling back to the
  invoked member or the only member. Members may path-depend on each other, a
  registry requirement that names a member is rejected, and members stay out of
  the lockfile. A root package is itself a member and the default target.
  Duplicate names, missing member manifests and nested workspaces are rejected
  at load time. `tests/oskelp_test.cpp` and `tests/run_oskelp_case.cmake` cover
  the loader, the resolver and the CLI.

- **`async fn`, `await` and `Future` (PHASE 11.1).** A call to an async function
  returns a `Future`; `await` yields its payload, and the declared return type
  is the payload type (`async fn f(): int` returns `Future<int>`). `await` is
  only valid inside an `async fn` (a lambda and the top level are rejected), an
  `async fn init` is rejected, and a replacement for an async method must be
  async too. The body runs eagerly in this phase: a future is a plain map
  `{state, value, error}`, so the feature adds no opcode and no builtin and the
  VM, the AOT backend and the WASM backend agree by construction. A pending
  future has no producer yet, and awaiting one is a runtime error. This is the
  PHASE 11.1 surface, not a scheduler: `await` never suspends. The 11.2.2
  entry above adds the pending futures, `spawn` and `yield`; the 11.2.3 entry
  adds real suspension for every construct that can contain an `await`.
  A `join`, `then`/`catch` chaining and an async lambda are still open. Covered by
  `tests/65_async.oskl`, `tests/119_async_modules.oskl`, the `oskel.build_binary_async`
  and `oskel.build_wasm_async` fixtures and the `tests/errors/async_*.oskl`
  diagnostics.
- **The macOS own linker closes a hosted Mach-O executable (PHASE 10.3d).**
  `linkMachOExecutable` parses the `MH_OBJECT` and emits a non-PIE
  `MH_EXECUTE` with `__TEXT`/`__DATA`/`__LINKEDIT`, `LC_MAIN`,
  `LC_LOAD_DYLINKER`, `LC_LOAD_DYLIB` (libSystem), `LC_SYMTAB`,
  `LC_DYSYMTAB` and `LC_DYLD_INFO_ONLY`. A call import becomes a `__stubs`
  entry and a non-lazy `__got` bind; `__const` is carried through.
  `link_macho_test` pins the container on every host and
  `oskel.build_hosted_own_macos` runs the image on `macos-15-intel` (x86-64); the
  arm64 runner checks the `file` type only.
- **`oskelp` resolves the latest release and inspects registry updates.**
  `oskelp add <name>` without `--version` writes a caret requirement for the
  highest published release (a prerelease-only package needs an explicit
  version), `oskelp outdated` prints the compatible and latest registry
  versions, and `oskelp update <name> --precise <version>` pins one registry
  version, failing when it is missing or outside the manifest requirement.
  `tests/oskelp_test.cpp` and `tests/run_oskelp_case.cmake` pin the behavior.
- **`oskelint`, the linter.** A fifth binary reports suspicious but legal code.
  The first rule, `builtin-shadow`, warns when a declaration (`var`, `let`,
  `const`, `fn`, `struct`, `enum`, a parameter, a lambda parameter or a
  `for ... in` variable) replaces a builtin; a bodyless declaration reports its
  name but not its parameters, which bind nothing. Shadowing is legal — the
  standard library re-exports its own builtins with `let time = time;` — so the
  check belongs in a tool and not in the compiler, which must accept every
  program the language defines and must stay clear of the builtin names. The
  re-export idiom is deliberately silent, and the rule reads the builtin names
  from the engine (`VM::globals()` after `registerBuiltins`) instead of keeping
  a second list that would drift. A lint warning exits 0. See
  `docs/oskelint.md`.

- **`oskelp yank` withdraws a published version without deleting it.**
  `oskelp yank <name> --version <version>` writes a `.yanked` marker in the
  registry entry; `add`, `update` and `outdated` skip the version, while a
  lockfile that already pins it keeps building. `--precise` refuses a yanked
  version instead of silently choosing another, and `--undo` clears the marker.
  Both directions are idempotent. `tests/oskelp_test.cpp` and
  `tests/run_oskelp_case.cmake` cover the resolver, the lockfile exception and
  the CLI.

### Changed

- **`std.ui` widgets are classes (breaking).** The lowercase widget
  constructors are gone. `Window`, `Column`, `Row`, `Padding`, `Spacer`, `Text`,
  `Button` and `Checkbox` are classes, and each owns its `measure`, `place`,
  `collect`, `hitTest` and pointer-state methods through the `Widget` contract;
  `Button` and `Checkbox` also implement `Interactive.activate`. `Text` exposes
  `withColor`, and `Button` exposes `withStyle`/`withStates`, replacing
  `textColor`, `buttonStyle` and `buttonStates`. A widget no longer carries a
  `kind`: use `type(node)` (`"Checkbox"`, `"Button"`, ...). `layout`,
  `commands`, `layoutWith` and the pointer functions keep their names, and the
  display list still uses `kind` because it is the backend protocol. Classes
  desugar to maps with a method table, so the VM and `oskel build` stay in step;
  `native_build_ui.oskl` and the Skia fixtures cover both engines.
- **`Future` is opaque to the type checker (PHASE 11.2.1).** Indexing,
  slicing, iterating and reading or assigning a member on a `Future`-typed
  value are compile errors, so user code cannot read or forge the
  `state`/`value`/`error` protocol that `await` owns. A local alias, a
  parameter and a returned future keep the type. A future is still a map at run
  time, but PHASE 11.2.5 tags it as class `Future` and moves the protocol to
  private `$`-prefixed keys, so an `any`-erased value cannot index it and has no
  ordinary `state`/`value`/`error` members. `tests/errors/async_future_*.oskl`
  pin every rejected form.
- **`oskel build` map lookups are O(1) (BACKLOG §6 item 6).** The AOT map kept
  an insertion-ordered entries array and `mapFind` scanned it, so a loop over a
  large map was O(n²) where the VM used an `unordered_map`. The map header now
  carries a lazily built open-addressing index (FNV-1a, linear probing): built
  by the first lookup above eight entries, kept in step by every append, and
  dropped by `delete`/`clear`. The entries stay the only source of truth — the
  index is trusted only while its recorded count matches the map's length, so a
  stale index costs a rebuild and never a wrong answer. 120k lookups over 300
  keys measure 0.006s against 0.053s for the scan.
  `tests/native_build_map_index.oskl` pins the parity with the VM byte for
  byte.
- **The test suite runs under `OSKEL_GC_STRESS` in CI (BACKLOG §20 item 7).**
  A `gc-stress` job builds with `-DOSKEL_GC_STRESS=ON`, where the collector runs
  at every safe point instead of only when enough objects were allocated, so a
  root the collector forgets shows up as a failure instead of surviving until a
  sanitizer run. Two fixtures build ~200k objects one at a time
  (`tests/11_cycles.oskl`, `tests/47_deep_container_teardown.oskl`); a
  collection per safe point is quadratic in the object count there and each
  takes minutes, so both carry the `gc-stress-slow` label and the job runs
  `ctest -LE gc-stress-slow` — 520 of 522 tests in 21s. The label is applied
  unconditionally, so renaming a fixture breaks every configure rather than
  only the stress job.
- **The assignment rule is one function (BACKLOG §3 item 1).** `checkAssignable`
  carried its own copy of the union cases — a per-member recursion plus the
  `nil` and nullable probes — next to `assignError`'s plain path, so a change in
  one could be missed in the other. `assignError` now covers unions by
  recursing through itself and `checkAssignable` only reports its verdict. The
  nullable hint is a single helper, so the plain form (`use 'int?'`) and the
  union form (`add '| nil' or '?'`) cannot drift apart.
  `testAssignmentErrorsAreSpecific` pins both hints and both union directions,
  including the union-to-union and nullable-union cases that must still
  compile.

### Fixed

- **A bound method call no longer allocates in the native binary.** `xs.push(i)`
  compiles to a member read plus a `CALL`, and the member read built an
  `AotClosure` over a fresh heap cell before every call: ~44 ns of allocation
  per call -- more than the push itself -- and unbounded arena growth in a loop.
  The lowerer now recognises the pair (`GETTABLE` with a constant name whose
  result the next `CALL` consumes) and hands the receiver, the name, the count
  and the argument window to `oskel_bound_call`, which resolves the name through
  the same comparisons `oskel_member_get` uses and calls the method body with a
  stack-built `self`. Nothing is bound, nothing is allocated, and the member's
  value still behaves as before: a member that is not a method goes to
  `oskel_call` (so `arr.length()` reports the same "cannot call a value of type
  'int'"), a missing member reports the same message, and a method *read* as a
  value (`var p = xs.push`) still binds a closure, so `xs.push == xs.push`
  stays `false` as in the VM. `benchmarks/arrays.oskl` drops from 20.9 ms to
  12.5 ms (200 000 pushes), and the 5 000-call loop in
  `tests/native_build_bound_call.oskl` runs the same as the VM;
  `oskel.build_binary_bound_call` compares every method of the four families
  with the VM byte for byte. `docs/BACKLOG.md` §6 item 35.
- **`join` is linear in the AOT and WebAssembly backends.** Both built the
  result by concatenating the accumulator with one item at a time, and a
  concatenation allocates a fresh string, so joining n parts allocated O(n^2)
  bytes: a 20 000-part `join` cost 2.5 s and ~2 GB in the native binary and 22 s
  in the WebAssembly module, against 22 ms in the VM, whose `join` is a linear
  `std::string`. The binary now appends each rendered part to an
  `AotStringBuilder` (its growth doubles the block) and the module renders every
  part once, totals the bytes and copies into one allocation, rejecting a result
  past the 32-bit address space instead of wrapping its length. At 20 000 parts
  the binary takes 6.0 ms -- faster than Node, Lua and CPython, and 3.8x faster
  than the VM -- and the module 44.8 ms; `benchmarks/strings.oskl` runs that size
  on every engine, and `tests/native_build_join_large.oskl` pins the result, the
  separator shapes and a 20 MB join against the VM on both backends
  (`docs/BACKLOG.md` §6 item 36).
- **The WebAssembly host harness no longer mangles an address above 2 GiB.**
  The JS API hands an `i32` parameter over as a signed number, so once the arena
  passed 2 GiB the `ptr` the module passed to `oskel.write` arrived negative and
  `new Uint8Array` rejected it with `RangeError: Start offset -232277628 ...`,
  which looked like a broken module. A 20 000-part `join`, whose arena passes
  2 GiB, now prints the same line as the VM and the native binary.
  `tests/run_wasm.cjs` masks the three parameters.
- **String iteration is linear and works on both engines (BACKLOG §6 items 7
  and 10).** `for c in s` was O(n^2) everywhere: the VM rebuilt the whole
  character vector on every turn and the AOT step called `utf8CharAt`, which
  scans from byte 0 each time; only the WASM backend already stepped a byte
  offset. The cursor is now a byte offset in the VM and in AOT too — each step
  reads the lead byte and skips its continuation bytes — so 200 000 characters
  went from 17s to 9ms on the VM and from 24s to 9ms in the binary, and the
  1M-character loop that used to hang runs in 217ms and 37ms. Combined with the
  arena growth above, the 40 000-character loop that used to die with
  `oskel: out of memory` under `oskel build` now completes. The cursor is
  internal to the compiler, so no program observes the change, and `nil` still
  means "start at the first byte". `tests/native_build_string_iteration.oskl`
  is the first test of string iteration at all: it pins ASCII, multibyte,
  empty, `break` and the `arr.push(c)` non-aliasing case against the VM byte
  for byte.

- **The AOT arena no longer stops at 1 MiB.** A compiled binary mapped one fixed
  region at entry and never grew it, so a program that allocated more than that
  -- ten thousand `arr.push` calls, a twenty-thousand-part `join`, a map with
  thirty thousand keys -- died with `oskel: out of memory` while the VM ran the
  same source. `oskel_alloc` now maps a fresh chunk when the current one cannot
  satisfy the request (`mmap` on freestanding Linux, `VirtualAlloc` on
  freestanding Windows, `malloc` in the hosted modes) and retries; the
  exhausted chunk is abandoned, because a bump region has no free, so peak
  memory is the sum of the chunks rather than a hard ceiling. The allocator's
  register contract is now explicit and enforced: it clobbers only `rax` and the
  `r10`/`r11` scratch pair, which is what the emitted helpers are written
  against -- string concatenation reads an operand out of `rsi` after the
  allocation, so the growth path saves the caller-saved registers instead of
  corrupting them. `tests/native_build_arena_growth.oskl` allocates ~8 MiB
  across an array, a concatenation loop and a map and is compared with the VM on
  the freestanding image, on the hosted image (`oskel.build_hosted_own_*`) and
  on Windows. Bare metal has no page allocator, so its `.bss` region stays the
  ceiling and the allocator keeps reporting `out of memory` there.

- **A failed union assignment names the union, not one of its members.** When a
  value of type `int | string` did not fit a plain target, the diagnostic
  reported the last member the union probe tried — `cannot assign 'string' to
  'int'` — pointing at a type the caller never wrote at that site. It now
  reports `cannot assign 'int | string' to 'int'`. The rejection is decided by
  the unified `assignError` (see Changed), so a union that fails reports the
  same shape a plain assignment would.
- **A malformed `struct`/`class`/`enum` declaration is now reported at the
  declaration.** `parseProgram` registers type names in a prescan so a literal
  or annotation written before the declaration still parses, but it took any
  `struct`/`class`/`enum` followed by an identifier as a declaration without
  checking for the `{`. A malformed declaration was therefore skipped, and a
  *use* written before it failed instead: `let v = Point { x: 1 }; struct`
  reported "expected ';' after variable declaration" at the use, several lines
  away from the real problem. `rejectMalformedTypeDeclarations()` now checks
  the `keyword Name {` shape in the same prescan pass and reports the
  declaration itself; it looks only at brace depth 0, so a declaration inside a
  block keeps its own "only allowed at the top level" message. A class's
  optional `implements A, b.C` clause is skipped before the brace is expected,
  so a valid declaration with one is not rejected by the check. The script-test
  runner accepts an optional `// expect-message:` header, so the three new
  `tests/errors/*_malformed_after_use.oskl` fixtures pin the message and not
  just the exit code.
- **Structural tests for the Mach-O and PE containers.** Each image is now
  checked field by field on every host: load-command sizes sum to `sizeofcmds`,
  segment file ranges and VM ranges are valid, `LC_MAIN` enters `__text`, the
  symbol/indirect/bind tables lie inside the file, and the PE sections, data
  directories and import descriptors are in range and terminated.
- **A test for an object created during a collection.** A `clear` that
  allocates used to have no coverage; the new case pins that the pass pins the
  garbage before clearing and leaves the new object intact.
- **A test that CRLF and CR-only sources keep token positions.** The lexer
  folds line endings before scanning; the test proves the fold never moves a
  token, which is what makes a Windows file report the same line and column.
- **A test for a repeated `GcNode::track()`.** `track()` is guarded and
  `link()` is private, so the double-link hazard was unreachable; the test
  pins the invariant (it aborts without the guard).
- **`oskel` says when the JIT is not available.** The JIT is on by default and
  fails silent (`JitCode::assign` returns false) on any host without the
  backend, so a Windows or macOS user got an interpreter with no hint. The
  engine now prints the reason once at startup, in `runChunk` and in the REPL.
- **A test for `SETUPVAL` through a null cell.** `GETUPVAL`, the failed run's
  reset and a root `RETURN` were covered; the write side was not. Removing the
  `SETUPVAL` null-cell guard segfaults the new test, so the guard is now pinned.
- **Tests for `from` outside imports and a shared `extern "C"`.** A variable
  named `from` stays an ordinary identifier beside an `import`, and two modules
  that declare the same C symbol with the same signature bind one thunk instead
  of failing. Both were uncovered behaviour; the tests pin it.
- **A `JMP` to the end of a chunk lowers.** The VM accepts a jump target of
  exactly `code.size()`: the pc passes the last instruction and the next
  dispatch falls off the end, which is an implicit `return nil`. The AOT
  lowerer rejected the same chunk with "jump target N is outside the code", so
  a chunk the VM ran had no image. Each chunk now carries one extra label,
  bound after the last instruction to publish `nil` and run the frame's
  epilogue.
- **The Mach-O linker writes the right indirect-symbol start index.** The
  indirect symbol table holds the `__stubs` block first and the `__got`
  pointers second, so `__stubs` starts at index 0 and `__got` at
  `imports.size()`. The two sections had them swapped, which made dyld resolve
  every GOT slot through the stub block: same symbol name, wrong section. A
  data import (a pcrel `X86_64_RELOC_SIGNED` reference) is now covered by
  `link_macho_test`, which is what exposed it.
- **The JIT cache is bounded.** A long REPL session created a fresh `Bytecode`
  per entry and the cache kept every one of them, plus its executable memory
  mapping, alive for as long as the session lived. `Jit` now keeps at most
  `kMaxEntries` (256) and evicts the oldest, mapping included; a proto that
  comes back is recompiled. A failed compilation is still cached, so a proto
  outside the JIT subset is analyzed once and not on every call.
- **The macOS own linker emitted a desynchronised dyld bind stream.** The
  `LC_DYLD_INFO_ONLY` bind stream wrote `0x32` where dyld expects
  `SET_SEGMENT_AND_OFFSET_ULEB` (`0x70` with the segment index in the low
  nibble, so `0x72` for `__DATA`); `0x32` is `SET_DYLIB_SPECIAL_IMM`, which
  consumes no ULEB. Every instruction after the first symbol was therefore
  decoded from the wrong offset, so the image could not bind its libSystem
  imports even though the symbol names were still present in the bytes.
  `link_macho_test` now walks the bind stream opcode by opcode -- it must reach
  `DONE` at the exact end with one `DO_BIND` per import -- so the container is
  checked on every host, not only where a Mach-O image can run.

- **`import { x } from from;` silently resolved a module named `from`.** A
  `from` keyword in the module-name or path-segment position of an `import` was
  accepted as an identifier, so `import { square } from from;` and
  `import m. from;` produced a confusing "module not found" instead of naming
  the real problem. Both positions now report `'from' is a keyword and cannot
  name a module` (or `... cannot be a module path segment`).

- **`oskelint` missed an `enum` shadow and reported a bodyless parameter.** An
  `enum len { A, B }` binds a global named `len` — the compiler accepts it and
  the builtin is replaced — but the walker never visited `EnumDeclStmt`, so the
  diagnostic was lost. The same block read an `extern "C"` declaration
  backwards: it reported the parameters, which are the C side's names and bind
  nothing in Oskel, and stayed silent on the declaration's own name, which does
  bind a global. A bodyless declaration (`extern "C"`, `native fn`) now reports
  its name and skips its parameters. Four cases in `tests/oskelint_test.cpp`
  pin the shapes.
- **`oskelp.end_to_end` aborted on Windows.** `tests/run_oskelp_case.cmake`
  checked the output with `macro(require_contains ...)`, and a macro
  substitutes its arguments textually and re-parses them: the workspace path
  `oskelp tree` prints (`D:\a\Oskel\...`) reached `string(FIND)` as an escape
  sequence and CMake aborted with "Invalid character escape '\a'" before any
  assertion ran. `require_contains`, `require_file_contains` and
  `require_file_not_contains` are `function`s now, so the value travels through
  a variable untouched. The Linux and macOS jobs were green only because their
  paths carry no backslashes.

## [0.3.0] - 2026-11-23

### Added

- **`std.os` and `std.sys`, the system surface in two halves.** `std.sys` is the
  target-independent half (`time()`/`clock()`, the `platform()` and `arch()`
  names, `exit`) and builds on every target, bare metal included. `std.os` is
  the process and filesystem half (`cwd`, `chdir` over `std.fs.dir`, `exit`) and
  is therefore not a bare-metal module. The split exists because a module built
  over a builtin that only some targets seed fails `oskel build` on the rest:
  `platform()`/`arch()` resolve to the compile-time target under `oskel build`
  and to the host on the VM, and `memSize()` stays out of `std.sys` because only
  the bare-metal target backs it. `args()` is not re-exported either, since a
  Windows freestanding image has no argv.

- **`oskelc -c` produces a portable `.oskc` bytecode image.** A compiled chunk
  can now be written to disk and loaded back, so a program ships as bytecode
  instead of source and runs on the VM or builds through the AOT backend without
  a reparse. The format is versioned and verified on load, so a truncated or
  stale image is rejected instead of executed, and `-pkg` (`.oskpkg`) is
  refused with a dedicated message rather than written wrong.

- **`std.fs` grows a streaming `File`, `copyFile` and `dir.walk`.**
  `std.fs.File` is a class module over a streaming handle (read and write
  incrementally instead of loading a whole file), owning the `ptr` the `fs*`
  builtins return and closing it exactly once; `copyFile` refuses a source equal
  to its destination instead of truncating it, and `dir.walk` returns every
  entry below a path, sorted, built in Oskel over `listDir`/`isDir` so it runs
  unchanged under `oskel build`.

- **`bindgen --abi` selects the destination ABI.** A generated module must not
  emit a shape the destination cannot marshal: `--abi system-v` emits
  struct-by-value, callbacks and variadics; `--abi win64` emits only the
  variadic; `--abi aapcs64`/`wasm` comment all three out. `--target llp64`
  implies `win64`, because that data model is Windows, and `--abi` overrides it
  when a header is generated on another host. The decision comes from
  `ffi::capabilitiesForAbi`, not from the host running the tool, so a module
  generated on Linux for Windows is correct. `tests/bindgen_test.cpp` and
  `tests/run_bindgen_target.cmake` pin the matrix.
- **`std.decimal`, Java-style arbitrary-precision decimals.** `BigDecimal`
  stores an arbitrary-precision signed unscaled integer plus an `int` scale and
  implements the Java `java.math.BigDecimal` surface: exact `add`, `subtract`
  and `multiply`; exact `divide` when the expansion terminates and
  `divide(divisor, scale, mode)` otherwise; `divideToIntegralValue`,
  `remainder`, `setScale`, `round`, `compareTo`, scale-sensitive `equals`,
  `stripTrailingZeros`, `pow`, `intValue` and `doubleValue`; and the Java
  rounding modes (`UP`, `DOWN`, `CEILING`, `FLOOR`, `HALF_UP`, `HALF_DOWN`,
  `HALF_EVEN`, `UNNECESSARY`). The class lives in the
  `std.decimal.BigDecimal` class module and the `std.decimal` facade exposes
  `decimal(value)`. It is pure Oskel, so the VM, `oskel build` and WebAssembly
  agree exactly. `tests/68_std_decimal.oskl` and
  `tests/native_build_decimal.oskl` pin the three engines.

- **`std.bytes`, the byte-string and binary-codec module.** A byte is an `int`
  in `0..255` and a byte string is an ordinary array, so no runtime type is
  added. The module provides UTF-8 `fromString`/`toString`/`byteLength`,
  `hexEncode`/`hexDecode`, standard and URL-safe Base64, fixed-width
  little-/big-endian readers and writers for 8/16/32-bit signed and unsigned
  integers, and the `concat`/`slice`/`indexOf`/`contains`/`startsWith`/
  `endsWith`/`equals`/`compare`/`reversed`/`repeat`/`isAscii` array helpers.
  Every public function validates its input and raises on an invalid byte,
  offset, digit or width; `isValid` checks without raising. The module stays on
  the portable primitive surface, so the VM, `oskel build` and WebAssembly
  agree byte for byte. `tests/67_std_bytes.oskl` and
  `tests/native_build_bytes.oskl` pin the three engines.

- **`std.ui` buttons react to the pointer.** A button now carries `hover` and
  `pressed`, and `pointerMove`/`pointerDown`/`pointerUp` update them; a release
  runs `onClick` only when it lands on the pressed button, so releasing outside
  cancels the click. `button` uses distinct blue shades, `buttonStates` exposes
  all three fills, and `buttonStyle` keeps one fill for compatibility.
  `std.ui.window` routes SDL mouse motion, press and release through the same
  primitives, and clears both states when the pointer leaves the window or the
  window loses focus. `ui.click` remains the headless press/release helper.
  `tests/native_build_ui.oskl` pins the state transitions on the VM and under
  `oskel build`.

- **VM/AOT parity for callbacks (PHASE 7f.11).** A callback may now return a
  struct by value under `oskel build`: the AOT body stages the returned map's
  fields into the C bytes and loads them into the System V return registers
  (`rax`/`rdx`/`xmm0`/`xmm1`), or copies them through the hidden `sret` pointer
  for a struct over 16 bytes, which also shifts the declared parameters one
  integer register along. A stored callback now works on the VM too: `Runtime`
  retains the `CallbackObj` and the CLI's `VM` lives until the process exits, so
  an `atexit` handler runs after the chunk returns just as it does in a native
  binary. `tests/native_build_extern_callback_struct.oskl` covers the register,
  mixed INTEGER/SSE and MEMORY shapes, and the stored/exit/struct fixtures run
  the VM with the helper preloaded and compare its output with the hosted
  binary.

- **The WebAssembly backend binds the pointer builtins (PHASE 9.6).**
  `cstring`, `buffer`, `cstr`, `byteLen`, `loadByte`, `storeByte`,
  `intToPtr`, `ptrToInt` and `free` now work in a `.wasm` module. A handle is
  the `AotPtr` layout in linear memory (`{kind, data, length, released}`), so
  `type()` reports `cstring` for a `cstring` and `ptr` for a buffer or a
  `void *`, `str`/`repr` render a `cstring` as its text (quoted for `repr`)
  and every other handle as `<ptr>`, and `free` marks the handle released
  without reclaiming the arena. The error paths use the AOT wording, but stay
  in the AOT fixture because `pcall` is still VM-only.
  `tests/native_build_wasm_pointers.oskl` is the parity fixture and
  `oskel.build_wasm_pointers` runs it.

- **The WebAssembly backend binds the range methods (PHASE 9.5).**
  `r.toArray()` materialises a range into an array (exclusive or inclusive,
  ascending or descending), `r.contains(x)` is the method form of `x in r`, and
  a range's `.length` saturates at INT64_MAX instead of wrapping negative on a
  span wider than the signed range. `contains` reuses the `in` helper, so a
  non-integer operand reports the VM's "range membership requires an integer";
  `toArray` keeps the VM's "range is too large to convert to an array" cap.
  The bound methods are receiver-capturing closures like the array, map and
  string ones. `tests/native_build_wasm_range_methods.oskl` is the WASM parity
  fixture and `oskel.build_wasm_range_methods` runs it.

- **`std.ui` accepts a renderer font metric.** `layoutWith(root, width, height,
  measure)` takes a `measure(text, size)` callback, so a backend can drive
  layout with the same advance it draws with. `layout` keeps the deterministic
  fixed `0.6 * size` advance for headless tests. `std.internal.skia_ui` exposes
  `measure`, and `std.ui.window` passes it to `layoutWith`, so widget positions
  follow Skia's real font instead of the approximation. `native_build_ui.oskl`
  pins a custom measurer on the VM and under `oskel build`.

- **The WebAssembly backend tree-shakes the runtime (PHASE 9.4).** A bound
  method is only reachable through a static member read (`a.push`, `a?.push`);
  indexing (`a[k]`) is an index, never a method. The compiler records those
  names on the proto (`Bytecode::usedMethods`) and the WASM lowering keeps a
  body only for the reachable helpers, replacing the rest with an `unreachable`
  stub and omitting the Unicode case table a program never uses. A
  `print("hello")` module drops from 60,384 to 34,179 bytes (gzip: 24,141 to
  15,473), while a program that reads `"abc".upper` keeps exactly the upper
  helper and its table. `tests/wasm_tree_shake.cmake` pins both the size and
  the VM parity.

- **`std.ui.window` presents widgets through SDL3 and Skia.** The public entry
  point opens the window, draws the `std.ui` display list into a raster Skia
  surface, copies the whole surface into one tightly packed BGRA buffer
  (`SkImage::readPixels`, one FFI call per frame), uploads it to a streaming
  `SDL_Texture`, presents the renderer, polls events and dispatches a left click
  through `ui.hitTest`. `maxFrames` bounds the loop for a headless test.
  `std.internal.sdl` now binds `SDL_Texture`, `SDL_CreateTexture`,
  `SDL_UpdateTexture` and `SDL_RenderTexture`. `tests/sdl_bindings.oskl`,
  `tests/cxxbind/skia_test.oskl` and the new
  `tests/cxxbind/skia_window_test.oskl` cover the path on the VM and the hosted
  AOT binary.

- **The UI backend bundle needs no flags.** The SDL3 and Skia libraries that a
  UI program links ship under `lib/oskel/ui` and `oskel build` finds them from
  the modules the compiler loaded, not from symbol names: it links them by
  absolute path with an rpath on Linux and macOS and copies the DLLs beside a
  Windows hosted image, so a user passes neither `--link-lib` nor
  `LD_LIBRARY_PATH`. `ui_runtime.cpp` resolves the bundle from
  `$OSKEL_UI_LIBDIR`, then the installed prefix, then the build tree, so a
  packaged engine never keeps using its build directory. SDL3 is opened lazily,
  only when a program asks for one of its symbols, so a non-UI program never
  loads it.

- **Class modules: a PascalCase module binds its class.** A module whose last
  path segment starts with an uppercase letter is a class module: it must
  export exactly one public name, the file name, and every other top-level
  name starts with `_`. `import std.io.StringReader;` now binds the class
  itself (the full path and the short name), `as` binds it under the alias, and
  `.*`/selective already bind the one export. Lowercase modules keep the
  namespace semantics, so `ns.deep.leaf.leaf()` and
  `std.io.text.splitLines(...)` are unchanged. `std.io` is split into
  `std/io/StringReader.oskl` and `std/io/StringWriter.oskl` (class modules),
  `std/io/reader.oskl`, `std/io/writer.oskl` and `std/io/text.oskl` (namespace
  modules) and the `std/io.oskl` facade; `import std.io.*` and the existing
  four import forms keep working. A parent module imported after one of its
  children now merges its public names into the namespace table instead of
  replacing it, so the facade and its submodules can be imported in either
  order. See `docs/language.md` §18.6 and `tests/module_test.cpp`.

- **The WebAssembly backend binds the string methods.** `upper`, `lower`,
  `trim`, `trimStart`, `trimEnd`, `split`, `lines`, `replace`, `replaceFirst`,
  `startsWith`, `endsWith`, `contains`, `indexOf`, `substr`, `chars`,
  `repeat`, `reversed`, `padStart` and `padEnd` now compile to `.wasm` and
  match the VM byte for byte, including the Unicode simple-case tables and
  multibyte UTF-8. `tests/native_build_string_methods.oskl` is the shared AOT
  fixture and `oskel.build_wasm_string_methods` adds the WASM run.

- **The project's own linker (`oskelld`).** `oskel build --mode hosted
  --linker own` and the standalone `oskelld <object.o> -o <out>` close the
  object `--emit-object` writes into a dynamically linked x86-64 Linux ELF
  without a C toolchain: PLT/GOT, `DT_NEEDED` libc/libm, a link-time `.dynsym`
  check and the canonical `_start` that calls `__libc_start_main`. `-L` and
  `--link-lib` select the libraries, and the SONAME is what the binary records.
  `oskelc` shares the same core, and the three paths produce byte-identical
  images. The macOS/Windows containers are PHASE 10.3.

- **The own linker links several objects and `ar` archives (PHASE 10.2).**
  `oskelld a.o b.o libfoo.a -o out` and `oskel build --linker own
  --link-object <file>` merge objects, resolve a relocation against a
  definition in any input, and pull an `ar` member in only when it defines a
  still-undefined symbol. `oskelld -r` combines the inputs into a new
  relocatable object that can be linked again. The macOS/Windows containers are
  PHASE 10.3.

- **The own linker loads `.data` and `.bss` (PHASE 10.2b).** A real GCC/Clang
  object with a string literal, an initialised global, a zero-initialised
  `.bss` global and a `.data` pointer table now links: the linker merges the
  `.text*`/`.rodata*`/`.data*`/`.bss*` sections, resolves `STT_SECTION` symbols
  and `R_X86_64_64/32/32S/PLT32/PC32/GOTPCREL*`, and puts `.data`/`.bss` in the
  RW segment. `-r` preserves `.data`/`.bss` and their relocations. TLS and the
  C++ runtime sections remain out of scope.
- **The own linker emits Windows PE32+ images (PHASE 10.3a).** `--linker own`
  on Windows parses COFF objects, merges `.text`/`.rdata`/`.data`/`.bss`,
  resolves the common x86-64 COFF relocations and builds the import table for
  the runtime's UCRT (`ucrtbase.dll`) and Windows API (`kernel32.dll`) calls.
  A generated `_start` calls `main` and `ExitProcess`; `oskelld --target
  x86_64-windows-win64` shares the path. macOS Mach-O is 10.3d.
- **Relocatable COFF links on Windows (PHASE 10.3b.1).** `oskelld -r` merges
  COFF objects into a new COFF object: defined symbols at their merged
  offsets, uniquely renamed local symbols, section symbols with aux records,
  and section-symbol relocations retargeted to the output section symbol with
  the addend adjusted. The result links with `oskelld`/`--linker own`.
- **MSVC `.lib` archives (PHASE 10.3b.2).** The Windows linker expands
  `!<arch>` inputs before parsing: it skips the first/second linker members,
  resolves `//` long names and `/N` references, strips the member's trailing
  `/`, and rejects a short import object with a dedicated message. A static
  `.lib` member links through both the direct PE path and `-r`.
- **`args()` on the Windows own linker (PHASE 10.3b.3).** The generated
  `_start` calls `msvcrt.dll`'s `__getmainargs`, then hands `(argc, argv)` to a
  `main` wrapper that moves the Microsoft x64 `rcx`/`rdx` pair into the chunk's
  `rdi`/`rsi`. The hosted `cl` path shares the wrapper, so `args()` matches the
  VM under both linkers; an argument containing a space survives as one
  element. The freestanding Windows image still rejects `args()` by name.
- **`.pdata`/`.xdata` and TLS are rejected on the own linker (PHASE 10.3b.4).**
  The COFF parser refuses a `.pdata`/`.xdata` input with a dedicated message,
  because the AOT object emits no unwind data and a C++ exception must not
  cross an Oskel frame; the PE exception directory stays zero. A `.tls` input
  is rejected too, and the PE TLS directory stays zero. `link_pe_test` pins
  both messages and both zero directories.

- **The Windows linker refuses the sections it cannot represent (PHASE
  10.3b.4).** An input carrying `.pdata`/`.xdata` (the PE exception directory)
  or `.tls` is rejected with a dedicated message instead of being linked into a
  zero-directory image: an Oskel frame has no unwind data, and the image
  defines no TLS variables, so a C++ exception must not cross it. Emitting them
  is future container work; `pcall`/`error` uses the runtime's own handler.

- **`std.io` adds in-memory text streams built on classes.** `StringReader`
  walks a string by code point (`readLine`, `read`, `readChar`, `readToken`,
  `readWhile`, `skip`, `lines`, ...); `StringWriter` accumulates chunks
  (`write`, `writeln`, `writeAll`, `writeLines`, `toString`, `clear`); and
  `splitLines`/`joinLines` are the free-function line helpers. A `StringReader`
  normalises CRLF and counts code points, so it composes with `std.strings` and
  `std.collections`. File access stays with the `readFile`/`writeFile`/
  `fileExists` builtins: the freestanding AOT backend does not seed them, so a
  module that mentions one fails `oskel build` even when the function is never
  called. Classes are maps with closures, so the VM, the AOT backend and
  WebAssembly agree; `tests/116_std_io.oskl` and `tests/native_build_io.oskl`
  prove it.

- **`std.collections` gains the missing sequence helpers.** `flatMap` maps to
  an array and flattens one level; `scan` returns the running fold, with the
  initial value as its first element; `findLast`/`findLastIndex` search from
  the end; `takeWhile`/`dropWhile` split the leading run that satisfies a
  predicate; `sliding` yields overlapping windows of a fixed size; `zipWith`
  combines two arrays element by element; and `intersperse` inserts a separator
  between elements. All of them stay on the portable primitive surface, so the
  VM, `oskel build` and the WebAssembly backend produce the same output;
  `tests/115_std_collections.oskl` and `tests/native_build_collections.oskl`
  cover the VM and the AOT/WASM parity. `scan` is documented as returning
  `len(xs) + 1` elements and `sliding` rejects a size below 1. (feat(native): add oskelld, the project's own linker)

- **The Skia bridge compiles and runs against a real Skia build.** The
  generated shim now covers text (`SkFont` + `drawString`) and one-pixel
  readback (`SkImage::readPixels`), and `skia_facade.h` selects
  `SkSurfaces::Raster` or the pre-milestone-115 `MakeRasterN32Premul` factory.
  `tests/cxxbind/skia_test.oskl` clears a surface, draws a rectangle and a
  circle, and checks the pixels; the VM and the hosted AOT binary agree.
  `tests/cxxbind/skia_ui_test.oskl` renders a widget tree and checks the window
  and button pixels. `cxxbind.skia` is opt-in with `OSKEL_SKIA_DIR` /
  `OSKEL_SKIA_LIB`, so a checkout without Skia keeps the suite green.

- **The first declarative UI layer: `std/ui.oskl`.** `window`, `column`, `row`,
  `padding`, `spacer`, `text` and `button` build a widget tree; `layout`
  attaches deterministic frames; `commands` emits a `rect`/`text` display list;
  `hitTest` returns the deepest button. The module is pure Oskel over the
  portable primitive surface, so `tests/native_build_ui.oskl` and
  `oskel.build_binary_ui` keep the VM and AOT outputs identical.
  `std/internal/skia_ui.oskl` is the Skia renderer for the display list, and
  `std.ui.window` presents it in an SDL3 window. `docs/ui.md` documents the
  widget set, layout rules, display list and the remaining limits (no input
  widgets, real font metrics or text wrapping yet).

- **`std.strings`, a text-helper module.** `import std.strings;` adds the
  free-function helpers the string methods do not express: `words`, `isBlank`,
  `countOf`, `indexOfAll`, `containsAll`, `containsAny`, `padBoth` and
  `truncate`. Every length and index is a code-point count, occurrences are
  non-overlapping, and `padBoth`/`truncate` repeat and clip their fill/ellipsis
  the way `padStart`/`padEnd` do. The module stays on the portable primitive
  surface (indexing, slicing, `len`, `for ... in`, closures, `panic`), so the VM,
  `oskel build` and the WebAssembly backend produce the same output;
  `tests/59_std_strings.oskl` covers the module on the VM and
  `tests/native_build_strings.oskl` pins the AOT and WASM parity. Case mapping
  stays with the Unicode `upper`/`lower` methods.

- **The C++ bridge now generates factories and owned class returns.**
  `bindgen --cxx` accepts an `object` of functions (emitted as a map, so
  `Surfaces.raster(...)` reads like a namespace), `sp` returns for
  `sk_sp`/`std::unique_ptr` (`.release()`), `value` returns for a C++ value
  type (`new T(result)`), `borrow` returns for a handle owned by someone else,
  and `Class&`/`const Class&` parameters that the shim dereferences. A class
  chooses `release "delete"`, `"unref"` or `"none"`, and an adopt-only class
  takes `Class(handle, owned)` so `close` releases only an owned handle. A
  class return needs an adopt-only target and `value` needs `release "delete"`;
  a ctor with `release "none"` is rejected before any file is written.
  `bindings/skia/skia.oskelbind` is the first real descriptor (surface, canvas,
  paint, rect, image); its shim needs a Skia checkout, while generation and
  `oskel -c` run on every platform. `tests/cxxbind/factory.*` exercises the VM
  and the hosted AOT binary; `tests/cxxbind/invalid_*.oskelbind` pin the
  rejection messages.

- **The bound range methods now work under `oskel build`.** `r.toArray()` and
  `r.contains(x)` used to answer "value has no such member" in a compiled
  binary, because `emitMemberGet` only knew a range's `.length`. Both are bound
  now, over the same closure-with-one-upvalue mechanism the array, map and
  string methods use: `toArray` materialises the range (half-open or closed,
  either direction) and refuses a span over ten million items with the hosted
  message, while `contains` is the method form of `x in r` and rejects a
  non-integer operand like the operator. The same change closes a `.length`
  divergence: a span wider than INT64_MAX used to wrap to `-1` in AOT, and now
  saturates at INT64_MAX in unsigned magnitude, exactly like the hosted
  `Range::length`. `tests/native_build_range_methods.oskl` compares the
  compiled binary with the VM byte for byte, the saturation and the error
  paths included (PHASE 7c.3l, BACKLOG §6 item 1).
- **A function value now renders its name under `oskel build`.** `print`,
  `repr`, `str` and string interpolation used to render every function as the
  literal `<fn>` in a compiled binary, where the VM renders `<fn add>` for a
  named function and `<native fn array.map>` for a bound method. The AOT
  closure header gained a fourth word, `display`, holding the address of a
  static `AotString` with the exact text to render, so the closure keeps its
  fixed size and the render is a plain append with no per-value allocation. The
  text is emitted once per proto (`<fn ` + the proto's name + `>`), once per
  builtin and once per `extern "C"` thunk (`<native fn ` + symbol + `>`), and
  once per bound array/map/string method (`<native fn owner.method>`). A
  closure built by a path with no name keeps the `<fn>` fallback.
  `tests/native_build_function_repr.oskl` compares the compiled binary with the
  VM byte for byte across a declared function, a lambda, a class method, a
  builtin, a `native fn`, a bound method of each family and a function nested
  in a container (BACKLOG §6 item 22).
- **WebAssembly backend (PHASE 9).** `oskel build --target
  wasm32-freestanding-wasm` emits a freestanding `.wasm` module behind the
  existing `Target` descriptor. The value model is the AOT `(tag, payload)`
  pair; arrays, maps, slicing, closures, variadics, the array/map/string
  methods and the portable builtins are lowered to ordinary WASM functions, so
  `std/json`, `std/datetime`, `std/collections`, `std/path` and the bound
  `std.math` surface agree with the VM byte for byte. The module imports only
  `oskel.write`, `oskel.exit`, `oskel.time` and `oskel.clock`; Node is the test
  host.
- **`oskelp`, the project and package manager.** A Cargo-style tool that owns
  the project instead of the language: `oskel.toml` (a strict TOML subset with
  `[package]` and path `[dependencies]`), `oskel.lock`, recursive path
  dependency resolution (cycles, duplicate names and name mismatches are
  errors), and the `new`/`init`/`build`/`run`/`check`/`test`/`clean`/`tree`
  commands. It is a standalone executable under `tools/` that drives
  `oskel`/`oskelc` as child processes, so the engine carries no project or
  dependency policy. A package lives under `src/<package>/`, imports stay
  qualified (`import pkg.mod`), and dependencies are materialised under
  `.oskel/deps/`; the compiler learns the project root through the new
  `OSKEL_MODULE_ROOT` variable, honoured by `resolverFor` for both the VM and
  the AOT backend. `oskelp test` runs every `tests/**/*.oskl` and exits 101 on a
  failure; `--native` compiles each test and runs the binary, which makes the
  suite an AOT parity check. Path and local-registry dependencies are both
  supported; a string dependency resolves from `$OSKEL_REGISTRY` (BACKLOG §20).
- **`oskelp add` and `oskelp remove`.** They edit `[dependencies]` in place
  instead of rewriting the manifest, so comments, blank lines and CRLF survive,
  then refresh `oskel.lock` and `.oskel/deps`. `add` validates the dependency's
  manifest name and optional exact `--version` before writing, so a failed add
  leaves `oskel.toml` untouched; a duplicate add is a no-op, a new version for
  the same path updates the entry, and omitting the name derives it from the
  dependency's manifest. `remove` refuses an entry that spans multiple lines
  rather than deleting a partial one. Both accept `--manifest-path`; `add`
  without `--path` writes a registry requirement instead.
- **`oskelp` registry: semver requirements, `publish` and `update`.** A string
  dependency (`utils = "^0.1.0"`) is resolved from the local registry named by
  `OSKEL_REGISTRY` (`<root>/<name>/<version>/`), with exact versions, `^`, `~`,
  comparators, wildcards and a comma/space-separated conjunction; a prerelease
  is selected only by an exact requirement for it. `oskelp publish` copies
  `oskel.toml` and `src/` into the registry and refuses to overwrite a version
  or publish a package that keeps a path dependency. `oskel.lock` records
  `registry+<name>@<version>` and a normal build keeps the pin while it
  satisfies the manifest; `oskelp update [<name>]` moves it explicitly and
  prints each change. The resolver is flat and does not backtrack, so two
  incompatible requirements for one name are reported instead of silently
  choosing one.
- **SDL3 bindings: `std/sdl.oskl`.** The standard library now binds SDL3's
  window, renderer and event surface, so a program can open a window and draw
  into it on both engines. `bindings/sdl/sdl3_subset.h` is the curated C surface
  `bindgen` translates, and the module adds the constants, the `SDL_Event`
  accessors (the union stays a 128-byte buffer, read at fixed offsets) and the
  `SDL_FRect` helpers. SDL3's float rectangles and event coordinates are
  encoded in Oskel (`storeF32`/`loadF32`), so no builtin was added and the VM
  and the AOT backend agree by construction. The development engine links SDL3
  when CMake finds it; a native binary uses
  `oskel build --mode hosted --link-lib SDL3`. `tests/sdl_bindings.oskl` runs
  headless under the dummy video driver and is also the AOT parity fixture;
  `tests/check/sdl_import.oskl` type-checks the module on every platform. See
  `docs/sdl.md`.
- **FFI: up to eight register-sized values, with stack spill.** The
  `kMaxExternArgs` bound moves from six to eight, so `SDL_ReadSurfacePixel` and
  `SDL_WriteSurfacePixel` (seven arguments) are now bound and exercised by
  `tests/sdl_bindings.oskl`. The VM's typed call lets the C++ compiler place the
  seventh and eighth GPR arguments on the stack; the AOT thunk writes them to
  the outgoing stack area (`AotThunkParam::stackOffset`), keeps all eight SSE
  registers free (`XmmScratch` moved to xmm15), and passes a register-class
  struct that no longer fits the remaining registers wholly on the stack.
  `tests/native_build_extern_many_args.oskl` pins the 7/8-argument and
  stack-struct shapes against a C helper.
- **`oskel build --link-lib <name>`.** The hosted link accepts a third-party
  library as `-l<name>`, which is what lets an `extern "C"` symbol in SDL3 (or
  any other library) resolve. The flag is repeatable, requires `--mode hosted`
  (the freestanding image has no linker), and restricts the name to letters,
  digits, `_`, `+`, `-` and `.` so it cannot inject a shell metacharacter. Both
  entry points share the parser, so `oskelc` gains it too.
- **`sort`/`sorted` now run under `oskel build`.** They were the last array
  methods the AOT backend answered with "value has no such member", and the
  only ones whose comparator is arbitrary program code: the body calls back
  through `oskel_call` from inside a bottom-up stable merge sort. The algorithm
  is stable, like the VM's `std::stable_sort`, so equal keys keep their input
  order, and it is iterative, so a large array cannot deepen the program's
  stack by log2(n) frames. Both forms sort a copy and commit only on success:
  `sort` copies the sorted block back over the receiver and returns it, while
  `sorted` leaves the receiver untouched and returns a new array. A comparator
  that raises therefore leaves the array exactly as it was, matching the VM's
  strong guarantee, and a comparator that does not return a `bool` fails with
  the same "comparator must return a bool" message. `tests/native_build_sort_methods.oskl`
  compares the compiled binary with the VM byte for byte, covering the default
  order, stability on duplicate keys, the mutating and non-mutating forms, and
  the strong guarantee (BACKLOG §6 item 1).
- **The twelve pure string methods now run under `oskel build`.** `upper`,
  `lower`, `trim`, `trimStart`, `trimEnd`, `contains`, `startsWith`,
  `endsWith`, `indexOf`, `substr`, `reversed` and `repeat` are bound on the
  AOT backend with the same semantics as the VM: Unicode simple case mapping
  through the shared `unicode_case` tables, code-point (not byte) indexing for
  `indexOf` and `substr`, and the same empty-string and negative-bound edges.
  `tests/native_build_string_methods.oskl` compares the compiled binary with
  the VM byte for byte. The methods that return a collection or call back into
  the program (`split`, `lines`, `chars`, `replace`, `replaceFirst`) still fail
  in AOT with "value has no such member" (BACKLOG §6).
- **An opaque `ptr` returned by an `extern "C"` function now builds and runs in
  the hosted AOT backend.** `ptr` was the last pointer shape PHASE 7f.6 left
  out: a `cstring`/`ptr` parameter and a `cstring` return already crossed the
  boundary, but a signature like `getenv(name: cstring): ptr` failed
  `oskel build --mode hosted` with "cannot be resolved by the AOT backend". The
  thunk now boxes the address in `rax` as an `AotPtr` of kind `Void`, the same
  handle `intToPtr` builds, so `ptrToInt` recovers the address and feeding it
  back to C works. A NULL return becomes `nil` (`type()` says `"nil"`, not
  `"ptr"`), matching the hosted engine's `wrapPointerValue`.
  `tests/native_build_extern_ptr_return.oskl` compares the binary's output with
  the VM's, and `memset` through the rebuilt handle proves the payload is the
  real address rather than a synthetic token.

### Changed

- **SDL3 and Skia are internal implementation details.** `std/sdl.oskl` moved
  to `std/internal/sdl.oskl`; the generated Skia bridge moved to
  `std/internal/skia.oskl`, and the display-list/window backends live at
  `std/internal/skia_ui.oskl` and `std/internal/skia_window.oskl`. Public code
  imports `std.ui` for widgets and `std.ui.window` for the event loop; the
  widget module stays pure and portable, so a headless `import std.ui` does not
  pull in SDL3 or Skia.

### Fixed

- **`std.decimal` integral division keeps Java's preferred scale.**
  `divideToIntegralValue` now returns `10.5 / 3` as `3.0` (scale 1) and
  `10.5 / 3.0` as `3` (scale 0), matching `java.math.BigDecimal`; a negative
  preferred scale is reduced toward zero only when the integer quotient cannot
  carry it. The values were cross-checked against OpenJDK 21 and the regression
  cases are in `tests/68_std_decimal.oskl` and the AOT/WASM fixture.

- **A direct call to a user function is checked at compile time.** A parameter
  annotation used to be erased without ever being compared to an argument, so
  `fn f(x: int) { return x; }` accepted `f("s")` and failed only when the body
  touched `x` (`unsupported operand types for '+'`), or silently produced a
  wrong value when it did not. The compiler now records each function's
  parameter list and checks the arity and every argument against its annotation
  at the call site, reusing the same assignability rule as a declaration and an
  assignment (`int` widens to `float`/`double`, `nil` fits `int?`, `any` and an
  unannotated parameter accept anything, a `...` variadic takes any number of
  extras). The check is metadata only: the emitted bytecode is unchanged, so the
  VM and `oskel build` agree byte for byte
  (`tests/native_build_call_checks.oskl`). Because a function is a first-class
  value, reassigning it (`f = (x, y) => x + y;`) or shadowing it with a local
  drops the recorded signature and the call falls back to the run-time guard,
  which is why an indirect call (`let g = f; g()`) is still checked at run time.
  The diagnostics match the native-call form: `cannot assign 'string' to 'int'
  in argument 1 of 'f'` and `f() expects 1 argument, got 0`.

- **Runtime error messages now match the VM across the AOT and WebAssembly
  backends.** A program that inspects `pcall`'s `error.message` saw a different
  sentence under `oskel build`: a string index reported `array index must be an
  integer`, a map key reported `map key must be a string`, and a non-string
  needle to `in` reported the generic `unsupported operands for 'in'` instead
  of the map, string or range membership message. Those are now worded
  identically (`string index must be an integer`, `map keys must be strings`,
  `map membership requires a string key`, `string membership requires a string
  operand`, `range membership requires an integer`), and the messages that
  quote a type or member name keep the VM's fixed words instead of a separate
  AOT wording: `cannot iterate over a value of type`, `cannot index a value of
  type`, `cannot assign to an index of a value of type`, `cannot set a field on
  a value of type`, `cannot call a value of type`, `cannot slice a value of
  type`, `len() is not defined for values of type`, `unsupported unary operator
  for type`, `unsupported operand types for`, `operator 'in' is not supported
  for` and `type ... has no member`. The file builtins name the function too
  (`fsRead() expects a file handle`, not `file handle expected`), and `$slice`
  checks the receiver before the bounds so `5[1:2]` names the receiver in both
  engines. The WebAssembly pool was aligned the same way.
  The dynamic tail is assembled too, not truncated at the fixed prefix:
  `emitTypeTailFail` appends `, got '<type>'`, `emitTypeQuoteFail` appends
  ` '<type>'` for a prefix that already names the condition, and
  `emitNoMemberFail` builds `type '<t>' has no member '<name>'`. The type name
  comes from the same table `type()` reads, so a pointer handle reports
  `cstring` or `ptr`. A builtin, method or operator that used to stop early now
  prints the VM's sentence: `free() expects a pointer, got 'int'`,
  `insert() expects an integer index, got 'string'`,
  `padStart() expects a string fill, got 'int'`, the string
  `contains`/`startsWith`/`endsWith`/`indexOf`/`split`/`replace`/
  `replaceFirst`/`substr`/`repeat` tails, the map `has`/`get`/`set`/`delete`
  key tail, and `unsupported unary operator for type 'int'`. The two-operand
  tails quote both operands too: `cannot compare 'int' with 'string'` and
  `operator 'in' is not supported for 'int' and 'int'`; `>` and `<=` swap the
  names, because the VM lowers them to `lessThan(b, a)` and its message is the
  one a program sees. The callback methods name themselves too -- `map() must
  be a function, got 'int'`, and the same for `filter`, `each`, `find`, `any`,
  `all` and `reduce` -- and only at the call, so an empty receiver still
  returns without reporting, as in the VM. The arithmetic, bitwise, shift and
  power operators name themselves too, from the selector the helper already
  receives: `unsupported operand types for '+': 'int' and 'string'`. A shift by
  a non-integer now reports that operand pair instead of the count range, which
  is what the VM does. One tail still stops at the prefix: the FFI
  struct-field name, which names a C layout field rather than a runtime value.
  `tests/native_build_runtime_error_messages.oskl` pins both halves through
  `pcall` and compares the binary's output with the VM's.

- **The standard-library docs no longer claim an AOT gap that does not exist.**
  `std/collections.oskl`, its two fixtures, `docs/language.md` §12.12 and
  `DEVELOPMENT.md` said `sort`/`sorted` and the string methods were not bound
  by the AOT backend, so `oskel build` supposedly compiled them and the binary
  then failed with `value has no such member`. Both engines bind them now
  (PHASE 7c.3i/7c.3j), and the modules stay on the portable primitive surface
  so they also run on WebAssembly, where the methods are still absent. The
  comments now say that instead of describing a retired limitation.

- **A wrong argument count now reports the same text under `oskel build` as
  in the VM.** Every guard stopped at the constant prefix, so the VM said
  `len() expects 1 argument, got 0` where the compiled binary said
  `len() expects 1 argument`, and a user function raised the bare
  `wrong number of arguments` with neither its name nor the counts. One runtime
  helper, `oskel_arity_fail(msg, len, argc)`, appends `, got N` to the constant
  prefix through the arena string builder and fails through the same dynamic
  sink as every other assembled message, so `pcall` presents it identically.
  The builtins and bound methods pass their own name and expected count, a user
  function's prologue builds `name() expects N argument(s)` (adding ` or more`
  when it is variadic) from the name it already has, and `error()` passes its
  `between 1 and 2` range. The same change fixes a second divergence: `floor`,
  `ceil`, `round`, `exp`, `log`, `pow`, `sin`, `cos` and `tan` reported a
  *type* error (`floor() expects a number argument`) when the argument *count*
  was wrong, and `int()`, `float()` and `double()` still used the prefix-only
  path. `tests/native_build_builtin_arity.oskl` now compares the message text
  itself instead of only the fact that the call fails (PHASE 7c.5b.6,
  BACKLOG §6 item 25).
- **WASM `double` formatting now matches the VM across the whole range.**
  The formatter generated up to 17 fractional digits and trimmed zeros, which
  diverged from `std::to_chars` whenever the shortest form needed rounding
  (`123456789.123`), scientific notation (`1e10`, `1e150`) or the subnormal
  boundary (`5e-324`). It now scales with a 633-entry `pow10` table, generates
  18 significant digits, rounds the 18th into the 17th, tries every shorter
  precision and re-parses the candidate, then emits the shorter of fixed and
  scientific. `parseDoubleStr` combines the fraction into one
  `mantissa / scale` division and applies the exponent with one table
  multiply/divide, so the candidate check cannot accept a value that does not
  round-trip. `tests/native_build_double_format.oskl` and
  `tests/native_build_math.oskl` pin the result against the VM.
- **Windows `lookupSymbol` now searches every loaded module.** After the
  process image, `kernel32.dll` and the CRT, `PlatformPosix::lookupSymbol`
  walks the modules the process has loaded with `CreateToolhelp32Snapshot`
  (`TH32CS_SNAPMODULE`) and resolves the name with `GetProcAddress`. A `std.sdl`
  program linked against `SDL3.dll` can now find `SDL_*` at run time; the
  Windows-only `platform_lookup_test` loads a DLL with `LoadLibrary` and
  resolves an export only that DLL provides.
- **Eight builtins read past the argument window instead of rejecting a wrong
  argument count, and `seed()` did not return `nil`.** The AOT builtins for
  `len`, `type`, `str`, `repr`, `bool`, `isError`, `ord` and `chr` never looked
  at `argc`. The argument window grows *down* from `args`, so a call with no
  argument read a slot nobody had written: `type()` returned a type name built
  from whatever was there -- `int` after a four-`int` call, `nil` before it --
  instead of raising, and a call with a second argument silently ignored it, so
  `chr(65, 1)` printed `A` where the VM raises "expects 1 argument". Each one
  now checks `argc` first and fails with the fixed prefix `X() expects 1
  argument`; `$str` shares `str`'s entry and always passes one argument, so
  interpolation and computed map keys are unaffected. Separately, `seed()`
  returned whatever the reseed helper left in `rax:rdx` rather than `nil`, so
  `print(seed(42))` failed with "cannot print this value" while the VM printed
  `nil`; the epilogue now writes the nil explicitly. The message keeps only its
  fixed prefix in AOT, the same convention `free()` and the index checks
  already follow (BACKLOG §6 item 25). Pinned by
  `tests/native_build_builtin_arity.oskl` (sixteen wrong-count calls driven
  through `pcall`, compared with the VM line for line) and by new `seed` cases
  in `tests/native_build_random.oskl`.

- **A returned struct with a `cstring` field can be passed straight back into a
  C function.** `extern "C" fn f(): CS` boxing the field as a pointer handle
  was not enough on its own: the argument side only accepted a string or `nil`
  for a `cstring` field, so `oskelTestCStringLength(oskelTestMakeCString())`
  failed with "argument type does not match the extern \"C\" declaration" and
  never produced a binary. Both places that marshal a `cstring` argument -- the
  scalar parameter and the field of a struct passed by value -- now accept the
  handle and pass its own NUL-terminated bytes, so the round trip compiles and
  the value survives. Pinned by
  `tests/native_build_extern_memory_struct.oskl`.
- **A release made by hand is published as a final release.** The publish step
  reused an existing release instead of creating it, but never touched its
  flags, so a release created in the UI kept the "pre-release" mark the UI gives
  it by default. `v0.2.0` shipped that way: every asset was correct, yet GitHub
  kept the release out of the "Latest" slot, so `releases/latest` answered
  nothing and a tagless `gh release download` had no release to resolve. The
  step now edits an existing release first, deriving the pre-release/latest
  flags from the tag, so only a tag with a `-` stays a pre-release.

## [0.2.0] - 2026-11-20

### Added

- **Every builtin now exists in both engines.** Fourteen builtins ran only in
  the development engine: a program that called one built fine on the VM and
  failed `oskel build` with "global 'X' is read but never assigned" (exit 65).
  They are implemented in the AOT backend now, so the VM/AOT parity list in
  `tests/check_builtin_parity.cmake` is empty. The pointer builtins (`cstring`,
  `cstr`, `buffer`, `byteLen`, `loadByte`, `storeByte`, `intToPtr`, `ptrToInt`,
  `free`) back an `AotPtr` in the arena with the same four fields as the hosted
  `PtrObj`, and need nothing from the host, so every target emits them. The
  file builtins (`readFile`, `writeFile`, `fileExists`) are written against four
  prelude handles (`oskel_open`, `oskel_read_fd`, `oskel_write_fd`,
  `oskel_close`), so the Linux syscalls, the kernel32 calls and the hosted libc
  path stay in the prelude. `clock()` reads a new `monotonic` handle
  (`clock_gettime(CLOCK_MONOTONIC)`, libc, `GetTickCount64`, the bare-metal PIT
  counter) and subtracts the origin captured at entry, so it reports elapsed
  time; `args()` reads a hidden global the chunk fills from the `(argc, argv)`
  the process entry passes. A target that cannot back one of these now says so
  by name ("args() needs a process argument vector", "readFile() needs a file
  system", "input() needs a keyboard") instead of the unassigned-global error a
  typo produces. Three parity
  fixtures pin the result (`native_build_pointers.oskl`,
  `native_build_files.oskl`, `native_build_clock.oskl`, and
  `native_build_args.oskl` where the entry receives an argument vector), each
  compared with the VM byte for byte. Two latent bugs in the Windows prelude are fixed with
  them: the file thunks stored their saved path over the fifth outgoing argument
  and reused `rdx` for `lpBuffer` before reading the length out of it.

- **The AOT backend binds the callback-taking and folding array methods**
  (PHASE 7c.3h). `map`, `filter`, `each`, `find`, `any`, `all`, `reduce`,
  `sum` and `join` now work in an `oskel build` binary, closing the last
  array-method divergence between the VM and a compiled program except
  `sort`/`sorted` (docs/BACKLOG.md §6 item 1). The callback ones are the first
  emitted helpers that call back into the program: each invokes the closure it
  was handed through `oskel_call`, once per item, so a callback runs real
  Oskel code — allocating, recursing, capturing locals — inside the helper.
  `reduce` is the first to hand its callback two values, so the argument
  window is built with the accumulator at its highest address (a callee reads
  `args[i]` at `args - 16*i`, because the register file grows down); getting
  that backwards passed the callback the closure itself instead of the item.
  `sum` follows the hosted all-int fast path and switches to a binary64 total
  at the first float, and `join` renders both the items and the separator
  through `$str`, since the hosted `join` calls `toString` on whatever
  separator it is given. Covered by the `oskel build` fixtures
  `tests/native_build_array_callbacks.oskl` and
  `tests/native_build_array_folds.oskl`, which compare the VM's output with
  the binary's byte for byte.
- **The VS Code extension reports the compiler's diagnostics.** Saving an
  `.oskl` file now runs `oskel -c` and publishes the result as editor
  diagnostics, so a type error is a squiggle on the line that caused it instead
  of a message in a terminal. `Oskel: Check file` runs the same check on demand
  and `Oskel: Clear diagnostics` clears the Problems panel; three settings
  (`oskel.check.enable`, `oskel.check.onSave`, `oskel.check.path`) control it.
  There is no language server: the compiler already prints
  `file:line:col: severity: message` and exits 65, which is what a
  `DiagnosticCollection` needs, and a check costs about 2 ms. The binary is
  `oskel`, not `oskelc`, whose `-c` is not implemented — a non-zero exit with
  nothing parsed becomes a diagnostic of its own rather than a silent "no
  problems". An error inside an imported module is reported under the root
  file's name with the module's line and column, so a position past the end of
  the open document is clamped instead of dropped. `src/diagnostics.js` holds
  the parser and imports no `vscode`, so `node --test` covers it
  (`tests/check_vscode_diagnostics.cmake`, CTest `vscode_diagnostics`), with
  real compiler output as fixtures. Two editor-side races are covered by the
  same suite: a programmatic save is suppressed by counting the expected
  `onDidSaveTextDocument` events (`src/save-guard.js`) rather than clearing a
  flag in `finally`, because the event's ordering relative to `document.save()`
  resolving is not documented and a flag suppresses only one of the two; and a
  failing check is reported to the user instead of becoming an unhandled
  promise in the extension host log. The compiler counts its column in UTF-8
  **bytes** while a `Range` counts UTF-16 units, so the two disagree on any
  line with an accent or an emoji before the error; the column is converted
  against the document text, which is why `parseDiagnostics` takes the source
  as well as the output.

- **Compound bitwise assignment: `&=`, `|=`, `^=`, `<<=` and `>>=`.** The
  assignment operators had an arithmetic form (`+=`, `-=`, `*=`, `/=`, `%=`,
  `**=`) and a short-circuiting logical form (`&&=`, `||=`, `??=`), but the
  five bitwise operators had none, so `x &= 3` failed in the parser with
  "expected an expression, found '='" while the shipped VS Code grammar already
  highlighted it. `x op= y` now means exactly `x = x op y` on a variable, an
  index or a member target: it reuses `AssignExpr` with a new token, emits no
  new opcode (the compiler maps each token to the existing `BAND`/`BOR`/`BXOR`/
  `SHL`/`SHR`, so the budget stays 39/40) and inherits the binary operator's
  rules — `int` operands only, shift count 0..63. The AOT backend already lowers
  those five opcodes, so the feature is in the VM and in `oskel build` at once;
  `tests/native_build_compound_ops.oskl` pins the parity and
  `tests/compiler_test.cpp` pins the emitted shape (`GETGLOBAL; LOADK; op;
  SETGLOBAL`).

- **The VS Code extension gains snippets, editor defaults and a drift test.**
  The grammar was only a highlighter; the extension now also ships 26 snippets
  (`fn`, `class`, `struct`, `switch`, `extern "C"`, `@MustUse`, the three
  `import` forms, `catch`, `defer`, ...), a `snippets` contribution, and
  per-language editor defaults (`[oskel]`: two spaces, no indentation guessing,
  bracket-pair guides). `language-configuration.json` gained the indentation
  rules (a line opening `{`/`(`/`[` indents, a closing bracket dedents) and
  block-comment continuation, so pressing Enter inside `/* ... */` keeps the
  comment. `tests/check_vscode_grammar.cmake` (CTest `vscode_grammar`) derives
  the keyword, type, builtin and operator vocabulary from `src/lexer.cpp`,
  `src/ast.h`, `src/builtins.cpp` and `isAssignOp` in `src/parser.cpp`, and
  `tests/check_vscode_snippets.cmake` (CTest `vscode_snippets`) expands every
  snippet and compiles it with `oskel -c`, so neither the grammar nor the
  snippets can drift from the compiler again.

- **`oskelc`, the host compiler, split out of `oskel`.** The toolchain now
  builds two binaries from one front end: `oskel` (the development engine: run,
  REPL, `-c`, `build`) links the runtime on top of it, and `oskelc` links the
  front end alone, so the compiler you ship carries no VM, no JIT and no
  builtins. `oskel build` stays as a thin alias: both entry points call
  `runBuildCommand` in the new `src/cli.cpp`, so their flags, defaults,
  diagnostics and exit codes cannot drift, and the emitted image is byte for
  byte identical (`tests/oskelc_parity.cmake`). The sources are split by
  directory (see the entry below); three guards keep the boundary: the include
  graph of every front-end source (`tests/check_compiler_boundary.cmake`, which
  CMake feeds the exact source list), the archive `oskelc` links
  (`tests/check_oskelc_no_vm.cmake`: `nm` must show no `VM::`, `jitCompile`,
  `Jit::`, `registerBuiltins`, `ops::binary` or `Runtime::fail` in either the
  binary or `liboskel_frontend.a`) and the configure step, which refuses a
  source outside the three directories. `oskelc` ships in every package beside
  `oskel` and `bindgen`. `-c` (`.oskc`) and `-pkg` (`.oskpkg`) are refused by
  name with exit 64 until a bytecode serializer exists.

- **The engine's sources are split into `src/core/`, `src/frontend/` and
  `src/runtime/`, and the boundary is enforced in both directions.** The
  toolchain boundary used to be a hand-maintained `OSKEL_RUNTIME_SOURCES` list
  whose check only ran one way: it failed when a listed runtime file did not
  exist, but a new runtime file that nobody listed silently defaulted to the
  front end and was linked into `oskelc`. The directory a file lives in is now
  its classification — `core` (Value, cycle collector, platform layer),
  `frontend` (lexer, parser, bytecode compiler, AOT backend) and `runtime` (VM,
  JIT, builtins, operators, FFI marshalling) — so there is no list to forget,
  and the configure step fails on a `.cpp` dropped straight into `src/`.
  `src/native/` moved to `src/frontend/native/`, and every include now names its
  directory (`core/value.h`, `runtime/vm.h`, ...), which removes the silent
  resolution order that let `value.h` and `native/value.h` both answer to the
  same spelling. The `nm` check now inspects `liboskel_frontend.a` as well as
  the binary: a static library only pulls in the objects a reference needs, so
  an unreferenced runtime object never reaches `oskelc` and a binary-only check
  could not see it. `build.sh`, `build.bat` and the `tests/run_*.sh` scripts
  glob the same three directories. No behaviour changes; the emitted images stay
  byte for byte identical.

- **`bindgen` translates a `struct` by value and a C `enum` (PHASE 6.6).** A
  header that declares `struct Point { int x; int y; };` and
  `struct Point make_point(int x, int y);` now produces the matching
  `struct Point { x: int32; y: int32; }` before the `extern "C"` block plus
  `fn make_point(x: int32, y: int32): Point;`, so a struct crosses the boundary
  by value instead of being skipped. An anonymous body
  (`typedef struct { int quot; int rem; } div_t;`) takes the typedef's name,
  which is the only name the header gives it. The layout is validated with
  `ffi::buildStructLayout`, the same check the runtime applies, so a body Oskel
  cannot represent — a union, an array field, a bitfield, a nested struct — is
  reported as `// skipped:` with its real reason and never emitted with a wrong
  layout; a body the runtime rejects is not queued for emission at all. A C
  `enum` is an `int` at the ABI (BACKLOG §7.10), so a declaration that mentions
  one maps to `int32` and the members become module constants (`let GREEN = 5;`),
  which is what lets a program name them. `bindgen::Result` gained `structs`
  and `constants`, and the CLI summary reports both. Covered by four new
  `tests/bindgen_test.cpp` cases and the extended
  `tests/bindgen/sample.h` fixture, whose output is fed back to `oskel -c` by
  `tests/run_bindgen_case.cmake`. Verified end to end against libc: the
  generated `div_t div(int, int)` returns the right quotient and remainder and
  the enum constants print `5` and `6`.

- **`class` hardening: field defaults, the `init` completeness check, method
  reassignment rules and a typo warning (PHASE 6.8.1).** A `class` stays pure
  sugar over the map-plus-closures idiom, so every check below lives in the
  parser or the compiler and the AOT backend inherits it unchanged. A field may
  now carry a default (`n: int = 5;`), which the desugaring seeds into the
  instance map instead of `nil`, per instance. A class that declares `init` must
  assign every non-nullable annotated field that has no default, or the field
  would hold `nil` where the annotation promises a value; the check is
  syntactic, so an assignment inside an `if`, a loop or a `switch` counts and a
  lambda body inside `init` does not. Only `=` and `??=` count as setting a
  field: every other compound reads the field first, so `self.n += 1` on a field
  that is still `nil` is reported instead of crashing the constructor at run
  time (a compound on a field that has a default is fine). Replacing a declared
  method is allowed
  only with a function of the same arity, because a method body reads its
  parameters positionally. Assigning a name within two edits of a declared
  field is a **warning**, not an error: an instance is a map, so the key is
  really added, but the near miss is far more likely a typo than a deliberate
  new key. Covered by `tests/60_class_hardening.oskl`,
  `tests/61_class_field_typo.oskl`, six `tests/errors/class_*.oskl` cases and
  the `oskel build` fixtures that pin VM/AOT parity.

- **The class field-type check now reaches every statically known receiver.**
  `checkFieldAssign` could only see a direct `let p = Point(...)`; a call to a
  function with a declared return type (`let b = make(); b.n = "text"`) and a
  field of another instance (`o.inner.n = "text"`) fell through untyped even
  though both types are known at compile time. `inferExprType` now returns the
  declared return type of a user function and the declared type of a member of a
  statically known struct or class, so those writes are checked like a direct
  one, with the same message and the same exit 65 under `oskel build`, which
  writes no binary. A receiver whose type is genuinely unknown (an element of an
  array or a map, an unannotated parameter or function) stays unchecked, since
  the language is untyped by default.
- **Structs by value across `extern "C"` in the hosted AOT backend (PHASE
  7f.7).** A `struct` parameter or return now resolves through `oskel build
  --mode hosted` in both System V ABI classes. A struct of 16 bytes or fewer is
  flattened to its eightbytes and travels in registers; a larger one is class
  MEMORY, passed in the outgoing stack-argument area and returned through a
  hidden `sret` buffer in `rdi`. The thunk reads each field out of the `AotMap`
  the program holds and rebuilds a returned struct into a fresh map, so a struct
  behaves the same on the VM and in a hosted binary. The development engine
  gained the class-MEMORY half too (through `libffi`, so it needs libffi and the
  System V AMD64 ABI). Covered by `tests/native_build_extern_struct.oskl`,
  `tests/native_build_extern_memory_struct.oskl` and `tests/vm_test.cpp`.

- **Builtin `memSize()`: the machine's physical memory in bytes.** The RAM
  analogue of `time()` — a property of the machine, not of the program. On the
  development VM it comes from the platform (`sysconf(_SC_PHYS_PAGES)` on POSIX,
  `GlobalMemoryStatusEx` on Windows, `0` on a platform with no view of the
  machine). Under `oskel build` it is implemented for the bare-metal target
  (`x86_64-freestanding-sysv`): the multiboot header now requests the memory
  information, the prelude captures the multiboot info pointer from `EBX`, and
  the generated `oskel_mem_size` sums the available entries of the boot loader's
  memory map (falling back to `mem_lower`/`mem_upper`). On any hosted target the
  lowerer rejects a call with a message naming the target instead of emitting a
  binary that reads a nil handle; a user binding of the same name still shadows
  the builtin, so `var memSize = 5` compiles on every target. Covered by
  `tests/bare_metal_test.cpp` (a `-m 256M` boot asserting 255 MiB),
  `tests/lower_test.cpp` and `tests/vm_test.cpp`.

- **`bindgen` reads function-pointer declarators and calling conventions.**
  Three shapes a sweep over real headers (glibc, Windows-style SDK headers)
  turned up. A **calling convention** (`__stdcall`, `__cdecl`, `__fastcall`,
  `WINAPI`, `CALLBACK`, ...) ended the specifier list, so the whole declaration
  vanished with no skip report; it is now dropped like any other qualifier, and
  skipped inside a callback declarator (`int (WINAPI *cb)(int)`), where it used
  to become the parameter's name. A **pointer to a callback**
  (`int (**pp)(int)`, `int (*arr[4])(int)`, `cb_t *pcb` on a callback typedef)
  was spelled `fn(P...): R`, claiming the engine can call something it only
  passes through; it is an opaque `ptr`, as the pointer semantics require. And a
  function type with **redundant parentheses** (`int (cb)(int)`), which C
  adjusts to a function pointer exactly like `int cb(int)`, was skipped while
  its unparenthesized twin was generated.

- **`bindgen` never drops a declaration in silence.** A declaration prefixed by
  a **function-like macro** (`MY_API(int) f(void)`) vanished without a trace:
  without a preprocessor the argument may be the return type, so the tool now
  reports it as a skip and points at `cc -E` instead of guessing. A declaration
  whose **type the tool cannot resolve** (`Foo (*fp)(void);`) vanished the same
  way and is now reported too, under a best-effort declarator name.

- **`bindgen` translates a callback parameter.** A C function-pointer parameter
  becomes the Oskel `fn(P...): R` the engine accepts as a parameter (PHASE 6.6),
  in all three C spellings: the inline declarator (`int (*cmp)(const void *,
  const void *)`), the function *type* (`int cmp(int, int)`, which C adjusts to
  a pointer) and a function-pointer `typedef` used as a type. This unblocks the
  common C APIs — `qsort`, `atexit`, `signal`, `pthread_create` — that were
  skipped wholesale before. The shapes the vocabulary does not accept stay
  skipped with a reason: a callback *returned* by a function, one that takes
  another callback, a variadic callback, and a callback returning a struct by
  value. A pointer *to* a function pointer stays an opaque `ptr`. No token, AST
  node, parser rule, opcode, VM or compiler change: `bindgen` only writes the
  `extern "C"` the engine already accepts.

- **`bindgen` respects the FFI register budget.** A non-variadic declaration
  passing more than `kMaxExternArgs` (6) register-sized values is now skipped
  with a reason instead of being emitted; the compiler rejects such a signature,
  so the old output was a module `oskel -c` refused.

- **`std.collections`: functional helpers over arrays.** A new standard-library
  module for mapping, filtering, folding, searching, reshaping, grouping and
  sorting. It offers `map`, `filter`, `reject`, `each`, `fold`, `sum`, `sumBy`,
  `minimum`/`maximum`, `minBy`/`maxBy`, `count`, `find`/`findIndex`,
  `any`/`all`/`none`, `take`/`drop`, `partition`, `chunk`, `zip`, `flatten`,
  `reverse`, `unique`/`uniqueBy`, `groupBy`, `countBy` and
  `sort`/`sortBy`/`sortByKey`. Every function returns a new array or map and
  never mutates its input; `sort` is a stable merge sort. The module exists
  because the array methods (`xs.map(f)`, `xs.sort()`, ...) are VM-only today:
  the AOT backend does not bind them, so `oskel build` compiles a call and the
  binary fails at run time with `value has no such member` (BACKLOG §6 item 1).
  These are the same operations over the portable primitive surface, so they
  behave identically on the VM and under `oskel build`. No new runtime type,
  opcode or builtin.

- **`class`: named shapes with methods** (PHASE 6.8). A `class` declares fields
  and methods; instantiating is calling the class name (`Point(3, 4)`, no
  `new`), `self` is explicit inside a method, and there is no inheritance. The
  feature is **pure parser sugar**: the declaration is rewritten into an ordinary
  top-level constructor function that builds the instance as a map (each field a
  key, starting `nil`), assigns every method as a closure capturing `self`, runs
  the optional `init` (whose parameters are the constructor's) and returns the
  instance. It therefore adds one token (`class`) and no AST node, opcode,
  compiler path or VM logic, and the desugared program is plain Oskel the AOT
  backend already lowers — `class` behaves identically on the VM and in an
  `oskel build` binary with zero backend work (`tests/58_classes.oskl`,
  `tests/native_build_classes.oskl`). A class name is a valid type annotation
  (pre-scanned like a `struct`, and seeded across REPL entries). Rejected at
  parse time: a nested class, a duplicate class name, a class/`struct` name
  collision (in either order), a duplicate field or method, a field and a method
  sharing a name, `self` as a member name, and a variadic `init`. An instance is a
  map at runtime (`type(p)` is `"map"`), and two instances compare unequal even
  with identical fields because their method entries are distinct closures. A
  field annotation is enforced on assignment, like a `struct` literal's field:
  `self.field = value` inside a method and `instance.field = value` through a
  typed binding (annotated, or inferred from the constructor call) are checked
  against it, at compile time, so the AOT backend inherits the same diagnostics.
  An unannotated field, a key the class never declared and a compound assignment
  stay unchecked. `class` is now a reserved word.

- **`std.path`: filesystem paths.** A new standard-library module for joining,
  splitting and normalising filesystem paths. A path is an ordinary string, not
  a new type, so a result feeds the file builtins (`readFile`, `writeFile`,
  `fileExists`) directly and nests, compares and interpolates like any other
  string. The module is pure Oskel over the portable primitive surface and
  offers `join`, `basename`, `dirname`, `extension`, `stem`, `withExtension`,
  `withBasename`, `split`, `isAbsolute`/`isRelative`, `normalize` and
  `relative`. The separator is `/` on every platform and a `\` is folded to `/`,
  so the results are deterministic across Linux, macOS and Windows;
  `normalize`/`relative` match `posixpath.normpath`/`relpath` exactly, with
  three documented deviations elsewhere (`basename("a/b/")` is `b`,
  `dirname("a")` is `.`, and `join("a", "/b")` is `a/b`). No new runtime type,
  opcode or builtin; the VM and `oskel build` agree byte for byte.

- **AOT allocating array methods** (PHASE 7c.3f). The bound array methods
  `slice`, `concat`, `reversed` and `clone` were unbound in the AOT backend, so
  a native binary answered each with "value has no such member". They now bind
  like the in-place methods (`push`/`pop` in PHASE 7c.3c,
  `shift`/`unshift`/`insert`/`removeAt`/`contains`/`indexOf`/`clear` in PHASE
  7c.3e): the receiver goes into a shared cell, the method is an `AotClosure`
  over that one upvalue, and the body is reached through `oskel_call`. Each
  returns a *new* array and leaves the receiver untouched, so a shared
  `emitArrayAlloc` helper allocates a fresh `AotArray` header plus its items
  block once, sized to the exact item count. `slice(start?, end?)` follows the
  hosted binder (optional bounds, a negative bound counts from the end, every
  bound clamped and `end < start` raised to `start`), `concat(other)` appends
  another array (a non-array fails with "concat() expects an array"),
  `reversed()` copies the items in reverse and `clone()` copies them in order
  (a shallow copy). No new opcode and no compiler change: the member form of
  `GETTABLE` plus `CALL` already carries it, so the `.oskc` is untouched. The
  failure paths report the hosted messages and exit 70.

- **AOT error values** (PHASE 7c.5c). `error()` and `isError` were unbound in
  the AOT backend (`isError` returned a constant `false`), so value-based
  `try`/`catch` never caught in a native binary. `oskel build` now has a real
  `error` value: `error(message, code?)` builds an arena-backed `AotError`
  (message string + integer code, `0` by default; one or two arguments, else
  the wrong-arity error), and the tag flows through every shared helper so
  `type(err)` is `"error"`, `isError`/`$isError` see it, `==` compares by
  message and code, `print`/`toString` render the message, `repr` renders the
  `error("message")` / `error("message", code)` debug form, interpolation
  renders the message, and `err.message`/`err.code` read the fields. No new
  opcode and no bytecode change — it is a runtime value like the others. This
  is what makes `try` propagate and `catch` recover in a freestanding binary,
  matching the development VM; a raised *runtime* error (no unwinding in AOT)
  still exits 70. Covered by `tests/native_build_error.oskl` and
  `test_error_values` in `tests/freestanding_test.cpp`.

- **Bare-metal keyboard input: the IRQ1 handler and the `input` builtin.** The
  multiboot kernel now has a keyboard. After the PIC remap, IRQ1 is vector
  `0x21`; the handler reads the scancode from the i8042 data port (`0x60`),
  tracks the two shift keys, translates a set-1 *make* code to ASCII through a
  pair of 128-byte tables and appends the character to a 256-byte ring buffer in
  the zeroed kernel-data page. The master PIC is masked with `0xFC` (unmasking
  IRQ1 alongside IRQ0), and the handler acknowledges the PIC and `iretq`s like
  the timer handler. A new `oskel_read` thunk drains the buffer for the
  `input([prompt])` builtin, which reads one line (blocking with `hlt` on an
  empty buffer) and returns it as a string, an empty line included. `input` is
  seeded only for the bare-metal target — the one whose prelude binds
  `entry.read` — so on Linux and Windows the name stays unresolved and a
  program that calls it fails the build with the usual unseeded-global error.
  Backend-only: no token, AST node, parser rule, opcode, VM path or compiler
  path changes (`docs/bare-metal-interrupts-design.md` §9). The end-to-end test
  is deterministic and host-independent: the guest injects its own scancodes
  through the i8042 (`0xD2`), because a QEMU-monitor `sendkey` does not reliably
  reach the guest.

- **A VM/AOT parity fixture for `switch`, `defer` and `struct`.** The curated
  parity list covered functions, collections, ranges, slices and builtins but
  never exercised these three constructs, which the AOT backend lowers
  correctly. `tests/native_build_control_flow.oskl`
  (`oskel.build_binary_control_flow`) covers `switch` on an int, a string and a
  range, `defer` in LIFO order across nested scopes, and `struct` with typed and
  untyped fields, nesting, a struct return type and structural equality; the
  CMake script asserts the VM and the binary agree byte for byte.

- **`bindgen`, the C binding generator.** A standalone executable (built next to
  `oskel`, shipped in `bin/`, and *not* linked into the engine) that reads a C
  header and writes an Oskel `extern "C"` module, so a C library can be called
  from Oskel without spelling every signature by hand:
  `bindgen mylib.h -o mylib.oskl`. It translates the PHASE 6.6 FFI scalar
  vocabulary (pointers, `cstring`, the fixed-width/unsigned integers, `float`,
  `double`, `bool`, `void`), resolves the header's own `typedef`s, decays an
  array parameter to a pointer, drops qualifiers, storage classes and
  attributes, and recognizes the `stdint.h`/`stddef.h` names without reading
  them. It never runs the preprocessor and never emits something the compiler
  would reject: a declaration outside the vocabulary (a struct by value, a
  callback, `long double`, ...) becomes a `// skipped:` comment and is counted on
  stderr, and a C variadic is written commented out (it needs libffi and the
  System V AMD64 ABI). No lexer token, AST node, parser rule, opcode or VM
  change: the tool only writes the `extern "C"` the engine already accepts
  (`docs/bindgen.md`).

- **`std.datetime`: dates and time.** A new standard-library module
  for civil dates and wall-clock times. A `Date` is a calendar day and a
  `DateTime` adds a time of day plus a UTC offset in minutes; both are plain
  maps, so they print, compare and nest like any other value. The module is pure
  Oskel over the portable primitive surface and offers the `days_from_civil`
  algorithm (exact for every representable year, pre-epoch included),
  conversion to and from the Unix epoch, calendar arithmetic (`addDays`,
  `addMonths`, `addSeconds`), differences, components (`weekday`, `isoWeek`,
  `dayOfYear`, ...), a `strftime`-like `format`, ISO-8601 `parse`/`iso`, and
  `isValid`/`tryParse`. A `DateTime` carries its offset as data, so the module
  never consults a timezone database.

- **`time()` builtin, and a wall clock on every AOT target.** A new
  `time()` builtin returns the seconds since the Unix epoch as an `int`
  (`clock()` stays monotonic and is untouched). The AOT backend binds it as the
  `now` runtime handle on all four paths: a syscall on Linux (freestanding),
  `time(NULL)` in hosted mode, `GetSystemTimeAsFileTime` on Windows, and the
  CMOS real-time clock in a bare-metal kernel — the last converting the RTC's
  BCD/binary fields to a Unix timestamp in assembly, so `std.datetime.now()`
  works even with no OS and no libc.

- **The bare-metal interrupt path: the timer tick** (PHASE 7g). The
  bare-metal prelude now *services* interrupts, not just reports exceptions. It
  remaps the 8259 PIC off the CPU's exception vectors onto 0x20-0x2F (the
  standard ICW1-ICW4 sequence), programs the 8254 PIT channel 0 in mode 3
  (divisor 11931, 100 Hz), unmasks only IRQ0 and masks the rest, and enables
  interrupts with `sti` as the last step before the program runs -- so no
  interrupt arrives with the IDT or the PIC half-configured. The IDT now backs
  two handlers: the fatal *fault* handler (unchanged; every vector but the
  timer still reports and halts) and a *timer* handler for IRQ0 that
  acknowledges the PIC and returns with `iretq`. The handler saves and restores
  every register it touches and forces 16-byte stack alignment around its
  `call`, because an interrupt lands at an arbitrary instruction. It counts
  ticks in a new `.bss` kernel-data page and is silent on every tick -- a
  per-tick print would interleave with the program's own output, since a normal
  program already spans a tick -- so after 500 ticks (five seconds) a program
  that never returned gets one `tick limit` line and the dedicated exit code
  `0x77`. `CodeGen` gains `sti` (`FB`) and `iretq` (`48 CF`), two
  single-instruction primitives, each byte-checked in `tests/codegen_test.cpp`.
  The design is in `docs/bare-metal-interrupts-design.md`. No token, node,
  parser rule, opcode, VM or compiler change.

- **Bare-metal CPU-exception handler** (PHASE 7g). The entry point installs
  an interrupt descriptor table (256 gates, one stub per vector) before the
  program runs, so a CPU fault reaches a handler that prints `oskel: cpu
  exception 0xVV rip=0xRRRRRRRRRRRRRRRR` on COM1 and halts. Each stub pushes
  the vector and, for the ten vectors the CPU does not already tag with one, a
  dummy error code, so the frame the handler reads is uniform: vector, error
  code, faulting RIP. Without an IDT a `#UD` is a double fault and then a
  reset -- a silent hang, which is exactly how the missing `CR4.OSFXSR` hid.
  `tests/bare_metal_test.cpp` boots a `#UD` (vector 6, no error code) and a
  `#PF` (vector 14, with error code) under QEMU and checks both are reported
  with the right vector and RIP. No new opcode: the prelude drives the CPU with
  `lidt`, `rep movsb` and `push imm8`, primitives the emitter gained (each one
  instruction, so the 1:1 budget holds).
- **Two AOT link modes** (PHASE 7f.3). `oskel build --mode
  freestanding|hosted` (default `freestanding`) selects how the image is closed.
  `freestanding` is the self-contained binary every target already emits;
  `hosted` links against the host C library so an `extern "C"` symbol resolves
  to the real C function — the mode that makes FFI work. The mode is a
  deployment choice, never language syntax, and the (target, mode) matrix is
  validated (freestanding: all targets; hosted: Linux x86-64 only, for now) so
  an unsupported pair is reported instead of emitted. The freestanding binary is
  unchanged, byte for byte.
- **Hosted AOT image: relocatable object + link against libc** (PHASE 7f.4).
  `oskel build --mode hosted` now closes the image. The emitter produces an
  ELF64 `ET_REL` object (`native/object.h`): `.rela.text` carries one relocation
  per external reference (`R_X86_64_PLT32` for a call, `R_X86_64_PC32` for an
  address) and `.symtab` exports the program's `main`, while the entry prelude
  reaches the system through libc (`write`/`exit`/`malloc`) instead of a raw
  syscall. The host C compiler links the object against libc (`$CC`, default
  `cc`, `-no-pie -lm`). The freestanding output is byte-identical, and the
  hosted binary agrees with the development VM byte for byte. General
  `extern "C"` marshalling (a per-signature thunk) is PHASE 7f.5.
- **`std.json`**, a pure-Oskel standard-library module for parsing and
  serializing JSON. It maps JSON onto Oskel's own values (null → `nil`, number →
  `int`|`double`, object → `map`, array → `array`), so no new runtime type is
  introduced, and exposes `parse`, `isValid`, `tryParse` and `stringify`
  (compact, or pretty-printed with an `indent`). A JSON number is an `int` when
  the literal fits the signed 64-bit range and a `double` otherwise; `\uXXXX`
  escapes are decoded, with surrogate pairs combined and a lone surrogate
  rejected; the nesting depth is bounded at 256; and `stringify` refuses the
  values JSON cannot spell (a non-finite number, a function, a range). The
  module is written over the portable primitive surface, so it behaves
  identically on the development VM and under `oskel build` (the AOT backend),
  which the new `tests/native_build_json.oskl` fixture guards.
- **Bare-metal AOT target** (PHASE 7g). `oskel build --target
  x86_64-freestanding-sysv` emits a multiboot 1 kernel that a boot loader
  (QEMU `-kernel`, GRUB, Limine) loads at 1 MiB and enters directly, with no
  operating system underneath. The image is an ELF32/i386 whose 32-bit
  trampoline builds an identity page table, turns on long mode and installs its
  own 64-bit GDT before jumping into the shared 64-bit runtime, so the program
  itself is the same machine code the Linux target emits. The runtime talks to
  a 16550 serial port at COM1 (`oskel_write`), ends the program with a `cli`/
  `hlt` loop (`oskel_exit`) and takes its bump-allocator arena from a `.bss`
  region the loader zeroes (`oskel_init_arena`). Verified end to end under
  `qemu-system-x86_64 -kernel` in `tests/bare_metal_test.cpp`.
- AOT: the public builtins `range`, `assertEq` and `exit` compile into the
  freestanding binary (PHASE 7c.5b.5), so a program that uses them builds with
  `oskel build` instead of failing on an unassigned global. `range` builds the
  same `Range` value as the hidden `$range` helper (one bound means `0..end`);
  `assertEq` compares with the shared structural `==` and, on a mismatch,
  renders the hosted `"<msg>: expected A, got B"` text through the embedded
  `repr` and string builder before exiting 70; `exit` leaves through the entry
  prelude's `oskel_exit`, so it stops the program with the given code. All three
  match the development VM byte for byte and are covered by
  `tests/native_build_builtins.oskl` and the `freestanding_test` suite.
- A `switch` case label may be a `const` name (a top-level `const`, or a local
  `const`/`let` in the same frame), not only a literal or a range, so a shared
  constant reads as a label instead of a repeated magic number. The name is
  checked to be an immutable binding; a `var`, an unknown name or a captured
  binding is a compile error, so a label stays a fixed value. No new opcode:
  the label lowers to the same `EQ` (or `IN` for a range) against the subject.
- AOT: `oskel build` no longer fails on an unused host declaration (PHASE 7f.1).
  A `native fn`/`extern "C"` declaration binds a name to a host function; the
  lowerer now counts reads against declarations, so a program that imports a
  module declaring host functions (`std.math` declares ten) builds even when it
  calls none of them — the original gap, where `import std.math` broke the build
  for a program that used only the pure Oskel `abs`/`min`/`max`/`clamp`. A *used*
  declaration without a stub fails with a dedicated message
  (`native fn 'X' cannot be resolved by the AOT backend (PHASE 7f)`) instead of
  the generic unassigned-global error a typo produces. `sqrt` is seeded from the
  exact `sqrtsd` stub, so `native fn sqrt` resolves without a host; the libm
  primitives (`exp`, `log`, `pow`, `sin`, `cos`, `tan`) resolve from the embedded
  musl ports (PHASE 7c.5b.4).
- A qualified call to a module's native export is now checked at compile time
  and rejected by `oskel build` (PHASE 7f.2). `std.math.pow(...)` reads the
  module table with `GETTABLE`, not with `GETGLOBAL`, so the AOT lowerer never
  saw the use: a program that called a host binding through its namespace
  compiled to a binary that faulted at run time (`cannot call a non-function
  value`) instead of failing the build. The compiler propagates each public
  native export's signature on the imported module, records the qualified access
  when it emits the member read, and resolves it once the chunk is compiled
  (deferred, because a hoisted function is compiled before the `import` that
  loads the module). The build now rejects the use with the same message as the
  direct form, and a qualified call is checked against the export's signature
  (arity and argument types) exactly like `pow(2.0)`, so `std.math.pow(2.0)`
  fails with `'std.math.pow' expects 2 arguments, got 1`.
- AOT: the transcendental builtins `exp`, `log` and `pow` (PHASE 7c.5b.4a) and
  the trigonometric builtins `sin`, `cos` and `tan` (PHASE 7c.5b.4b) are now
  available in a freestanding binary. The development engine resolves them
  through the host's libm, which a freestanding AOT binary cannot link, so the
  musl routines (MIT, Arm Limited) are emitted directly as x86-64 through
  `CodeGen` (the approach already used for `dtoa` and `parse_float`) and the
  runtime stays libc-free. `exp`/`log`/`pow` port the musl kernels and the
  `pow` special cases; the trigonometric family ports `__rem_pio2` (with its
  large-argument helper), the `__sin`/`__cos`/`__tan` kernels and the public
  entry points. The wrappers do the arity/type checks and the `log`
  non-positive check, and are seeded into their global slots like the other
  builtins, so neither the compiler nor the bytecode changes. glibc is not
  correctly rounded for these functions, so the contract is "agrees to 1 ulp".
- `struct` literals support field shorthand: `Point { x, y }` is sugar for
  `Point { x: x, y: y }`, taking each value from the variable of the same name
  in scope. The shorthand and the `name: value` form mix freely in one literal
  (`Point { x, y: 5 }`). It is a parser-level desugaring — no new token, node,
  opcode or runtime change — so the lowered bytecode is identical to the
  explicit form and the VM and the AOT backend are unaffected.
- **Windows AOT target** (PHASE 7e). `oskel build --target
  x86_64-windows-win64` emits a static Windows PE32+ executable; the default
  target follows the host, and a Windows output name gets the `.exe` suffix.
  The lowering and the embedded runtime are shared with the Linux target
  unchanged — only the entry prelude differs, reaching kernel32
  (`GetStdHandle`/`WriteFile`, `ExitProcess`, `VirtualAlloc`) through the
  Microsoft x64 ABI. The PE emitter now writes a real import table with a
  `.idata` section pinned at a fixed RVA and declares
  `IMAGE_FILE_RELOCS_STRIPPED`, so the non-PIE image is mapped by a Windows
  with "Force ASLR" instead of aborting.
- Variadic functions (`rest...`) now compile to a static binary (PHASE 7c.6).
  The AOT prologue accepts `numParams - 1` or more arguments and builds the
  packed array with the new runtime helper `oskel_pack_rest`, so a program
  using variadic parameters behaves the same on the VM and in an AOT binary.
- FFI: a struct larger than 16 bytes (System V class MEMORY) now crosses the C
  boundary by value. Such a struct travels on the stack and comes back through
  a hidden `sret` pointer, a shape the register thunks cannot express, so the
  call goes through `libffi` where the development engine links it on the
  System V AMD64 ABI; elsewhere the declaration is rejected at compile time as
  before.
- FFI: a callback (`fn(P...): R`) may now return a struct by value. The
  trampoline serialises the map the Oskel function returns into the C return
  storage using the struct layout, so C reads the fields back through the
  registers the ABI assigns.
- AOT: `oskel build` reports an `extern "C"` symbol with a dedicated message
  (`extern "C" symbol 'X' cannot be resolved by the AOT backend (PHASE 7f)`)
  instead of the generic unassigned-global error a typo produces. The symbol
  still cannot be lowered (PHASE 7f work), but the failure now names the real
  problem. Pinned by `tests/build_error.cmake`.
- FFI: `extern "C"` declarations support a C variadic. A trailing bare `...`
  (`fn printf(fmt: cstring, ...): int`) declares one; the named parameters are
  the fixed prefix and the extra arguments pass through the default argument
  promotions. Like a class-MEMORY struct, the call goes through `libffi` and the
  declaration needs the System V AMD64 ABI, so off that it is rejected at
  compile time instead of mis-called.

### Changed

- **The status table and the phase line catch up to the AOT error values
  (PHASE 7c.5c).** `docs/language.md` still said `pcall`/`error` "and real error
  catching do not" lower, which the 7c.5c work made false: `error` values and
  value-based `try`/`catch` now behave identically on the VM and under `oskel
  build` (`error`, `isError`, `type`, `.message`/`.code`, equality, `print`,
  `repr`, interpolation, `catch` recovering a returned error). Only `pcall` and
  raised runtime errors stay out, the latter because the AOT runtime has no
  unwinding. The row now says so. `DEVELOPMENT.md`'s Phase 7 status line also
  omitted the completed `7c.4a-d`, `7c.5a`, `7c.5c` and `7c.6` slices; it lists
  them, and keeps `7c.5b` marked in progress as its section says. The same stale
  claim survived in five module notes (`std/json.oskl`, `std/path.oskl`, and the
  `std.json`/`std.datetime`/`std.path` bullets in `DEVELOPMENT.md`), which listed
  `pcall`/`error` together as unimplemented in AOT; they now name only `pcall`,
  which is what actually remains.

- **The docs stop promising what the tree does not do.** `DEVELOPMENT.md` §8 now
  marks the `.oskc`/`.oskpkg` formats and their bytecode verification as
  *planned* (nothing serializes a `Bytecode` to disk yet), and `docs/language.md`
  §19 says the same for the extension table. `DEVELOPMENT.md` §8 also states
  what the JIT's "1:1" rule actually means: the invariant is over the bytecode
  opcodes, not the native instruction count, so the slice-3 compare-branch
  fusion is a peephole rewrite of the emission, not a superinstruction.

- **FFI is documented as hosted-only under `oskel build`.** The decision (PHASE
  7f) is recorded in `docs/language.md` §4.5 and §16 and BACKLOG §7.20: a program
  using `extern "C"` builds with `--mode hosted`; the freestanding default, which
  is self-contained by construction, reports the unresolved symbol instead of
  emitting a broken binary. This is the design, not a temporary gap.

- **`docs/BACKLOG.md` reflects the tree.** The Env and parity items are marked
  done (VM/AOT parity already runs through `tests/build_binary.cmake`), the JIT
  item is decided as *keep* (it ships on by default in `oskel` and gives ~420x
  on its integer leaf subset), and §6.22 plus `docs/language.md` §16 record the
  one known parity gap: a function rendered as `<fn name>` in the VM but `<fn>`
  in the AOT binary, since the AOT closure object had no name field. (Closed
  since: the closure carries a `display` pointer and both engines agree.)

- **`docs/language.md` now states the real implementation status.** The
  reference claimed "collections (PHASE 6 done)" and "No JIT ... planned for
  PHASE 8+", both stale: PHASE 6.5/6.6/6.7 are complete on the development
  engine and the JIT slices 1-4 ship in `oskel`. It also said the compiler
  emits "40 opcodes" (it is 39, with 40 the budget ceiling), presented
  `oskelc` as if it existed (`oskel build` is the AOT entry point and `oskelc`
  is not part of 0.1.0), and described the AOT backend as lowering pointers and
  callbacks to stubs when PHASE 7f only resolves a scalar `extern "C"` call in
  the hosted link mode. A new "Implementation status" table opens the document
  and §16 and §4.5/§15 are corrected to match the tree. Documentation only.

- **Bare-metal boot tests now run in CI instead of skipping, on all three
  platforms.** The `bare_metal_test` end-to-end cases boot the kernel under
  `qemu-system-x86_64`, but CI never installed the package, so `haveQemu()`
  returned false and the boot, float and CPU-fault tests silently skipped —
  the new IDT exception handler was never exercised on a runner. The boot tests
  were also compiled out on Windows and macOS, where the harness assumed POSIX
  (`/tmp`, `chmod`, `WEXITSTATUS`, `command -v`). The compile guard now covers
  the three platforms, the harness picks its temp directory, QEMU probe,
  exit-code decoding and null device per platform, and the image stays x86-64
  because QEMU emulates it anywhere (the arm64 macOS image included). Every CI
  job installs QEMU (apt/brew/choco) and exports `OSKEL_REQUIRE_QEMU`, which
  makes a missing binary a test failure rather than a skip; a developer box
  without the variable still skips the boot tests and runs the structural
  ones. No product code changes.

- **JIT (slice 4): web-based register allocation with copy coalescing.** The JIT
  used to tie every slot to a fixed register by index (`R0` to the first pool
  register, `R1` to the second, ...), so a temporary reused for two values forced
  a `mov` at every reuse and each `GETLOCAL`/`SETLOCAL` copied between the
  temporary's register and the local's. The emitter now resolves each read and
  write through a per-instruction allocation table, and an allocator fills it:
  it builds a web per slot (the definitions a single live use can observe),
  interferes webs that are live at the same point, coalesces the copies that do
  not interfere (a `MOVE`, a local copy, or an in-place `s = s + x`), and colors
  the result greedily over the seven-register pool; a web the pool cannot cover
  keeps its 16-byte stack slot, exactly like the old overflow path. A liveness
  pass that mirrors the emitter's fold decisions also drops a definition nothing
  observes, which removes the constant a folded expression left behind. The
  integer loop drops from 17 instructions to 9 (a hand-written `-O2` C++ loop is
  7) and from 0.051s to 0.039s, within ~1.08x of the C++ loop and about 420x the
  interpreter. Still 1:1 with the bytecode -- no opcode, superinstruction or
  runtime specialization is added, and the differential suite (including a
  20k-round fuzz over 12-local bodies) still proves the compiled body identical
  to the interpreter.

- **JIT (slice 3): compare-branch fusion.** When a comparison's boolean result
  only feeds the conditional branch right after it, the JIT no longer builds the
  bool (`cmp; setcc; movzx; mov; test; jcc`) and jumps straight off the flags
  (`cmp; jcc`). A backward liveness pass proves the result dead past the branch
  and that the branch is reached by fall-through alone (never a jump target), so
  the re-test the VM would perform is never lost; a result that is reused
  afterwards stays unfused and correct. The integer loop drops from 0.062s to
  0.051s (about 320x the interpreter, within ~1.4x of a hand-written `-O2` C++
  loop). Still 1:1 with the bytecode — the fusion rewrites how one opcode and its
  branch are emitted, and no opcode, superinstruction or runtime specialization
  is added. The differential suite (including the fuzz corpus) still proves the
  compiled body identical to the interpreter.

- **JIT (slice 2): constant folding, strength reduction and register-direct
  codegen.** The development engine's JIT now folds an expression whose operands
  are compile-time constants (`2 * 3` becomes `6`), applies a constant operand as
  a machine immediate (`n + 7` is one `add`, `i * 2` is one `shl`), and computes
  in the destination register instead of copying operands through scratch, so a
  tight integer loop is another ~2x faster than slice 1 (about 260x the
  interpreter, within ~1.7x of a hand-written `-O2` C++ loop). Everything stays
  1:1 with the bytecode — a constant propagation over the proto feeds the same
  emitter, and no opcode, superinstruction or runtime specialization is added.
  The differential suite (including the fuzz corpus) still proves the compiled
  body identical to the interpreter.

- The development-engine JIT keeps each scalar slot in a physical CPU register
  instead of its 16-byte stack slot. The bytecode contract is untouched (no new
  opcode, no superinstruction, no runtime specialization): the JIT still lowers
  each opcode 1:1, but a slot the dataflow proves only ever holds
  `nil`/`bool`/`int` now lives in `rax`/`rcx`/`rdx`/`rsi`/`rdi`/`r8`/`r9` with
  the raw payload, and the tag is materialized only at the frame boundary. A
  slot that changes scalar kind (a `bool` comparison feeding an `int` slot and
  back) stays in its register, because the kind at each use is read from the
  dataflow state rather than fixed per slot. A tight integer loop is now about
  130x faster than the interpreter (about 5x faster than the previous
  stack-slot JIT), and the differential suite still proves the compiled body
  identical to the interpreter for every accepted proto.
- `ITER` now yields a map's paired value directly. The opcode took two new
  operands: `Instruction::d` is the register that receives the value (`-1` when
  the loop has no value variable) and `Instruction::e` is the done flag, which
  used to overload `Instruction::jump` (backlog §1.2). `jump` is now a jump
  target only. `for k, v in map` no longer calls the hidden `$mapValue` helper
  (retired from the hosted engine and the AOT runtime), so the value form is one
  `ITER` per turn instead of an `ITER` plus a call.
- The `oskel build` CTest cases now run the same fixture list on Windows as on
  Linux. Windows registered only two cases (`build_binary` and
  `build_binary_deep_recursion`) against Linux's ten, so the Windows PE path was
  exercised by two programs while the shared AOT backend was covered by ten —
  the gap the 1 MiB stack reserve slipped through. The runners
  (`tests/build_binary.cmake`, `tests/build_error.cmake`,
  `tests/aot_runtime_error.cmake`) are now portable: the Windows output keeps
  its `.exe` suffix and the static-link `ldd` check is Linux-only. The
  Windows-only `tests/build_binary_pe.cmake` is gone, and one list registers
  every case on both hosts.
- The AOT backend compares two arrays or maps by content, like the hosted
  engine, instead of by pointer identity. `[1, 2] == [1, 2]` is now true in a
  compiled binary, and `in` over an array of arrays matches the VM. The
  equality helper tracks the pairs already under comparison on the stack, the
  same `visited` rule as `Value::equals`, so a cyclic structure compares equal
  to an isomorphic one and terminates instead of recursing forever.
- `examples/tui_editor.oskl` now exercises every feature its header claims:
  the non-null assertion `!!`, safe access `?.` with `??`, a union return type
  (`configValue`), `byteLen`/`buffer`/`cstring` and a range, all checked by the
  self-test. The header's FFI list is corrected (`system`, not `stty`), it
  documents both ways to run the example, and the untestable parts
  (`render`/`readKey`/`enableRawMode`/`restoreTerminal`) are called out. The
  self-test cleans up its temporary file, and the editor reports a clear status
  for `Ctrl-S`/`:wq` with no file name and for a failed `:wq`.
- The README documents the VM/AOT split explicitly (a "What runs where" section):
  the AOT backend covers the language core, so collection methods (`arr.push`,
  `map.keys`, `str.upper`), `pcall`, the remaining standard-library builtins and
  catchable `try`/`catch` are VM-only in 0.1.0, while structural equality and
  `map.get` behave differently in an AOT binary. The FFI callback dependency on
  `libffi` and the JIT's narrow scope are now stated in the README too.
- `DEVELOPMENT.md` marks PHASE 4 completed and notes that `env.cpp` is unused
  dead code (kept only by `tests/gc_test.cpp`).

### Removed

- **The unused `Env` scope chain and `Function::closure`.** The VM keeps locals
  in reference-counted `Cell`s and `Function::upvalues`, so `Env` was never
  constructed and `closure` was only ever assigned by the GC test. `src/env.h`
  and `src/env.cpp` are deleted, the field is dropped from `Function`, and the
  `envGcOps` table and the closure edge in the `value.cpp` function visitor go
  with them. The three `gc_test.cpp` cases are rewritten over `Cell` and
  `Function::upvalues`, which is what the VM actually uses.

### Fixed

- **A `cstring` returned by a C function is a `cstring` in the AOT backend
  too.** `extern "C" fn strchr(...): cstring` came back boxed as a string, so
  `type()` said `"string"` where the VM says `"cstring"`, `found == "llo"` was
  true where the VM says false (a `cstring` compares as a handle), and
  `"x" + found` built a string where the VM raises "unsupported operand
  types" — a silent divergence, not a crash. The thunk now boxes the address as
  a `Ptr` of kind `CString`, the same handle `cstring(text)` produces, and a
  `Ptr` argument crosses as its own NUL-terminated bytes so the handle can be
  fed back into another C function. A `cstring` field of a returned struct is
  boxed the same way. The freestanding image is untouched (it emits no thunk)
  and stays byte for byte identical. Pinned by
  `tests/native_build_extern_hosted.oskl` and
  `tests/native_build_extern_memory_struct.oskl` (BACKLOG §6 item 23).
- **`clock()` in a compiled binary now reports elapsed seconds instead of
  `inf`.** The AOT emitter converted the nanosecond count to a double with
  `cvtsi2sd` but loaded the divisor `1000000000` with `movqToXmm`, which copies
  the *bit pattern* of the integer into the XMM register. Read as a binary64
  that pattern is a denormal near `4.9e-315`, so the division overflowed to
  `+inf` and every difference of two readings was `nan`. The divisor is now
  converted with `cvtsi2sd` as well. The existing fixture only asserted
  `clock() >= 0.0` and monotonicity, and both hold for `inf`; it now bounds the
  value, so the regression fails the suite.
- **`oskel build` no longer rejects a class-MEMORY `extern "C"` struct on an
  engine built without libffi.** The compiler validated every declaration
  against the *build's* ABI capabilities, which derive from `OSKEL_HAVE_LIBFFI`;
  the AOT backend, however, emits its own thunks and marshals a struct larger
  than 16 bytes natively (stack-passed, `sret`-returned), so it never needed
  libffi for it. The two were conflated, and the hosted fixture failed on any
  machine without `libffi-dev` even though the emitted code was correct. The
  compiler now asks `validateSignature` with the destination's capabilities
  (`Compiler::setAbiCapabilities`): `oskel build` passes
  `ffi::kAotAbiCapabilities`, the interpreter keeps this build's
  `AbiCapabilities{}`. A variadic stays rejected for the AOT destination
  regardless of libffi, because the backend does not lower a variable argument
  list (PHASE 7f.5). `oskel.build_hosted_extern_memory_struct` now passes with
  no libffi installed.

- **The VS Code grammar highlighted syntax the language does not have and
  missed three real builtins.** `0x10`, `0b1010` and `0o17` were split into `0`
  and a name, because the decimal rule ran first; the lexer accepts all three
  prefixes. `time`, `memSize` and `args` were builtins the grammar never
  highlighted, `@MustUse` and `self` were plain text, and a struct literal
  (`Point { x: 1 }`) or a constructor call (`Point(3, 4)`) did not name a type.
  In the other direction the grammar advertised `===`, `!==` and `->`, none of
  which the lexer produces, so a file using them looked valid and failed to
  compile. The auto-closing pair for `/*` also inserted a space (`" */"`), and
  there was no indentation rule at all.

- **`bindgen` no longer emits a declaration the compiler rejects on a
  non-System V ABI.** The tool promises that every declaration it writes as
  active code compiles, and three shapes broke that promise — all of them on
  Windows and macOS, which is why only the `windows-latest` job caught it. The
  register budget was counted in *parameters* while the compiler counts
  *eightbytes*, so `struct Q { double x; double y; }` plus five scalars came out
  as six parameters and seven eightbytes, and the generated module failed
  `oskel -c` with "may pass at most 6 register-sized values". A struct by value
  was emitted regardless of the target ABI, although `OSKEL_FFI_STRUCT_BY_VALUE`
  is true only on System V AMD64 without Windows. A struct inside a callback was
  emitted even though the compiler always rejects it. The fix removes the
  duplicated rules instead of patching each one: `ffi::validateSignature` and
  `ffi::validateTypeSpec` take an `ffi::AbiCapabilities` (this build's by
  default, `ffi::kFullAbiCapabilities` for "is the shape in the vocabulary at
  all?") and `bindgen` asks twice — a shape the vocabulary cannot express is
  skipped with the compiler's own reason, while one only some builds can
  marshal is written commented out, which is how a variadic was already
  handled. A fourth divergence went with them: an anonymous
  `struct { int x; }` inline in a signature has no name to spell and used to be
  emitted as a scalar `int32`; it is now skipped. Covered by new
  `tests/bindgen_test.cpp` cases (the eightbyte budget, the anonymous struct)
  and by making the existing struct-by-value and variadic assertions
  ABI-aware, so the suite is green on both a System V and a Microsoft x64
  build; the end-to-end test still feeds the generated module to `oskel -c`,
  which is the property that actually failed.

- **`bindgen` no longer drops a declaration in silence.** A function returning
  a function pointer (`int (*signal(int, void (*)(int)))(int);`) vanished
  without a `// skipped:` comment and without being counted, which broke the
  tool's "never silently mis-translate" contract; it is now reported as a
  callback the vocabulary cannot express, while a function-pointer *variable*
  (`int (*fp)(void);`) stays silently ignored, since it is not a function. Two
  malformed diagnostics are corrected as well: the skip reasons read as noun
  phrases (`'cb_t' is not expressible in the FFI vocabulary (callbacks are not
  generated)`, `'MyType' is not a known type`) instead of concatenating a
  sentence fragment after `parameter type `, and a type the vocabulary does not
  know *after a modifier* (`unsigned __int64 x`) is now reported instead of
  discarding the whole declaration. No token, AST node, parser rule, opcode,
  VM or compiler change: `bindgen` only writes the `extern "C"` the engine
  already accepts, and the end-to-end fixture is unchanged.

- **AOT: silent memory corruption when a rendered collection crossed 64
  bytes.** `oskel_sb_append_escaped` (the helper that renders a quoted string
  into a collection's text) kept its loop index in `r13` and pushed/popped it
  around the loop. `r13` is `kAotArenaCursor` — the arena's next-free pointer
  (`include/native/entry.h`) — and the loop calls `oskel_sb_append`, which
  *allocates* a fresh block once the builder outgrows its 64-byte initial
  capacity. Two things then went wrong: the allocator read the clobbered `r13`,
  and the closing `pop r13` rewound the cursor past blocks already handed out.
  The symptom was silent corruption of `str()`/`repr()`/`print`/interpolation
  output (a garbled line, or a crash) for any array or map of strings whose
  rendering passed 64 bytes — nondeterministically, since it depended on the
  arena layout. The loop index now lives in a caller-saved scratch (`r11`) and
  is reloaded from its stack slot after every call. Covered by
  `tests/native_build_string_repr.oskl`, which renders arrays and maps of
  strings well past the initial capacity and is compared with the VM byte for
  byte.

- AOT: the remaining in-place and query array methods now work in a compiled
  binary: `shift`, `unshift`, `insert`, `removeAt`, `contains`, `indexOf` and
  `clear`. They bind like `push`/`pop` (the receiver goes into a shared cell and
  the method body is an ordinary closure reached through `oskel_call`), so no
  opcode and no compiler change are needed. The AOT `oskel_member_get` answered
  every one of them with "value has no such member", a VM/AOT divergence. The
  member dispatch now resolves the nine bound array names through a
  selector-indexed table, `shift`/`removeAt` return the removed item (or nil
  when empty), `unshift`/`insert`/`clear` return the receiver, `contains`/
  `indexOf` scan with structural equality (an array or map needle compares by
  content) and a negative index counts from the end, matching the hosted
  binder's messages and exit code on the failure paths (bad arity,
  `insert()/removeAt() index out of range`). Covered by `tests/lower_test.cpp`
  (`testExecArrayMethodsInPlace`), `tests/freestanding_test.cpp`
  (`test_array_methods_inplace`) and a `tests/build_binary` fixture.
- Tests: the bare-metal wall-clock boot test now writes its image through the
  portable `tempPath()` helper instead of a hard-coded `/tmp/...`, so it runs on
  Windows too. `test_qemu_wall_clock` was the only one of the five boot tests
  that still named `/tmp` directly; `writeFile` failed silently there, QEMU
  booted a kernel that did not exist and the guest printed nothing, which the
  test reported as an empty integer. `writeFile` now fails loudly when it cannot
  open the image, so a bad path reads as a write error instead of a silent
  empty guest.
- AOT: `**` now accepts a float/double operand or a negative exponent, like the
  hosted engine. `oskel_pow` only lowered int/int with a non-negative exponent;
  every other numeric pair failed with "unsupported operand types for '**'", so
  `2 ** 0.5`, `2.0 ** 3`, `2 ** -1` and `2.0f ** 3.0f` ran in the VM but not in
  a compiled binary — a VM/AOT divergence. The helper now takes the same
  int/float/double promotion as `ops::binary`: int/int with a non-negative
  exponent keeps the wrapping integer loop, and every other numeric pair
  converts to binary64, calls the embedded musl `pow` already used by the `pow`
  builtin, and re-tags the result with `makeNumeric`'s rank rule (binary32 only
  when at least one operand is a float and none is a double). The result type is
  decided before the call, since the embedded `pow` clobbers the volatile
  registers. Covered by `tests/lower_test.cpp` and a `tests/build_binary`
  fixture (`tests/native_build_pow.oskl`).
- AOT: a negative string index now counts code points from the end, like the
  hosted engine. `"abc"[-1]` is `"c"` and `"héllo"[-1]` is `"o"` in the VM, but
  the string branch of `oskel_table_get` passed the raw index straight to
  `utf8CharAt`, which walks forward only, so a compiled binary reported "index
  out of range" and exited 70 on a program the VM accepts. The branch now
  rebases a negative index against the code-point length (the same rule
  `ops::normalizeIndex` applies to an array index), so the VM and the AOT
  backend agree; an out-of-range index still reports the error. Covered by
  `tests/freestanding_test.cpp` (`test_negative_string_index`).
- AOT: `arr.push`/`arr.pop` now work in a compiled binary. The hosted engine
  binds both to a native closure that captures its receiver, so `a.push(3)`
  appends in place and returns the array, and `a.pop()` removes and returns the
  last item (or nil when empty); the AOT `oskel_member_get` only knew `.length`,
  so `a.push` failed at run time with "value has no such member" — a
  VM/AOT divergence. `oskel_member_get` now returns a bound method built the
  same way the hosted `bindArray` does: the receiver is stored in a shared cell
  (a closure upvalue) and the method body is reached through the ordinary
  `oskel_call` path, so the bytecode and the compiler are unchanged. A
  `tests/build_binary` fixture pins the binary against the VM on Linux and
  Windows.
- The `oskel build` end-to-end tests (`tests/build_binary.cmake`,
  `tests/build_error.cmake`, `tests/aot_runtime_error.cmake`) wrote their
  generated binary to a fixed name under `CMAKE_CURRENT_BINARY_DIR`. That
  variable is the same in every `cmake -P` run, so under `ctest -j` the
  registered tests (each a separate process) clobbered one another's output:
  one test removed the file another had just built, or ran a binary produced
  from a different fixture, and the suite failed intermittently with "oskel
  build did not create ..." or "the generated binary disagrees with the VM".
  Each test now passes its unique CTest name (`-DOSKEL_TEST_NAME`) and writes
  to `${OSKEL_TEST_NAME}${exe_suffix}`, so the output paths never collide. A
  parallel run is now deterministic.
- AOT bare metal: the trampoline now sets `CR4.OSFXSR` and `CR4.OSXMMEXCPT`
  (bits 9 and 10) in addition to PAE, so the SSE instructions the float path
  emits execute instead of raising `#UD`. With no IDT installed that fault was
  a triple fault, so any program doing float *arithmetic* (`1.0 / 3.0`, a
  `float` comparison) hung the machine silently, while printing a float
  *literal* worked because it only exercises the integer `dtoa`. The 64-bit
  entry point also brings COM1 up (mask interrupts, divisor 1 for 115200 baud,
  8N1, enable the FIFO) before the program runs, so a real 16550 transmits
  rather than only QEMU's emulated one. `tests/bare_metal_test.cpp` pins both:
  a structural check for the CR4 sequence and an end-to-end float-arithmetic
  boot under QEMU.
- AOT: `+` on two arrays now concatenates in a compiled binary. The hosted
  engine builds a fresh array with the left items followed by the right items
  and leaves both operands unchanged (`docs/language.md`: "concatenation of
  strings or arrays"; `tests/06_operators.oskl` asserts `[1] + [2] == [1, 2]`),
  but the AOT `oskel_arith` rejected the pair as "unsupported operand types", so
  a program that ran on the VM exited 70 as an AOT binary — a mis-compiled
  image, which the backend must never emit. `oskel_arith` now dispatches `+` on
  two arrays to the new `oskel_array_concat` helper (one `ADD` path, no new
  opcode), and a `tests/build_binary` fixture pins the binary against the VM on
  Linux and Windows.
- A compiled binary printed `0 1 2` for `for c in "abc"` instead of `a b c`.
  The `str` branch of `oskel_iter_next` built the character but fell through
  into the `range` block, which overwrote `rax:rdx` with the cursor index; a
  missing `jmp` after the string was built. The VM was correct, so this was an
  AOT-only divergence, now pinned by `tests/freestanding_test.cpp`.
- A `struct` name and an import binding the same name no longer coexist
  silently. `struct Point { ... }` plus `import std.math as Point;` used to
  leave both alive: `Point { ... }` stayed a struct literal while
  `Point.sqrt(9.0)` resolved to the alias, so the winner was undefined. The
  collision is now a compile error in both source orders and for every import
  form (alias, wildcard, selective), reported by `recordImportBinding` within a
  chunk and by `compileStructDecl` across REPL entries. A struct is
  compile-time metadata, not a value binding, so it is not covered by the
  "a local `let`/`var`/`fn` wins over an import" rule.
- A Windows AOT binary was killed with no message when a program recursed a few
  thousand frames with a non-trivial frame. The PE emitter reserved only 1 MiB
  of stack (the Windows default) while the AOT runtime has no call-depth guard,
  so the recursion a native binary reaches is bounded only by the OS stack;
  Linux hands a process 8 MiB (`ulimit -s`), so the same program ran there and
  was torn down silently on Windows (exit code 1, no output). The emitter now
  reserves 8 MiB, matching Linux, and `pe_test` pins the value. Covered by
  `tests/native_build_deep_recursion.oskl` (`oskel.build_binary_deep_recursion`
  on Linux and Windows).
- `chr(code)` now rejects a lone surrogate (U+D800..U+DFFF) instead of
  encoding it as CESU-8 (three bytes, invalid UTF-8), matching the `\uXXXX`
  escape. The check lives in the builtin, so the VM and the AOT backend reject
  the same value with the same message (`chr() code point is a surrogate`) and
  the same exit code. The scalar values on either side of the range
  (U+D7FF, U+E000) still encode.
- A `\uXXXX` string escape whose value is a lone surrogate (U+D800..U+DFFF) is
  now a compile error instead of producing a string with invalid UTF-8. The
  lexer previously encoded the code point as CESU-8 (three bytes), so
  `"\uD800"` yielded bytes the rest of the language (`len`, indexing, `==`)
  treated as one character but that are not valid UTF-8. The check lives in the
  lexer, so the VM and the AOT backend reject the same source identically.
- `extern "C"` declarations on Windows could not name the Win32 API. The
  development engine's `lookupSymbol` searched only the process image and the
  C runtime, so a declaration such as `GetTickCount` or `Sleep` — which live in
  `kernel32.dll` and have no CRT equivalent — failed at run time with
  `extern "C" symbol '...' was not found in the host`. The search now also
  covers `kernel32.dll`, matching the set of modules `dlsym(RTLD_DEFAULT)`
  reaches on POSIX; the CRT names still resolve.
- AOT: `double(f)` on a `float` operand returned `0` instead of the widened
  value. A boxed `Float` already holds its value widened to binary64, but the
  `double` builtin widened the payload a second time, reading the binary32 bits
  as binary64. The `sqrt` stub had the same shape, so both are fixed together.
  `tests/native_build_conversions.oskl` pins the conversions against the VM
  (the script tests that cover them only run on the hosted engine).
- The PE emitter padded the image only to the end of `.text`'s bytes, not to
  the `SizeOfRawData` the section header declares, so the file could end up to
  `FileAlignment` bytes short of the image it described. Windows rejected such
  an `.exe` with `ERROR_BAD_EXE_FORMAT` (Wine tolerated it, which hid the bug);
  the same short image made `pe_test` hang on Windows when it launched the
  rejected binary and the loader's error dialog blocked. The emitter now pads
  to the declared size and publishes the IAT data directory
  (`DataDirectory[12]`), which was left zero. `pe_test` also measured its
  `call [ExitProcess]` displacement from two bytes past the call site, so the
  stub faulted once the image loaded; the offset is now exact. `pe_test`
  asserts the image size and the IAT directory on every platform.
- The PE import directory table held one descriptor per imported function
  (four identical kernel32.dll descriptors) instead of one per DLL, which the
  PE/COFF specification requires ("one entry for each DLL"). Windows tolerated
  the duplicates, so it never surfaced at run time, but the table was
  non-conformant and `objdump` interpreted it as four kernel32.dll imports.
  The emitter now writes a single descriptor for kernel32.dll followed by the
  null terminator, and `pe_test` pins the descriptor count.
- FFI: two `extern "C"` declarations of the same C symbol with different
  signatures are now a compile error instead of a silent last-wins. The check
  spans the whole program, so a conflict between two imported modules is caught
  as well.
- Removed leftover debug `printf` output from the compiler, VM and PE test
  suites.
## [0.1.0] - 2026-11-14

The first public release. Oskel is a dynamic, general-purpose language
implemented from scratch in C++17: lexer, parser, AST, bytecode compiler,
register-based VM, AOT backend, JIT and standard library, with no external
dependencies beyond the C++ standard library.

### Added

- **Language core**: `nil`, `bool`, `int` (64-bit), `float` (binary32),
  `double` (binary64), `string`, `error`, `array`, `map`, `function` and
  `range` values; `var`, `let` and compile-time `const` bindings with block
  scope; first-class functions, recursion, `=>` lambdas and variadic
  `rest...` parameters; real closures over shared cells.
- **Operators**: arithmetic, logical, bitwise, comparison, ternary and
  compound assignment, including the short-circuiting `&&=`, `||=` and `??=`.
- **Control flow**: `if`/`else`, `while`, classic `for`, `for ... in`
  (arrays, maps, strings and ranges, with the `for k, v in map` key/value
  form), `switch` on literals and integer ranges, `break`/`continue`, the
  post-test `do { ... } while (cond);` loop, `defer { ... }` and brace-less
  single-statement bodies.
- **Types and nullability**: optional annotations (`let x: int = 5`), local
  inference, nullable `T?`, unions (`T | E`), `@MustUse`, and the null-safe
  expressions `?.`, `??` and `!!`.
- **Strings and collections**: `"${expression}"` interpolation with UTF-8
  support, ordered arrays and maps with insertion-order iteration, ranges
  (`1..5`, `0..=10`, `5..0`) and slicing (`s[1:3]`, `a[::2]`, `a[::-1]`).
- **Error handling as values**: `error(message, code?)`, `isError`, `pcall`,
  `try expr`, `expr catch default` and the dedicated `error` value type.
- **Modules**: Java-style `import` (qualified, wildcard `.*`, alias `as` and
  selective `{ ... } from`) with compile-time conflict detection and a
  reserved `std.` prefix.
- **C interop**: `extern "C" { ... }` blocks and `native fn` declarations,
  marshalling scalars, strings, pointers and structs by value without
  `libffi`, plus callbacks from C into Oskel through `libffi` in the
  development engine.
- **Standard library**: `std.math` and the builtins for strings, arrays,
  maps, math, files, console and utilities.
- **Development engine**: a register-based bytecode VM, an interactive REPL
  with session state (`:help`, `:load`, `:vars`, `:clear`), and a JIT that
  compiles integer leaf functions to native x86-64.
- **AOT backend**: `oskel build file.oskl` compiles the bytecode to a
  self-contained, statically linked executable with no libc and no runtime to
  install (`ldd` reports "not a dynamic executable").
- **Tooling**: `oskel -c` for a full compile check, diagnostics with file,
  line, column, code snippet and stack trace, and a VS Code
  syntax-highlighting extension.
- **Packaging**: `.deb`/`.rpm` (Linux), an Inno Setup installer (Windows),
  `.pkg`/`.dmg` (macOS) and the VS Code extension (`.vsix`), published as
  GitHub Release assets with a `SHA256SUMS` file on a `v*` tag.

### Notes

- The development engine ships a JIT; the AOT binary never contains it, and
  the JIT never changes the result of a program.
- The AOT backend targets `x86_64-linux-sysv`; on any other target `oskel
  build` reports the unsupported target instead of emitting bytes.

[Unreleased]: https://github.com/yasmramos/Oskel/compare/v0.8.0...HEAD
[0.8.0]: https://github.com/yasmramos/Oskel/compare/v0.7.0...v0.8.0
[0.7.0]: https://github.com/yasmramos/Oskel/compare/v0.6.0...v0.7.0
[0.6.0]: https://github.com/yasmramos/Oskel/compare/v0.5.0...v0.6.0
[0.5.0]: https://github.com/yasmramos/Oskel/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/yasmramos/Oskel/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/yasmramos/Oskel/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/yasmramos/Oskel/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/yasmramos/Oskel/releases/tag/v0.1.0
