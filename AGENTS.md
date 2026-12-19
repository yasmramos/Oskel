# AGENTS.md — agent instructions

Instructions for AI agents working on Oskel. The project conventions (the
language specification, the architecture rules and the development phases) live
in `DEVELOPMENT.md`; this file records how to deliver work and how to behave.

The system-level description -- the value model, the runtime contract, the
module ABI and the portability strategy -- is `docs/architecture.md`.
Read it before changing the engine; `DEVELOPMENT.md` is the phase plan.

Open backlog items are in `docs/BACKLOG.md`; a finished one moves to
`docs/BACKLOG_CLOSED.md`, which keeps its full text and an index of every closed
item. Item numbers are stable and never reused, so a `§N #M` reference that is
not in `docs/BACKLOG.md` resolves in `docs/BACKLOG_CLOSED.md`. The closed
index therefore never reuses a number the active list still answers: a
closed item that would collide moves to the next free number (a sweep, not a
rename, with every reference that meant it repointed in the same change),
and `tools/backlog_numbers.py` -- CTest `backlog_numbers` -- fails the suite on
a collision, on a number repeated inside one section, or on a reference that
names an item neither file has.

## Delivery

- **Bring the remote changes before starting any work.** Run
  `git fetch origin` and merge (or reset the base to) the current
  `origin/main` **before** creating the work branch. Do it again before
  opening the PR and after any other PR lands. Starting from a stale tree is
  what turns a clean PR into a conflict: `main` moves while the branch is
  being written, and a later PR that touches the same lines makes the branch
  `dirty` without any push to it.
- **Every finished task ends with a pull request against `main`.** Do not
  wait to be asked. `main` is the base branch (CONVENTIONS.md §2).
- Branch naming: `feat/phase-X.Y.Z-<slug>`, `fix/<slug>`, `docs/<slug>`.
- Commit messages: English, Conventional Commits, imperative summary.
  Author/committer `yasmramos <yasmramos95@gmail.com>`. **No AI attribution**
  of any kind (see Commit authorship below): no `Generated with ...`, no
  `Co-Authored-By:` bot trailers.
- One logical change per commit.
- **A pull request that changes the rendered UI must include screenshots.**
  Attach at least one image of the new state to the PR body. When the change is
  interaction-only, attach a short GIF (preferred) or two before/after frames:
  a still image cannot show motion. Generate it from a real example with
  `python3 tools/capture_ui_screenshots.py --only <name>` (add `--gif` for the
  animated examples) or the headless `--dump` renderer, and commit the image
  beside the example. A text-only description is not enough for a widget,
  layout, theme or window change; a backend-only change that leaves the
  display list identical may cite the existing screenshot instead.
- **A defect you find is yours to fix.** When a run, a review or a failing job
  turns up a bug outside the task you were given -- a red test on another
  platform, a fixture that only passes on a fresh tree, a doc that drifted --
  fix it in the same session, with its own commit (and its own PR when it is
  unrelated), instead of reporting it as a caveat and moving on. A BACKLOG
  entry is the last resort, not the first: it is for work that genuinely
  cannot be done yet (a platform nobody can test, a design decision that is
  not yours to take), and it has to name what unblocks it.
- Before opening the PR: build clean and the full CTest suite green
  (`ctest` in the build directory).
- **Never block the session on a build or a test run.** The user gets an
  answer while the compiler runs, not after it: start the build in the
  background, keep working, and monitor the log (see Build and tests).

### A pull request is not finished until it is mergeable

Creating the PR is the middle of the task, not the end. Check all of the
following when you revisit the PR or when the user asks for its state, and fix
what is not true rather than reporting it as a caveat:

- **Never block on CI/CD.** After pushing, do not poll, sleep-loop, or keep the
  session open waiting for workflows to finish. Report the PR URL and which
  checks are still pending, then continue with the next task or hand off. CI is
  asynchronous: a failure discovered later is fixed with a follow-up commit on
  the same branch.
- **`mergeable` is true and `mergeable_state` is `clean`.** Read it back from the
  API (`GET /repos/{owner}/{repo}/pulls/{n}`) — `gh pr view` and the tool that
  creates the PR both report the state as computed *before* the last push, and
  GitHub needs a moment to recompute after a push, so re-read until the field is
  no longer `null`. A `dirty` state means a conflict with `main`: merge
  `main` in, resolve it, re-run the suite, push. A `behind` state means the
  branch needs the base merged in. Never open a PR and leave it conflicting.
- **The base is `main`.** The repository keeps one long-lived branch: every
  task lands on `main` through a pull request, and a release is a tag cut on it
  (CONVENTIONS.md §2). A PR based on `develop` names a branch that no longer
  exists, and GitHub closes it the moment that base is deleted.
- **Every CI job is green**, not just the one you expected to break. Read each
  failing job's log and name the real cause. A red job that is infrastructure
  (a registry 503, a runner image change) is re-run once and then reported as
  infrastructure, with the evidence — never as "probably flaky".
- **The suite is green *on the merge commit*.** CI tests `main` merged with
  the branch, so a file another PR added after you branched is already in the
  tree CI builds. Run `git fetch && git merge origin/main` locally and run
  `ctest` before pushing, or a hard-coded path in someone else's new test will
  fail all eight runners (that is exactly how `vscode_grammar` broke).
- **When several PRs are open at once, open them in dependency order and
  re-check the earlier ones after the later ones land.** A later PR that touches
  the same lines makes an earlier one `dirty` without any push to it. Re-read
  every open PR's `mergeable` at the end of the session, not only the one just
  created.

## Response language

- Reply to the user in **Spanish**. All repository artifacts (code, comments,
  docs, commit messages, PR titles/bodies) stay in **English**.

## CI

- Two workflows: `cmake-multi-platform.yml` builds and runs the full CTest
  suite on every pull request, and `artifacts.yml` builds the release
  artifacts. Both cover Linux, Windows and macOS — keep the three in step. A
  platform missing from the `cmake-multi-platform.yml` matrix passes CI while
  never being built, which is how a macOS-only break slips through.
- `cmake-multi-platform.yml` carries a `netbeans` job beside the matrix: it
  installs Apache NetBeans 32 (the `netbeans-32-bin.zip` from `dlcdn.apache.org`,
  verified against Apache's `.sha512` and cached by version), points
  `NETBEANS_HOME` at the unpacked platform and runs `netbeans_module`, which is
  the only place `ant netbeans` compiles the module's NetBeans-facing classes
  and the generated layer is read back. Without it the module build is skipped
  on every runner and a Java source that stopped compiling ships green. One
  Linux job covers it because the module's Java is portable; the job compiles
  and validates the module, it does not start the IDE.
- `artifacts.yml` does **not** run on a pull request or a branch push: a `v*`
  tag publishes, and a nightly run at 02:00 UTC (plus a manual
  `workflow_dispatch`) keeps the packaging path honest without building
  installers on every PR. The gate for a pull request is
  `cmake-multi-platform.yml` alone.
- **A closed pull request cancels the run its branch still has queued.** Both
  `cmake-multi-platform.yml` and `format.yml` also trigger on
  `pull_request: closed`: the run joins the pull request's concurrency group,
  so it cancels the run still queued (or running) for that branch, and every
  job skips the event itself. A queued run is otherwise never cancelled when
  its pull request is merged, and every merge left an eleven-job run behind —
  31 of them waiting at once put jobs twelve hours back and cost a macOS job
  the 24-hour limit. A push to `main` does not cancel the run in progress for
  the same reason: the newest merge waits behind it, so a run reaches the end
  and the merge commit is actually verified. The group is the **pull request
  number**, never `github.ref`: on a `closed` event the ref names the base
  branch, and a ref-keyed group made every merge cancel the `main` build
  instead of its own.
- The `cmake-multi-platform.yml` matrix is `os` × `c_compiler` with
  `include`/`exclude` pinning one `cpp_compiler` per job. Adding an `os` means
  adding its real compiler to `include` *and* excluding the impossible pairs,
  or the product grows dead jobs.
- Compilation is cached with `hendrikmuhs/ccache-action` (ccache on Unix,
  sccache on Windows) and CMake's compiler launchers. Unix jobs use Ninja, and
  both `cmake --build` and `ctest` run with `--parallel`. The ASan/UBSan job is
  split into four test-number shards (`ctest -I <shard>,,4`): a single serial
  run took over 30 minutes. Keep the cache keys distinct per job so a Debug
  sanitizer cache never displaces a Release one.
- QEMU is installed by `.github/actions/install-qemu`, which caches the apt
  package, the Homebrew download and the Windows install, and sets
  `OSKEL_REQUIRE_QEMU`. Windows downloads weilnetz's pinned `2026.8.11`
  **date-stamped snapshot** directly and verifies its SHA512: the Chocolatey
  `qemu` package points at a `/w64/` URL that now returns 404, and the host
  certificate is expired, so the installer is fetched with `curl -k` and
  authenticated by the pinned hash. The snapshot reports
  `QEMU emulator version 11.1.0 (v11.1.0-12130-ge470268ff4)`. The `2026.12.1`
  snapshot never returns from `isa-debug-exit`, so `bare_metal_test` hung until
  the CTest timeout and turned every Windows job red for a reason outside the
  tree. Unpin only after a newer snapshot is verified to boot.
  `bare_metal_test` also carries its own `TIMEOUT 300`, so the next emulator
  regression costs five minutes instead of the whole job.
- The `Format` workflow (`format.yml`) checks **only the lines the pull request
  changes**, against the pull request's base sha, with `clang-format==23.1.5`.
  A build-clean branch can still be red there, so reproduce it before pushing:
  `pip install clang-format==23.1.5`, then
  `git clang-format --binary clang-format --diff --extensions c,cc,cpp,h,hpp
  <base-sha> -- . ':(exclude)src/core/unicode_case.cpp'
  ':(exclude)include/unicode_case.h'`; `--diff` prints what it wants and exits
  1, and the same command without `--diff` applies it. A hand-wrapped call that
  clang-format would join onto one line is exactly how this fails while every
  build is green.
- **Every text file is LF, and `.gitattributes` is what enforces it.** A CRLF
  working tree turns two tests red for reasons that look unrelated:
  `oskel fmt --check` reports the file as one it would rewrite
  (`filecheck.format_check`) and `std_docs` sees every committed `docs/std`
  page as stale, because the checked-out bytes carry a carriage return and the
  freshly rendered ones do not. Windows runners check out with
  `core.autocrlf` on, so `* text=auto eol=lf` is what keeps the tree
  byte-identical; `.bat`/`.cmd` are the exception and keep CRLF.

## Build and tests

- **A build or a test run never blocks the session.** `cmake --build` and
  `ctest` take minutes on this tree, so running them in the foreground leaves
  the user without a reply while the tool waits, and a soft timeout can abort
  the build halfway. Start them in the background with the output redirected to
  a log and the PID recorded:
  `cmake --build build -j4 > /tmp/oskel-build.log 2>&1 & echo $! > /tmp/oskel-build.pid`,
  and the same shape for the suite from the build directory:
  `(cd build && ctest --parallel 4) > /tmp/oskel-ctest.log 2>&1 &`.
  Keep working on the next step (read the diff, review a file, prepare the
  commit) and poll with `tail`, `grep` and `kill -0`; report the result only
  after the process has exited and the log's final status has been read. Never
  `sleep`-loop on it, never call a suite green before seeing its summary, and
  never leave a background build orphaned: a failed one is read, fixed and
  restarted in the same session.
- `cmake -S . -B build && cmake --build build -j4 && (cd build && ctest)`.
  The suite globs `tests/*.oskl` and `examples/*.oskl` at **configure time**, so
  a new example or test needs `cmake -S . -B build` again before `ctest` picks
  it up (the build alone will not).
- An example is a **program, not a snippet**: `examples.<name>` runs it on the VM
  and `oskel.build_examples` builds it for the native target, so an example that
  the AOT backend rejects (a closure reading a local declared later resolves to a
  never-assigned global, which `oskel build` refuses) fails the suite. It does
  not *run* the images -- several examples are interactive -- so the VM output is
  the reference. `tui_editor.oskl` is excluded from the build guard: it reads the
  terminal through `extern "C"`, so it is a hosted-only program.
- Full projects under `examples/<name>/` are outside the `examples/*.oskl`
  glob. `examples/ledger` is driven by `oskelp.example_ledger`;
  `examples/baremetal-hello` is driven by `oskelp.example_baremetal`
  (`tests/run_example_baremetal.cmake`), which runs `oskelp check` and
  `oskelp test`, builds the multiboot image and boots it under QEMU when
  `qemu-system-x86_64` is on `PATH`. The kernel is a project, not a globbed
  example, so adding or changing it does not need a new `examples.<name>` entry.
- A user `@interface` may be **declared in one module and used in another**.
  The parser probes the provider through `Parser::AnnotationScanner`, the fourth
  module scanner beside enums, interfaces and classes (`ModuleScanners` in
  `src/frontend/cli.cpp` cross-wires all four, and every driver must set it:
  `cli.cpp`, `cli_emit.cpp`, `check.cpp` and `main.cpp` -- a driver that forgets
  it rejects the imported use as `unknown attribute`). An import seeds the
  spelling (`Route`, or `alias.Route` for a qualified import), the declaration
  is validated against the provider's fields and defaults, and the AST records
  the declaring module on `AnnotationUse::module`. A local declaration owns its
  plain name; two imports binding one plain name to different modules is
  `ambiguous annotation '@X'`, never a silent pick. A name starting with `_` is
  private and the scanner must not export it. A selective import of an
  annotation is accepted by `compileImport` as a compile-time export with no
  table entry, which is why the annotation map is consulted there and why
  `--annotations-json` reports the declaration only in its own module.
- `@Test` marks a top-level `fn` with no parameters and a `void` (or omitted)
  return type; `Test` is reserved like `MustUse`, so `@interface Test` is an
  error. `oskelc --list-tests <file> [-o <out>]` (and `oskel --list-tests`) is
  a front-end-only query that prints the names, one per line. `oskelp test`
  calls it through the compiler instead of re-parsing Oskel, writes a runner
  that appends `name();` to the test source, and runs one process per function
  so a panic does not hide its siblings; a file without `@Test` keeps the
  whole-program exit-0 contract. The runner is deleted after each run, the
  native binary stays in `target/tests`. `oskelp test <filter>` selects a
  subset after discovery: the filter is a case-sensitive substring of the file
  path or the `@Test` name, a file-path match selects every function in it, and
  a whole-program file is one test selected by its path. The summary reports
  `N filtered out`; a filter that matches nothing exits `0`.
  `tests/run_oskelp_case.cmake` covers discovery, isolation, filtering and both
  engines.
- `std/test.oskl` is the **explicit** test framework: `run` registers a root
  suite, `suite` nests one, `test` declares a case, and
  `beforeAll`/`afterAll`/`beforeEach`/`afterEach` provide the hooks. It is pure
  Oskel over the portable surface and needs no annotation processor, so a file
  that uses it is an ordinary program: `oskelp test` runs it whole and uses its
  exit code. A failing assertion is caught by `pcall`, so the remaining cases
  still run and the runner exits `1`. A filter selects such a file by its path
  but cannot select its internal cases, which exist only at run time. Do not mix
  `run` with `@Test` in one file; `tests/run_oskelp_case.cmake` covers both
  engines.
- `oskelp bench [<filter>]` runs every `benches/**/*.oskl` as an ordinary whole
  program and reports the best wall-clock time of `--iterations` runs (default
  one). There is deliberately no `@Bench` annotation and no harness API: the
  compiler stays minimal, the harness times the process, and a benchmark that
  needs a tighter measurement uses `clock()` itself. `--native` compiles once
  into `target/benches/` and times the binary; the filter is the same
  case-sensitive path substring as `test`; a non-zero benchmark exits `101`
  after the remaining files run. At a virtual workspace root it covers every
  member, and `--package` narrows it. `tests/run_oskelp_case.cmake` covers the
  filter, the iteration count, the failure path, the native path and the
  workspace.
- `oskelp metadata` prints the project graph as JSON: the workspace root, the
  target directory, every package with its dependencies and `bin`/`test`/`bench`
  targets, and the `resolve` nodes. `--no-deps` reads only the manifests (no
  registry, lockfile or `.oskel/deps` side effect) and emits `"resolve": null`;
  `--package` narrows `packages` to one member and its closure while
  `workspace_members` stays whole; `--format-version` accepts only `1`. The full
  form resolves and refreshes `oskel.lock` but must not materialise
  `.oskel/deps` (`prepareProject(..., materialize=false)`). Paths are normalized
  to forward slashes, and the schema is documented in `docs/oskelp.md`; keep the
  e2e assertions in `tests/run_oskelp_case.cmake` in step with it.
- Annotation processors live in `tools/oskelp/src/oskelp/annotations.oskl` and
  hang off `commands.oskl`'s `_prepareProject(manifestPath, locked, process)`,
  which every compiling command calls; `metadata` and `annotations` pass
  `process = false`, because they report the model instead of building it. The
  hook is a module-level function, not a call inside `project.prepare`, because
  `annotations.oskl` imports `project` for `run`/`findTool` and a reverse import
  would be a cycle. The model is the compiler's: one `--annotations-json` per
  module under `src/` into `target/annotations/`, merged by **string
  concatenation** into `{"formatVersion", "package", "modules": [<doc>, ...],
  "generated": [{"module", "processor"}, ...]}` (no second JSON writer), which
  is also what `oskelp annotations` prints. A
  processor is an ordinary Oskel *program* (top-level code, not `fn main`,
  which never runs) receiving `args()[0]` = the model and `args()[1]` = the
  output directory, and it needs `$OSKEL` (the engine), not just `oskelc`. The
  processors run in **rounds** (`kMaxRounds = 8`): each round re-collects the
  model, so a module one processor generated is an ordinary module of the next
  round; a processor's own output is removed from the document it reads (the
  `generated` list is how the runner knows whose it is, and how a processor can
  see that a module is generated); and a round whose processors leave `output`
  byte for byte unchanged ends the pass. A processor that keeps generating new
  modules fails with `annotation processing did not settle after 8 rounds: a
  processor keeps generating new modules` (exit 1) instead of looping. The
  output directory must be strictly inside `src/` -- the one module root, and a
  value naming `src/` itself would be deleted by the refresh -- and is cleared
  on every run, so a stale generated module cannot survive. A generated module
  keeps the class-module rule: a PascalCase file name must export exactly one
  public name, so a generated namespace module is lowercase. A dependency
  exposes exactly `src/<package>/` (materialised as `.oskel/deps/<name>/`), so
  a package a consumer imports must generate inside `src/<name>/`; the default
  `src/generated` is for an application. `oskelp publish` runs the member's
  processors before copying and ships the processor files, so the published
  copy is current and still builds on its own, and it refuses a processor that
  lives outside the package directory.
- The bare-metal boot tests need `qemu-system-x86_64` (`apt install
  qemu-system-x86` on Debian/Ubuntu, `brew install qemu` on macOS, `choco
  install qemu` on Windows). Without it `bare_metal_test` skips the
  end-to-end cases and runs only the structural ones; CI installs QEMU on every
  runner and sets `OSKEL_REQUIRE_QEMU`, which makes a missing binary a failure.
  QEMU emulates x86-64 on any host, so the boot tests run on all three
  platforms, the arm64 macOS image included. Reproduce CI locally with
  `OSKEL_REQUIRE_QEMU=1 ctest` after installing the package.
- `oskel build` prints lowering errors (unsupported builtins, unlowered
  opcodes) and exits 65 without writing a binary; it never emits a
  mis-compiled one.
- `oskelp` (`tools/oskelp`) is implemented in Oskel. The `oskelp` executable is
  a launcher (`tools/oskelp_launcher.cpp`) that finds `oskel` and the source
  tree and runs `oskel --no-jit tools/oskelp/src/oskelp/main.oskl`; there is no
  C++ copy of the project manager. A command-line change lands in
  `tools/oskelp/src/oskelp/main.oskl`; `oskelp.oskl_suite` runs the package
  suite through the launcher, `oskelp.oskl_native` builds the same program with
  `oskel build --mode hosted` and runs the suite through that image where the
  AOT backend can run, and `oskelp.end_to_end` drives the whole workflow. Its
  `tools/oskelp/tests/*.oskl` are globbed at **configure** time like the rest.
  Probe `build/oskelp <command> ...` before changing a message: the suite pins
  the wording, and one failure is worded differently per command. An unknown
  option is
  `oskelp <command>: unknown option '<arg>'` (64) except in `outdated`, which
  has no unknown-option branch and calls a stray option an *unexpected
  argument*; `--` is an unknown option to the hand-written commands, an
  unexpected argument to the project ones and forwarded by `run`; and a valued
  option with no value is `oskelp: option '--target' needs an argument`, with
  the bare `oskelp:` prefix rather than the command's. `-h` prints the help and
  stops. `--name=value` is accepted.
- `OSKEL_MODULE_ROOT` leaks into CTest: exporting it in a shell to run one
  script makes every later module test fail in 0.01 s with a missing-module
  error, because CTest inherits the variable. Pass it per command
  (`OSKEL_MODULE_ROOT=... ./build/oskel -c file`) and run the suite with
  `env -u OSKEL_MODULE_ROOT ctest`.
- Every `tests/*.oskl` script the AOT backend can compile belongs to
  `oskel_aot_parity_fixtures` in `CMakeLists.txt`, which drives
  `tests/build_binary.cmake` for each one (build with `oskel build`, run both
  engines, compare stdout and exit code). A new fixture that is not on that list
  is invisible to the backend: a sweep of the unregistered scripts found three
  divergences (`44_range_length`, `58_classes`, `61_class_field_typo`) that the
  suite was green on. The scripts that stay off it are named with their reason
  in `docs/BACKLOG.md` §19 #1 -- keep that list and the reasons current instead
  of dropping a fixture silently.
- The release SDK bundles the UI runtime. `tools/prepare_ui_deps.py` builds a
  shared SDL3 and a static Skia with the pinned vcpkg checkout and exports
  `CMAKE_PREFIX_PATH`; CMake links the static Skia into `libskia_shim`, and
  every package installs the pair under `lib/oskel/ui`. A user never installs
  SDL3 or Skia. `install_stdlib` runs the real shim from the installed tree, so
  a package that drops `lib/oskel/ui` fails the suite; do not make that test
  optional when `OSKEL_SKIA_FOUND` is true.
- A host binding (`native fn`, `extern "C"`) and `var x = x;` both compile to
  `GETGLOBAL N; SETGLOBAL N` at the top level (or `GETGLOBAL N; SETLOCAL` inside
  a function). The AOT backend has no host. An *unused* declaration is harmless
  (PHASE 7f.1) and builds; a *used* one the backend has no stub for fails with a
  dedicated message (exit 65); a genuine self-read (`var x = x;`) keeps the
  generic "global 'N' is read but never assigned". `sqrt`, `floor`, `ceil` and
  `round` are the curated stubs (`sqrtsd` and the SSE rounding are exact).
- A runtime error message is observable through `pcall`, so the AOT wording
  must start with the VM's. The messages without a dynamic tail are identical
  (`array index must be an integer`, `string index must be an integer`,
  `map keys must be strings`, `map membership requires a string key`,
  `string membership requires a string operand`, `range membership requires an
  integer`), and the ones that quote a type, member, operator or method name
  carry the same tail: `, got '<type>'` for a builtin argument, ` '<type>'` for
  an index or a member (`cannot index a value of type 'int'`, `type 'string'
  has no member 'nope'`), the two-operand form (`cannot compare 'int' with
  'string'`, `operator 'in' is not supported for 'int' and 'int'`,
  `unsupported operand types for '+': 'int' and 'string'`) and the callback
  method's own name (`map() must be a function, got 'int'`). The FFI
  struct-field name is covered for a callback's returned struct, nested path
  included (`the struct returned by a callback, field 'p' is missing field
  'y'`); a struct *argument* still reports the generic extern-type message.
  The file
  builtins name the function too (`fsRead() expects a file handle`), and
  `$slice` checks the receiver before the bounds so `5[1:2]` names the receiver
  in both engines.
  `tests/native_build_runtime_error_messages.oskl` pins both halves. A new
  index or operator message starts from the VM's text, never from a new
  wording, and `emitIn`'s range branch uses `msgRangeIntType` rather than the
  generic `msgBadIn` -- the WASM backend already did.
- The compiler validates an `extern "C"` declaration against the **destination**,
  not against how the engine was built: `oskel build` passes
  `ffi::kAotAbiCapabilities` (struct-by-value and class-MEMORY on, variadic off)
  through `Compiler::setAbiCapabilities`, while the interpreter keeps
  `AbiCapabilities{}`, this build's. The backend emits its own thunks, so a
  class-MEMORY struct must not be rejected for `oskel build` just because the
  engine lacks the x86-64 FFI trampoline — that conflation made
  `oskel.build_hosted_extern_memory_struct` fail without an FFI backend even
  though the emitted code was right. A C variadic is accepted for the AOT
  destination whatever the build has, because the backend lowers the variable
  argument list itself (PHASE 7f.5, 7f.10); the development engine's descriptor
  stub covers System V and Microsoft x64.
- A qualified access to a module's native export (`std.math.pow`) is a use too,
  but it reads the module table with `GETTABLE`, not with `GETGLOBAL`, so the
  lowerer cannot see it by counting reads. The compiler records such a use on
  the proto (`Bytecode::nativeUses`) and resolves it once the chunk is compiled
  — deferred, because a hoisted function is compiled before the `import` that
  loads the module (PHASE 7f.2). The same record lets a qualified call be checked
  against the export's signature (arity and argument types), exactly like the
  direct form. The argument types are captured at the call site, not at flush
  time: a local that shadows a global is gone by then.
- An emitted helper that calls back into the program (`oskel_call` on a closure
  it was handed) saves only `rbx`/`r12`. `r13`/`r14` are the arena cursor and
  end: the callback allocates, so they must be left advanced by whatever it
  allocated — pushing and popping them rebinds the cursor and a later
  allocation overwrites a returned array. `r15` is the global table and is never
  written. An argument window is built *upward in memory* from its highest
  address: a callee reads `args[i]` at `args - 16*i`, because the register file
  grows down, so `args[0]` sits at the window's highest slot. Getting that
  ordering wrong passes the callback a plausible but wrong value (the callback
  itself, or `nil`) instead of the item, so every fold fixture asserts on both
  a one-item and a many-item receiver.
- `AotRuntimeHandles` (`include/native/runtime.h`) is all `CodeGen::Label`, and
  `newAotRuntimeHandles` fills them with one flat sweep guarded by a
  `static_assert` on the struct size. Adding a handle used to mean bumping a
  positional `{...}` initialiser by hand; a short one silently left the new
  labels unbound and `oskel build` failed with "codegen: binding an unknown
  label". A new non-label field must trip the `static_assert`, not shift every
  handle by one. `RuntimeHandles` (`include/native/entry.h`, the prelude's
  handles) had the same hand-written list and now uses the same sweep.
- **The builtin vocabulary has one owner: `include/native/builtin_catalogue.h`.** Every
  engine writes the same 91 names by hand -- the VM's `addNative` registry, the
  x86-64 lowerer's seed table and the WebAssembly backend's `name == "..."`
  dispatch -- so a builtin added to one and forgotten in another only fails when
  a program runs on the other engine (the WebAssembly backend seeds a missing
  name as a trapping closure, a run-time failure on Node and WASI alone). The
  table gives each name a family that says *why* a destination lacks it:
  `Core` (all three engines), `Files` (WebAssembly reaches it through the
  host's file imports), `Threads`, `Loader`, `Errno` (hosted surfaces
  WebAssembly has none of) and `HostAddress` (`cstrAt`, which dereferences a raw
  address and is meaningless in linear memory). The x86-64 backend's bare-metal
  and freestanding rejection loops read their names from
  `namesOf<Family>()`, and `tests/check_builtin_catalogue.cmake` (CTest
  `builtin_catalogue`) verifies that the VM and the x86-64 backend implement
  every name and the WebAssembly backend exactly `Core` + `Files` -- and that no
  engine has a name the table does not declare.
- **The runtime's text has one owner: `include/native/messages.h`.** A runtime
  error is observable through `pcall`, so the three engines must word the same
  failure identically -- and the AOT wording must start with the VM's. The
  sentence used to be typed once per engine (`rt.fail("...")`,
  `addText("...")`, `pool.addString("...")`), which is how a reworded message
  landed on one engine while the others stayed right. The header owns 143
  shared sentences and fragments (a name ending in `Fragment` is a piece an
  engine concatenates: a prefix a type name follows, or the `, got '` tail);
  the VM, the x86-64 runtime and the WebAssembly backend reference the
  constants, and `tests/check_message_parity.cmake` (CTest `message_parity`)
  fails when a quoted copy of one comes back into an engine. It skips comment
  lines, so a comment may still describe a message.
- **The bound method vocabulary has one owner: `include/native/methods.h`.**
  It lists every `(name, owner, selector)` the four receivers answer -- array
  24, map 10, string 24, range 2 -- and the *bodies* stay per engine, because a
  body is emitted code. The x86-64 backend generates its `has*Methods` gates and
  its `repr` display islands from it (so a bound method's name and its selector
  cannot disagree), and `wasm.cpp` pins its own selector-numbered table to the
  vocabulary with a `static_assert` on the (name, owner) set. The VM's four
  binders are hand-written `if (name == "...")` chains that no compiler can
  inspect, so `tests/check_method_parity.cmake` (CTest `method_parity`) reads
  them and compares the per-owner sets: a method added to the vocabulary without
  a VM binder, or the other way round, fails the suite. Adding a method means an
  entry here, a body in each engine that must support it, and -- for x86-64 --
  a `methodLabel(...)` entry in the binder table (the table's order *is* the
  selector order).
- **The boxed value layout has one owner: `include/native/value.h`.** It
  derives every offset and size the emitters address (`offsetof`/`sizeof`) and
  pins them with `static_assert`s, so a layout change is one edit that either
  follows through every backend or fails to compile in all of them. The
  x86-64 lowering and runtime, the arm64 lowering and `wasm.cpp` read
  `kAotValueSize`/`kAotValuePayloadOffset` and the container offsets from it;
  `src/core/value.h` does the same for the hosted `Value` (`kValueSize`,
  `kValuePayloadOffset`), which is the layout the JIT's frame addresses as
  memory. Never write `+ 8` or `* 16` for a value slot in a backend: five
  hand-written copies is how the WebAssembly map header drifted to five words
  (40 bytes, `className` at 24) while x86-64 had seven (56, at 40) and both
  called themselves "shared with `native/value.h`". WebAssembly now uses the
  x86-64 header and leaves the lazy-index words zero, because it scans.
- The AOT arena is not a fixed region: when an allocation no longer fits,
  `oskel_alloc` calls `oskel_arena_grow`, which maps a fresh chunk
  (`mmap` freestanding Linux, `VirtualAlloc` freestanding Windows, `malloc`
  hosted), repoints the r13/r14 cursor/end pair at it and retries. A chunk is
  `max(request + reserve, 1 MiB, 2 * the chunk it follows)`, so a workload that
  keeps outgrowing one chunk converges on a chunk large enough for it instead of
  mapping the same size forever. The chunk it leaves is abandoned -- a bump
  region has no free -- so peak memory is the sum of the chunks, but no region
  size caps a program any more. Every chunk carries a footer at `[kAotArenaEnd]`
  (its base and its length, 16 bytes the allocator never hands out); the base is
  what lets a rewinding frame tell whether its mark still lies in the current
  chunk. Bare metal has no page allocator and binds the grow handle to a thunk
  that returns 0, so its `.bss` region stays the hard ceiling and the allocator
  reports "out of memory" there, never a pointer past the segment.
- `oskel_alloc` clobbers **only** rax (the result) and the r10/r11 scratch pair;
  every other register survives. That is not the System V convention, but the
  emitted helpers are written against it -- `oskel_concat` reads the second
  operand out of rsi *after* the allocation -- so the growth path saves rdi,
  rsi, rdx, rcx, r8 and r9 around `oskel_arena_grow`. Turning the allocator
  into a leaf that follows the C ABI instead is what made every string-building
  program crash the moment the first growth ran; if a helper needs to follow
  System V across an allocation, it must save its own state first.
- A runtime error in a compiled binary names the source position
  (`oskel: FILE:LINE:COL: <message>`), quotes the failing line with the VM's
  caret, and prints the same bounded `stack trace:`, so a failure is locatable
  without a debugger (PHASE 7g.3). The lowering publishes the line and column
  into hidden globals before the instruction runs, deduplicated per position
  change **and always republished at a jump target** — a fall-through path can
  skip the store that published, so an `if` inside a loop would otherwise
  report a stale position. The path travels in the `.oskc` chunk, which is what
  makes a build from the image emit the same bytes as a build from the source;
  `oskel build` also reads that `.oskl` so the snippet can quote it (a missing
  file loses only the snippet). `--no-source-positions` drops the stores, the
  path, the embedded text and the trace and reproduces the historical
  freestanding image byte for byte; that flag is the frozen-image escape hatch,
  and removing it breaks the byte-for-byte contract below.
- The AOT backend has two link modes (`LinkMode`, PHASE 7f.3/7f.4), chosen on
  the command line and never in the source: `freestanding` (the default on
  Linux and Windows) is the self-contained image (no libc, no linker, `ldd`
  says "not a dynamic executable"); `hosted` links against the host C library
  so an `extern "C"` symbol resolves to the real C function — the mode that
  makes FFI work. `isSupportedLinkMode` pins the matrix (freestanding: Linux,
  Windows and bare metal; hosted: Linux, Windows and macOS x86-64) and an
  unsupported pair is reported, never emitted. macOS has no freestanding image,
  so `runBuildCommand` defaults its mode to `hosted` there (and an explicit
  `--mode freestanding` is reported as unsupported). The freestanding program
  code itself is never restructured; position tracking only adds stores and
  blobs on top of it, and `--no-source-positions` reproduces the pre-7g.3
  image byte for byte, which is how the frozen-output contract is checked.
  `oskel build --mode freestanding` is the explicit form.
- A standard-library module that must work on both engines stays on the
  **portable primitive surface**: indexing and slicing (`s[i]`, `s[a:b]`),
  `len`, `ord`/`chr`, `int`/`double`/`str`/`type`, `panic`, `for ... in`,
  closures, variadic `rest...` and the operators. The AOT backend binds the
  array methods (`push`, `pop`, `shift`, `unshift`, `insert`, `removeAt`,
  `slice`, `concat`, `join`, `contains`, `indexOf`, `map`, `filter`, `each`,
  `find`, `any`, `all`, `reduce`, `sum`, `reversed`, `clone`, `clear`,
  `sort`, `sorted`), the ten map methods and every string method
  (`upper`, `lower`, `trim`, `trimStart`, `trimEnd`, `contains`, `startsWith`,
  `endsWith`, `indexOf`, `substr`, `reversed`, `repeat`, `split`, `lines`,
  `chars`, `replace`, `replaceFirst`, `padStart`, `padEnd`), so no string
  member builds and then faults at run time. It also seeds `pcall`, `error` and
  the file builtins, including the directory half of `std.fs.dir`, so a module
  may use them. A module
  written over the portable surface behaves identically on the VM and under
  `oskel build`; `std/json.oskl` and
  `tests/native_build_json.oskl` are the reference, and `std/datetime.oskl`
  with `tests/native_build_datetime.oskl` is a second one (it also exercises
  the `time()` wall clock, the one builtin whose AOT binding differs per
  target). `std/ui.oskl` is the declarative widget/layout layer over the same
  surface; `tests/native_build_ui.oskl` is its VM/AOT fixture.
- `std.io` is **in-memory text streams, not file I/O**. `StringReader` and
  `StringWriter` are classes (maps with closures), and `splitLines`/`joinLines`
  are free functions. `tests/116_std_io.oskl` is the VM test and
  `tests/native_build_io.oskl` the VM/AOT/WASM parity fixture.
- `std.os.process` is the one standard-library module that is **hosted-only by
  import**. It declares the C library's `getenv` and `system`, so the compiler
  records the requirement on the module (`HostRequirements::process`, the
  `kOskcNeedsProcess` header bit) and `runBuildCommand` refuses it by name --
  `std.os.process requires a hosted binary; add '--mode hosted'`, or
  `std.os.process is unavailable on WebAssembly; it runs the host shell` -- with
  exit 65, rather than letting the lowerer report whichever symbol it reaches
  first. It is deliberately **not** re-exported from `std.os`, which must keep
  building freestanding: a re-export is a `GETGLOBAL` of a host binding, and it
  would drag every `cwd`/`chdir` program into the same refusal. `env`, `hasEnv`
  and `envOr` wrap `getenv` because the raw binding answers a `cstring` (NULL
  when the variable is unset); `exec` decodes the POSIX wait status (exit code in
  the high byte, a signal death as `128 + signal`) and answers the code directly
  on Windows, and both `-1` and `0xFFFFFFFF` mean "the shell did not start"
  because the ABI may hand the value back either way. `exec` runs the *shell*,
  so `shellQuote` is part of the contract: POSIX single quotes with `'\''` for
  an embedded quote, `cmd.exe` double quotes with a doubled embedded one.
  Fixtures: `tests/94_std_process.oskl` (VM, all three platforms),
  `tests/native_build_process.oskl` (`oskel.build_process_hosted`, VM parity)
  and `tests/aot/process_needs_host.oskl` (`oskel.build_process_requires_host`
  and `oskel.build_process_rejects_wasm`).
- `std.fs` is the disk module, split three ways: the facade (`std.fs`), the
  class module `std.fs.File` and the namespace `std.fs.dir`. The streaming half
  (`fsOpen`/`fsRead`/`fsWrite`/`fsSeek`/`fsClose`, plus `readFile`,
  `writeFile`, `fileExists`) is seeded wherever the prelude has a file system:
  freestanding Linux/Windows and hosted. The prelude owns the target differences
  -- `openat`/`lseek`/`read`/`write`/`close` on Linux, `CreateFileA`/
  `SetFilePointerEx`/`ReadFile`/`WriteFile`/`CloseHandle` on Windows,
  `_open`/`_lseeki64`/`_read`/`_write`/`_close` hosted -- so the builtins stay
  target-independent. Append is mode `2` at the prelude boundary
  (`O_APPEND`/`_O_APPEND`/`FILE_APPEND_DATA`). The directory half
  (`fsRemove`, `fsRename`, `fsMkdir`, `fsRmdir`, `fsList`, `fsStat`, `fsCwd`,
  `fsChdir`) is seeded on the same targets and rides the prelude too: Linux
  `unlink`/`rename`/`mkdir`/`rmdir`/`chdir`/`getcwd` plus `getdents64` and
  `newfstatat`, Windows `DeleteFileA`/`MoveFileA`/`CreateDirectoryA`/
  `RemoveDirectoryA`/`SetCurrentDirectoryA`/`GetCurrentDirectoryA` plus
  `FindFirstFileA`/`FindNextFileA` and `GetFileAttributesExA`, and hosted
  `remove`/`rename`/`mkdir`/`rmdir`/`chdir`/`getcwd`/`opendir`/`readdir`/
  `closedir`/`stat`. A bare-metal image rejects a used name with the same
  "needs a file system" message, never a mis-compiled image. `listDir` sorts
  in `std.fs.dir`, so the host order does not reach the program. Fixtures:
  `tests/native_build_fs.oskl` (both halves, freestanding parity),
  `oskel.build_fs_hosted` (hosted parity) and `tests/118_std_fs.oskl` (VM
  directory/error paths). The `fsClose` emitter saves only `rbx`, so it
  reserves 8 extra bytes before
  calling the close thunk: Windows C APIs require `rsp` 16-byte aligned at the
  call, and an odd number of saved registers otherwise crashes under `cl` and
  kernel32. The same rule sizes every fixed frame, from the other side: a
  helper whose prologue is `push rbp; mov rbp, rsp` plus an even number of
  `push`es is 16-byte aligned, so its `sub rsp, N` must be a multiple of 16 or
  every call it makes is off by 8 and the callee's `movaps` faults. `$wait`
  shipped with `kFrameBytes = 536` and `sbAppendEscaped` with 40; both printed
  their message and then died inside kernel32 on Windows -- an access violation
  and exit 1 where a runtime error must exit 70. The `$wait` descriptor path is
  the one frame that allocates and then fails; the Windows wait binding now
  makes it succeed, so no fixture reaches that refusal there any more.
- `std.toml` is the format `oskel.toml` and `oskel.lock` are written in, and
  the manifest layer the Oskel `oskelp` uses. A document is the
  language's own model -- a table is a `map`, a table array an array of maps --
  so the module needs no new type. `parse`/`tryParse` report
  `std.toml: line:column: reason`, `render` sorts keys and writes scalars before
  sub-tables, and `setValue`/`removeKey` edit the **text** so comments, blank
  lines and the file's CRLF survive an edit, which is what `oskelp add` and
  `oskelp remove` need. Multi-line strings and the date/time types are out of
  scope on purpose: a manifest uses neither, and a date is kept as the text it
  was written as. Fixtures: `tests/141_std_toml.oskl` (VM),
  `tests/native_build_toml.oskl` (the same file built by
  `oskel.build_binary_toml` and `oskel.build_wasm_toml`, so the module stays on
  the portable primitive surface).
- A module whose last path segment is **PascalCase** is a **class module**
  (`docs/language.md` §18.6). It exports exactly one public name, the file name,
  and every other top-level name starts with `_`. `import std.io.StringReader;`
  binds the class itself, not the module table, so `StringReader(...)` works;
  `as` binds the class under the alias, and `.*`/selective already bind the one
  export. A lowercase module keeps the namespace semantics, which is why
  `ns.deep.leaf.leaf()` and `std.io.text.splitLines(...)` still work. The
  compiler enforces the shape: a PascalCase module with zero or several public
  names, or a different name, is a compile error. `std/io/` is the reference:
  `StringReader.oskl`/`StringWriter.oskl` are class modules,
  `reader.oskl`/`writer.oskl`/`text.oskl` are namespace modules, and
  `std/io.oskl` is the facade. The facade imports
  `std.io.reader as reader;` and aliases `reader.StringReader`, so keep that
  shape when adding a class to the module.
- A parent module imported after one of its children **merges** its public names
  into the existing namespace table instead of replacing it, so `std.io` and
  `std.io.text` work in either order. `compileQualifiedImport` records a module
  leaf in `namespaces_` and `ensureNamespace` reads the existing table; do not
  put back a bare `SETTABLE` for the leaf, because that drops the child paths
  (and a class path such as `std.io.StringReader` that was bound first).
- A `struct` is compile-time metadata, so an importer cannot read it from the
  module table: the shape travels through a probe. `Parser::StructScanner` (the
  same cached per-module scan the enum, interface, class and annotation
  scanners use) feeds `seedImportedStructs`, which makes the name a type name
  and a literal form in the importing module, and
  `Compiler::registerImportedStructs` records the fields so
  `compileStructLiteral` validates an imported literal against the other file's
  declaration. **Both the root chunk and every block need the call**: the root
  has its own registration list in `compileTopLevelBody`, and a call only in
  `registerBlockMetadata` leaves every top-level import unregistered, because
  imports are top-level only. A selective import may name a struct even though
  it binds nothing, like an interface or an annotation. Two traps when adding
  another metadata kind: the dotted-name lookahead starts at offset **0** after
  `match(Tok::Ident)` (the name is already consumed), and the compiler's
  selective-import validation needs the new kind or the import is reported as
  "has no export named".
- `sort`/`sorted` are the only collection methods whose comparator is arbitrary
  program code, so their AOT body calls back through `oskel_call` from inside a
  bottom-up stable merge sort (a recursive one would deepen the program's stack
  by log2(n) frames). The algorithm must stay *stable*: the VM sorts with
  `std::stable_sort`, so an unstable sort would reorder equal keys and diverge
  on any comparator that treats distinct items as equal. Both forms sort a
  *copy* and commit only on success — `sort` copies the sorted block back over
  the receiver and returns it, `sorted` returns the new array — so a comparator
  that raises leaves the receiver untouched, exactly as in the VM. The auxiliary
  block is allocated once before the first callback, because a callback
  allocates and the arena cursor must not be snapshotted across it.
- `time()` (epoch seconds, an `int`) is bound as the `now` runtime handle on
  every AOT path: syscall 201 on Linux, `time(NULL)` hosted, `GetSystemTimeAsFileTime`
  on Windows (a kernel32 import), and the CMOS RTC in bare metal. `clock()` is
  bound too, as the separate `monotonic` handle (`clock_gettime(CLOCK_MONOTONIC)`,
  libc, `QueryPerformanceCounter`, the PIT tick counter), and the chunk subtracts
  the value it captured at entry, so it reports elapsed time -- not the VM's CPU
  time, but the same observable shape (a non-negative, non-decreasing double).
  Windows used `GetTickCount64` and that was a real divergence: its resolution is
  the system timer's (10..16 ms), while the async scheduler parks until the
  nearest deadline and then asks the same clock whether the deadline passed. A
  coarse tick wakes the drain late, several deadlines come due in one wake-up and
  it runs them in queue order -- `oskel.build_binary_async_event_loop` printed
  `deadline order false` on Windows while the VM, parked in `poll(2)`, was exact.
  A park over a *precise* clock is no better on its own: it returns before a
  coarse `clock()` has moved, the drain sees nothing due, parks again, and the
  wake-up order comes out `3,2,0,1` -- which is what an experiment with
  `QueryPerformanceCounter` only in `oskel_wait` produced. The park and the
  deadline comparison must read the **same** high-resolution tick, so
  `oskel_monotonic` is `QueryPerformanceCounter` on both Windows paths
  (`emitWindowsMonotonic`) and the wait helper's timer parks in `Sleep`; the
  drain's deadline comparison still reads that tick. The conversion
  splits the quotient from the remainder (`ticks / freq * 1e9 + ticks % freq *
  1e9 / freq`) because `ticks * 1e9` overflows after a few days of uptime.
  A `divUnsigned` in the AOT emitters zeroes `rdx`, so a divisor must never live
  there. A string's `for-in` cursor is a **byte offset** in all three engines
  (VM, AOT, WASM): a step reads the lead byte at the cursor and skips its
  continuation bytes. It used to be a code-point index, which forced the VM to
  rebuild `utf8Chars` and the AOT step to call `utf8CharAt` -- a scan from byte
  0 -- on every turn, so `for c in s` was O(n^2) (200 000 chars: 17s on the VM,
  24s in a binary). Never reintroduce an index that has to be resolved by
  walking from the start; the cursor is internal to the compiler, so no program
  observes its representation. A thunk that reaches a Windows API with five or more arguments must
  keep its saved state *above* the outgoing stack slots (`[rbp-16]` in a 72-byte
  frame), never at `[rbp-48]`, and must read a length out of `rdx` before reusing
  `rdx` for `lpBuffer` -- both were real bugs in the file thunks.
- A macOS image carries its own ad-hoc code signature (PHASE 10.3d.3) and the
  end-to-end test must *verify* it, never add it. `build_hosted_own_macos` used
  to run `codesign --force --sign -` on the linked image before executing it,
  which made the suite green while the linker emitted no `LC_CODE_SIGNATURE` at
  all -- a gap that only shows on a host that refuses an unsigned binary (arm64
  macOS). A test step that patches the artifact it is about to check hides the
  defect it should catch; `codesign --verify --strict` recomputes every page
  hash, which no structural parse can do. The signature lives in
  `native/codesign.h`, which is standalone like `bindgen` (no engine code), so
  it can be unit-tested on Linux and its `sha256` is pinned against the FIPS
  180-4 vectors. The layout is a fixed point: the signature starts at its own
  `codeLimit`, so its offset follows from the tables already placed, and the
  `LC_CODE_SIGNATURE` `dataoff`/`datasize` are written *before* hashing because
  both derive from the image length -- never zero or patch a field after
  hashing it, or the hash no longer covers the bytes on disk.
- The hosted image is an object plus a link (PHASE 7f.4/7f.9), not a closed
  binary the emitter writes. `native/object.h` emits the target's container:
  ELF64 `ET_REL` on Linux (`.rela.text`, `R_X86_64_PLT32` for a call and
  `R_X86_64_PC32` for an address, addend `-4`), Mach-O `MH_OBJECT` on macOS
  (`LC_SEGMENT_64` with `__text`/`__const`, `LC_BUILD_VERSION`, `LC_SYMTAB`,
  pcrel `X86_64_RELOC_BRANCH`/`X86_64_RELOC_SIGNED`, underscore-prefixed names)
  and COFF `IMAGE_FILE_MACHINE_AMD64` on Windows (`.text`/`.rdata`,
  `IMAGE_REL_AMD64_REL32`, the 18-byte symbol table and its string table). The
  `.symtab`/COFF symbol table exports the program's `main`; `emitHostedRuntime`
  binds the same entry handles as the freestanding prelude but reaches the
  system through libc (`write`/`exit`/`malloc`) on Linux and macOS, while
  `emitWindowsHostedRuntime` uses the UCRT's `_write`/`_read`/`_open`/`_close`
  and `GetTickCount64`. `oskel build --mode hosted` then invokes the host C
  compiler: `$CC` (default `cc`) with `-no-pie -lm` on Linux, `-arch x86_64
  -lm` on macOS and `cl /MT /Fe:... /link /SUBSYSTEM:CONSOLE libcmt.lib
  libucrt.lib libvcruntime.lib kernel32.lib` on Windows, writing the temporary
  object beside the output and removing it either way. The Windows object is
  not produced by `cl`, so it carries no `.drectve` asking for the CRT; the
  libraries are named explicitly. `$OSKEL_CC_KIND=msvc|posix` names the
  command-line dialect when `$CC` is a wrapper whose file name does not; the
  Windows CI wrapper is one. The test helper takes `CMAKE_C_COMPILER` and
  falls back to `CMAKE_CXX_COMPILER` when C is not enabled -- the Visual Studio
  generator used by the artifacts workflow leaves `CMAKE_C_COMPILER` empty, and
  the wrapper needs a real compiler path to derive `vcvarsall.bat`. This makes
  a C toolchain a *build-time* dependency of the hosted mode only; the
  freestanding path still needs no toolchain and emits no relocation. The
  extern thunk takes the ABI as a parameter: System V (Linux, macOS) keeps the
  six GPRs/eight SSE registers and the struct/callback/variadic surface;
  Win64 uses four of each, 32 bytes of shadow space and stack arguments from
  offset 32, supports the scalar/`cstring`/`ptr` classes, a C variadic, a
  struct by value (1/2/4/8 bytes in one integer register, every other size by
  reference with an `sret` return) and a callback. Win64 selects the
  register by **argument position**, not by class: argument i uses the i-th
  integer or SSE register, a floating value in a register position is
  duplicated in the integer register of the same position on a variadic call,
  and position four onward travels on the stack. The variadic thunk reserves
  the whole outgoing area at run time (shadow space plus fixed and variable
  stack arguments); a non-variadic one keeps it in the frame. `main` on
  Windows moves the CRT's `(argc, argv)` from rcx/rdx to rdi/rsi before the
  chunk so `args()` works there too. The UCRT opens stdout/stderr in text
  mode, so `oskel_init_arena` calls `_setmode(1/2, _O_BINARY)` before the
  first write; without it every `\n` becomes `\r\n` and the binary diverges
  from the VM. `tests/hosted_cc.cmake` wraps `cl` in a batch file that calls
  `vcvarsall.bat` first, because CTest does not inherit the `PATH`/`INCLUDE`/
  `LIB` the build step had -- a bare `cl` link fails with "cannot open
  libcmt.lib" even when `cl.exe` is found. `tests/build_hosted_helper.cmake`
  compiles a C helper with the same compiler and appends its object to the
  link; on Windows it reaches `cl` through that same wrapper.
- The hosted thread base (PHASE 15.2a) is emitted runtime, not a host
  callback: `threadStart`/`threadJoin`/`threadIsAlive`/`threadCurrentId`/
  `threadSleep`/`threadYield` are seeded only for `--mode hosted`, while
  freestanding and WASM keep rejecting `std.thread` with exit 65. The thread
  record lives in the caller's arena and carries the callable, a snapshot of the
  argument array, the caller's `r15` global base and the result. A worker calls
  `entry.arenaGrow` for a fresh 1 MiB arena before it allocates, keeps the same
  global table and calls the closure through `oskel_call`; it must save and
  restore `rbx`/`r12`/`r13`/`r14`/`r15` for the C caller. The POSIX prelude
  stores a `pthread_t` behind an opaque handle and the Windows prelude uses
  `CreateThread` with a VirtualAlloc context; its adapter switches the Microsoft x64 argument register to
  the lowering's System V one and saves `rdi`/`rsi`, which Win64 treats as
  nonvolatile. The POSIX hosted link adds `-pthread` because glibc before
  2.34 keeps the symbols in libpthread. Test:
  `tests/native_build_thread.oskl` (VM parity, shared globals, a
  worker-created array and nested `threadStart`).
- `Mutex` (PHASE 15.2b) is a real OS mutex in the hosted backend. The id is a
  **1-based index into a fixed 64-slot handle table**, not an address: a forged
  id must be a clean error, and dereferencing a wild address would be a crash.
  The table pointer lives in the hidden `$mutexTable` global (`mutexTableSlot`),
  because the image has no writable data segment, and the slot is reserved only
  when the program reads `mutexCreate`, so a program with no mutex keeps its
  image byte for byte. A slot holds an 80-byte arena record -- a magic word,
  then the storage -- which is never freed, so a mutex outlives the thread that
  created it. The storage is a `pthread_mutex_t` on POSIX (40 bytes on glibc, 64
  on macOS, so the record is sized for the larger and the allocator's 8-byte
  alignment is what `pthread_mutex_init` requires) and an `SRWLOCK` on Windows,
  whose `SRWLOCK_INIT` is all zero, so `mutexInit` is one store and the two calls
  are `AcquireSRWLockExclusive`/`ReleaseSRWLockExclusive` (kernel32 imports the
  own PE linker must know by name). Both are non-recursive, like the VM's
  `std::mutex`. Every id is validated -- range, table, slot, magic -- *before*
  the host call, because a lock blocks and cannot report afterwards. The VM
  serializes its registry with a lock; the image scans the table without one, so
  two threads calling `Mutex()` for the first time at the same instant can race
  (create mutexes before starting workers; BACKLOG §6 item 41). Fixture:
  `tests/native_build_thread_mutex.oskl` -- four workers over one critical
  section with an exact total (without the mutex the same program loses
  updates, so a broken lock fails the fixture), a worker-created mutex, the
  arity messages word for word and the forged-id errors.
- `Channel` (PHASE 15.2c) is a real OS queue in the hosted backend, with its
  own 64-slot table behind the hidden `$channelTable` global (`channelTableSlot`,
  reserved when the program reads any channel builtin, so a program without one
  keeps its image byte for byte). The record holds the host mutex and condition
  variable -- `pthread_mutex_t`/`pthread_cond_t` on POSIX, exposed by the prelude
  as `condInit`/`condWait`/`condBroadcast`, and `SRWLOCK`/`CONDITION_VARIABLE` on
  Windows via `SleepConditionVariableSRW`/`WakeAllConditionVariable`, two
  kernel32 imports the own PE linker must know by name -- plus head, tail, a
  free-list, count, capacity and the closed flag. The queue is a singly-linked
  list of 24-byte arena nodes and `receive` recycles its node through the
  free-list, so a long-lived channel allocates at most the peak number of queued
  values. `capacity == 0` is unbounded and a positive one parks `send` while the
  queue is full; `receive` parks while it is empty; **every** mutation
  broadcasts (a signal would wake a receiver when it was a sender that could
  make progress) and every wait is a predicate loop, so a spurious wake-up costs
  a re-check. `send` after `close` raises and `receive` returns an `error` value
  once the queue drains -- the VM's asymmetry -- so `receive` builds its message
  with `emitBuildMessage`, the value-producing half of `emitFailParts`. Unlock
  before raising from inside a held lock (closed send, allocation failure), or a
  `pcall` handler that recovers would leave the channel locked forever. A handle's
  numeric value is **not** comparable across engines: the VM numbers threads,
  mutexes and channels from one `nextId_` counter while the image keeps one table
  per surface (BACKLOG §6 item 60), so a fixture must never print a handle and
  an error that names one is only comparable by its tail. Fixture:
  `tests/native_build_thread_channel.oskl` -- an unbounded FIFO of mixed types,
  a channel bounded at two with a producer and a consumer (a lost wake-up hangs
  or loses a value), a receiver that parks until the send, the close/error
  paths, the arity and type messages word for word and the forged-id errors.
- `Mutex.with` catches a raised body with `pcall`, so a hosted image cannot keep
  the `pcall` handler in the shared global table: two workers would overwrite
  each other's handler and a caught error would resume the wrong frame. The
  hosted backend reserves a hidden `$pcallKey` slot instead and keeps the
  handler in a host thread-local key (`pthread_key_t` on POSIX, `TlsAlloc` on
  Windows), created once by `tlsInit` at entry. `emitFailDynamic` reads and
  restores the per-thread value, and the restore is a *call* (`tlsSet`), so the
  saved `rsp`/`rbp`/resume words are parked on the stack across it. The
  freestanding backend has no threads and keeps `$pcallHandler`; both slots are
  seeded only when the program mentions `pcall`, so an image without it stays
  byte for byte. Fixture: `tests/native_build_thread_pcall.oskl` -- four workers
  raise and catch in a loop with a nested `pcall`, and `Mutex.with` re-raises
  after it unlocks.
- A `struct` crossing `extern "C"` by value is supported in the hosted backend
  in both ABI classes (PHASE 7f.7). A struct of 16 bytes or fewer is flattened
  to its System V eightbytes and travels in registers; a larger one is class
  MEMORY, passed in the outgoing stack-argument area and returned through a
  hidden `sret` buffer in `rdi`, which shifts every integer argument one register
  along. The thunk builds the C bytes field by field from the `AotMap` the
  program holds (a struct is a map at run time), reading each field with
  `oskel_member_get`, and rebuilds a returned struct into a fresh map with
  `oskel_member_set`. On Win64 a 1/2/4/8-byte struct is one integer argument
  and every other size is a pointer to a caller-owned copy, with an `sret`
  return that shifts the declared arguments one position. The frame keeps the
  outgoing area, the `sret` buffer, the register-class staging buffers and the
  integer staging slots disjoint. `tests/native_build_extern_struct.oskl`
  covers the register class on System V and the by-reference class on Win64,
  `tests/native_build_extern_memory_struct.oskl` the System V MEMORY class (it
  links `tests/hosted/memory_struct_helper.c`, because no libc symbol exercises
  that shape), and `tests/native_build_extern_struct_win64.oskl` with
  `tests/hosted/win64_struct_helper.c` the Windows-only shapes. A struct passed
  to a callback is rejected by both engines. A struct in the *fixed prefix* of a
  C variadic works on both, because the prefix is placed by the ordinary struct
  path -- `callDynamic` in the VM, and in the thunk one `AotThunkParam` per
  eightbyte, so the tail's `fixedGpr`/`fixedSse` counts count eightbytes and a
  class-MEMORY struct travels in `stackArgs` -- and only the tail is special
  (PHASE 7f.14, BACKLOG §6 item 45). What the AOT backend still refuses is a
  fixed prefix that *spills*: the tail's outgoing area is reserved below the
  fixed frame, so the prefix must stay in the registers. That limit predates the
  struct case, applies to scalars too, and now has a dedicated message naming the
  rule (`tests/errors/variadic_prefix_spill.oskl`) instead of the generic "no
  stub". `tests/native_build_variadic_prefix.oskl` runs the three supported
  shapes against the VM through the preloaded helper.
- A bound method call allocates nothing, on either backend (BACKLOG §6 items 35
  and 39). `xs.push(i)` compiles to `GETTABLE R[a], R[b], <const name>` plus the
  argument evaluations and `CALL R[a], n`, so the two instructions are **not**
  adjacent; `fusedMemberCalls` -- in `lower.cpp`, declared in
  `include/native/lower.h` because the WASM backend fuses the same shape --
  pairs them by scanning for the first write of the callee register (the slot is
  live from the read to the call, so only the `CALL` writes it) and refuses to
  fuse across a jump target or a control-flow instruction. `jumpTargetIndices`
  is shared for the same reason: two analyses that disagreed about where control
  can enter would fuse different shapes. The `GETTABLE` then parks the receiver value in R[a] and the
  `CALL` reaches `oskel_bound_call`, which is `oskel_member_get`'s own body
  emitted a second time with `MemberUse::Call`: the same name comparisons, but
  each method tail calls the body with a stack-built `self` whose upvalue slot
  points at a stack cell, and any member that is not a method goes to
  `oskel_call`. Two rules follow. `self` is an `AotClosure`, so the cell pointer
  lives at `kAotClosureHeaderSize` (32), not at 16 -- the wrong offset made the
  body read the closure's `upvalueCount` as a cell pointer and crash on the first
  push. And the fusion must stay invisible: caching the bound closure instead
  would make `xs.push == xs.push` true, where the VM (and the unfused AOT path)
  says `false`, which is why a method *read* as a value still binds a closure.
  `tests/native_build_bound_call.oskl` walks every selector of the four families
  plus the shapes around the fusion (a receiver that is an expression, a call in
  a branch or a loop condition, a nested call in the argument list, a class
  method reached through a map) and compares all three engines byte for byte.
- The emitted code is a **threaded interpreter unless a fast path is inlined**:
  `ADD`, the comparisons, `GETGLOBAL` and the branch condition were each a
  `call` into a helper that re-dispatched on the operand tags, so a `while` loop
  spent six calls per iteration. They are now inline for the common case
  (`emitIntArith`/`emitIntCompare` in `src/frontend/native/lower.cpp`, the
  global slot read as two loads off `r15`, the truthiness rule in three
  compares) with the helper kept as the slow path. Two rules keep it correct:
  **the tag checks run before anything is written**, so a pair that is not
  `int`/`int` reaches the helper with its operands untouched (floats, string
  and array concatenation, the mixed promotion and the operand-type message
  all live there), and **the inline body must be the helper's own arithmetic**
  -- the int path wraps, so `add`/`sub`/`imul` are exact, and the compare is
  signed. `tests/native_build_int_fast_path.oskl` pins both halves against the
  VM; a new inline path gets a line there rather than a green `fib` only.
  Measured effect: `fib` 48.7 -> 27.8 ms, a 20M-iteration loop 350 -> 137 ms.
  The remaining gap is the call itself (`oskel_call` plus the argument window
  copy and the arity check in the callee), ~10 ns against ~1.5 ns for C.
  A frame stores the closure it was entered with in the `self` slot only when
  a proto can read it back: `GETUPVAL`/`SETUPVAL` walk the captured cells
  through it and a `CLOSURE` can re-export an upvalue the frame has, and
  neither exists without an upvalue table (`frame.writesSelf`). The slot stays
  reserved, because the frame shape is fixed, but the store is gone -- 22 772
  of them over the 218 AOT fixtures, 62 080 bytes of `.text`. Do not reuse
  `frame.hasSelf` for this: that flag means "this is a function proto, not the
  root chunk", and it decides which epilogue a `RETURN` emits and whether a
  `HALT` is rejected, so clearing it for a proto with no upvalues makes the
  frame run the root epilogue and mis-compiles the body.
  A function's epilogue ends in `leave` (`c9`), not `mov rsp, rbp; pop rbp`:
  one byte instead of four and one instruction instead of two, on every
  `RETURN` of every proto. Over the 218 AOT fixtures that is 234 354
  instructions and 714 032 bytes of `.text` fewer, and `fib` does not move
  (17.6 against 17.8 ms over 21 runs), because the `leave` uop count is the
  same as the pair it replaces on the cores we measured.
- An `int` constant a `LOADK` defines for its only consumer is folded into
  that consumer, and the `LOADK` is not emitted at all: `x + 1` is one
  `add $1` instead of two stores, two loads and a tag check. The fold is the
  carry's trade one instruction wider, and it proves the same things -- the
  `LOADK` is the value's last use (`plan.values[].last == def + 1`, so nothing
  else reads the slot), neither instruction is a jump target, and the consumer
  is `ADD`/`SUB`/`MUL` or one of the six comparisons. A constant beyond `imm32`
  goes into the payload register rather than an immediate, and a folded operand
  is materialized as a tagged value on the helper's path, which is what keeps
  `double + 1` and the operand-type message right. Two shapes must **not**
  fold: a `LOADK` in a concat chain or feeding one (`chainedIndices`), because
  the chain stages its parts by reading their slots, and anything the promoting
  pass owns. A folded `LOADK` writes no register, so the **carry survives it**:
  the consumer still skips the load of the side the previous `ADD` left in
  `rdi:rsi` (dropping the carry there cost `x + 1 + 2` a reload per chained
  operation). Measured over the 196 AOT fixtures: 373 804 instructions and
  1 376 856 bytes of `.text` fewer, with no image larger. The timings (`fib`,
  `arith`, `classes`) stay inside the placement noise §6 item 59 documents, so
  the counts are the metric of record here.
  `tests/native_build_int_const_operand.oskl` pins both operand positions, the
  imm32 and register forms, the refusals, the slow path and the carry.
  The fold reaches **every scalar type** (`int`, `bool`, `nil`, `float`,
  `double`) and the consumers that read one value rather than a pair: `RETURN`,
  `SETTABLE` (both the index and the member form), `SETGLOBAL` and `MOVE`, which
  is where most of it lands -- 108 633 `LOADK`+`RETURN` and 60 928
  `LOADK`+`SETTABLE` in the fixture corpus. A string keeps its `LOADK` (its
  bytes are a label the definition emits), and a constant in an argument window
  or an interpolation keeps its slot (the window and the concat chain read
  slots). Measured over the 218 AOT fixtures against `main`: 375 050
  instructions and 1 019 536 bytes of `.text` fewer, no image larger. The
  consumer checks the folded register (`foldedOperand(folded, instr.a)`), which
  is what caught a `memberSet` branch that skipped the `LOADK` without
  consuming it. Fixture: `tests/native_build_typed_constants.oskl`.
- The loop register promotion covers an `int` **global**, not only a local
  (BACKLOG §6 item 42): the body keeps the value in a register and
  `emitPromotedPublish` writes the global table once, at the exit label, so the
  loop condition, a `break` and the loop ending all leave it consistent --
  `promotedOpcode`'s ban on `CALL` is what makes nothing else able to observe it
  mid-loop. The gate is `globalsWrittenNonInt`, the greatest fixed point of
  "every `SETGLOBAL` of the name in the chunk stores a slot `slotTypes` proves
  `Int`" (assumed proven on the way in, so `acc = acc + i` grounds itself in its
  own initialiser), plus "the loop's read is not a `checkedGlobalReads` read",
  because an unset global is `nil`, not `0` -- which is also why a function loop
  reading a top-level `var` stays unpromoted. `IntGlobals` is the parameter that
  lets `slotTypes` type a `GETGLOBAL` result, and `promotedLoops` is its only
  caller: an emitter must never start trusting a global. Three traps, each a
  mis-compile first: `instrReadsReg` must not read `GETGLOBAL`'s or
  `SETGLOBAL`'s `b` (a constant index, not a register); `LOADK` still writes its
  register when it owns one, because a slot reused by another value in the range
  otherwise keeps the previous iteration's payload (`g = 7` published 4); and a
  store of a *pure* constant (a register with no entry in `loop.values`) keeps
  the unpromoted path instead of reading a slot nothing wrote.
  `tests/native_build_loop_globals.oskl` pins both halves against the VM.

- `ADD`/`SUB`/`MUL` leave their result in **rdi:rsi**, the pair every binary
  helper takes its left operand in, and `lowerInstruction` carries the slot it
  wrote to the next instruction when the instructions in between are
  transparent (`LOADK`, `MOVE`, `GETLOCAL`, an unchecked `GETGLOBAL`), so the
  consumer skips its two loads. The set is a whitelist, not a rule about
  "cheap" opcodes: `SETGLOBAL` stages its value in **rsi**, so adding an
  instruction to it without reading its emission mis-compiles the next
  consumer, and a jump target always drops the carry. `oskelc` images shrink by
  the instructions removed, but the suite's timings do not move: they are
  placement-bound, a 12-byte shift of the image is worth 2x on `arith`
  (BACKLOG §6 item 59).

- The AOT arena is a bump allocator, and three layers hand it back: the frame
  rewind (14.1), the implicit loop mark and the explicit `mem.scoped` pair, and
  a mark-and-sweep collector (14.2) reached from `oskel_alloc`'s failure path
  and enabled on every target -- so a value that escapes to a global is
  reclaimed too (1M JSON lines: 1.08 GB -> ~10 MB). The design record, including
  the rules each crash taught, is `docs/phase14-arena-design.md`; do not
  reintroduce a statement here that the collector makes false.
  A proto rewinds the cursor to its entry mark on return when
  nothing it allocates can outlive the frame: it has no
  `SETGLOBAL`/`SETUPVAL`/`CLOSURE`/`SETTABLE`, and every `CALL` targets a
  builtin that does not retain its arguments (`kPureBuiltins` in
  `protoReleasesArena`). The returned value is not part of the static
  decision -- the epilogue compares its tag against `AotTag::Double` and skips
  the rewind for a string, array, map, closure, range, error or pointer, so a
  `return` of a frame-built value is never freed. A new pure builtin belongs in
  that list; a builtin that stores its argument must never be added to it, or
  the caller frees memory the callee still holds. A proto that does not qualify
  emits byte-for-byte the same code as before (no frame slot, no mark).
- The **implicit loop mark** extends the same rewind to every iteration:
  `Compiler::arenaLoopIsEligible` wraps a `while`/`do`/`for`/`for-in` whose body
  provably keeps its allocations to itself in `ARENA_MARK`/`ARENA_RELEASE`, and
  emits the release at the back edge *and* once after the loop (so a `break`,
  the final condition's temporaries and the exit path are handed back too).
  Three rules, each a real mis-compile first. **Only a plain variable may be
  assigned, and only a scalar**: a write into a container can reallocate its
  storage above the mark while the container still points at it
  (`out[len(out)] = 0` on an array declared outside the loop), and an
  interpolated key is stored in the map (`m["k${i}"] = v`), so both escaped.
  **A loop that provably allocates nothing gets no pair**: the interpreter
  would pay two instructions per turn for garbage that does not exist, and
  `arith`'s `(acc + i) % 1000` must stay untouched. **The release goes after
  the `continue` target** -- skipping it keeps garbage alive, releasing at the
  target would free a value the next turn reads.
  The pair is two opcodes, not calls to `arenaMark()`/`arenaRelease()`: the JIT
  refuses a proto that calls anything, so calls would cost every loop its
  compilation, and the interpreter would pay two global lookups per turn. The
  VM answers the mark with `0` and ignores the release (it reclaims through the
  cycle collector), which is why the value is never observable and the three
  engines stay comparable; the AOT's mark is the real `r13` cursor and its
  release is one call to `oskel_arena_rewind`, which shares the clamp with the
  builtin (`emitArenaRewindBody`). The analysis reads the *type* of a local
  (`arenaShapeOf`), so a `var` whose initializer is a scalar is scalar; an
  unannotated parameter, a member read, a ternary of two unknowns and every
  string are not. An **assignment** answers the shape of the value it stores
  (`s = s + i * 2` is scalar), and that case is what keeps a loop like `arith`'s
  free of the pair: without it every loop that assigned anything looked like it
  allocated, and the `oskel_arena_rewind` call at the back edge cost 175 ms
  against 12 ms for the same 20 000 000-iteration loop. A compound operator
  combines both sides (`s += 1` on a string stays unknown) and `++`/`--` answer
  the target. `tests/native_build_arena_loop_scope.oskl` is the fixture and
  `compiler_test`'s `testScalarAssignmentLoopHasNoArenaScope` pins the absence
  of the opcodes.
- A frame that outgrows its chunk must not rewind to a mark the end register no
  longer describes: the cursor would be paired with a foreign chunk's end, and
  the next allocation would hand out memory past that mapping. The epilogue
  therefore range-checks the mark against the **current** chunk's `[base, end)`
  -- read from the footer at `[kAotArenaEnd]` -- and, when the mark is outside,
  keeps the chunk the frame grew into and restarts it from its base. Never
  compare two chunks' bases to decide this: `mmap` hands addresses out
  *downward*, so a later chunk usually sits below the one it replaced, and a
  `mark >= base` test rewound into the old chunk and mapped a fresh one on every
  call (a 200-call `str(bigArray)` loop reached ~1 GB and then failed to map).
  What the marks cannot reclaim is a value that reaches a global, a later frame
  or a caller's array -- that needs a collector.
  `tests/native_build_arena_scope.oskl` pins the plain rewind,
  `tests/native_build_arena_reuse.oskl` the growth half, and
  `oskel.build_binary_arena_reuse_limit` runs the image under `ulimit -v`
  (`OSKEL_RUN_LIMIT_KB` in `tests/build_binary.cmake`, which also asserts the
  ceiling is really in force) so a per-call chunk costs a failure, not a swap.
- The **explicit** arena scope is `arenaMark()`/`arenaRelease(mark)` plus
  `std.mem.scoped(body)` (BACKLOG §6 item 49). `arenaMark` answers the cursor as
  an `int`, `arenaRelease` rewinds it, and a mark outside the current chunk
  restarts that chunk from its base -- the epilogue's fallback, so any integer
  is safe to pass and a forged mark costs a wasted chunk, never a crash. The
  pair is seeded on every target and every engine: the AOT pair is two `mov`s on
  `r13` with the arity/type guards, the module's cursor is its one mutable
  global (`gget`/`gset`, ignoring a mark past the cursor), and the VM has no
  arena at all, so its mark is `0` and its release is a no-op. A mark is
  therefore **not** comparable across engines: never print one.
  `std.mem.scoped` releases only when the body answered a scalar (`nil`, `bool`,
  `int`, `float`, `double`), because a string or a container built inside the
  block lives in the memory the release hands back; a body that raises leaves
  its block unreleased, and there is no `defer` in the wrapper because
  WebAssembly has no such statement. Fixtures:
  `tests/native_build_arena_release.oskl` (VM/AOT parity plus the 48 MiB
  ceiling, 258.8 MB -> 5.2 MB on the same loop) and
  `tests/native_build_wasm_arena_release.oskl` (the module, same shapes and
  sizes; its render became linear with BACKLOG §6 item 62).
- A builtin whose argument window the AOT backend walks by hand has to read
  `args[i]` **downward**: `slotOffset` is `-16 * (index + 1)`, so `args[1]` sits
  16 bytes *below* `args[0]` (`-16` tag, `-8` payload), not at `+16`/`+24`. A
  `+16` read passes a smoke test whenever the two arguments happen to be equal
  and fails as "bound must be positive" otherwise — `random(low, high)` was
  shipped with exactly that bug.
- A fixed-arity builtin has to check `argc` (the `rsi` the entry receives)
  **before** it reads `args[0]`, and reject any other count. The window grows
  down from `args`, so `argc == 0` means the slot `args[0]` names was never
  written: reading it is an out-of-bounds read of the caller's frame, not a
  benign default. Eight builtins shipped without the check — `len`, `type`,
  `str`, `repr`, `bool`, `isError`, `ord`, `chr` — so `type()` returned a type
  name built from whatever happened to sit there (`int` after a four-`int` call)
  and `chr(65, 1)` returned `"A"` while the VM raised "expects 1 argument".
  The VM's `need(in, name, args, 1)` is the counterpart; a new builtin gets the
  guard in the same commit. A guard fails through `emitArityFailCall`, which
  calls the one `oskel_arity_fail(msg, len, argc)` body: the prefix is constant
  and the helper appends `, got N`, so both engines word the count identically
  (`len() expects 1 argument, got 0`). A guard whose count is not in `rsi` passes
  the register it is in — `error()` keeps its count in `r12`. A user function's
  prologue uses the same body with `name() expects N argument(s)` (` or more`
  when variadic), and `tests/native_build_builtin_arity.oskl` drives every
  wrong-count call through `pcall`, because a raised runtime error is not a value
  and `try`/`catch` never sees it. The fixture prints the message text, not just
  the fact of failing (PHASE 7c.5b.6).
- A runtime error that quotes a value assembles the tail instead of stopping at
  the fixed prefix. `emitTypeTailFail` writes `, got '<type>'`,
  `emitTypeQuoteFail` writes ` '<type>'` for a prefix that already names the
  condition, and `emitNoMemberFail` builds `type '<t>' has no member '<name>'`;
  the type name comes from the same table `type()` reads, so a pointer handle
  reports `cstring`/`ptr`. `emitFailGotType` is the shared body, and a prefix
  blob must not carry its own `, got '` — the helper writes it, and a blob that
  did shipped a truncated message with no type and no closing quote. Every
  argument-type tail is converted: the builtins (`ord`, `chr`, `error`, `exit`,
  `seed`, `random`, the numeric ones, the pointer and file families), the array,
  string and map methods, and the `$slice`/`len`/call/member/index/iteration
  operator messages. `tests/native_build_runtime_error_messages.oskl` asserts
  the exact text on both engines through `pcall`, so a new message gets a line
  there rather than a prefix-only assertion. The two-operand tails quote both
  operands through `emitTwoTypeFail` (`cannot compare 'int' with 'string'`,
  `operator 'in' is not supported for 'int' and 'int'`); `>` and `<=` swap the
  two names, because the VM lowers them to `lessThan(b, a)`. The callback
  methods (`map`, `filter`, `each`, `find`, `any`, `all`, `reduce`) guard the
  callback at the call site, not at entry, so `[].map(1)` returns `[]` like the
  VM while `[1].map(1)` reports `map() must be a function, got 'int'`. The
  arithmetic, bitwise, shift and power helpers name the operator from the
  selector they already receive (`unsupported operand types for '+': 'int' and
  'string'`), and a shift by a non-integer reports that pair rather than the
  count range. The FFI struct-field name is a pre-built message per field
  (`AotStructMessages`), nested path included, so a returned map that misses a
  field reports the VM's sentence; a struct *argument* still uses the generic
  extern-type message.
- A *direct* call to a user function is checked at compile time — arity and
  argument types against the annotations — by `Compiler::checkUserCall`, using
  the parameter list `functionParams_` records at the declaration. It mirrors
  `functionReturnTypes_`: a shadowing binding, a `native fn` of the same name, a
  module boundary and `clearSession` all clear or save it, and **a reassignment
  erases it** (`f = (x, y) => ...;`), because a function is a first-class value
  and the recorded signature then describes a binding that no longer holds it.
  `checkArgumentAssignable` is the one place a string argument is allowed
  against a `cstring` parameter (the string stays alive for the call), shared
  with `checkNativeCall` so the two cannot drift. An indirect call (`let g = f;
  g()`) is still checked at run time, which is why the VM's arity guard and its
  tests stay: those tests must reach it through a value of unknown type
  (`let g = f; g()`), never through a direct `f()`, which no longer compiles.
- `random`/`seed` are AOT-backed (PHASE 7g): `mt19937_64` is emitted as machine
  code, so a native binary reproduces the VM's stream after the same `seed(n)`.
  Three rules keep it correct, and each was a real bug first: only `rbx` and
  `r12` survive the runtime calls (never `r13`/`r14`/`r15` — the arena cursor
  and the global base live there); every helper keeps `rsp` 16-byte aligned at
  its `call`s, including a thunk that just forwards; and `divUnsigned` leaves the
  remainder in `rdx`, so an integer draw adds the low bound to `rdx` rather than
  reloading the quotient. The 312-word state is a hidden global the lowerer
  reserves only when the program mentions `random`/`seed`, so a program that
  does not keeps its byte-for-byte binary. `tests/native_build_random.oskl`
  compares VM and native output line for line. The argument-error messages
  (`bound must be positive`, `needs an upper bound greater than the lower bound`,
  `expects between 0 and 2 arguments`, `expects an integer argument`) are
  matched to the VM's but cannot go in that fixture: a raised runtime error is
  not a value, so `try`/`catch` does not capture it and `build_binary.cmake`
  requires exit 0 from both engines.
- A `str` passed as a `cstring`/`ptr` is copied into a per-call buffer, so a C
  callee that writes through the pointer cannot mutate the Oskel string; the
  AOT thunk already materialises the same copy in the arena. The copy also
  covers a `cstring` field of a by-value struct and a string in a C variadic.
  `tests/vm_test.cpp::testExternMutatesAStringCopy` and
  `tests/native_build_extern_hosted.oskl` pin the two engines.
- The development engine's FFI no longer links a host FFI library. A fixed
  scalar signature (and a register struct on System V) is a compile-time thunk;
  a C variadic, a class-MEMORY struct and a callback use an x86-64 descriptor or
  closure stub emitted with the AOT `CodeGen` (`src/runtime/ffi_trampoline.*`).
  The stubs are available on x86-64 only: System V (Linux, x86-64 macOS) and
  Microsoft x64 (Windows) for all three. arm64 keeps the fixed-scalar typed
  thunk but rejects a struct by value, a variadic, a class-MEMORY struct and a
  callback. Three bugs
  were first: the
  `CodeGen` SSE emitters take a synthetic register number (`kXmmBase + N`), so
  passing `0..7` encoded xmm8..15 and the first double variadic crashed; the
  descriptor's 32-bit fields (`stackBytes`, `vectorCount`) must be loaded with
  `movFromMem32`, because an 8-byte load picked up the adjacent field and
  subtracted 4 GiB from `rsp`; and on Microsoft x64 the outgoing stack arguments
  start at `[rsp+32]`, after the 32-byte shadow space, not at `[rsp]`. The VM
  variadic fixture uses `printf` rather than `sprintf`, because Wine's
  `sprintf` mis-handles `%.1f` even though `printf` is correct.
- A C callback (`fn(...): R` parameter) is a generated stub in the hosted
  backend (PHASE 7f.8), not a host FFI closure. `oskel_callback_create` allocates
  a 32-byte context (closure tag/payload, the Oskel global base, a pointer to a
  16-byte shared arena-state block) and a private executable page holding
  `movabs r10, context; movabs r11, body; jmp r11`. The page is mapped
  read+write only while the stub is copied in, then made read+execute (W^X);
  it is never writable and executable at the same time (`mmap`/`mprotect` on
  POSIX, `VirtualAlloc`/`VirtualProtect` plus an instruction-cache flush on
  Windows).
  The body saves the C arguments, boxes `ptr`/`cstring`, calls the closure
  through `oskel_call` and
  converts the result to the declared C return class. Three rules matter, each
  a bug first: a C caller expects r13/r14/r15 preserved, so the body saves them, loads
  the Oskel arena cursor/end and global base from the context/state, runs, parks
  the advanced cursor/end back and restores the C values; the stage base must
  clear every saved register (five, or seven on Win64 where rdi/rsi are
  nonvolatile), or the SSE slots overwrite one; and
  every extern thunk in a program with a callback publishes the current
  cursor/end before the C call and reloads it afterwards (the root epilogue
  publishes the final state), so a callback C stores for a later call resumes
  from the program's current arena. The global table is an array of 16-byte
  `AotValue` slots, so the state pointer lives at `16 * slot + 8`; using
  `8 * slot` read the wrong slot and crashed. A callback returning a struct by
  value is supported too: the body stages the returned map's fields into the C
  bytes with `oskel_member_get` and loads them into `rax`/`rdx`/`xmm0`/`xmm1`,
  or copies them through the hidden `sret` pointer for class MEMORY, which also
  shifts the declared parameters one integer register along. The VM and the AOT
  backend both keep a callback alive past the extern call now: `Runtime`
  retains the `CallbackObj` and the CLI's `VM` is process-lifetime, because an
  `atexit` handler runs after the chunk returns (BACKLOG §6 item 57). A struct
  parameter is supported too (PHASE 7f.13): a register-class struct is rebuilt
  from its eightbytes in the C register file and a class-MEMORY struct from the
  incoming stack area, then boxed into the same map shape a struct return uses.
  The VM callback stub copies the stack argument area by its address
  (`lea rsi, [rbp+16]`), not by loading the first eightbyte as a pointer; that
  load crashed on a MEMORY struct whose first field was a small integer. The
  callback stubs share 512-byte slots in a pool page (eight per 4096-byte
  page), and the page is writable only while a slot is copied; it is
  process-lifetime because C may store the pointer (a stored callback,
  including an `atexit` handler), so freeing it when the extern call returns
  would break that contract. A returned `cstring`/`ptr` (and a `cstring`/`ptr`
  field of a returned struct) is retained by the `CallbackObj` in
  `returnedValues`, because C may keep the pointer after the callback returns;
  the AOT backend returns a pointer into its arena. The Win64 body reads a
  struct return's hidden pointer from `rcx` and assigns every parameter by
  position (four GPRs, four xmm registers, 32 bytes of shadow space); an extern
  thunk whose own return is
  by-reference must shift a callback argument by the same `rcx` position, or
  the callback lands in the `sret` slot and C calls null. The POSIX stub maps
  its page with `MAP_ANON` = `0x1000` on macOS, not Linux's `0x20`.
  `tests/native_build_extern_callback_returns.oskl`
  exercises a stored callback and a returned pointer that outlives the
  invocation. Tests: `tests/native_build_extern_callback.oskl` (`qsort`, VM
  parity), `tests/native_build_extern_callback_struct.oskl` (register and
  MEMORY returns, VM parity through the preloaded helper),
  `tests/native_build_extern_callback_struct_param.oskl` (register, SSE,
  MEMORY and `cstring` struct parameters, VM parity through the preloaded
  helper),
  `tests/native_build_extern_callback_{stored,exit,wx,many_args,returns,pool}.oskl`
  (`tests/hosted/*_helper.c`; stored, exit, pool and struct also compare the
  VM) and `tests/native_build_extern_callback_nested_struct.oskl` (a nested
  struct parameter and return, VM parity through the preloaded helper).
- An `extern "C"` return class has a *box* per class, and adding one means
  adding its box: the thunk calls a helper that turns the raw register contents
  into an `AotValue`. `cstring` had one (`emitCStringBox`) and `ptr` did not, so
  `getenv(name: cstring): ptr` — the natural shape of an accessor — was rejected
  at build time while `strchr` returning a `cstring` worked. A `ptr` return
  boxes as an `AotPtr` of kind `Void` whose `data` is the address (what
  `intToPtr` builds), and **NULL must map to `nil`, not to a `Void` handle of
  zero**: `wrapPointerValue` in the hosted engine returns an empty `Value`
  before it reads the type name, so `type()` says `"nil"` there and must say the
  same here. `tests/native_build_extern_ptr_return.oskl` pins both halves, and
  `memset` through a handle rebuilt by `ptrToInt`/`intToPtr` is what proves the
  payload is the real address rather than a synthetic token — a box that stored
  an invented id would pass every `type`/`== nil` assertion and fail only when C
  dereferences it.
- Windows code paths can be exercised locally without a Windows host, through a
  mingw cross build run under Wine. Do not hand-compile the engine: `src/*.cpp`
  holds several `main` functions (`oskel`, `oskelc`, `oskelld`, ...) and a flat
  `g++ src/*.cpp` fails with "multiple definition of `main'". Configure with a
  toolchain file instead, which also keeps the target list and the conditional
  test registration identical to a real Windows build:

  ```sh
  apt install g++-mingw-w64-x86-64 wine64      # g++ package, not just gcc:
                                               # gcc-mingw-w64 alone ships no C++ driver
  cat > /tmp/mingw-toolchain.cmake <<'EOF'
  set(CMAKE_SYSTEM_NAME Windows)
  set(CMAKE_SYSTEM_PROCESSOR x86_64)
  set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)
  set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
  set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
  set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)
  set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
  set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
  set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
  EOF
  cmake -S . -B /tmp/bwin -DCMAKE_TOOLCHAIN_FILE=/tmp/mingw-toolchain.cmake \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static \
        && cmake --build /tmp/bwin -j8
  wineboot --init   # once, with WINEPREFIX=$HOME/.wine-oskel
  ```

  `CMAKE_EXE_LINKER_FLAGS=-static` matters: without it the C++ runtime stays an
  imported DLL (`libstdc++-6.dll`, `libgcc_s_seh-1.dll`) and every run exits 53
  with no message until both files are copied beside the `.exe`. With it the
  binary imports only `KERNEL32.dll` and `msvcrt.dll`, so nothing else is needed.
  Wine also needs `XDG_RUNTIME_DIR` set, or it prints an `XDG_RUNTIME_DIR is
  invalid` line and exits 53 the same way — which looks identical to a missing
  DLL and is worth ruling out first.

  Run a script with a Windows path (`wine /tmp/bwin/oskel.exe
  'Z:\workspace\...\tests\x.oskl'`). CTest drives the scripts through
  `tests/run_oskel_case.cmake`, which invokes the `.exe` directly, so
  `CMAKE_CROSSCOMPILING_EMULATOR` does not reach them: a plain `ctest` there
  fails every script test with exit 2. Drive the harness by hand instead, and
  compare against the *registered* list (`ctest -N`), never against
  `tests/*.oskl`: a Windows build registers fewer tests than a Linux one, and the
  difference is exactly the families `CMakeLists.txt` excludes with `NOT WIN32`
  (callbacks and SDL). Running the full glob under
  Wine reports those as failures when they are deliberate skips. Do not write the
  two counts down — they move with every PR; derive them with `ctest -N`.

  This is how `lookupSymbol` (kernel32) and the PE image were checked before CI.
  CI still gates the merge, since Wine is not Windows: a green Wine run is a
  signal, not a substitute for the `windows-latest` job.

- A fixture that declares `extern "C"` must name symbols the Windows CRT
  actually exports. Windows resolves the symbol with `GetProcAddress` against
  `ucrtbase.dll` (then `msvcrt.dll`, kernel32, and every loaded module), and
  many `float` entry points are POSIX-only: `ldexpf`, `hypotf`, `frexpf` and
  `fabsf` are absent, so a fixture naming one dies on the Windows runner with
  `extern "C" symbol 'ldexpf' was not found in the host` (exit 70) while passing
  everywhere else. Check before pushing, with the import library rather than by
  assumption:

  ```sh
  x86_64-w64-mingw32-nm /usr/x86_64-w64-mingw32/lib/libucrt.a | grep __imp_powf
  ```

  Pick a symbol present in both CRTs — `powf`, `fmodf`, `scalbnf`, `atan2f`,
  `sqrtf`, `ceilf`, `floorf` are — and keep the fixture's coverage (mixed
  float/int, a negative value, a second entry point) so the substitution does
  not quietly weaken the test. A `float` argument crosses the boundary as its
  bit pattern in the low 32 bits of an xmm register, so a fixture must also keep
  a value that would differ under a naive cast (`0.0` instead of the real
  number); otherwise the regression the test exists to catch goes unnoticed.
- A C++ test binary prints **nothing** when it passes: a failure names the
  check it broke, and the run says nothing else. `pe_test`'s `check()` printed
  `ok: <name>` per assertion, so a green run buried a real failure among
  forty-four lines of noise (BACKLOG §19 #16). A new test binary follows the
  same rule and prints a summary or nothing, never a line per assertion.

## Classes in the AOT backend (shared method tables)

- A `$class$fields$Name` builder whose map is a list of constant pairs is
  filled **in place** (PHASE 14.15): `analyzeFieldBuilder` matches the shape and
  the backend writes the entries itself -- one allocation, then the key's
  address, the value and the original key per entry, in declaration order --
  instead of one `SETTABLE` call per field. The entries are exactly what the
  helper inserts, so the map is indistinguishable; a field whose initializer is
  an expression, a class with a parent (its builder calls the parent's first)
  and a builder with no fields keep their code. `LoweredChunk::instanceBuilds`
  counts the fast path because the difference is invisible in behaviour, which
  is why `lower_test` asks the counter and `tests/native_build_ctor.oskl` the
  output.
- A `class` is parser sugar (DEVELOPMENT.md PHASE 6.8), and the AOT backend
  builds the method table **once** for a class it can prove is uniform: the
  constructor body is exactly the desugared shape (`NEWTABLE` entries,
  `NEWTABLE` methods, one `SETTABLE self.<name> = CLOSURE` per method, return),
  every method body's only upvalue is `self`, and no method name is read as a
  **value**
  (`let f = obj.name`) or reached through `super`. Inheritance or such a read
  keeps the per-instance table; `init` does **not** -- the builder is a
  separate proto and its shape is the same with or without one, so the table is
  built once and cached in both cases. The full rules and the measurement are
  in DEVELOPMENT.md.
- The shared table stores the method bodies tagged `AotTag::Unbound`, not
  `Func`. `bound_call` that finds one appends the receiver to a fresh argument
  window and calls the body directly (no closure, no cell, no `oskel_call`);
  the body reads its receiver from a hidden local slot. The tag must never
  reach a program value: the sharing analysis is what guarantees it, so a
  change to the detection that lets an `Unbound` escape is a mis-compile.
- The cache slot and the unbound marker are one decision, not two: the same
  `sharedCacheSlot` gate makes the builder's `CLOSURE`s store `Unbound` bodies
  and makes the builder cache its table. Disabling the cache alone (an
  experiment that measured the construction cost) leaves `unboundSelfSlots`
  rewriting every body to take `self` as a trailing argument while the builder
  hands out bound closures, and every construction dies with the nonsensical
  `P.init() expects 2 arguments, got 2`. A change to one must keep the other.
- Do **not** mark an unbound body by tagging its code pointer. Code addresses
  are not aligned: bit 0 is set on roughly half of ordinary closures, so every
  per-instance method was called with an extra receiver argument and a method
  that read `self.x` segfaulted. A separate value tag is the marker.
- **A literal's block rides in the header's allocation (PHASE 14.16).**
  `oskel_table_new` sizes one `oskel_alloc` as `headerSize + count * itemSize`
  and points the block at `header + headerSize`, so a class instance costs one
  allocation instead of two. The only code that may assume otherwise is
  `oskel_block_ensure`: it copies `length * itemSize` bytes out of the old
  block and repoints, which is what makes growth out of the header's allocation
  correct. Never derive the block's address from anything but the field, and
  keep `kAotMapHeaderSize`/`kAotArrayHeaderSize` multiples of 8 -- the block
  starts at that offset and its entries are 8-byte aligned.
- A method reassignment (`obj.name = fn ...`) copies the table before writing
  (copy-on-write), so the write stays on that instance; the copy is
  unconditional because a reassignment is rare. `map.clone()` copies the entries
  and nothing else, so a clone of an instance is a plain map -- no class name and
  no method table, exactly as the VM and the WebAssembly backend answer it. The
  copy helper (`oskel_map_copy`) keeps both because the method-table write needs
  them, which is why the clone drops them again right after the copy.
- Fixture: `tests/native_build_shared_methods.oskl`
  (`oskel.build_binary_shared_methods`), which covers a method that reads and
  mutates `self`, parameters, a method calling a method, a nested closure
  capturing `self`, a `length` method, a reassignment and the non-shared path.
- A fused call site whose name belongs to a shareable class carries an **inline
  cache** (PHASE 14.13): two hidden slots, the class's method-table pointer and
  the body, checked inline before the name dispatch. The key is the table
  pointer because the table is immutable per class — `memberSet` copies it
  before a method write — and a field cannot share a method's name, so a pointer
  match proves the cached body is what the name resolves to. Publish order is
  body-then-key and the read order is key-then-body; reversing either lets a
  worker validate a key against the previous class's body. The site passes the
  entry's address in **r10**, which `bound_call` parks in `kMemberPublishSlot`
  before r10 becomes scratch — a site with no entry must still pass 0
  (`xor r10d, r10d`) whenever the program has any cache, because the frame slot
  is reserved only then. The window builder lives once, in
  `oskel_call_unbound`: `bound_call`'s shared branch and the cache's hit path
  both call it, and the hit path must materialize the argument window before it
  overwrites rdi/rsi with the helper's own arguments.
  `tests/native_build_dispatch_ic.oskl` pins the hit, the two-class site, a map
  field of the same name, an array at a class-method name, a reassignment, a
  child class and a twenty-method table.
- A member read or write with a **constant name** carries a **field inline
  cache** (PHASE 14.14): three hidden slots -- the class name the receiver
  carries, the entry index and the canonical key stored at that index -- checked
  inline before the entry is touched. The class name is what makes the index
  meaningful (one field builder lays out every instance of a class, so the
  declared fields sit at the same indices) and the key pointer is what makes a
  stale index harmless; the length check keeps the hit path sound on its own
  terms, because a `delete` shifts the entries down. A plain map carries no
  class name, so it never caches and keeps `memberGet`/`memberSet` and their
  diagnostics. The gate is the presence of a class (`isMethodBuilder`), not of a
  shareable method table: a class with inheritance keeps a per-instance method
  table but its fields are still built in declaration order. The hit path reads
  the value **payload first, tag last** -- the entry address lives in rax, so
  the tag load is what overwrites it -- and `storeValue`'s convention is tag in
  rax, payload in rdx; getting the pair backwards shipped `p.x` as a `bool` with
  no fault. The publish runs on the miss path **before** the helper (a class
  instance never appends a field, so the entry cannot move), and it pushes
  rdi/rsi/rdx/rcx/r8/r9 because a member *write* keeps its value in r8:r9.
  `oskel_field_cache` must park its slot pointer in a reserved frame word:
  `[rbp-24]` under two pushes is *below* rsp, and the callee's own prologue
  overwrote it -- every instance read segfaulted.
  `tests/native_build_field_ic.oskl` pins the monomorphic loop, two instances of
  one class at a site, two classes, the same field at a different index, a plain
  map, a clone, a method read as a value, a `delete` then a write, every tag a
  field can hold, a parent/child pair and a field named `length`.

## Classes in the VM (shared method tables)

- The VM shares a class's method table too, and it shares **more** than the AOT:
  the shape check is `analyzeMethodBuilder` (`include/native/method_table.h`,
  implemented in `src/frontend/native/method_table.cpp`), which is the single
  source both engines read, so a change to the desugaring must keep it green on
  both. `VM::prepareSharedMethodTables` marks every matching proto at load
  (`Bytecode::sharedMethodSlot`, `mutable` and never serialized, so a `.oskc`
  image is analysed again when it is loaded), the builder's first call caches
  its table in `sharedMethodTables_` from `leaveFrame`, and a later `CALL` to
  that builder answers from the cache **without a frame**.
- The stored bodies stay unbound: they read `self` from upvalue 0. `memberGet`
  and the fused `boundMethodFor` bind the receiver with `ops::bindUserMethod`
  (a `Function` with `hasSelf` and `selfReceiver`), and `pushFrameImpl`
  substitutes a **fresh cell** holding the receiver for upvalue 0 in that
  frame's copy of the window. Never write the receiver into the shared
  closure's cell: the cell belongs to the class, a reentrant call on another
  instance would clobber it, and the outer frame would read the wrong `self`
  (`tests/102_shared_method_table.oskl`'s `cross` is the shape that catches it).
- The VM shares under the **same** rules as the AOT, and both read them from
  `memberNamesReadAsValue`/`isShareableTable`: a method name read as a value
  anywhere in the chunk, or a `$`-prefixed entry (`$super$Parent`), keeps the
  class on the per-instance table. A read has to answer a bound closure and a
  shared table stores unbound bodies, so sharing it would change
  `p.m == p.m` (the per-instance table answers the same closure twice, and
  `tests/102_shared_method_table.oskl` pins that). A method body is either
  unbound over `self` (its single upvalue, index 0) or captures nothing at all;
  a body with **no** upvalue is accepted and simply never reads the receiver the
  call appends. Requiring exactly one upvalue made one factory method
  (`fn make(): P { return P(); }`) cost the whole class its table, and every
  instance then rebuilt the N method closures -- 2.8x the construction,
  measured; `lower_test`'s `testSelfLessMethodKeepsTheTableShareable` pins the
  analysis and `tests/102_shared_method_table.oskl` the behaviour.
- Reading a method twice from one instance answers the same value (the fused
  bound-method cache holds it) and two instances answer different ones, which
  is what the per-instance table gave for free. A reassignment
  (`p.m = fn ...`) copies the table first (`memberSet`), so the class's other
  instances keep the original method; that is the same copy-on-write the AOT
  does.
- The bound `Function`'s receiver is traced (`functionVisit`) and cleared
  (`functionClear`); without the visit a bound method stored in a global would
  let the collector free the instance it points at.
- The WASM backend keeps the per-instance table: its `memberGet` is emitted once
  for the whole program and has no per-proto flag to branch on yet.

## The type system: strong typing, `any` as the only dynamic type

Oskel is dynamically typed today and is migrating to a **strongly typed** model
in which `any` is the single way to keep a value dynamic. Two decisions are
already taken and constrain every slice that touches types:

- **Annotations are not erased from the compiled artifact any more.** AOT and
  the JIT consume a `Bytecode`, never the AST, so the frontend used to be a dead
  end for a declared type. `TypeDesc` (`paramTypes`/`returnType`) rides on the
  proto and `.oskc` v4 writes it (PHASE 7h). The *code* is unchanged — the VM
  ignores the table, so VM/AOT/WASM parity holds by construction — and that is
  the property to preserve: never make the VM read the table.
- **An empty name means *unknown*, never `any`.** An unannotated parameter is
  not a dynamic parameter; it is a parameter nobody wrote a type for. A backend
  must take the generic path for it. `any` is the explicit spelling and must
  never be specialized.

The table is a **hint**, not a proof: a reassignment or an `any` can break an
annotation at a point the checker does not see, so a backend that specializes on
it must first prove the value holds the type (the JIT's dataflow analysis is the
reference). A mis-compiled binary is worse than a slow one.

**`x as T` is the checked downcast, and it is front-end only.** `any` is the
only dynamic type, so the way back out of it must be able to fail: the compiler
lowers `x as T` to the same `type(v) == "T"` comparison a `match` type pattern
builds, then to a `panic` whose message (`cannot cast 'X' to 'T'`) it assembles
with `+`, so no opcode, no builtin and no engine change is involved and the VM,
the AOT image and WebAssembly agree by construction. The target vocabulary is
`isPatternTypeName` plus a class name; a nullable or a union is rejected because
those are alternatives and `match` already asks for them one arm at a time. A
cast is a **type test, not a conversion** (`1 as double` fails; `double(1)`
converts), and when the compiler already knows the value's type no test is
emitted. `as` stays contextual -- it is not a keyword, so no program loses the
name -- which is also why the grammar needs no new entry. An implicit `any` ->
narrow assignment is still unchecked; that is the remaining half of BACKLOG item
43(c), not a bug in the cast.

**The signature rule is the default (BACKLOG item 43).** Every compile rejects
a user-written `fn` or lambda whose parameter or return type is not spelled out,
and the error names `any` as the escape. Two things keep a file that predates
the rule compiling, and both are greppable: a `// oskel: loose-types` line in
the leading comment block, which the file carries itself, and `--loose-types`
on any driver for one run. `--strict-types` ignores the marker, so CI can
measure the migration while the marker still exists. A module's own marker
applies to its own file only: `std` is migrated file by file, so a strict
program imports a loose module and vice versa.

Order of the remaining work (BACKLOG items 42 and 43): annotated *locals*
(scope-aware slots — a slot is reused by sibling scopes, so a `slot -> type` map
is wrong), then the first consumer (an unboxed prologue and a direct call for an
all-scalar signature), then dropping the `loose-types` escape once `std` and the
corpus are clean.

## Benchmarks

- `benchmarks/` holds the suite: `startup`, `fib`, `arith`, `arrays`,
  `strings`, `classes` and `classes-shared`, each written once per language
  where the shape exists, all printing the same checksum. `classes` is the row
  that measures the class representation (construction, method dispatch, field
  access) and `cpp` is its zero-overhead reference column; `classes-shared` is
  the same workload over a class with no `init`, the only shape the AOT backend
  gives a shared method table, so it is **Oskel-only** and every other column
  reports `n/a` with the missing file named (an `Unavailable`, not a `fail`).
  `arith` measures a loop inside a leaf function, which the JIT now compiles on
  its first call (`Jit::getHot` compiles a proto that has a backward branch
  immediately) and the AOT register allocator still wins.
  `python3 benchmarks/run.py` runs what is installed and prints a Markdown
  table; `--output docs/benchmarks.md` regenerates the checked-in one. It is
  not in CI: it needs `cc`, `node`, `lua` and `luajit`, and a timing test on a
  shared runner is a flaky test, so it is a developer tool run after a change
  to allocation, the call path, method dispatch or the arena.
- The JIT is a set of parallel opcode tables, not one switch: `analyze`'s
  transfer function, the verifier, the constant propagation (its reads and its
  transfer), the `defConst` purity list, `instrReads`/`instrWrites`, the
  liveness pass behind `regResident` and the emitter each name the arithmetic
  opcodes by hand. Teaching the JIT an opcode means adding it to **all** of
  them; a missing one fails no build, because `instrWrites` and the liveness
  pass fall through to `default:` -- the allocator then believes the
  destination still holds its old register and the body computes with the stale
  value (`i % 8` summed `i`). And a helper whose result the emitter needs must
  be called *outside* an `assert`: the build is Release, so `NDEBUG` strips the
  call with the assert, `constIn` never ran, and the emitted `idiv` divided by
  the variable's zero initialiser (SIGFPE). `jit_test` is what catches both,
  because its fixtures run the same source on the VM and compare.
- **The VM's output is the reference.** The runner refuses to time an
  implementation whose output differs, so a divergence between engines fails
  the cell (`fail`) instead of becoming a number. A new benchmark therefore
  needs a checksum that every language computes identically, not a printout
  that happens to look alike; `n/a` means the runtime is absent and is named in
  the footnotes, never dropped silently.
- The measurement is the **whole process** (fork to exit) and the reported
  value is the median of `--reps` runs after one warm-up. The `startup` row is
  the baseline: an empty Node process costs ~28 ms against ~0.2 ms for a static
  Oskel image, so a single-digit-millisecond row is mostly start-up.
- The `## Peak RSS` table comes from `benchmarks/maxrss.c`, not from `wait4` on
  a `posix_spawn`ed child. A `fork` copies the runner's page tables into the
  child, so the copied pages are resident before the program starts and every
  cell floors at the runner's own ~10 MiB -- C's 9 MiB `memory` row reported
  16, and a small program's real peak was invisible. The helper `vfork`s and
  execs, so the measurement is the program's own; it is built `-static` because
  the launcher's peak is still the floor (a dynamic one adds ~0.6 MiB), with a
  plain build as the fallback where there is no static libc. `vfork`/`wait4`
  are POSIX only, so Windows keeps `n/a` for that column.
- A local cell is recycled, not freed, when its frame returns: `leaveFrame` and
  `unwindFramesTo` hand the cells of `locals_[localBase..]` to `cellPool_` when
  `Ref::unique()` says nothing else holds them, and `DECLLOCAL` takes one from
  the pool (a captured cell belongs to its closure and must never be pooled).
  The pool is bounded by `kMaxPooledCells` and clears each cell's value on the
  way in.
- `Map` scans its `entries` while it holds at most `Map::kIndexThreshold` (8)
  of them and keeps `index` (key -> position) only above that, so a small map
  allocates its entries and nothing else. `Map::find` is the one lookup the
  accessors go through; `set` builds the index when the ninth key arrives and
  `erase` rebuilds or drops it, so `index.empty()` always means "scan". Do not
  reintroduce a hash insert on the small path: a record, a config table and a
  class instance are what a program builds most, and the index cost more than
  the scan for every one of them.
- `len(s)` and `s[i]` are **O(1) after the first call**: the immutable string
  body caches its code-point count and, on the first index, the byte offset of
  every code point (`StringObj::length`/`charAt`, published with a
  compare-and-swap because `std.thread` workers share a string). Every scanner
  is written `while (i < len(s))`, so a per-access rescan (`utf8Chars`,
  `utf8Len`) makes it O(n^2): that is what took `oskeldoc` 44 s on one module
  and 3m13s on a 43 KB JSON model before the cache, and 0.14 s after. Never
  reintroduce the rescan on the VM path; `tests/json_large.oskl` (registered
  with `TIMEOUT 30`) fails when it comes back. The AOT and WebAssembly backends
  still rescan -- `AotString` has no room for the table (BACKLOG §6 #51), so a
  compiled image of the same scanner is quadratic, which is why that fixture is
  VM-only.
- A member access that is only a call callee (`xs.push(i)`) is marked by the
  compiler (`Instruction::e` on the `GETTABLE`) and the VM answers it from
  `VM::boundMethods_`, a 32-slot cache keyed by receiver identity and method
  name, instead of binding a closure per call. A member *read* as a value is
  not marked, so `xs.push == xs.push` stays `false` — the property the AOT
  backend's own fusion preserves. The cache must hold the **receiver**, not
  just its address: a string's bound method copies the text, so an
  address-keyed entry outlived the string and answered a later string allocated
  at the same address, which silently corrupted `padEnd` and every text module.
  `length`, a map field, a class method and anything `bindMethod` does not
  recognise fall through to `memberGet`.
- The globals table is locked only while `runtimeThreadCount() > 0`. That is sound because `runtimeThreadStarted()`
  runs before the worker's `std::thread` exists and `runtimeThreadFinished()`
  runs after the worker has stopped touching the runtime, so a zero count means
  the main thread is the only reachable writer. Do not extend the pattern to a
  table a worker can reach without the counter being up.
- The interpreter's dispatch loop caches the current frame: its chunk, its
  instruction count and the register/local windows are re-derived only when
  `frames_.size()` **or** a shared-stack `data()` pointer changes -- a nested
  `call()` can grow and shrink the stack and leave the same frame count behind
  a new allocation. The `reg`/`loc` windows are for opcodes that cannot call
  back into the VM; a native, a builtin or a closure may push a frame and
  reallocate the stacks, so those cases keep the checked `getReg`/`localAt`,
  whose failure path is out of line (`regFail`/`localFail`) so the accessor
  inlines. A debug `assert` re-checks the window against the frame. The
  `int`/`int` arithmetic and comparison fast paths must stay `ops::binary`'s
  own arithmetic: wrapping through `uint64_t`, with the `INT64_MIN / -1`
  guards and the zero-divisor failure left to the helper.
- `CALL` reads its arguments out of the caller's register window
  (`pushOskelFrameFromWindow`), so a call allocates nothing; only a native
  still gets an owned `std::vector`, because it keeps its arguments across a
  re-entry. The copy into the callee's window is deliberate: a string or an
  array argument must still be usable in the caller after the call, so never
  move out of the caller's registers.
- `join` is **linear** in all three engines, and it is the shape that regressed
  once (BACKLOG §6 item 36): the AOT body appends to an `AotStringBuilder`,
  whose growth doubles the block, and the WASM body renders every part once,
  totals the bytes and copies into one `newStr`. Appending with `oskel_concat`
  or `concat` per item reallocates and copies the whole accumulator, which made
  a 20 000-part join cost 2.5 s and ~2 GB instead of 6 ms.
  `tests/native_build_join_large.oskl` pins a 20 000-part join, the separator
  shapes, multibyte parts and a 20 MB result on the VM, the binary and the
  module, so a backend that reverts to per-item concatenation fails on
  correctness as well as on speed. Any new bulk-string path (an accumulator in
  a loop) is the same bug waiting to happen: measure it with
  `python3 benchmarks/run.py --only strings`.
- A `a + b + c` chain is one allocation in the x86-64 backend (`concatChains`
  + `oskel_concat_parts`, PHASE 14.10). Each `ADD` of the run stages its own
  part into a stack window and checks it against `Str`; the last one calls the
  helper. The fallback replays the *whole range* (the `ADD`s and the
  instructions between them), so the analysis has to prove that the range is
  straight line, that nothing in it reads or writes the accumulator, and that
  every instruction in it is a `LOADK`, `MOVE` or `GETGLOBAL`. Dropping any of
  the three is a mis-compile that only shows when a part is not a string:
  replaying only the `ADD`s re-reads an operand slot the skipped `LOADK` never
  rewrote (an `int` chain computed `a + b + b`), and staging a part whose slot
  the accumulator aliases reads the initial value instead of the intermediate.
  `tests/native_build_concat_chain.oskl` covers both sides. On
  `benchmarks/memory.oskl` it is 24.62 -> 19.12 MiB and 59.7 -> 48.9 ms.
- The WASM `str`/`repr` of an array or a map had the same defect (BACKLOG §6
  item 61, 40 000 elements ran the module out of memory) and now share one
  emitter with `join`: `Runtime::emitAssembleParts` totals the parts in a table
  the caller fills, then allocates the result exactly once. Its last three
  parameters are **local indices**, not constants -- a pool address passed as a
  local index emits `local.get <address>` and the module fails validation with
  `invalid local index` -- so a branch that has a constant separator or bracket
  stores it in a local first. `oskel.build_wasm_str_repr_large` pins a 40 000
  element array, a 2 000-field map, the nested shapes, the empty ones and a
  class instance; the module half of the arena fixture is at the AOT size
  again, since the render it wraps is linear now.
- `hosts/wasm/oskel_host.mjs` masks the three `oskel.write` parameters with
  `>>> 0`. The JS API passes an `i32` as a *signed* number, so an address above
  2 GiB arrives negative and `new Uint8Array` rejects it with a `RangeError`
  that looks like a broken module (item 37). Do not "simplify" the mask away.
- The WASM method helpers take the receiver as a parameter, not out of a bound
  closure's captured cell: `(window, argc, recvTag, recvPayload)` under its own
  type (`tMethod`), while `tValue` stays the `(window, argc, self)` shape the
  function table holds. A fused call therefore reaches the body with no
  allocation at all, and the value path (`var f = xs.push`) still binds a
  closure whose `+8` selector `methodDispatch` turns into the same four
  arguments. Two consequences. `memberGet` grew the pair of the fusion: params
  4/5/6 are the call mode and the argument window, and the third result is
  `handled`, which says whether it already called a method -- a member that is
  not one (`arr.length()`) goes through the new `callValue` helper, so the
  "is not callable" message is the same one a plain `CALL` reports. And a method
  branch is now a `methodTail` call, which emits the direct call or the
  binding; adding a selector means adding it to `kEntries`, to
  `reserveArrayMethods` (with `tMethod`) and to the branch list of
  `emitMemberGet`, or the fusion silently returns nil.
  The mode check costs 309 bytes on a module that uses all four families
  (`tests/native_build_bound_call.oskl`), because only the tail is duplicated,
  never the name comparisons.
- `arrays` no longer pays for a bound-method closure per `xs.push(i)` on any
  engine (items 35 and 39): 58.1 -> 49.1 ms on the module, 116 -> 12 ms on the
  binary. That is the real overhead of the code a user writes; do not make the
  benchmark cache the closure to flatter the backends.

## The own linker (PHASE 10)

- The core is `include/native/link.h` + `src/frontend/native/link.cpp`, inside
  `oskel_frontend`; `src/oskelld.cpp` is a thin third entry point and is
  excluded from the stray guard like `src/main.cpp` and `src/oskelc.cpp`.
  `oskel build --mode hosted --linker own`, `oskelc --linker own` and `oskelld`
  all call `linkHostedExecutable` (and `linkRelocatable` for `-r`). Never let
  one of them grow its own ELF writer: `tests/build_hosted_own.cmake` and
  `tests/build_hosted_own_multi.cmake` compare all three images byte for byte
  against the VM.
- `--emit-object` writes the ET_REL `oskelld` consumes and requires
  `--mode hosted`. `--linker own` is opt-in on `x86_64-linux-sysv`,
  `x86_64-windows-win64` and `x86_64-macos-sysv`; `host` stays the default.
  `-L`/`--link-lib` are hosted concepts too.
- The output is a non-PIE `ET_EXEC` at `0x400000`: four `PT_LOAD` segments,
  `PT_INTERP` `/lib64/ld-linux-x86-64.so.2`, SysV `.hash`, `.dynsym`/`.dynstr`,
  a standard PLT, `.got.plt`, `.dynamic`, and a linker-provided 34-byte
  `_start` that calls `__libc_start_main`. The `_start` is what makes the
  program's `malloc` legal: do not replace it with a direct `call main`.
- Binding is eager (`DT_BIND_NOW` + `DT_FLAGS=DF_BIND_NOW`), so the GOT slots
  start at zero and the loader fills every `R_X86_64_JUMP_SLOT` before the entry
  point. `R_X86_64_PLT32` targets a PLT entry; `R_X86_64_PC32` targets a
  `R_X86_64_GLOB_DAT` slot.
- The symbol check is at link time. The linker reads the `.dynsym` of
  `libc.so.6`, `libm.so.6` and every `--link-lib` library (`-L`,
  `LIBRARY_PATH`, `LD_LIBRARY_PATH`, system defaults). `libm` is added only
  when a symbol needs it. A library's `DT_SONAME` becomes its `DT_NEEDED`, so
  `--link-lib SDL3` records `libSDL3.so.0`; the dev symlink is only the
  link-time input.
- PHASE 10.2 makes the input plural. `linkHostedExecutable` takes a
  `std::vector<LinkInput>`: it concatenates each object's `.text`/`.rodata`
  (16-byte aligned), builds one global symbol table and resolves a relocation
  against a definition in any input. `linkRelocatable` emits a new `ET_REL`
  (`-r`), preserving `.rela.text` and leaving undefined symbols undefined; the
  output is a valid input for either function. `oskelld` accepts several
  objects and System V/GNU `ar` archives; a member is pulled in only when it
  defines a still-undefined symbol (thin archives are rejected). `--link-object
  <file>` is the same through `oskel build`/`oskelc` (repeatable, requires
  `--mode hosted`, mutually exclusive with `--emit-object`).
- PHASE 10.2b loads `.data` and `.bss` and the `.text*`/`.rodata*`/`.data*`/
  `.bss*` variants (GCC puts a string in `.rodata.str1.1` and a pointer table
  in `.data.rel.ro`). A `STT_SECTION` symbol is resolved from the section kind
  and offset, with the relocation addend carrying the offset inside the
  section; `-r` maps it to the output section symbol and adds the object's
  section offset to the addend. `.tbss`/`.tdata`, `.init_array`/`.fini_array`
  and `.gcc_except_table` are ignored; a symbol there is a named error.
  `STT_FILE` symbols are skipped: a C object's `STT_FILE` has `SHN_ABS` and
  would otherwise look like a defined symbol in an unsupported section.
- Copy every loaded section into the image **before** applying the patches.
  The `.data` copy originally ran after the patch loop, so every `.data` pointer
  table was silently zeroed again. `.text` had the copy before the loop; the
  `.rodata`/`.data` copy must stay there too.
- Supported relocations are `R_X86_64_64`, `32`, `32S`, `PLT32`, `PC32` and
  the `GOTPCREL`/`GOTPCRELX`/`REX_GOTPCRELX` family. Absolute types use
  `S + A`; PC-relative types use `S + A - P`. A GOTPCREL reference to a defined
  symbol allocates a local GOT slot filled at link time; an undefined one uses
  the dynamic GOT (`GLOB_DAT`). `.bss` is `SHT_NOBITS`: it has no file bytes,
  the RW `PT_LOAD` `p_filesz` ends before it and `p_memsz` covers it, and its
  `sh_offset` may equal the following non-alloc section's offset.
- The data helper is built twice, `-fno-pie` and `-fPIC`, to exercise direct
  `PC32`/`R_X86_64_64` and `GOTPCREL`; both are `-fno-sanitize=all` under ASan
  because they are linked into a plain emitted binary.- Writable state travels the same way in every x86-64 container:
  `buildRelocatableObject` takes a `data` block, `CodeGen::leaRipData` reaches
  it and `LoweredChunk::data` carries it. ELF emits `.data` with a relocation
  whose addend stays in `r_addend`; COFF and Mach-O have no addend slot, so the
  reference names one local symbol at the base of the block (`oskel_data` on
  Mach-O) and the offset travels in the field, which both linkers read as the
  addend. That is why `tests/link_macho_test.cpp` spells the `lea` with its
  full four-byte displacement: a short field is read as a non-zero addend.
  The arm64 Mach-O writer rejects a block (it would need an ADRP/PAGEOFF12
  pair) and so does the Mach-O `-r` merge (it would have to rename each
  object's `oskel_data`); neither is reachable today, since nothing lowers a
  program with writable state yet (BACKLOG section 6 item 28).- `export fn` (PHASE 10.5) is the library entry point. It is an ordinary
  function for Oskel code -- the modifier adds an external symbol, not a new
  kind of callable -- so it adds no opcode and the VM runs it unchanged. The
  compiler validates the signature (`int`, `double`, `bool`, `cstring`, `ptr`
  and nothing) and records `Bytecode::exportedFns`, which is serialized in
  `bytecode_io` because the wrapper is emitted after the body and must not
  re-derive the types. `export` is a keyword now, so the VS Code grammar
  carries it. `oskel build` still stops with "export fn 'X' has no C entry
  point yet" and exit 65: the wrapper is the remaining piece, and exporting the
  internal convention would produce a symbol a C compiler calls wrongly.
  `tests/export_fn.oskl` is the VM half and is deliberately absent from
  `oskel_aot_parity_fixtures`; `oskel.build_rejects_export_fn` pins the
  refusal. `docs/library.md` describes the state block the wrapper needs.

## The own Windows PE linker (PHASE 10.3a)

- `linkWindowsExecutable` (`include/native/pe_link.h`,
  `src/frontend/native/pe_link.cpp`) parses COFF `IMAGE_FILE_MACHINE_AMD64`
  objects. It classifies `.text*`/`.rdata*`/`.data*`/`.bss*`;
  `.pdata`/`.xdata`/`.drectve`/`.debug$*` are ignored. A COFF section symbol
  (`STATIC`, value 0, name equal to the section) is resolved from the section
  base; the field value is the addend. Aux symbol records are skipped, but
  their raw indices stay in `symbolByRawIndex` so a relocation can never name
  an aux record.
- `dllForImport` maps an unresolved COFF symbol to `kernel32.dll`,
  `ucrtbase.dll`, `msvcrt.dll` or `libcmt`'s companions; an unknown name fails
  with "has no known import DLL". The callback thunk reaches `VirtualAlloc`,
  `VirtualProtect`, `FlushInstructionCache` and `GetCurrentProcess`, so a new
  runtime external must be added to that table in the same change or
  `--linker own` breaks only on Windows.
- Supported COFF relocations: `REL32` (and `REL32_1..5`), `ADDR64`, `ADDR32`,
  `ADDR32NB`. `REL32` is `S + A - (P + 4 + n)`; the absolute forms are `S + A`;
  `ADDR32NB` is the RVA. A defined symbol resolves through the object's local
  map or the cross-object global map; an undefined `REL32` becomes an import
  thunk (`jmp [rip + IAT]`); an undefined data relocation is an error.
- The `.idata` layout stores **RVAs** (0x1000-based) because the import
  descriptors and thunks use them, while the section bytes are indexed from
  zero. Writing at the RVA directly threw "internal: PE write out of range";
  `buildIdata` subtracts `kIdataRva` for every write. Keep the two coordinate
  systems separate.
- The freestanding image's `.idata` is built from a static list in
  `src/frontend/native/pe.cpp`, and it groups its imports the same way: one
  descriptor per DLL, each with its own terminated ILT/IAT run, so the prelude's
  entry point can call `msvcrt.dll`'s `__getmainargs` (kernel32 does not export
  it) and still address every other slot through `importIatRva`. `pe_test` walks
  the descriptors and checks each run's names against the `PeImport` order, so
  adding an import means adding its name and its DLL to that table.
- Imports are grouped by DLL: `kernel32.dll` for the Windows API and
  `ucrtbase.dll` for `_write`/`_read`/`_open`/`_close`/`_setmode`/
  `_get_osfhandle`/`malloc`/`exit`/`_time64` and the other `_`-prefixed UCRT
  entry points (the fallback
  is what picks up `_lseeki64`). The runtime must name `_time64`, not `time`:
  the UCRT headers define `time` as an inline wrapper and `ucrtbase.dll`
  exports only `_time64`, so an import of `time` makes the loader fail with
  `0xc0000139`. The import table has one descriptor per DLL,
  ILT/IAT per DLL, hint/name entries and DLL names. The runtime's UCRT calls
  are reached through `jmp [rip + IAT]` thunks; the `_start` calls
  `ExitProcess` through its IAT slot directly.
- The generated `_start` is `sub rsp, 8`; `xor ecx, ecx`; `xor edx, edx`;
  `call main`; `mov ecx, eax`; `call [rip + ExitProcess IAT]`; `hlt`. The
  `sub rsp, 8` is required: the entry point arrives at 8 mod 16 and `main`
  must see the Microsoft x64 alignment. The freestanding image has no such
  `_start` -- its PE entry point is the prelude's own stub -- and that stub
  parses the command line with `__getmainargs` so `args()` works there too. The
  image is non-PIE
  (`IMAGE_FILE_RELOCS_STRIPPED`, fixed `0x140000000`), so the loader needs no
  base relocations.
- `tests/link_pe_test.cpp` (all platforms) builds a COFF object with
  `buildRelocatableObject(Target::winX64(), ...)` and checks the PE headers,
  sections, imports, thunks and `_start`. `oskel.build_hosted_own_windows`
  (Windows only) runs a real `print` binary end to end; the `windows-latest`
  runner is the execution gate, since the Linux development host has no Wine.
- `-r` COFF (`linkRelocatableCoff`, PHASE 10.3b.1) is implemented. It emits a
  normal COFF object: section symbols with their aux record, defined globals
  deduplicated, local symbols renamed `name$object.index` (the second link
  resolves locals by index, not by name), and section-symbol relocations
  retargeted to the output section symbol with the input section's merged
  offset added to the field. The output is accepted by `linkWindowsExecutable`
  and by the two-object `link_pe_test` fixture.
- MSVC `.lib` archives (`expandCoffArchives`, PHASE 10.3b.2) are handled. The
  first and second linker members are skipped because the own linker walks
  every member; `//` long names and `/N` references are resolved; the member's
  trailing `/` is stripped; a short import object (`0x00 0xFF`) is rejected
  with a dedicated message. The archive test builds a `.lib` with a long member
  name and links the member through both `linkHostedExecutable` and `-r`.
- `args()` is handled on Windows (PHASE 10.3b.3). The generated `_start`
  imports `__getmainargs` from `msvcrt.dll` (the UCRT does not export it),
  builds the CRT's `argc`/`argv`, and calls `main` with them in `rcx`/`rdx`;
  the Windows hosted runtime exports a two-instruction `main` wrapper
  (`mov rdi, rcx; mov rsi, rdx; jmp chunk`) so the chunk's `rdi`/`rsi` entry
  reads the same vector under `--linker cl` and the own linker.
  `oskel.build_hosted_own_windows_args` runs `args()` with an argument
  containing a space.
- A `.pdata`/`.xdata` input is loaded by `parseCoffObject` as read-only data
  (PHASE 10.3b.4b): the `.pdata` RUNTIME_FUNCTION array and the `.xdata`
  UNWIND_INFO travel in the PE `.rdata`, and the optional header's exception
  directory (index 3) points at the `.pdata` RVA and size. This is what lets a
  C object compiled by MSVC be linked with `oskelld`/`--link-object`. A `.tls`
  input's initial data is loaded as read-only data and, when the input defines
  `_tls_used`, the PE TLS directory (index 9) points at that 40-byte
  `IMAGE_TLS_DIRECTORY`; `_tls_index` and the raw block are resolved by the
  ordinary `ADDR64` relocations. The `.CRT$XL*` callback sections are
  concatenated in name order into the `.rdata` and bounded by the
  linker-defined `__xl_a`/`__xl_z`, so a `_tls_used`'s AddressOfCallBacks
  resolves. The AOT image itself carries a `.pdata`/`.xdata`:
  `LoweredChunk::functions` records each lowered function's `.text` range,
  frame size and prologue size, and `buildStaticPe` writes the
  `RUNTIME_FUNCTION` array and the `UNWIND_INFO`s into a `.rdata` and points
  the optional header's exception directory (index 3) at it. The `main`
  wrapper is recorded too (its prologue has no `sub rsp`), and so is every
  runtime helper that uses the shared `prologue`/`epilogue`: the epilogue
  decodes `push rbp; mov rbp, rsp[, push ...][, sub rsp, N]` and records the
  frame and the saved registers. The `UNWIND_INFO` codes are emitted in reverse
  prologue order (the allocation, the pushes last-first, the `mov`, the
  `push rbp`); a helper with a different prologue is left out rather than
  described wrongly, and a `push` that happens after the `sub` (mid-body) is
  not part of the prologue.
- The macOS own linker (PHASE 10.3d) closes the `MH_OBJECT` into a non-PIE
  `MH_EXECUTE`: `__TEXT`/`__DATA`/`__LINKEDIT`, `LC_MAIN`/`LC_LOAD_DYLINKER`/
  `LC_LOAD_DYLIB` (libSystem)/`LC_SYMTAB`/`LC_DYSYMTAB`/`LC_DYLD_INFO_ONLY`/
  `LC_FUNCTION_STARTS`, `__const`, and a `__stubs` + non-lazy `__got` bind per
  call import. A data import reaches its `__got` pointer through
  `X86_64_RELOC_SIGNED` (`testDataImport`), `-r` combines the objects
  (`linkRelocatableMachO`) and the ad-hoc signature is emitted by
  `native/codesign.h` (PHASE 10.3d.3). `LC_FUNCTION_STARTS` is built from
  symbols, not from an object-level table: every lowered function becomes a
  local `__text` `N_SECT` symbol in the object (`oskel_fnN`), `-r` keeps the
  locals first, and the executable rebuilds the ULEB128 start table and the
  `LC_DYSYMTAB` local/extdef/undef ranges from them -- an object's `__text`
  `addr` is 0, so an object-level table could not name the first function (a
  zero delta is the terminator). ARM64 is the remaining. `link_macho_test` is
  structural on all hosts (`testFunctionStarts` decodes the table and checks
  the `LC_DYSYMTAB` shift); `oskel.build_hosted_own_macos` runs on
  `macos-15-intel` and only checks the `file` type on the arm64 runner.
- The macOS compact unwind table (PHASE 10.3e) travels object-to-linker in two
  forms: `oskel build --emit-object` writes `__LD,__compact_unwind` for the
  bodies a `RBP_FRAME` encoding describes exactly (`push rbp; mov rbp, rsp[;
  sub rsp, N]` with no callee-saved pushes; the root chunk and helpers that
  save registers are left out rather than described wrongly), and `oskelld`
  reads it and synthesises `__TEXT,__unwind_info` (version 1, a two-level index
  with a sentinel and one regular second-level page). Each entry's
  `functionAddress` is a **local** relocation, and a local Mach-O relocation
  names a *section ordinal*, never a symbol index: `r_symbolnum` is 1 (`__text`
  is always the first section) and the addend in the field is the function's
  `__text`-relative offset. Writing the symbol index there made entry 1 name
  section 3, and `ld` refused every object with more than one entry with
  "address=0x0 points to section(3) with no content" -- which is why twelve
  macOS hosted tests could not link. The writer and the reader share
  `kMachOTextSectionOrdinal` (`include/native/object.h`) so they cannot drift
  apart again, and `testMachOCompactUnwind` asserts the addend, not just the
  ordinal. A
  fixed-width Mach-O name field need not be NUL-terminated (`__compact_unwind`
  is exactly 16 bytes), so the linker reads section names with a bounded
  `fixedString` -- `Reader::string` overran into the segname and the section
  was never recognised. `testMachOCompactUnwind` and `testUnwindInfo` parse
  both sections on every host, and `build_hosted_own_macos` checks `otool -l`
  and, when present, `unwinddump`. `-r` does not carry `__compact_unwind` yet.
- The arm64 backend starts with `include/native/arm64.h` +
  `src/frontend/native/arm64.cpp` (PHASE 10.3f), a standalone `arm64::Encoder`
  with two-pass labels (a backward branch patches immediately, a forward one at
  `bind`). It is not wired into `lower.cpp`: the x86-64 `CodeGen` interface is
  x86-specific, so arm64 is a parallel encoder, not a re-parameterised one.
  Every expected word in `tests/arm64_codegen_test.cpp` is the output of an
  independent assembler for the same instruction, so a wrong bit field fails
  before any arm64 runtime exists. The object half is done too:
  `buildRelocatableObject(Target::macArm64(), ...)` emits `CPU_TYPE_ARM64` and
  the four AArch64 relocation shapes (`BRANCH26`, `PAGE21`, `PAGEOFF12`,
  `UNSIGNED`) through `ExternalRef::kind`; `arm64_object_test` pins them. An
  arm64 object carries no `__compact_unwind` yet. `linkMachOExecutable` accepts
  `aarch64-macos-aapcs64` too: `CPU_TYPE_ARM64`, a 12-byte `adrp`/`ldr`/`br`
  stub per import (`kStubSizeArm64`) and `BRANCH26`/`UNSIGNED` relocations;
  `PAGE21`/`PAGEOFF12` and arm64 compact unwind are rejected until the emitter
  needs them. `linkRelocatableMachO` (`-r`) takes arm64 too: the merge copies
  each object's text and rodata and re-emits every relocation with the type,
  the pcrel bit and the length the input carried, so only the header's CPU
  fields name the arch, and `link_macho_test`'s arm64 case follows a merged
  `BRANCH26` into the executable. `link_macho_arm64_test` pins the image structure; it
  is not executed because there is no arm64 code emitter yet. The lowering
  starts with `arm64::lowerEmptyMain` (`include/native/arm64_lower.h`): a frame
  record, a zero return value and `ret`, wrapped by `arm64_lower_test` into an
  `MH_OBJECT` and a structural `MH_EXECUTE`. `arm64::lowerArm64Chunk` lowers
  the scalar surface over a 16-byte register file based at x19: `LOADK`
  (nil/bool/int/float/double/string), `MOVE`, the integer arithmetic and
  comparison opcodes, `UNOP`, the branches, `GETGLOBAL`/`SETGLOBAL`,
  `DECLLOCAL`/`SETLOCAL`/`GETLOCAL`, `ARENA_MARK`/`ARENA_RELEASE`, `CALL`,
  `RETURN` and `HALT`; any other opcode throws `LoweringError`. The runtime
  prelude and entry are `arm64::emitRuntimePrelude` (`oskel_write` and
  `oskel_exit` call libSystem's `write`/`exit` through `BRANCH26` relocations)
  and `arm64::lowerArm64Program`, which emits the whole image: `oskel_fail`,
  the integer arithmetic and comparison helpers, `oskel_call`, a `print` over
  `str`/`int`/`bool`/`nil`, the globals table (seeded with `print`), the
  locals area and a `main` that preserves the callee-saved `x22`.
  `arm64_runtime_test` checks the words, the object and the image on every host
  and runs a hello, an arithmetic, a loop and a bool/nil/branch fixture on an
  arm64 macOS host. **The target is on the CLI**: `emitNativeImage` dispatches
  on `isArm64Target` before `lowerToX64`, writes the Mach-O object and closes
  it with the host C compiler (`-arch arm64`, the *destination*'s arch) or
  `--linker own`; the mode is hosted-only, because macOS has no freestanding
  image. `isOwnLinkerTarget` accepts `aarch64-macos-aapcs64` and
  `linkRelocatableMachO` still refuses `-r` there. An `export fn` is refused
  with the x86-64 freestanding wording ("no C entry point yet"), because the
  arm64 emitter writes no wrapper. `oskelc.parity_arm64` and
  `oskel.build_rejects_arm64_freestanding` run on every host (the image builds
  everywhere; only an arm64 runner executes it), and `oskel.build_arm64` /
  `oskel.build_arm64_own` are the execution gates on `macos-latest`.
  **The arm64 half is testable on an x86-64 machine**: `--target linux-arm64`
  (`aarch64-linux-aapcs64`) runs the same lowering into an **ELF64** object
  (`e_machine` 183, `R_AARCH64_CALL26` for a `bl` with addend 0 -- the branch
  encodes its own displacement, unlike the x86-64 pair's `-4`), the link is
  closed statically by `aarch64-linux-gnu-gcc` (`hostedLinkerCommandFor`
  prefers it when `$CC` is unset) and the image runs under `qemu-aarch64`, so
  `oskel.build_arm64_linux` compares it with the VM on every Linux runner
  (`apt install gcc-aarch64-linux-gnu libc6-arm64-cross qemu-user`, which CI
  does). That loop is how the one real arm64 codegen bug was found:
  `emitFormatDouble`'s exponent loop used **x18**, which Darwin reserves as the
  platform register (libSystem keeps the thread pointer there) -- the image
  printed garbage doubles and crashed in `malloc` on Apple Silicon while the
  same lowering was correct on Linux, where x18 is free. **x18 is never a
  scratch register**: `Encoder::requireReg` rejects it, and the scratch set is
  x9-x15, x16/x17 (IP0/IP1) and a dead callee-saved x19-x28 inside a helper
  that saved it. A destination whose architecture is not the host's runs
  through `-DOSKEL_EMULATOR` in `tests/build_binary.cmake`. The whole
  string-method surface is lowered (`split` with its three shapes, `lines`,
  `replace`/`replaceFirst`, `padStart`/`padEnd`, and `upper`/`lower` over the
  VM's own Unicode case runs), and so are the four `Core` builtins that come
  first: `type()` over an interned type-name table (a class instance answers
  its class, read from the map's `className`), `len()` over a string, an array
  and a map, `ord()` and `chr()` over one- to four-byte code points. A wrong
  argument type builds the VM's full tail (`ord() expects a string argument,
  got 'int'`) by concatenating a prefix, the type name and the quote through
  `rt.concat` -- the `string method argument must be a string` shorthand is
  now the *methods*' wording only. A builtin's body is emitted only for a
  program that reads its name, so an image without it keeps its imports
  (`hello` still imports the same twenty-nine libSystem symbols) and its
  bytes. An `extern "C"` declaration is a thunk too (AAPCS64): the integer and
  pointer parameters take x0-x7 in declaration order, the floating ones v0-v7,
  and the call is one `bl` to the symbol; every argument is *staged* into the
  frame first and the ABI registers are loaded last, because marshalling a
  string argument calls `malloc` and a copy that would clobber a register
  already loaded is a mis-compile. The result is boxed per return class --
  `int`/`bool` normalized to their declared width, `double`/`float` as
  binary64/binary32, `cstring` as an `AotPtr` of kind `CString` that owns the
  bytes and their terminator (`length` counts both, as `cstring(text)` does,
  and NULL is `nil`), and `ptr` as a `Void` handle -- so `type()` reports
  `cstring`/`ptr`, `print`/`str` render the text and `==` compares identity,
  which is what the VM answers. A struct by value, a callback and a C variadic
  are refused *by name* when the program reads the declaration (an unused one
  stays harmless), because AAPCS64 marshals them through x8/HFA rules this
  thunk does not implement yet. The compiler's eight-value cap
  (`kMaxExternArgs`) coincides with x0-x7/v0-v7, so the outgoing-stack path the
  emitter carries is unreachable from Oskel source today; it exists so a
  widened bound stays correct. `int`, `float`, `bool` and `isError` are
  lowered too, and they are the first builtins whose answer depends on the
  *text* of a string: `int` picks the base from the literal prefix (`0x`/`0b`/
  `0o`, decimal otherwise -- never `strtoll`'s base-0 guess, which reads `010`
  as octal and rejects `0o`), `float` lowercases its copy and keeps a
  non-finite result only when the text spells `inf`/`infinity`/`nan` (`1e400`
  is `cannot convert ... to float (use inf, -inf or nan)`, and a finite value
  that narrows to an infinity is `out of range`), and both trim, copy into a
  NUL-terminated stack block and parse with `strtoll`/`strtod` so the answer
  matches the VM's own parse; a number is truncated only after the VM's two
  checks, because a non-finite value and an out-of-range one report different
  messages. The failure texts are the VM's word for word (`cannot convert
  '<text>' to int`, `float is out of the integer range`, `cannot convert an
  empty string to float`), pinned by `arm64_runtime_test`'s
  `runImageFailure`. The numeric half of `std.math` is bound too:
  `sqrt` (`fsqrt`), `floor`/`ceil`/`round` (`frintm`/`frintp`/`frinta`, an
  `int` argument answered unchanged), the six libSystem calls (`pow`, `log`,
  `exp`, `sin`, `cos`, `tan`), `double()` over
  `int`/`bool`/`float`/`double`/`string` and `panic()`/`panic(value)`, so
  `abs`, `min`, `max`, `clamp`, `sign`, `log2`, `log10`, `hypot`, `lerp`,
  `approxEqual`, `isNaN`, `isFinite`, `isInfinite`, `roundTo`, `gcd` and
  `lcm` -- ordinary functions in `std/math.oskl` over those names -- now run in
  an arm64 image. `double(string)` trims the text into a dynamically sized
  stack buffer and requires the whole trimmed text to be consumed (`strtod`'s
  end pointer must land on the terminator); `inf`/`infinity`/`nan` are accepted
  in any case and with a sign, and an infinity the text did not spell is the
  VM's `(use inf, -inf or nan)` error. Ranges and the error surface are
  lowered too: `..`/`..=` build the 16-byte `AotRange` (`$range`/`range()`),
  `for-in` walks one in either direction, `len`/`length` answer the saturated
  distance, `==` compares the bounds (a fresh header per `..` makes identity
  useless) and `str`/`print`/`repr` render `a..b`/`a..=b` through one helper;
  `error(message[, code])` builds the 16-byte `AotError`, `isError`/`$isError`
  read its tag, `$nonNull` (`a!!`) answers its argument or raises the VM's
  sentence, `.message`/`.code` are the two members, `assert` reports its string
  argument (or `assertion failed`) and `panic` reports `str(value)` through
  `oskel_fail` with exit 70. A map's literal/index key is rendered through
  `str` by one helper (`oskel_map_key`, escaping a string that begins with the
  tag byte), so `{1: ...}` and `{"1": ...}` name one entry. The four bit casts
  are bound too: a Float/Double slot's payload is its binary64 pattern, so
  `doubleBits`/`bitsDouble` are tag changes and `floatBits`/`bitsFloat` narrow
  to binary32 and widen back around `fmov`, which is the representation
  `std.mem`'s float accessors read and write; each quotes the VM's argument and
  arity sentences. A runtime error names its source position:
  `lowerArm64Program` takes a `DebugSource`, reserves two hidden globals after
  every user global when it carries a path, the lowering publishes
  `(line, column)` before an instruction whose position changed *and* at every
  jump target (a deduplicated store is stale on a path that reached the
  instruction from elsewhere), and `oskel_fail` prints `oskel: FILE:LINE:COL: `
  before the message -- the x86-64 prefix and the VM's position. The arity
  guard prints it too, through the one shared `emitFailPrefix`. The blobs and
  the slots exist only when a path does, so `--no-source-positions` keeps the
  image byte for byte; the snippet and the bounded `stack trace:` are still
  missing (they need the source text and the function range table). What is
  still missing is the pointer builtins (`cstring`/`buffer`/`loadByte`/
  `storeByte`/`intToPtr`/...), which `std.mem`, `std.clib` and `std.ffi` need;
  the bound-method surface
  beyond the inlined string fast path (item 56), which is also what the
  type-tagged map *method* keys need (item 50), the
  struct/callback/variadic half of the extern thunk and the `-r` relocatable
  merge (item 28); the fixture is `tests/native_build_arm64.oskl`, also on the
  x86-64 parity list so its expectations are checked on every runner, and
  `arm64_runtime_test`'s execution half pins the builtins, the extern thunks
  and the container rendering (values and failure texts) on an Apple Silicon
  host.
  `print`/`str` of an array or a map answers the whole text as one
  `AotString` from `oskel_repr`, so the two share it: a string is *quoted*
  inside a container (the VM's `repr` form) and bare at the top level
  (`print`'s display form), and a value past depth 8 renders `...`, which is
  what keeps a nest finite without a collector-aware cycle check. The pieces
  are joined with `oskel_concat`, so a large container is quadratic --
  acceptable while the backend has no string builder, and the reason a
  `join`-shaped workload must not be pointed at an arm64 image yet. The map key
  is the entry's *canonical* key: the arm64 map stores no second copy of the
  original, and a string key's canonical form is the text itself.
- The multi-object e2e helper is an `OBJECT` library compiled with
  `-fno-sanitize=all` when the build is sanitized: the object is linked into a
  plain emitted binary that does not carry the ASan runtime. The archive test
  uses the real `ar`, whose long member name goes through the `//` table.
- The macOS Mach-O and Windows PE containers are PHASE 10.3 and are separate
  linkers, not a generic abstraction.
- Determinism is a test: no timestamp, no build id, stable symbol order. Two
  builds must be byte-identical. The freestanding path must stay byte-identical;
  `oskel.build_binary` still asserts `ldd` says "not a dynamic executable" for a
  freestanding image.
- Every packaging format ships `oskelld` (`/usr/bin/oskelld`,
  `/usr/local/bin/oskelld`, `{app}\bin\oskelld.exe`) beside `oskelc`, `oskelp`
  and `bindgen`, and `oskelc_has_no_vm` scans it for VM/JIT symbols too.

## The library build (PHASE 10.4/10.5)

- A relocatable Mach-O object carries **one unnamed `LC_SEGMENT_64`** holding
  every section, `__data` included; its `addr` is the section's offset inside
  that segment (`dataOffset - textOffset`), not a segment of its own. A second
  `__DATA` segment command starts at `vmaddr` 0 like the unnamed one, and ld64
  refuses the object ("vm range of segment '' overlaps segment '__DATA'") -- a
  data-less object never shows it, which is why the hosted backend worked for
  months and the library build broke on macOS the day it was added.
  `tests/object_test.cpp` (`testMachODataSegment`) parses the *object* for this:
  the executable the project's own linker builds from it hides the defect,
  because that linker reads the section's file offset, not the segment's address.
- A registration placed inside a platform gate that excludes the platform is
  invisible, not skipped: `oskel.build_library_macos` sat inside the
  `Linux OR WIN32` x86-64 block and never ran on macOS, the platform it exists
  for. Derive the registered list with `ctest -N` when adding a test, and check
  the *platform's* job log names it. A rejection fixture has to name the target
  it is about, because the default mode is the host's: macOS has no freestanding
  image and defaults to hosted, where an `export fn` is a valid library, so
  `oskel.build_rejects_freestanding_export_fn` passes `-DOSKEL_TARGET=x86_64-linux-sysv`.
- A module-level `export fn` is an ordinary Oskel function plus a C entry point.
  `oskel build --mode hosted --emit-object` emits the object; the VM runs the
  same file unchanged. The object defines **no `main`** and exports one symbol
  per `export fn` plus `oskel_module_init`. `--emit-object` requires hosted: a
  freestanding image has no host and no linker, so an `export fn` there is a
  dedicated message and exit 65 (`oskel.build_rejects_freestanding_export_fn`),
  never the internal convention exported.
- The wrapper **is** `emitCallbackBody` with
  `AotCallbackSignature::libraryState`: the context address comes from
  `lea [rip + oskel_data]` instead of `r10`, and the body gains a first-call
  step. Do not fork a second argument-window/return-conversion emitter -- the
  two would drift.
- The state block is 48 bytes of `.data` (`kLibraryStateSize`), deliberately the
  callback context layout so one emitter serves both: `+16` global table base
  (also the "body has run" flag), `+24` pointer to the arena state, `+32`
  cursor, `+40` end. `emitRootEpilogue(cg, callbackStateSlot, libraryState)`
  publishes it on every root exit, so the next call resumes from the program's
  current arena. C may hold a pointer the library returned, so the block is
  process-lifetime.
- **Stage the C arguments before the module init.** The init runs the module
  body, which clobbers every caller-saved register; reading an argument
  afterwards hands the box a stale value. A `cstring` parameter arrived as
  garbage and the process segfaulted -- the first version had the init before
  the staging and every scalar test still passed, because `add`/`scale` were
  called after an explicit `oskel_module_init`.
- **The callback message blobs are interned when a body is emitted, not when an
  `extern "C"` block exists.** `msgExternType`, `msgCStringTooLong`,
  `msgCallback`, `msgCallbackStruct` and `msgCallbackField` were guarded by
  `externThunks != nullptr`, so a pure library build left `msgExternType`
  unbound and the body's `bad` path referenced label `-1` ("codegen: finalize
  with unbound label references"). The guard is now
  `externThunks != nullptr || !callbacks->empty()`; a program with neither keeps
  every blob unbound and its image byte for byte.
- The signature surface: a parameter is `int`, `double`, `bool`, `cstring` or
  `ptr`; a return is the first four or nothing. `ptr` is parameter-only -- a
  `ptr` return gives the caller an arena handle, not its own address
  (`tests/errors/export_fn_return_ptr.oskl`). `int` is a C `int` (32-bit,
  sign-extended into the payload), matching `extern "C"`.
- Tests: `tests/export_fn_library.oskl` is both a VM fixture (the `tests/*.oskl`
  glob) and the library `tests/hosted/export_fn_caller.c` links;
  `tests/build_library.cmake` drives it and is registered three times --
  `oskel.build_library` (Linux x86-64, the execution gate),
  `oskel.build_library_macos` (builds and links on an arm64 host, skips the run)
  and `oskel.build_library_windows` (MSVC or a POSIX-dialect mingw). The Windows
  object can be inspected without a Windows host:
  `oskel build --target x86_64-windows-win64 --mode hosted --emit-object` gives
  a COFF object with a 48-byte `.data` and one `IMAGE_REL_AMD64_REL32 .data`
  per entry point.
- `--emit-shared` closes the object into a shared library through the host C
  compiler: `$CC -shared` (plus `-Wl,-soname,<file>` on Linux), `-dynamiclib`
  on macOS and `cl /LD` on Windows, which is what `linkHostedSharedObject`
  builds. The object is already PIC (RIP-relative references, `PLT32` calls),
  so no `-fPIC` pass is involved. The ELF and Mach-O writers export every
  global symbol; a COFF object marks none, so the Windows link names each
  `export fn` and `oskel_module_init` (`/EXPORT:`, or `--export-all-symbols`
  for mingw), and `/IMPLIB:` keeps the import library beside the DLL. The own
  linker has no `ET_DYN` writer, so `--emit-shared --linker own` is rejected
  with exit 64; `--emit-object` and `--emit-shared` are mutually exclusive.
  Tests: `oskel.build_library_shared` (Linux, the execution gate),
  `oskel.build_library_shared_macos` (links, skips the run on arm64) and
  `oskel.build_library_shared_windows`.
- `--emit-header <file>` writes the C header of a library build: one prototype
  per `export fn` plus `oskel_module_init`, from the chunk's own export list
  (`renderExportHeader` in `src/frontend/export_header.cpp`), so the header
  cannot drift from the object. The mapping is the validated export surface
  (`int`, `double`, `bool`, `cstring` -> `const char*`, `ptr` -> `void*`, none
  -> `void`); parameters are `arg0`, `arg1`, ... because the export list
  carries types, not names. The guard is `OSKEL_<FILE>_H` (the extension is
  stripped) and the file is wrapped in `extern "C"`. It requires
  `--emit-object` or `--emit-shared` -- a header beside an executable would
  declare symbols the image lacks -- and a missing value or a missing library
  flag is exit 64 with its own message (`oskel.build_emit_header_usage`).
  Tests: `oskel.build_library_header` (Linux), `..._header_windows` and
  `..._header_macos`, which compile the caller from the generated header
  (`tests/hosted/export_fn_header_caller.c`), so a wrongly mapped type fails to
  compile.
- Not done yet: the arm64 Mach-O ADRP/PAGEOFF12 pair for the block and the
  Mach-O `-r` rename of `oskel_data`. BACKLOG §6 item 28 tracks them.

## The WebAssembly backend (PHASE 9)

- `oskel build --target wasm32-freestanding-wasm` emits a `.wasm` module. The
  target is `Target::wasm32()` (`Arch::Wasm32`, `Os::Freestanding`, `Abi::Wasm`)
  and the backend is `include/native/wasm.h` + `src/frontend/native/wasm.cpp`.
  `isWasmTarget()` routes it in `src/frontend/cli.cpp`; `isSupportedTarget()`
  deliberately stays x86-64-only, because `requireSupportedTarget` guards the
  x86-64 emitter.
- The module imports `oskel.write(fd, ptr, len) -> i32`, `oskel.exit(code)`,
  `oskel.fail(ptr, len)`, `oskel.time() -> i64`, `oskel.clock() -> f64`,
  `oskel.sleep(ms)` (the async timer's park; `$wait([], ms)` calls it),
  `oskel.input(promptPtr, promptLen) -> i32`, `oskel.argc() -> i32`,
  `oskel.arg(index) -> i32`, `oskel.pcall(...) -> i32`, the `oskel.fs*` family
  and `pow`/`sin`/`cos`/`tan`/`log`/`exp`. It exports `_start`, `memory`,
  `__oskel_invoke` and `__oskel_alloc`. `input` and `args` allocate their
  string blocks through `__oskel_alloc`; 0 from `input` is end of input, which
  the runtime maps to `nil`, while an empty line is `""`.
  `hosts/wasm/oskel_host.mjs` is the portable host; `tests/run_wasm.cjs` is its
  Node CLI and `hosts/wasm/wasi.mjs` maps the same surface onto
  `wasi_snapshot_preview1`. The tests are skipped where Node is absent.
- The file family is lowered too (`readFile`, `writeFile`, `fileExists` and
  the thirteen `fs*` names): the module owns the argument checks, the string
  boxing and the error wording, and the host only moves paths, descriptors and
  bytes. The host surface is `open`/`read`/`write`/`seek`/`close`/`remove`/
  `rename`/`mkdir`/`rmdir`/`list`/`stat`/`cwd`/`chdir`, supplied as
  `options.fs`: `hosts/wasm/node_fs.mjs` maps it onto `node:fs` (tracking the
  position itself, because Node has positional reads rather than `lseek`) and
  `createWasiFs` maps it onto `path_open`/`fd_read`/`fd_seek`/`fd_readdir`/
  `path_filestat_get` over the preopens, with a virtual `cwd` because WASI has
  no `chdir`. A host without one (the browser demo) raises
  `the host does not provide a file system` from the import, so the module
  still instantiates. `tests/native_build_wasm_fs.oskl` runs the same program
  on the VM and the module and compares them byte for byte under both hosts
  (`oskel.build_wasm_fs`, `oskel.build_wasm_fs_wasi`); it is out of the VM glob
  because each harness run already uses the VM as its reference.
- `pcall` is a host trampoline, not a WASM exception. The builtin builds the
  argument window and calls `oskel.pcall`; the host calls `__oskel_invoke`
  inside a `try`. A runtime error reaches it through `oskel.fail`, so only the
  tried call unwinds; `exit()` still leaves the process. The error message is
  written by the host into a string header in the message buffer, not as raw
  bytes: the error value stores the header address.
- The errors `pcall` can observe are built at run time from `concat`, `fmtInt`
  and `typeName`, not stored as fixed sentences: a math argument of the wrong
  type names the builtin and the actual type, an array index error carries the
  index and length, and an unknown class field carries the class and field
  names. A pointer builtin's type error carries the actual type, and its arity
  error carries the count the program passed. The generic `sBadArity` blob is
  gone (PHASE 9.12): every builtin, bound method and user function reports
  `<fn>() expects <n> argument(s)[ or more], got <m>`, including
  `needBetween`'s "between L and H" form. `unshift` requires exactly one
  argument, as the VM does, while `push` stays variadic; `error()`'s second
  argument reports `error() expects an integer code, got '<type>'`.
  `tests/native_build_wasm_errors.oskl` pins every family on the Node and WASI
  hosts. Do not replace one with a static blob; the shorter sentence is exactly
  the divergence that fixture catches.
- The transcendentals are host imports because WASM has no such instructions.
  The host's `Math` must agree with the VM's libm for values a fixture prints;
  `tests/native_build_wasm_math_builtins.oskl` pins the common exact cases.
- The runtime helpers (`print`, `toStr`, `repr`, the operators, iteration,
  member access, the builtins) are ordinary WASM functions emitted by
  `Runtime` in the same file, not a hand-written blob. Registers are `(i64 tag,
  i64 payload)` local pairs; the globals table is 16 bytes per slot at offset 0,
  followed by the static pool and the bump arena.
- The collection half of the language is supported too: `NEWTABLE` creates an
  array or a map, `GETTABLE`/`SETTABLE` dispatch to `indexGet`/`indexSet`
  (array/string/map) or `memberGet`/`memberSet` (error fields, map fields,
  `length`), `for ... in` walks arrays and maps (with the key/value pair), `in`
  covers both, `==` is structural (with the cycle-safe visited list), and a
  variadic proto packs its extras into an array bound to the last parameter.
  `$slice` and the string-to-number forms of `int`/`float`/`double` are bound,
  so `std/json`, `std/datetime` and `std/collections` build and match the VM
  byte for byte; `time()`/`clock()` read the host imports.
- The bound collection methods are receiver-capturing closures. The helpers are
  reserved before `emitCore` in `reserveArrayMethods` (the `methodHelpers`
  vector) and emitted after it, because a body calls the runtime helpers.
  `emitMethodValue` builds a closure whose first upvalue is a cell holding the
  receiver and whose `flags` word is the selector; the dispatcher indexes
  `methodHelpers[selector]`. The callback methods build the argument window
  **upward** (`window + 16*j`) and `emitCallbackCall` stores the tag/payload at
  `+0`/`+8`. A `block` + `loop` pair needs **two** `end`s: the insertion sort
  shipped with one and the validator rejected the module as an unterminated
  control structure.
- A map already has a member branch in `emitMemberGet`: it looks the name up in
  the entries first (so a stored `length` wins), then falls back to `length` and
  nil. New map methods go **inside that branch**; a second `kMap` branch after
  the range branch is unreachable, and a method added there silently returns
  nil. The string branch is separate and fails with "no such member" only for a
  name that is not one of its nineteen bound methods.
- The string methods (`upper`, `lower`, `trim`, `trimStart`, `trimEnd`,
  `split`, `lines`, `replace`, `replaceFirst`, `startsWith`, `endsWith`,
  `contains`, `indexOf`, `substr`, `chars`, `repeat`, `reversed`, `padStart`,
  `padEnd`) live in the string branch of `emitMemberGet` and are emitted by
  `emitStringMethods`, which reserves nineteen selectors after the map methods.
  They share `utf8SeqLen`, `decodeCodePoint`, `encodeUtf8`, `strFind`,
  `strSliceBytes` and `strReverse`. `caseMap` reads the Unicode simple-case
  runs (`kUnicodeUpperRuns`/`kUnicodeLowerRuns` from
  `src/core/unicode_case.cpp`) from a 12-byte `{first, last, delta}` table in
  the static pool, binary-searched by `caseLookup`. A string's `len` in the
  helpers is the **byte** length; the code-point count is `utf8Len`. `substr`
  is the one that must start from `utf8Len`: using the byte length made
  `"αβγδε".substr(-2)` empty because the negative start was offset by the byte
  count. `tests/native_build_string_methods.oskl` is the shared AOT/WASM
  fixture and `oskel.build_wasm_string_methods` is its WASM run.
- The range methods (`toArray`, `contains`) live in the range branch of
  `emitMemberGet` and are emitted by `emitRangeMethods`, which reserves two
  selectors after the string methods. `toArray` computes the count with the
  same unsigned magnitude as `.length`, saturates at INT64_MAX and rejects a
  count above 10,000,000 with the VM's message; it allocates
  `newArray(count)` and pushes each value, so a descending range needs the
  `-1` step. `contains` calls `opIn` with the argument and the receiver, which
  is why the range branch of `emitIn` must report "range membership requires
  an integer", not the generic comparison message. `.length` itself saturates:
  the old signed `select` wrapped a span wider than INT64_MAX to a negative
  length. `tests/native_build_wasm_range_methods.oskl` is the WASM fixture;
  the error cases stay in the AOT fixture because `pcall` is VM-only.
- The pointer builtins (`cstring`, `buffer`, `cstr`, `byteLen`, `loadByte`,
  `storeByte`, `intToPtr`, `ptrToInt`, `free`) keep an `AotPtr` in linear
  memory: `{kind, data, length, released}`, with `data` owning the bytes for a
  `cstring`/`buffer` and holding the opaque token for a `void *`. `type()` must
  inspect the kind and report `cstring` for a CString handle, not `ptr`; `str`
  renders a `cstring` as its text and every other handle as `<ptr>`, and `repr`
  quotes the text but not `<ptr>`. `free` only sets `released`, because the
  arena never reclaims, and every read checks it first. The error paths match
  the VM's `want*` wording: `cstring() expects a string argument, got 'int'`,
  an arity error includes `, got N`, and every reader rejects a freed handle.
  `tests/native_build_wasm_pointers.oskl` covers the happy paths and
  `tests/native_build_wasm_errors.oskl` pins the errors on Node and WASI.
  **`emitBuiltin`'s `index` is the function index.** A branch that
  declares a local named `index` (the byte offset) shadows it, so `return
  index` returns the WASM local number: `loadByte`/`storeByte` shipped that way
  and their table slots pointed at function 5, which trapped on first use. Name
  a byte offset `at`, never `index`. The bounds follow the VM, not the address:
  `buffer` rejects a size above `0xFFFFFFFF` before the `i32` narrowing, `alloc`
  reports `out of memory` on a wrapped cursor or a failed `memory.grow`, `cstr`
  skips `memory.copy` for a zero length (a `void *` token can point past linear
  memory), and `ptrToInt` returns a token only for `kPtrKindVoid`, because the
  VM returns `0` for a buffer or a cstring.
- The bit-cast builtins are `doubleBits`/`bitsDouble`/`floatBits`/`bitsFloat`.
  The VM uses `memcpy` on the host representation; the AOT backend narrows with
  `cvtsd2ss` and widens with `cvtss2sd`; WASM uses
  `f64.reinterpret_i64`/`i64.reinterpret_f64` plus
  `f32.demote_f64`/`f64.promote_f32` and `i32.reinterpret_f32`/
  `f32.reinterpret_i32`. `Float` holds a binary32 widened to binary64 in every
  engine, so `floatBits` must narrow before it reads and `bitsFloat` must widen
  after it writes. `floatBits` also has to clear the upper 32 bits that
  `cvtsd2ss` leaves behind before it tags the result `Int`. All four appear in
  the VS Code grammar and the builtin parity check.
- A construct the backend cannot lower yet must fail cleanly, never emit a
  mis-compiled module: an unbound builtin is seeded as a trapping closure, and
  a used `extern "C"`/`native fn` symbol with no stub is a build error (exit
  65). `tests/native_build_wasm.oskl` pins the supported surface against the VM
  byte for byte.
- `double` printing is the same shortest round-trip form `std::to_chars`
  produces, not a fixed-point approximation: `fmtDouble` generates 18
  significant digits by scaling with the 633-entry `pow10` table
  (`1e-324`..`1e308`, built with `strtod` so every entry is the correctly
  rounded double), rounds the 18th into the 17th, then tries every shorter
  precision and re-parses the candidate with `parseDoubleStr`. It emits the
  shorter of fixed and scientific (fixed on a tie), and handles `-0`,
  subnormals and `e±NN`. `parseDoubleStr` combines the fraction into one
  `mantissa / scale` division (a term-by-term sum rounds twice and accepts a
  15-digit prefix that does not round-trip) and applies the exponent with one
  table multiply/divide. `tests/native_build_double_format.oskl` pins the
  whole range and `tests/native_build_math.oskl` pins `PI`/`E`/`sqrt`.
- **Tree-shaking (PHASE 9.4).** A bound method is reachable only through a
  static member read (`a.push`, `a?.push`); `a[k]` is an index, never a method.
  The compiler records every member name on the proto
  (`Bytecode::usedMethods`), and `src/frontend/native/wasm.cpp` keeps a body
  only for the helpers named there: the rest become an `unreachable` stub and
  the Unicode case table is emitted only for `upper`/`lower`. A `hello` module
  is ~34 KB (gzip ~15 KB) instead of ~60 KB. `tests/wasm_tree_shake.cmake`
  pins the size budget and the VM parity; a new bound method must be added to
  `kEntries` and to `reserveArrayMethods` or it is silently stubbed.
- The module still carries the method *names* and the `memberGet` comparisons;
  the savings are the helper bodies and the case tables, not the dispatch
  table. Removing the comparisons needs a second analysis, not a bigger
  `kEntries`.

## Safe memory (`std/mem.oskl`, PHASE 14)

- `std.mem` is a **library layer**, not a language type: `Buffer` owns a
  `buffer(n)` handle, `Span` is a non-owning view returned by `Buffer.slice`,
  and `CString` wraps a `cstring`. There is no new opcode, AST node, lexer
  token or runtime type; the module is pure Oskel over `buffer`,
  `bufferPtrAt`, `loadByte`, `storeByte`, `cstring`, `cstr`, `byteLen`, `free`
  and the four bit-cast builtins `floatBits`/`bitsFloat`/`doubleBits`/
  `bitsDouble`.
- Do **not** add `Buffer.wrap(rawPtr, n)`. The VM cannot dereference an opaque
  `ptr` token and the AOT backend can, so accepting one would make the same
  program work under `oskel build` and fail on the VM (or diverge). FFI input
  is an owned `Buffer` passed as an out-parameter (`b.ptr()`); FFI text is
  copied through `CString`/`fromCString`.
- The one outbound escape is `Buffer.ptrAt(i)`/`Span.ptr()` over the
  `bufferPtrAt` builtin: a borrowed `Void` handle carrying the address of a
  byte in storage the program already owns. All three engines return a real
  address (the VM uses the `PtrObj` vector's data, WASM the linear-memory
  address), so a hosted `memset` writes into the buffer and the VM sees the
  same bytes. The handle owns nothing: `free` only retires it, and the caller
  must not use it after `close` or write past the checked subrange.
- The `ByteView` trait supplies the typed accessors to both `Buffer` and
  `Span`; the suffix is uppercase (`u16LE`, `u32BE`, `setI64LE`), never a
  host-endian default. A 64-bit value above `2^63-1` is the corresponding
  negative `int`; `i64LE`/`i64BE` are the same read.
- The float accessors are `f32LE`/`f32BE`/`f64LE`/`f64BE` and
  `setF32LE`/`setF32BE`/`setF64LE`/`setF64BE`. `f32` returns a `float`
  (binary32 widened to binary64) and `f64` a `double`. They read and write the
  integer accessors around the bit-cast builtins, so the host byte order never
  leaks into the representation.
- `Reader(view)` and `Writer(view)` are cursors over any `ByteView`. `_take`
  checks the range before moving `position`, so a failed read or write leaves
  the cursor where it was. `writeBytes` validates the whole array before it
  writes, so a bad element does not leave a partial write.
- `Buffer` owns its storage and `Span` borrows it. `close` is idempotent; a
  byte access after close raises `mem.Buffer: the buffer was closed`. A `Span`
  must not outlive its owner; it has no `close`.
- The module captures the pointer and bit-cast builtins into `_buffer`,
  `_bufferPtrAt`, `_free`, `_loadByte`, `_storeByte`, `_cstring`, `_cstr`,
  `_byteLen`, `_floatBits`, `_bitsFloat`, `_doubleBits` and `_bitsDouble` at
  load time.
  Builtins and program globals share one namespace, so without the capture a
  program-level `let buffer = ...` shadows the builtin inside `std.mem` (it did,
  in the first test run). A new builtin the module uses needs the same
  treatment.
- Tests: `tests/139_std_mem.oskl` is the VM fixture (including the error paths
  through `pcall`); `tests/native_build_mem.oskl` is shared by
  `oskel.build_binary_mem` and `oskel.build_wasm_mem`, which compare it with the
  VM byte for byte. `tests/native_build_mem_ptr_at.oskl` proves a hosted
  `memset` writes through `Buffer.ptrAt`/`Span.ptr` into the buffer. A new
  accessor needs a value in the shared fixtures.

## Dynamic FFI (`std/ffi.oskl`)

- `std.ffi` is the **named layer** over `dlopen`/`dlsym`/`cfn`: `process`,
  `open`, `openOrNil`, `has`, `symbol`, `symbolOrNil`, `bind`, `bindNamed`,
  `resolve`, and the pointer helpers `isNull`, `address`, `pointer`. The module
  captures the three builtins when it loads (the same namespace rule `std.mem`
  follows). Both halves of BACKLOG §6 item 46 have landed: a **hosted** image
  seeds `dlopen`/`dlsym` (`emitDlopenBuiltin`/`emitDlsymBuiltin`, gated by
  `extras.dynamicLoader`, which the lowerer sets only when the program reads one
  of the two names) and `cfn` (`emitCfnBuiltin`, gated by `extras.hasCfn`), so
  `open`/`symbol`/`has`/`bind`/`bindNamed`/`resolve` work in `oskel build
  --mode hosted` on Linux, macOS x86-64 and Windows. A freestanding image and
  WebAssembly still refuse all three with `dynamicFfiRefusal`, because neither
  has a loader; `tests/native_build_dyn_ffi_loader.oskl` and
  `tests/native_build_cfn.oskl` and `native_build_std_ffi.oskl` (the module's
  `resolve`, which passes its prototype to `cfn` as a variable) pin the VM/AOT
  parity, and the refusals stay in `native_build_dyn_ffi.oskl` and `_cfn.oskl`,
  both freestanding.
- `cfn` in a hosted image is a **compile-time** decision with a run-time match.
  The lowering offers every string constant that `ffi::parseSignature` accepts
  and `ffi::validateSignature` approves -- not the argument of each `cfn(...)`
  call site, because which call site passes a text is a run-time decision (a
  program may keep it in a variable) -- and builds one thunk per distinct
  prototype through the same `buildThunk` an `extern "C"` declaration uses, with
  `AotExternThunk::indirect` set. The builtin compares the text against those
  literals and builds a closure over the matching thunk with the address in its
  first upvalue cell; the thunk reads the cell and calls. Three traps:
  (1) the call is `call r11`, never `rax` -- a variadic call keeps its vector
  count in `al`, so `rax` is reserved at that point, and `r11` is free after the
  argument staging; (2) `self` (`rdx`) is an argument register, so the thunk
  saves it at entry in a slot reserved **only** for the indirect shape (the
  stage base shifts by 16 and `frameBytes` grows by 16), which is what keeps
  every `extern "C"` thunk's frame byte for byte; (3) the dispatch compares the
  text inline -- the `strEquals` label is local to the comparison helper, not a
  handle, so it cannot be reached from another emitter. A prototype computed at
  run time has no thunk and fails with a dedicated message pointing at
  `extern "C"`; the null address keeps the engine's `cannot bind 'cfn' at
  address 0` (the engine interpolates the name argument, the image quotes the
  default spelling). `hasCfn` is `unassignedRead("cfn")` -- **not** its
  negation: with the inversion the builtin was seeded but never emitted, and the
  only symptom was "codegen: finalize with unbound label references" at the end
  of codegen. `tests/check_builtin_parity.cmake`'s `vm_only` list is now empty,
  which is the check that no builtin is VM-only.
- The Windows half of the loader is not the POSIX half with different symbol
  names. `dlopen(nil)` is `GetModuleHandleA(NULL)` there, because
  `LoadLibraryA(NULL)` fails; a module handle exports only its own names, so
  `dlsym` widens the search to `kernel32.dll`, `ucrtbase.dll` and `msvcrt.dll`
  in the VM's `lookupSymbol` order -- without it `dlsym(dlopen(nil), "strlen")`
  answered nothing while the VM answered the address. `ntdll.dll` stays out of
  that list: its private CRT copy has no floating-point `sprintf`. Three more
  traps: the builtins call the host directly, so a Win64 body needs `Rcx`/`Rdx`
  and 32 bytes of shadow space at the bottom of its frame (the System V
  `Rdi`/`Rsi` registers are the *internal* convention, not the C one); the
  data pool packs blobs back to back, so a module name has to carry its own
  NUL (`addCStringText`, not `addText`) or `GetModuleHandleA` receives the
  concatenation of every name in the pool; and a `cstring` name takes its
  pointer straight from the argument, while the message path needs `kName`
  cleared or it reads an unwritten slot and page-faults on a failed resolve.
  The `void*` box is shared with the extern thunks: a program with both an
  `extern "C"` binding and `dlopen` used to die with "codegen: label bound
  twice", so the loader emits it only when the extern block did not, and
  `tests/native_build_dyn_ffi_loader.oskl` now declares a `ptr`-returning
  binding beside the loader to keep that pinned.
- Two failure policies, and they are the point of the module: `open`, `symbol`,
  `bind`, `bindNamed` and `resolve` raise the loader's runtime error naming the
  path, the symbol or the signature; `openOrNil`, `symbolOrNil` and `has`
  answer `nil`/`false`, so a version probe costs no `pcall`. `pointer(0)` is
  `nil` because `intToPtr(0)` is `nil` in this engine, which is why `isNull`
  takes `ptr?` rather than `ptr`.
- Tests: `tests/140_std_ffi.oskl` is the VM fixture (calls, probes, both failure
  policies, the pointer round trip); `tests/native_build_std_ffi.oskl` is
  registered for the freestanding, hosted and WASM destinations through
  `tests/build_error.cmake` (hosted rejects the module's `cfn` capture), and the
  VM runs the same file as an ordinary program. The VM fixture must keep to symbols every hosted engine exports
  (`strlen`/`abs`/`cos` through `dlopen(nil)`, the library name from
  `platform()`), or it fails on the Windows and macOS runners.

## The C error surface (`std/clib.oskl`, PHASE 7f.17)

- `errno` is `#define errno (*accessor())`, so it is **not a symbol**: no
  `extern "C"` declaration can reach it, and the accessor's name belongs to the
  C library -- `__errno_location` on glibc and musl, `__error` on macOS,
  `_errno` on the UCRT. The `cErrno()`/`cSetErrno(code)` builtins are the
  compiler's answer: the VM reads and writes the slot in process, and the AOT
  backend emits a call to the accessor the *target's* C library names (the same
  `extras.os` switch the hosted link uses). `std/clib.oskl` is a thin wrapper
  over the pair.
- Never reintroduce a declaration of the accessor in Oskel. An unused
  declaration is still a relocation, so the wrong spelling fails the link even
  when the program never calls it -- that is what kept the module Linux-only
  until 7f.17.
- The pair is seeded in `lower.cpp` for `LinkMode::Hosted` only, and only when
  the chunk reads the name (`unassignedRead`, so a user global of the same name
  shadows the builtin). A freestanding or WebAssembly image has no C library to
  ask and fails with a dedicated message; `tests/native_build_clib_freestanding.oskl`
  pins both refusals.
- The module captures `cstr`, `cErrno` and `cSetErrno` into `_cstr`,
  `_cErrno` and `_cSetErrno` at load, for the same reason `std.mem` captures
  the pointer builtins: a program-level global of the same name would otherwise
  shadow the builtin inside the module. A new builtin the module uses needs the
  same treatment.
- `tests/native_build_clib.oskl` is run by `oskel.build_clib_hosted` on the VM
  and as a hosted image on Linux, macOS and Windows, and the two outputs must
  match. Its C calls are the portable ones (`fopen`, `strlen`); the POSIX
  `open`/`close` are `_open`/`_close` on Windows.
- The `E*` constants keep the **Linux** numbering. Compare against the names,
  not the numbers: a few codes differ on macOS and Windows (BACKLOG §6, closed
  items).

## Real threads (`std/thread.oskl`, PHASE 15)

- `std.thread` is the **Java-style** layer: real OS threads, a shared heap and
  a shared global table, no GIL. `async fn` remains the cooperative layer; do
  not describe the two as the same feature.
- `VM::fork()` creates a worker VM: registers, frames, locals and the debug
  stack are private, while `VMShared` (globals, immutable set) and the
  `ThreadManager` are shared. A new piece of per-execution state belongs on the
  VM, not on `VMShared`; a new piece of program-wide state belongs on
  `VMShared` under its recursive mutex.
- `RefCounted::refs` is atomic and `destroyRefCounted` uses a thread-local
  pending list. Do not turn either back into a single-threaded global: a value
  can be released on the worker that last held it.
- The cycle collector is **quiescent while `runtimeThreadCount() > 0`**. It has
  no stop-the-world protocol; collecting while a worker can mutate the heap
  would be unsafe. Worker-created cycles are reclaimed after the last join, and
  `gcCollect`/`gcCollectIfNeeded` return early while a worker is alive. The
  counter lives in `src/core/gc.cpp` so `oskelc` links it without the runtime.
- The trigger is `gcThresholdFor(live) = clamp(live, kGcMinThreshold,
  kGcMaxThreshold)` (10 000 .. 1 048 576) in `src/core/gc.h`. Growing with the
  live set keeps the collector's `O(live)` cost constant per allocation; the
  **cap** is what bounds peak memory, because an uncapped threshold on a
  program holding millions of live objects lets millions of garbage ones pile
  up before the next pass. Above the cap a collection costs more per
  allocation -- that trade is deliberate, do not drop the cap. It is a pure
  function so `gc_test` can pin the curve without allocating a million objects;
  `gc_test` also has a stress-only case (one `gcCollectIfNeeded()` must reclaim
  a dropped cycle) and the fixture below exercises the concurrent half.
- `tests/89_std_thread_gc.oskl` is the multi-worker allocation fixture: four
  workers build and drop a self-referencing array plus a closure over a map 200
  times each, publish a map per iteration through a `Channel`, and the main
  thread keeps every message past the joins. It is deterministic (exact
  checksum and counts) and runs on the VM, under `-DOSKEL_GC_STRESS=ON` and as
  a hosted image (`oskel.build_hosted_thread_gc`). A fixture like this is the
  only place the atomic count and the thread-local destruction list run
  concurrently: `87_std_thread.oskl`/`88_std_thread_sync.oskl` are serial by
  design.
- Shared mutable arrays, maps and globals are the programmer's responsibility,
  exactly as in Java: `Mutex`/`Channel` are the synchronization points. The
  runtime guarantees atomic ownership transfer and a safe collector, not
  synchronization of arbitrary writes.
- PHASE 15.3 adds `Atomic`, `Condition`, `RwLock` and `thread.scope` as a plain
  Oskel layer over the same builtins; no new runtime type or opcode. `Atomic`
  serializes its read-modify-write operations with a `Mutex` (correct, not
  lock-free), `Condition.wait(lock)` releases `lock`, parks on a `Channel` and
  reacquires `lock`, and `RwLock` uses a `Mutex` plus a `Condition` with a
  writer-preference count. A condition signal posts a generation token and a
  waiter accepts only a newer token, so a stale token cannot wake a later
  waiter. `thread.scope(threads)` joins every thread in a `defer`, including
  when the block exits through a raised error.
- `ThreadManager` owns the thread records, the mutex registry and the channel
  queues. `threadStart` forks the VM before starting the thread; `join` waits on
  the record and erases it after `std::thread::join`, so a second join returns
  an error value. A worker must not join itself, and a `Mutex` is not recursive.
- The thread builtins are registered in `src/runtime/builtins.cpp`; the hosted
  AOT backend seeds the base surface (PHASE 15.2a), `Mutex` (15.2b) and
  `Channel` (15.2c), while a freestanding or WASM destination rejects the module
  by name with a dedicated message and exit 65.
- Tests: `tests/87_std_thread.oskl` and `tests/88_std_thread_sync.oskl` (VM),
  `tests/native_build_thread.oskl`, `tests/native_build_thread_mutex.oskl`,
  `tests/native_build_thread_channel.oskl`,
  `tests/native_build_thread_sync.oskl` and
  `tests/native_build_thread_pcall.oskl` (hosted AOT parity) and
  `tests/aot/thread_requires_vm.oskl` through
  `tests/build_error.cmake` (freestanding rejection). The grammar check requires every new builtin in
  `editors/vscode/syntaxes/oskel.tmLanguage.json`.

## The standard database layer (`std/database.oskl`)

- `std.database` is the **contract**, not a driver: `Driver`, `Connection`,
  `Statement` and `ResultSet` are abstract classes, and a driver module extends
  the first three. `std.database.sqlite` is the first driver. The core module
  must stay portable -- it imports only `std.url` -- so never add a driver
  import or a host builtin to it. A driver is a separate module and registers
  itself at load; `import std.database.sqlite;` is the discovery step, because
  Oskel has no reflection.
- A driver implements **total primitives** returning `{ok, value, error}` and
  never raises: `Connection._prepare/_begin/_commit/_rollback/_close/_meta` and
  `Statement._bindOne/_clearBindings/_parameterCount/_columns/_meta/_step/_row/
  _reset/_finalize/_changes/_lastInsertId` (plus optional `_value`). The base
  classes own the raising form, the `try*` form, `lastError`, the `ResultSet`
  wrapper, transactions, batching, savepoints and metadata. Do not fork a second
  argument/cursor/error path into a driver; a primitive that raises breaks the
  contract and the `try*` forms.
- `type()` of a class instance is the **class name**, not `"map"`, so
  `_tryConnect` recognises a driver's `DbError` with `type(err) == "DbError"`;
  field access works, but a `type(...) == "map"` test does not. A literal
  `{sql, params}` is a map and `_sqlText`/`_sqlValues` use that test.
- `panic(error(message, code))` loses the code: the caught value keeps the
  message only. That is why the structured error lives on `lastError()` and on
  the `try*` result, and why the docs say the raising form carries the message.
  Do not promise a code through `try`/`catch`.
- `ResultSet` tracks `_done` and returns `false` without stepping again after
  the cursor is exhausted. Re-stepping a finished SQLite statement is
  `SQLITE_MISUSE`, and JDBC callers legitimately call `next()` repeatedly.
  `get(index)` goes through `Statement._value` so a duplicate column name keeps
  both positions exact; the default `_value` reads the row map (last duplicate
  wins), which is why the SQLite driver overrides it with
  `std.sqlite.Statement.value`.
- `std.database.sqlite` enables SQLite's extended result codes on connect and
  maps them onto the ANSI/PostgreSQL SQLSTATE names (`2067`/`1555` -> `23505`,
  `787` -> `23503`, `1299` -> `23502`, `275` -> `23514`, `5`/`6` -> `40001`,
  `8` -> `25006`, and so on). A prepare failure is `SQLITE_ERROR` for both a
  syntax error and a missing table, so `_prepareState` reads the message and
  reports `42601`/`42P01`/`42703`. The driver is hosted-only: a freestanding or
  WebAssembly destination refuses the used symbols with exit 65 and names
  `memcpy` or a `sqlite3_*` symbol.
- `_SqliteConnection._close` finalises every statement it created before
  `sqlite3_close`, because SQLite reports BUSY for an open statement and the
  base class cannot know the driver's handles. The list is append-only and
  `close()` is idempotent, so a closed statement is harmless.
- `std.sqlite` gained two additive helpers the driver uses: `Statement.set(
  index, value)` (1-based, binds one position) and `Statement.declType(index)`
  (the declared type, `nil` for an expression). `bindings/sqlite/
  sqlite3_subset.h` gained `sqlite3_column_decltype` and the extended
  constraint defines as **literal** values, because `bindgen` reads only
  `#define NAME literal`; regenerate with `./build/bindgen ... >
  std/internal/sqlite_bindings.oskl` and keep `sqlite.bindgen` green.
- Tests: `tests/107_std_database.oskl` (VM, SQLite, every API path),
  `oskel.build_hosted_database` (the same file through `oskel build --mode
  hosted --link-lib sqlite3`, output identical to the VM),
  `tests/native_build_database.oskl` (the core over a fake driver; registered
  for AOT and WebAssembly through the `std_module` foreach),
  `oskel.build_database_freestanding` and `oskel.build_database_rejects_wasm`
  (exit 65, `memcpy|sqlite3_`). `107_std_database` is skipped when
  `OSKEL_SQLITE_FOUND` is false and `native_build_database_freestanding` is
  skipped by the VM glob, like the SQLite fixtures.
- `std.database.postgres` is the second driver, a new module rather than a
  change to the core: the SQLSTATE vocabulary was already PostgreSQL's. It
  registers the `postgres`/`postgresql` schemes, turns the URL into a libpq
  conninfo string, passes parameters as **unknown** types (a cast is needed
  where the server cannot infer), and maps `bytea` to an array of bytes,
  `boolean`/integer/float to their Oskel types and every other type to text.
  `lastInsertId` is `nil` and `generatedKeys()` is `[]`; a generated key is
  read with `RETURNING` and `query()`.
- The binding module is `std/internal/postgres_bindings.oskl`, generated from
  `bindings/postgres/libpq_subset.h` by `bindgen`; `postgres.bindgen` compares
  the whole file. The driver imports it with `.*` and calls `PQ*` unqualified:
  that leaves a `GETGLOBAL` the lowerer counts, which is what makes a used
  symbol a clean exit-65 refusal on freestanding and WebAssembly. A qualified
  `pg.PQconnectdb` goes through `GETTABLE` and is invisible to that count, so
  do not "tidy" the import back to `as pg`.
- `?`/`?n` placeholders are rewritten to `$n` only when the statement has no
  `$n` already, so the JSONB `?` operator survives a statement written with
  `$1`. The scanner skips string literals, quoted identifiers and comments.
- `_updateCount` is the PostgreSQL `PQcmdTuples` value; the name cannot be
  `_changes`, which the base `Statement` already declares as a field.
- Tests: `tests/108_std_postgres.oskl` (VM; skipped unless
  `OSKEL_TEST_POSTGRES_URL` is set), `oskel.build_hosted_postgres` (the same
  file through `oskel build --mode hosted --link-lib pq`, output identical to
  the VM), `oskel.build_postgres_freestanding` and
  `oskel.build_postgres_rejects_wasm` (exit 65, a `PQ*` name). The VM fixture
  is registered by the glob only when `OSKEL_POSTGRES_FOUND`; the hosted test
  also requires `OSKEL_TEST_POSTGRES_URL`. CI installs PostgreSQL on every
  matrix runner (Linux `postgresql`+`libpq-dev`, macOS `postgresql@17`+`libpq`,
  Windows Chocolatey `postgresql`), starts it and exports the URL, so the test
  runs instead of skipping. The ASan/UBSan and GC-stress jobs do not install
  libpq and therefore skip the runtime fixture.
- The WebAssembly backend rejects a used `extern "C"` symbol by the same read
  count the AOT backend uses (a declaration is one read, a call is a second),
  because an unqualified call through a `.*` import has no `nativeUses` entry.
  Without it `PQconnectdb` bound `nil` and the module built.

## SQLite3 (`std/sqlite.oskl`)

- `std/sqlite.oskl` is the hand-written `Database`/`Statement` layer; the C
  declarations live in `std/internal/sqlite_bindings.oskl`, generated by
  `bindgen` from `bindings/sqlite/sqlite3_subset.h`. Regenerate with
  `./build/bindgen bindings/sqlite/sqlite3_subset.h > std/internal/sqlite_bindings.oskl`;
  `sqlite.bindgen` compares the whole file, so a header edit that was not
  regenerated fails the suite.
- The subset declares `sqlite3_column_text` as `const char *` (cstring), the
  destructor and the `sqlite3_exec` callback as `void *` (ptr), and every
  out-parameter as `ptr`. The wrapper reads a pointer out-parameter from an
  8-byte `buffer` with `loadByte`, and passes `intToPtr(-1)` as
  `SQLITE_TRANSIENT` because `bindgen` cannot express the function-pointer
  cast. `memcpy` is declared in the wrapper for the TEXT/BLOB copy; it is a
  host symbol too, so the freestanding rejection names `memcpy` or a
  `sqlite3_*` symbol.
- CMake links SQLite3 when `find_package(SQLite3)` finds it
  (`OSKEL_ENABLE_SQLITE`), with `-Wl,--no-as-needed` on Linux because the
  engine resolves the symbols through `dlsym(RTLD_DEFAULT)`. The VM test
  `80_std_sqlite` runs only when `OSKEL_SQLITE_FOUND`;
  `oskel.build_hosted_sqlite` is the x86-64 Linux/macOS AOT parity run;
  `oskel.build_sqlite_freestanding` pins the exit-65 rejection on Linux and
  Windows.
- The module is host-only: no WASM binding, and the freestanding image must
  never emit a mis-compiled program. `docs/sqlite.md` is the user reference.

## SDL3 backend (`std/internal/sdl.oskl`)

- SDL3 is an **implementation detail**, not public API. User code imports
  `std.ui` for widgets and `std.ui.window` for the event loop; the low-level
  module lives at `std/internal/sdl.oskl`, and the Skia backend lives at
  `std/internal/skia*.oskl`. `std.ui` stays pure and portable; only
  `std.ui.window` pulls in SDL3 and Skia, so a headless `std.ui` import keeps
  working without either library.
- The module binds **SDL3**, not SDL2: `SDL_CreateWindow(title, w, h, flags)`,
  `SDL_CreateRenderer(window, name)`, `bool` predicates, `Uint64` window flags
  and `SDL_FRect` (floats). The `extern "C"` block is generated by `bindgen`
  from `bindings/sdl/sdl3_subset.h`; regenerate it rather than editing it.
  `sdl.bindgen` compares the block against a fresh `bindgen` run, so a header
  edit that was not regenerated fails the suite.
- A frame reaches the screen through a streaming `SDL_Texture`:
  `SDL_UpdateTexture` takes the tightly packed Skia readback and
  `SDL_RenderTexture` draws it. `tests/sdl_bindings.oskl` exercises the texture
  creation, update, draw and destroy path headlessly.
- `SDL_Event` is a union, so it stays an opaque `ptr` and the helpers read a
  128-byte buffer at fixed offsets. `tests/sdl_bindings.oskl` pins them by
  pushing a synthetic event of each kind.
- `SDL_FRect` and the event coordinates are encoded in Oskel
  (`storeF32`/`loadF32`), not with a builtin, so the VM and the AOT backend
  agree by construction and `check_builtin_parity` needs no entry.
- The development engine links `SDL3::SDL3` when CMake finds it, with
  `-Wl,--no-as-needed` on Linux, because `dlsym(RTLD_DEFAULT)` only sees a
  loaded shared object and `--as-needed` would drop a library nothing references
  at link time. `build.sh` probes `pkg-config --exists sdl3`. `oskelc` does not
  link it.
- A native binary uses `oskel build --mode hosted --link-lib SDL3`;
  freestanding rejects a used `SDL_*` with the dedicated message and exit 65.
  `--link-lib` requires hosted, is repeatable and accepts only
  `[A-Za-z0-9_+.-]`.
- The SDL tests need `SDL_VIDEODRIVER=dummy` and `SDL_AUDIODRIVER=dummy`
  (`tests/run_sdl_case.cmake` sets them). `sdl_bindings.oskl` is skipped by the
  `tests/*.oskl` glob and registered explicitly, because the environment has to
  be set and a build without SDL3 must skip it. The freestanding-rejection
  fixture is skipped too: it is a `oskel build` fixture, not a VM test.
- Windows `lookupSymbol` walks every loaded module with
  `CreateToolhelp32Snapshot`/`GetProcAddress`, so a third-party DLL the process
  loaded resolves. The Windows-only `platform_lookup_test` loads a DLL with
  `LoadLibrary` and resolves an export only it provides.
- The FFI accepts up to **eight** register-sized values (`kMaxExternArgs`).
  The VM's typed `dispatch` lets the C++ compiler spill the seventh and eighth
  GPR arguments; the AOT thunk writes them to the outgoing stack area
  (`AotThunkParam::stackOffset`). `XmmScratch` is xmm15 so it never collides
  with an SSE argument, and a register-class struct that no longer fits the
  remaining registers is passed wholly on the stack. `SDL_ReadSurfacePixel` and
  `SDL_WriteSurfacePixel` are bound, and
  `tests/native_build_extern_many_args.oskl` pins the 7/8-argument and
  stack-struct shapes. A ninth value needs a wider bound and a check on the
  VM's `3^N` template budget; MSVC also needs `/bigobj` (already in
  `OSKEL_WARNINGS`) at the eight-eightbyte bound.
- The Win64 FFI call stub in `src/runtime/ffi_trampoline.cpp` must save and
  restore `rdi`/`rsi`: both are nonvolatile in the Microsoft x64 ABI and the
  stub uses them for the stack-argument `rep movsb`. Clobbering them corrupts
  the C++ caller's live state and surfaces as `0xc0000409` in `vm_test` and
  `53_ffi_variadic` after `callDynamic` returns, while Linux and macOS stay
  green because those registers are volatile under System V. The callback stub
  is System V only, so it keeps its smaller save set.


## The UI backend bundle

- `std/ui.oskl` is pure Oskel (widget tree, layout, display list, hit testing)
  and builds freestanding. Only its native backends need a host:
  `std/internal/skia.oskl` (raster), `std/internal/skia_ui.oskl`,
  `std/internal/skia_window.oskl` and `std/internal/sdl.oskl`.
- `oskel build` chooses the mode from the **modules the compiler loaded**, not
  from symbol names. A user binding may spell `oskel_Rect_new` exactly like
  the Skia shim (`tests/cxxbind` does), so `oskel_*` cannot be the signal. A
  direct `extern "C"` declaration of an `SDL_*`/`skia_*` symbol is also enough.
  An explicit `--mode freestanding` still wins and fails with "std.ui requires
  a hosted binary"; `--linker own` is rejected the same way.
- `ui_runtime.cpp` is the single place that finds the bundle: `$OSKEL_UI_LIBDIR`
  first, then `<exe>/../lib/oskel/ui`, then `<exe>/lib/oskel/ui`, and finally
  the build directory CMake baked in. The installed prefix wins over the build
  path, so a packaged engine does not keep using its build tree.
- The build links the libraries the program needs by absolute path and adds
  their directory as an rpath; a user does not pass `--link-lib` or
  `LD_LIBRARY_PATH`. `std.internal.sdl` needs only SDL3, the Skia modules need
  only `skia_shim`, and the window module needs both. Windows has no rpath, so
  a hosted UI image gets the DLLs copied beside it. The bundle installs under
  `lib/oskel/ui` on all three platforms; the engine loads SDL3 lazily, only
  when a program asks for one of its symbols, so a non-UI program never opens
  the UI libraries.
- `skia_shim` is built only when `OSKEL_SKIA_DIR` and `OSKEL_SKIA_LIB` are
  supplied. A static Skia is linked into the shim; the shim is stripped in
  Release because the archive otherwise carries its debug information. A
  Windows DLL needs `WINDOWS_EXPORT_ALL_SYMBOLS`, because the generated shim
  has no `__declspec(dllexport)`.
- `tests/run_skia_case.cmake` is the end-to-end guard: VM, hosted AOT, UI and
  SDL window, with no `LD_PRELOAD`, `LD_LIBRARY_PATH` or `--link-lib`. The
  `cxxbind.end_to_end` fixture is the other guard: a non-UI binding whose
  symbols share the Skia names must stay a freestanding build.

## Inline assembly (`asm fn`)

- `asm fn name(params): ret { mnemonic operands; ... }` is a module-level
  native binding whose body is a target-neutral instruction list (PHASE 11).
  It is not a macro system: there is no `asm!`, no template expansion and no
  expression interpolation.
- The parser accepts any *word* as a mnemonic, because `in` and `int` are
  language keywords; the assembler (`src/frontend/native/asm.cpp`) owns the
  mnemonic/register/operand vocabulary. A new instruction means adding a
  `CodeGen` emitter and a case in `emitInstruction`, never a raw byte escape.
- The supported surface is GPR plus scalar SSE double: `mov` (register, immediate,
  `[base+disp]` or `[base+index*scale+disp]`, and
  `byte`/`word`/`dword`/`qword [mem], imm`), `add`/`sub`/`and`/`or`/`xor`/
  `cmp` (register or sign-extended imm32), `shl`/`shr` (imm8 or `cl`), `lea`,
  `push`/`pop`, `syscall`, `nop`, `hlt`, `cli`/`sti`/`cld`, `iretq`, `int imm8`,
  `in al, dx`, `out dx, al`, `cpuid`, `rdtsc`, `test` (`test al, imm8`,
  `test r64, imm`, `test r64, r64`), `jmp` and the `jcc` family with the Intel
  aliases. The SSE side is `xmm0`..`xmm15`, `movsd`, `movq`,
  `addsd`/`subsd`/`mulsd`/`divsd`, `sqrtsd`, `ucomisd`, `xorps`,
  `cvtsi2sd`, `cvttsd2si`, `cvtsd2ss` and `cvtss2sd`; `jp`/`jnp` expose the
  parity flag for `ucomisd`. A memory operand's index is a 64-bit register and
  its scale is 1/2/4/8; `rsp`/`r12` cannot be an index. A 32-bit index, an
  unsupported scale, a 32-bit sub-register, an xmm register in a GPR-only
  instruction, a GPR where an xmm operand is required, or an xmm memory base
  is a clear build error (exit 65) with the instruction's line and column.
  `float`/`double` parameters arrive in `xmm0`, `xmm1`, ... and a floating-point
  result returns in `xmm0`; integer/pointer arguments keep the System V GPRs,
  and a Win64 build remaps its positional GPR/XMM registers into that contract.
  A struct parameter arrives as a pointer to a private copy in the next body
  GPR and a struct return writes through `r10` (or the hidden `sret` pointer), a
  callback parameter is a C function pointer a body `call`s, and a C variadic
  exposes its tail through `r11` with the count in `r12` (PHASE 13.8). A
  callback is still rejected as a *return* type.
- A memory operand may carry `byte`/`word`/`dword`/`qword` before the bracket.
  `mov [mem], imm` needs it because the immediate alone has no width; on a
  register form the width must match the register. The parser stores it in
  `AsmOperand::width`, `memoryOperand` maps it to `RegWidth`, and
  `CodeGen::movImmToMemSized`/`movImmToMemIndexedSized` emit the matching
  opcode. `byte` is `C6 /0 ib`, `word` adds `0x66` and `C7 /0 iw`, `dword` is
  `C7 /0 id`, and `qword` is the sign-extended `C7 /0 id`.
- Labels and branches (PHASE 16.1) are part of that surface: `@name:` defines
  a target, `jmp`/`jcc` take one as their only operand, and every label is
  bound to a `CodeGen::Label` before the first instruction is emitted, so a
  forward jump resolves and an unused label emits nothing. An unknown label, a
  duplicate definition and a label in a data position are exit-65 errors that
  name the label. The condition-code table lives in `conditionCode`; a new
  spelling belongs there, not in `emitInstruction`.
- `test` exists because a poll loop needs a flag-only bit probe: `and al, 0x20`
  destroys the byte under test. `CodeGen::testReg` tests a register against
  itself and so only answers "is the whole value zero", which is why the
  two-register form is the separate `testRegReg`. A fixture with
  `test rdi, rsi` where both values are non-zero passes under either, so a
  body that pins it must AND to zero on one of its cases.
- The AOT backend emits each body through the ordinary scalar `extern "C"`
  thunk, with `AotExternThunk::target` bound to a local label instead of an
  external symbol. `native_asm::emitAsmFunction` writes the prologue
  (`push rbp; mov rbp, rsp; push rbx/rdi/rsi/r11/r12/r13/r14/r15`, keeping rsp 16-byte
  aligned), the body and the epilogue. A body must not `ret` or `leave` (the
  compiler emits the epilogue) and must not write `rbp`/`rsp`; the assembler
  rejects all three.
- A body names its arguments with the System V registers on every target, so
  the prologue takes the `Abi` and, on Microsoft x64, moves `rcx`/`rdx`/`r8`/`r9`
  into `rdi`/`rsi`/`rdx`/`rcx` before the body runs. Without it a body read
  whatever the thunk left in `rdi` — `build_asm` is Linux-only, so no body had
  ever executed on Windows and the gap survived. The move order reads each
  source before it is overwritten (`rdi`/`rsi` first, then `rdx`/`rcx`), which
  only a body with three or four parameters pins. A fifth argument is at
  `[rbp+16]` on System V and `[rbp+48]` on Microsoft x64, after the 32-byte
  shadow space; no fixture uses five yet.
- The VM seeds a native trap for every declaration in the proto tree, so a call
  reports `asm function '<name>' requires a native build` and exit 70; an
  unused declaration is harmless. The WebAssembly backend rejects a *used* one
  with `asm function '<name>' is only available for x86-64 native targets` and
  exit 65; an unused one binds `nil` and builds.
- `.oskc` is version 11: version 11 adds the optional documentation model after
  the chunk, version 10 the two arena-scope opcodes, version 9 the asm explicit
  memory width, version 8 the asm scaled index register and scale, version 7
  the asm label definitions and the label operand kind, version 6 the
  channel/thread runtime tables, version 5 the resolved callback parameter
  shapes, version 4 the proto parameter/return types, version 3 the bodies and
  version 2 `sourcePath`.
  `oskelc -c` writes them and
  `oskelc <image>` assembles them, so a change to `AsmFunction`/`AsmOperand`
  must update `writeChunk`/`readChunk` and the layout comment in
  `include/bytecode_io.h`.
- Tests: `tests/asm_case.cmake` builds and runs `native_build_asm.oskl` against
  a golden output and asserts the ELF is static; it deliberately does **not**
  compare with the VM, because the VM cannot execute the body. Do not route a
  calling fixture through `tests/build_binary.cmake`. The VM glob skips
  `native_build_asm`, `native_build_asm_branches`, `asm_bad_mnemonic`,
  `asm_frame*`, `asm_high_byte*`, `asm_mem_width*`, `asm_mem_base32`,
  `asm_mem_index*` and the three `asm_label_*` fixtures; `asm_parse.oskl` and
  `asm_privileged.oskl` stay in it because they only declare asm functions.
  `native_build_asm_branches` is the only body that runs on Windows (the macOS
  runners are arm64 and cannot execute an x86-64 image), and it runs through
  `asm_case.cmake` and through
  `asm_oskc_roundtrip.cmake` so a label survives the image.
  `tests/asm_vm_trap.cmake`, `tests/asm_wasm_reject.cmake` and
  `tests/check/asm_*.oskl` pin the failure paths and the cross-platform front
  end.

## `async` / `await` (PHASE 11.2.2)

- An `async fn` compiles to a **factory** and a **step** proto. The factory
  builds a pending future `{ "$future": true, state: "pending", value: nil,
  error: nil, task: <task frame>, waiters: [] }`, stores the step closure and
  the arguments in the task frame, enqueues the task and returns the future.
  The step binds its parameters from `task["args"]`, runs the original body and
  returns `{ kind: "done", value: ... }`. The annotation is the payload, so
  `async fn f(): int` returns `Future<int>` at the type level.
- `spawn expr` and `yield()` are prefix expressions parsed in `parseUnary` and
  guarded by `asyncDepth_`, exactly like `await`; `yield` accepts empty
  parentheses or a bare form. `spawn` lowers to `__oskel_async_spawn` and
  `yield` to `__oskel_async_yield`, so both are ordinary helper calls and add no
  opcode. `spawn` checks its operand's static type when it is known.
- The scheduler is ordinary Oskel emitted by `compileAsyncPrelude` once per
  compilation session (the helpers are globals): a ready array plus
  `__oskel_async_settle`, `__oskel_async_reject`, `__oskel_async_step`,
  `__oskel_async_spawn`, `__oskel_async_drain`, `__oskel_async_await` and
  `__oskel_async_yield`. No backend change, no builtin and no opcode is
  involved, which is why the VM, `oskel build` and WASM agree by
  construction. The prelude is emitted only when the session mentions async,
  so a non-async image stays byte-identical.
- A body that can suspend is split into a resumable state machine
  (PHASE 11.2.3a/11.2.3b): every local is boxed in a one-element array, the
  step reserves an eight-register scratch window, and a pending `await` spills
  the live registers plus the boxed locals into the task frame, publishes `pc`
  and returns a `suspended` status. The `pc` dispatch restores them and resumes
  at the offset, so loops, `switch`, `defer`, `try` and a ternary branch may
  all suspend. Top-level `await` landed in 11.2.4a.
- The end of a top-level chunk calls `__oskel_async_drain` before `HALT`, so
  `async fn main` runs without a top-level `await`. `compileModuleBody` does
  not drain, so a module's tasks wait for the root chunk.
- `compileAwait` must leave its result in the **operand's own register**, like
  `a!!`, and free only the registers above it. Allocating a fresh result
  register makes a call argument list non-contiguous and fails with "internal
  compiler error: call arguments are not contiguous" as soon as `print(await f())`
  is compiled. The pending path jumps back to the state read, so the state,
  fulfilled/rejected constants and comparison registers are allocated once.
- `currentAsyncBody_` (not `currentIsAsync_`) wraps a return in
  `compileMakeStatus("done", ...)`. `compileFunctionProto(..., asyncBody=true)`
  saves/restores it, so a nested lambda inside a step does not inherit the
  status wrapping.
- The parser tracks `asyncDepth_` and `functionDepth_`: entering any function
  body increments the latter, an async body also increments the former and any
  other body **resets it to zero**, so `() => await x` and a non-async `fn`
  nested in an async one are rejected. `await` is accepted at the top level,
  where `functionDepth_` is zero (PHASE 11.2.4a); `spawn`/`yield` stay
  async-only. `async fn init` is rejected because the constructor is called
  without `await`.
- `asyncReturnTypes_` holds the payload type of every async function in scope.
  `compileFnDecl` puts `Future` in `functionReturnTypes_` (the call-site type)
  and the annotation in `asyncReturnTypes_`; `inferExprType` uses the latter to
  type `await f()` for a direct call, and gives `spawn` the `Future` type. The
  table is part of `SessionSnapshot` and is saved/restored around `importModule`,
  like `functionReturnTypes_`.
- `ClassMethodSig::isAsync` makes a replacement match the method's asyncness; a
  non-async lambda for an async method is a compile error, because `await
  obj.m()` would otherwise await a payload. An async method is still a factory
  closure in the instance map.
- Tests: `tests/65_async.oskl` (payloads, recursion, values, methods, error
  values), `tests/119_async_modules.oskl` (imported async functions),
  `tests/125_async_scheduler.oskl` (spawn, yield, order, async main) and
  `tests/72_async_top_level.oskl` (top-level await in a `let`, `if` and loop)
  run on the VM; `oskel.build_binary_async*` and `oskel.build_wasm_async*`
  compare them byte for byte, and
  `tests/native_build_async_{scheduler,top_level}.oskl` add the order and the
  top-level await for VM/AOT/WASM. The compile diagnostics live in
  `tests/errors/async_*.oskl` (`async_spawn_outside`, `async_yield_outside`,
  `async_spawn_non_future`, `async_await_nested_fn`).


## Inline assembly (`asm fn`, PHASE 13)

- The x86-64 assembler accepts the 64-bit GPRs, the 32-bit sub-registers
  (`eax`..`r15d`), the 16-bit sub-registers (`ax`..`r15w`) and the byte
  sub-registers (`al`..`r15b`, including `spl`/`bpl`/`sil`/`dil`, plus the
  high-byte `ah`/`ch`/`dh`/`bh`). A 32-bit write zero-extends into its 64-bit
  register; a 16/8-bit write leaves the upper bits alone, which is the ISA rule.
  The two register operands of one instruction must have the same width.
  `push`/`pop` accept 64-bit and 16-bit registers; long mode has no 32-bit or
  byte form.
- The high-byte registers use ModRM codes 4-7 and must be encoded without REX:
  a REX prefix would turn those codes into `spl`/`bpl`/`sil`/`dil`. They
  therefore cannot share an instruction with an extended register, with
  `spl`/`bpl`/`sil`/`dil`, or with a memory base/index that needs REX; the
  assembler rejects that combination with the instruction's position. The
  low-byte forms always force a REX prefix for exactly that reason, and the
  16-bit forms put `0x66` before the REX prefix.
- `mov r/m8, r8` is `88 /r`, `mov r8, r/m8` is `8A /r`; the ALU byte opcodes
  are `00`/`28`/`20`/`08`/`30`/`38` and the immediate form is `80 /digit ib`.
  The 16-bit forms use the same opcodes as 32/64-bit with the `0x66` prefix.
  `lea` has no byte form; a byte `lea` is rejected.
- In `89 /r` the **reg field is the source** and **rm is the destination**, so
  REX.R extends the source and REX.B the destination. `movReg32` had them
  swapped (`REX.R` for the destination), which only surfaced with `r8d`-`r15d`;
  `add32Ext` in `tests/native_build_asm.oskl` is the regression. The other
  hand-written 32-bit encoders (`movToMem32`, `movFromMem32`, `aluReg32`,
  `aluImm32`, `shift32`) already had the fields right.
- A memory operand's base must be a 64-bit register: 32-bit addressing does not
  exist in 64-bit mode, so `[eax]` is a clear lowering error.
- XMM operands are encoded as `kXmmBase + N` for every `CodeGen` SSE method
  that subtracts `kXmmBase` (`movsdToXmm`, `movsdFromXmm`, `movqToXmm`,
  `movqFromXmm`, `cvtsi2sd`, `cvttsd2si`); `sseRegOp` masks with `0x0F`, so
  passing the raw 0-15 index there happens to work but is not the contract.
  The indexed `movsd` forms use `sseMemOpIndexed`, which sets REX.R for the xmm
  reg field, REX.X for the SIB index and REX.B for the base.
- `movsd` is xmm/xmm, xmm/[base+disp] and [base+disp]/xmm, including the
  indexed form. `movq` is the only xmm <-> GPR bridge and rejects a GPR-to-GPR
  move. `addsd`/`subsd`/`mulsd`/`divsd`/`sqrtsd`/`ucomisd`/`xorps`/
  `cvtsd2ss`/`cvtss2sd` take two xmm registers; `cvtsi2sd` takes an xmm
  destination and a 64-bit GPR source, `cvttsd2si` the reverse.
- `tests/native_build_asm.oskl` executes on Linux; `tests/asm_privileged.oskl`
  builds the same 32/16/8-bit forms on every host without calling them.
  `tests/asm_high_byte.oskl`, `tests/asm_high_byte_spl.oskl`,
  `tests/asm_high_byte_mem.oskl`, `tests/asm_high_byte_mem_store.oskl`,
  `tests/asm_high_byte_index.oskl`, `tests/asm_mem_width_mismatch.oskl`,
  `tests/asm_mem_width_imm.oskl`, `tests/asm_mem_width_lea.oskl`,
  `tests/asm_mem_base32.oskl`, `tests/asm_sse_gpr.oskl`, `tests/asm_sse_mix.oskl`,
  `tests/asm_sse_movq.oskl`, `tests/asm_sse_base.oskl`,
  `tests/asm_mem_index32.oskl`, `tests/asm_mem_index_rsp.oskl`,
  `tests/asm_mem_index_scale.oskl` and `tests/asm_frame32.oskl` pin the
  rejection paths.

### The async drain runs by deadline, not by queue position

- `__oskel_async_drain` asks `__oskel_async_due_index` which task to run: the
  first ready task whose deadline has passed, or else the first task with
  neither a deadline nor a descriptor (a fairness yield). It used to ask "did
  *any* task come due" and then run the **head** of the queue, so with
  deadlines spawned in descending order every wake-up spent a step on a task
  that was still sleeping: 39 steps for four sleepers against 19. The two
  spawn orders now cost the same, and
  `tests/73_async_event_loop.oskl` / `tests/native_build_async_event_loop.oskl`
  assert the difference (`descending <= ascending + 4`).
- The task that called into the drain through `yield` is **not** in the ready
  queue, so `due_index` folds its own deadline and descriptors into the park
  window. Without that a `sleep` inside the running task spins on `clock()`
  instead of parking: the drain would return on an empty queue and the `while`
  in `sleep` would re-check immediately.

### Windows waits on kernel handles, not on a spin

- A Windows AOT image binds `entry.wait` to `emitWindowsWaitHelper`: a
  descriptor set goes through `WaitForMultipleObjects`, a timer through
  `Sleep`. A disk handle is always ready and `WaitForMultipleObjects` refuses
  it, so `GetFileType` answers `FILE_TYPE_DISK` directly and a set containing
  one returns without waiting. A hosted file handle is a CRT descriptor and is
  mapped with `_get_osfhandle`; the freestanding runtime already holds the
  `CreateFileA` handle. A failed `_get_osfhandle` is the -1 the builtin turns
  into a runtime error, while `WAIT_FAILED` answers false, exactly as
  `PlatformPosix::waitReadable` does. The helper keeps only `rbx`/`r12` and the
  frame; it never touches the arena registers. Bare metal has no descriptor
  source and keeps the spin path.

## The VS Code extension

- `editors/vscode` holds a dependency-free extension (language id, TextMate
  grammar, `language-configuration.json`, `snippets/oskel.json`, and
  `extension.js` for diagnostics). It has no npm dependency and no build step;
  `vsce package` in that folder is how CI produces the `.vsix`.
- The grammar keeps its **own** keyword, type and builtin lists, because a
  TextMate grammar cannot read the compiler. `tests/check_vscode_grammar.cmake`
  (CTest `vscode_grammar`) derives the vocabulary from the single sources of
  truth — `kKeywords` in `src/frontend/lexer.cpp`, the `name == "..."` type names in
  `src/frontend/ast.h`, the `addNative` registry in `src/runtime/builtins.cpp` — and fails when
  the grammar misses a word, when a `#include` names a missing entry, or when
  the grammar highlights syntax the lexer never produces. Adding a keyword, a
  type or a builtin means updating `syntaxes/oskel.tmLanguage.json` in the same
  change; the test names the missing word, so run
  `cmake -DROOT=. -P tests/check_vscode_grammar.cmake` before opening the PR.
- The same test owns the **operators**, and in both directions. It rebuilds the
  spelling of every operator from the `if (c1 == 'a' ...)` guard that returns it
  in `src/frontend/lexer.cpp`, and it takes the assignment set from `isAssignOp` in
  `src/frontend/parser.cpp`, so a new `x op= y` cannot reach the compiler while the
  grammar stays silent. The grammar's own rules are reduced to literal spellings
  (character class, `\|`, lookahead, one line per key) before the comparison,
  and if that reduction finds fewer than 15 operators it fails rather than
  passing on an empty set. This is how the compound bitwise forms were caught:
  `&=`, `|=`, `^=`, `<<=` and `>>=` shipped in the compiler while the grammar
  still called them invalid.
- `tests/check_vscode_snippets.cmake` (CTest `vscode_snippets`) expands each
  snippet the way VS Code does and compiles the result with `oskel -c`, wrapped
  in the context the construct needs (a method in a class, `defer` in a
  function). A snippet that emits invalid Oskel fails the suite; four did while
  the check was written — `defer` with a bare statement instead of a block, a
  `switch` whose `case` label was an identifier instead of a literal, and two
  with an empty expression body.
- `$`-prefixed builtins (`$str`, `$slice`, `$range`, `$isError`, `$nonNull`)
  are compiler-private: Oskel source cannot spell them, so the grammar must not
  offer them and the test skips them on purpose.
- Every regex in the grammar runs on **Oniguruma** — VS Code's
  vscode-oniguruma and NetBeans' TM4E alike — and Oniguruma has no
  variable-length look-behind. `(?<=:\s*)[A-Z][A-Za-z0-9_]*` shipped that way:
  VS Code dropped the rule without a word (an annotation was never
  highlighted), and NetBeans threw while it rebuilt the token hierarchy, so the
  file could not even be typed into. Match the delimiter and capture the token
  instead; `vscode_grammar` fails on any look-behind whose body can match more
  than one length, so a new rule cannot reintroduce one.
- **Diagnostics** are the compiler's own, not a language server's. On save (and
  on `Oskel: Check file`) `extension.js` runs `oskel -c <file>` and turns its
  stderr into a `DiagnosticCollection`; `src/diagnostics.js` does the parsing and
  imports no `vscode`, which is why `node --test` can cover it
  (`tests/check_vscode_diagnostics.cmake`, CTest `vscode_diagnostics`, skipped
  where Node is absent). Two traps: the binary must be `oskel`, because
  `oskelc -c` means "write a `.oskc` image", not "check" — a stale path there
  would look like "no problems", so a non-zero exit with nothing parsed becomes
  a diagnostic of its own; and an error inside an imported module is reported
  under the *root* file's name with the module's line and column, so the parser
  clamps a position that falls past the end of the open document instead of
  dropping it. The clamp only helps when the module's line is past the root's
  last one: a *compile* error inside a module carries no marker, so when that
  line also exists in the root the squiggle lands on an unrelated line and
  nothing in the extension can tell (a *parse* error does say `in module 'x'`,
  but in the message, not in the position). Fixing that needs the compiler to
  emit the module's file name in the header, which is a compiler change, not an
  extension one. A third trap is the **unit**: the compiler counts its column in
  UTF-8 bytes and a VS Code `Range` counts UTF-16 code units, so the two agree
  only on ASCII — an accent or an emoji earlier in the line moves the squiggle
  off the token by two positions either way. `byteColumnToUtf16` converts
  against the document text, which is why `parseDiagnostics` takes the source as
  well as the output; do not "simplify" it back to a bare column.
- A programmatic `document.save()` fires `onDidSaveTextDocument`, and whether
  that event arrives before or after the promise resolves is **not documented**.
  A flag cleared in `finally` therefore suppresses it in one ordering only; in
  the other, "Save and check" starts two compiler processes and the second kills
  the first. `src/save-guard.js` counts the expected events instead, so the
  ordering stops mattering, and a save that throws cancels its own expectation.
  Both orderings are unit-tested — a stub that fires the event synchronously
  only ever exercises the one that happens to work.
- `check` is async and its callers are event handlers VS Code does not await, so
  every entry point goes through `checkSafely`; otherwise a rejection is visible
  only as an unhandled promise in the extension host log.
- The wiring is tested, not just the parser. `test/extension.test.js` loads
  `extension.js` with `test/support/vscode-stub.js` in place of the `vscode`
  module and drives it against the real compiler (`OSKEL_BINARY`, set by
  `tests/check_vscode_diagnostics.cmake` from `build/oskel`; those cases skip
  when it is absent). The stub implements only the surface the extension uses,
  so a new `vscode` call fails the test instead of passing against an
  over-general fake. `node --check` alone only ever proved the file parsed —
  the save race and the swallowed rejection both lived past that point.
- Keep `package.json` free of a `dependencies` block: the extension ships as
  plain CommonJS.

## The NetBeans module

- `editors/netbeans` is a NetBeans module (`org.netbeans.modules.oskel`) that
  gives the IDE the same language support the VS Code extension has: the
  TextMate grammar, auto-closing pairs, Enter indentation, code templates,
  toggle comment, folding and `oskel -c` diagnostics. It is built with the
  NetBeans harness (`ant netbeans`, `ant nbm`), not by CMake, and it has no
  third-party dependency: the only program it runs is the engine, and only for
  diagnostics.
- **There is one grammar, not two.** `src/org/netbeans/modules/oskel/oskel.tmLanguage.json`
  is a byte-for-byte copy of `editors/vscode/syntaxes/oskel.tmLanguage.json`;
  `tests/check_netbeans_module.cmake` (CTest `netbeans_module`) fails when they
  differ. When the language grows a word, edit the VS Code grammar and copy it
  over — never edit the copy. `@GrammarRegistration` reads the file's own
  `scopeName` (`source.oskl`), so renaming the scope renames what both editors
  bind.
- The MIME mapping is `@MIMEResolver.ExtensionRegistration` on
  `OskelDataObject`, not a resolver XML: a hand-written
  `Services/MIMEResolver/*.xml` is ignored by the platform ("Ineffective
  registration ... use @MIMEResolver.Registration", bug #191777) and only shows
  up as a warning in `messages.log`, which is how it was found. `DataObject.Registration`
  writes the loader, `Editors/text/x-oskel` and the node actions;
  `GrammarRegistration` writes the grammar entry; the three annotations plus
  `resources/layer.xml` (actions, options, kit) are the whole registration.
- **The options category and its panel are two registrations.**
  `@OptionsPanelController.ContainerRegistration` (on the package, in
  `package-info.java`) creates the "Oskel" category and nothing else;
  `@OptionsPanelController.SubRegistration(location = "Oskel")` on
  `OskelOptionsPanelController` is what puts the panel inside it. The container
  shipped without the sub-registration, so the category opened on an empty
  panel while every check stayed green — the annotations are only processed by
  the module build, and a `--nogui` run cannot see an empty panel. A GUI
  session found it. `check_netbeans_module.cmake` now compares the container's
  `id` with the controller's `location`, so the pair cannot drift apart again.
- The classes that import nothing from NetBeans (`OskelCompiler`,
  `OskelDiagnostics`, `OskelPairing`, `OskelIndentation`, `OskelComments`,
  `OskelFolding`) carry the logic, so they can be compiled and driven without an
  IDE. The NetBeans harness cannot
  run a unit test here — a binary distribution does not ship `nbjunit` — so
  `editors/netbeans/test/OskelSelfTest.java` is plain Java with a `main`, and
  the CTest step compiles it with `javac` and runs it against the real engine.
  Do not move that logic into the Swing/NetBeans classes: the test is what pins
  it.
- The diagnostic expectations are **not** hard-coded columns. The compiler
  prints the offending line and a caret under the position, and the self test
  reads the caret out of that snippet and compares it with what
  `OskelDiagnostics.parse` produced. That is what pins the UTF-8 byte column
  (the compiler's unit) to the UTF-16 column a Swing document needs; a
  hard-coded number would drift silently the first time an error message moved.
  `oskel -c` is the check — `oskelc -c` writes a `.oskc` image beside the
  source, so a check on save would write into the user's tree.
- Code templates are checked in **both** directions: every template, expanded
  the way the editor expands it (`${NAME default="x"}` → `x`, `${NAME}` and
  `${cursor}` → empty), is compiled with the real `oskel -c`, and every VS Code
  snippet prefix must have a template, so neither editor silently loses a
  construct. A template cannot spell Oskel's `${expr}` interpolation, because
  that is NetBeans' own parameter syntax; the `print` template inserts a plain
  string and says so.
- `NETBEANS_HOME` turns on the last step of the check (the real `ant netbeans`,
  which compiles every source and validates the layer). Without it — or without
  `ant`/a JDK — the step reports the skip and the static checks still run. The
  module build is where the NetBeans-facing classes (data object, kit, hooks,
  actions, options panel) are compiled at all.
- **`toggle-comment` is the kit's own action, not the platform's.** The base
  kit builds its action around a line-comment prefix that a kit without a syntax
  support never has, so the Source menu showed "Toggle Comment" greyed out and
  `Ctrl-/` did nothing. `OskelEditorKit.getCustomActions()` answers
  `OskelToggleCommentAction` under the name `ExtKit.toggleCommentAction`; the
  actions a kit answers from `getCustomActions` are merged **last**, so one that
  carries a platform action's name replaces it for this MIME type only, and the
  key binding and the menu item find it unchanged. The action edits through
  `AbstractDocument`, not `BaseDocument`: one `replace` is already an atomic,
  undoable edit, and the plain Swing type keeps the module from depending on the
  editor's document implementation (using `BaseDocument` here needs
  `LineDocument` and `CustomUndoDocument` on the compile classpath).
- **Folding is a `FoldManager` behind a MIME-registered factory**
  (`@MimeRegistration(service = FoldManagerFactory.class)`), and it *diffs*
  instead of rebuilding: a range that is still one of the ranges
  `OskelFolding.regions` finds is left alone, so an expanded block stays
  expanded while the text around it is edited. Braces inside a string or a
  comment must not open a block — that is why the scan is a state machine and
  why the fixture pins `var s = "{"` — and a marker pair that starts inside a
  block and ends outside it is dropped rather than added, because the fold
  hierarchy cannot hold ranges that cross. The module declares
  `org.netbeans.modules.editor.fold` in `nbproject/project.xml`; the dependency
  travels in the jar manifest (`OpenIDE-Module-Module-Dependencies`), which is
  what the running IDE reads.
- Headless smoke test, no display needed: build the cluster
  (`ant netbeans`), copy `build/cluster` into an extra cluster and start
  `netbeans --userdir ... --cachedir ... --nogui` with
  `netbeans_extraclusters=<cluster>`. The module must appear enabled in
  `<userdir>/var/log/messages.log` with no `WARNING` naming it and no
  `Exception` anywhere. That is what caught the ineffective resolver
  registration; a `--nogui` run does not exercise the editor UI, so a change to
  the typing hooks still wants a GUI session.

## Documentation comments and `oskeldoc`

- A doc comment is `/** ... */` or a line of `///`, attached to the declaration
  that follows it. The **lexer** decides what documents what: `skipTrivia`
  fills `Token::doc` (markers and the `*` gutter stripped, adjacent `///` lines
  joined), only a comment that starts its line documents, and an ordinary
  comment in between clears it. The parser moves the text out of the token
  (`Parser::takeDoc`) and onto the declaration's `DocComment doc`; the field is
  compile-time metadata and never reaches the bytecode. `tests/docs_erasure.cmake`
  pins that two sources with different doc text and the same shape compile to
  the same `.oskc`.
- `oskel --docs-json <file.oskl> [-o <out>]` and the `oskelc` twin are
  front-end queries (`runDocsCommand` in `cli.cpp`). They lex, parse with the
  module probes, and call `docsJson` (`src/frontend/docs.cpp`), which is the
  one model writer; `docs.h` documents the schema. Nothing lowers and nothing
  writes a binary. They also take a **`.oskc` image**: `oskelc -c --emit-docs`
  embeds the model after the chunk (one string, root only) and the query reads
  it back, so an installed image whose source is gone still renders. A plain
  image is refused by name with exit 65, never `{}`; the model is opt-in on the
  writer so a normal compile keeps the erasure contract
  (`tests/docs_erasure.cmake`, `bytecode_io_test`).
- `oskeldoc` is written in Oskel (`tools/oskeldoc/src/oskeldoc/*.oskl`) and the
  executable is the same bootstrap `oskelp` uses (`tools/tool_launcher.h`,
  configured by `tools/oskeldoc_launcher.cpp`): it finds `oskel` and the source
  tree and runs `oskel --no-jit <main.oskl> <args>`. There is **no second
  parser**: the tool asks `oskel --docs-json` for each module and renders the
  model. Adding a declaration kind means, in one change: a `DocComment doc` on
  its AST node, the attach in the parser, the emit in `docs.cpp`, the section
  in `tools/oskeldoc/src/oskeldoc/markdown.oskl`, and a line in
  `tests/docs_test.cpp` and `tests/docs/docs_sample.oskl`.
- The tags are `@param`/`@arg`, `@return`/`@returns`, `@raises`/`@throws`,
  `@since`, `@deprecated`, `@see` and `@example`; an unknown tag is kept and
  rendered so a typo is visible. `{@link X}`, `{@code X}` and `{@literal X}`
  are resolved inline. `oskeldoc` reports a `@param` that names no parameter and
  a `@return` on a void function; `--strict` turns the first report into exit 1.
- `oskeldoc` writes Markdown by default, a semantic HTML page with `--format
  html` (`<section>` per kind, `<article>` per declaration, the tags as `<dl>`,
  the comment body through a small Markdown-subset converter in `html.oskl`)
  and the JSON model with `--format json`. A doc comment at the top of a file,
  separated from the first declaration by a blank line, documents the module;
  rendered pages hide `_`-prefixed private names.
  `--out <dir>` writes one page per module and an `index.md` when there is more
  than one; the `index.md` summary is the module doc's first *sentence* (a doc
  comment is wrapped at the source margin, so its first line is a fragment),
  and the HTML body converts a pipe table and an indentation-nested `-` list --
  a construct outside that subset stays in its paragraph. `docs/std` is the
  checked-in tree, and the `std_docs` test (`tests/check_std_docs.cmake`)
  re-renders it and compares every page, so an edited comment that was not
  regenerated fails, and so does a page no module produces any more. Regenerate
  it with `./build/oskeldoc --out docs/std std`. Every packaging format ships
  `oskeldoc` and `share/oskeldoc/src`, beside `oskelp`; the launcher resolves
  the source tree the same way, and the CMake configure step refuses a version
  drift between `tools/oskeldoc/src/oskeldoc/main.oskl` and
  `include/version.h`.
- Tests: `docs_test` (lexer normalization, attachment, JSON), `oskel.docs_json`
  (the CLI shape and `-o`/stdout equivalence), `oskel.docs_erasure` (the text
  is not in the image) and `oskeldoc.end_to_end` (the launcher, Markdown,
  JSON, `--out`, `--strict` and usage errors). The last two are portable and
  run on every platform the engine builds on.

## Release and artifacts

- The maintainer checklist lives in `docs/RELEASING.md`; the release notes live
  in `CHANGELOG.md` (Keep a Changelog). Update the changelog before tagging.
- `.github/workflows/artifacts.yml` builds the engine on Linux, Windows and
  macOS, packages the VS Code extension plus a per-platform installable
  (`packaging/windows/oskel.iss`, `packaging/linux/package-linux.sh`,
  `packaging/macos/package-macos.sh`), uploads them as artifacts, and publishes
  a GitHub Release with a `SHA256SUMS` file when a `v*` tag is pushed. Only a
  tag releases; the nightly and a manual run stop at the artifacts, and a pull
  request or a branch push does not trigger the workflow at all.
- **The icon is generated, never edited.** `assets/make-icons.py` (standard
  library only, no dependency) renders one piece of geometry into the PNG set,
  `assets/oskel.ico`, `assets/oskel.icns`, `assets/oskel-icon.svg` and the
  editor's `editors/vscode/icons/*`, and `python3 assets/make-icons.py --check`
  re-renders and compares. CTest `icons`
  (`tests/check_icons.cmake`) runs that check and also reads the installer, the
  Linux/macOS scripts and the editor manifest, so an asset that drifted from the
  generator *or* a package that stopped shipping it fails on every runner --
  otherwise the gap only appears on the one platform that builds the artifact.
  Change the colour or the geometry in the script and re-run it; never touch a
  `.png`, `.ico` or `.icns` by hand.
  - Windows: `packaging/windows/oskel.rc.in` is configured by CMake into the
    build directory with an absolute icon path (`rc.exe`/`windres` resolve an
    `ICON` filename against the working directory, not the script's own), and
    every shipped executable compiles it, so Explorer, the taskbar and the
    association show the mark. Resource **id 1** is the lowest id, which is the
    one Explorer and the shell pick. The `.ico` keeps DIB frames up to 128 px and
    a PNG frame at 256: Inno Setup's `SetupIconFile`, `rc.exe` and `windres` all
    read that layout, and the PNG frame is what Explorer needs for the
    large-icon views. CMake installs the `.ico` to `bin` because
    `oskel.iss` uses the file for the wizard, the Start-menu entries, the
    uninstaller and `Software\Classes\Oskel.Source\DefaultIcon` -- an
    association that names `oskel.exe,0` instead breaks the moment the
    executable is rebuilt without the resource.
  - Linux: the `.deb`/`.rpm` install `oskel.png` (apps) and `text-x-oskel.png`
    (mimetypes) at seven hicolor sizes plus `packaging/linux/oskel.xml`, which
    declares `text/x-oskel` with a `*.oskl` glob. The `.deb` carries the
    `update-mime-database` and `gtk-update-icon-cache` triggers in
    `DEBIAN/triggers`: `dpkg-deb` only unpacks files, so without them a
    hand-built package leaves both caches stale until something else refreshes
    them. `rpmbuild` runs `%install` in its own shell, so the icon lines are
    generated with the repository path already expanded and pasted into the
    spec -- a function call there would not exist.
  - macOS: a CLI has no app bundle to carry an icon, so `oskel.icns` ships at
    `/usr/local/share/oskel/oskel.icns` in the `.pkg` payload and in the `.dmg`.
  - The editor: `icons/oskel.png` is the marketplace icon (it refuses SVG),
    `icons/oskel.svg` is `languages[].icon`, and
    `fileicons/oskel-icon-theme.json` maps the `.oskl` extension and the `oskel`
    language id to `icons/oskel-file.svg` -- the theme is what puts the mark on
    a file in the explorer, the language icon only marks the language.
- The engine ships as `bin/oskel` + `share/oskel/std/*.oskl`; `standardLibraryDir`
  finds the standard library through `../share/oskel/std` relative to the
  executable, so `import std.math` resolves from any unpacked archive with no
  environment variable. Every packaging format keeps that layout:
  `/usr/bin/oskel` + `/usr/share/oskel/std` (deb, rpm) and `/usr/local/bin/oskel` +
  `/usr/local/share/oskel/std` (pkg, dmg).
- Version has one source of truth: `include/version.h` (`OSKEL_VERSION`). CMake
  refuses to configure when it disagrees with `project(... VERSION ...)` in
  `CMakeLists.txt`, and the `version_consistency` test checks that the built
  binary prints it, so a hard-coded literal in `src/main.cpp` fails the suite.
  The direct build scripts read the header, which a CMake-generated header could
  not. Bump both files together.
- Version comes from the tag, or from `CMakeLists.txt` on a branch. Pre-release
  tags need per-format handling: RPM rejects a `-` in `Version`, and GitHub
  rewrites `~` to `.` in asset names (which breaks `SHA256SUMS`), so the `.deb`
  file name avoids `~` while its control file keeps it.
- `macos-latest` is the Apple Silicon image (arm64). The dev engine is portable
  C++; the native backend emits x86-64 (Linux, Windows and hosted macOS, plus
  bare metal), and its execution tests run only where that image can run. The
  macOS arm64 runner builds the hosted Mach-O image and checks its libSystem
  dependency, but skips running it (that needs Rosetta). The artifacts matrix
  also has `macos-15-intel`, which runs the hosted half of `cxxbind.skia` and
  `oskel.build_hosted_sdl`; the vcpkg cache key includes `runner.arch` so the
  arm64 and x64 install trees never collide. Only the arm64 job builds the
  `.pkg`/`.dmg`, because both jobs would otherwise write the same file name.
- To verify the release path without a real release, push a throwaway tag
  (`v0.1.0-<something>test`), confirm the assets and `sha256sum -c SHA256SUMS`,
  then delete the release *and* the tag. A failed run can leave a draft release
  behind; delete that too. Do not leave test tags or drafts.
- Inno Setup ships on the Windows runner but is not on `PATH` and its version
  appears in its directory name, so the workflow locates `ISCC.exe` instead of
  hard-coding the path. `dpkg-deb`/`pkgbuild`/`hdiutil` are on their images;
  `rpmbuild` is installed on demand and the `.rpm` is skipped, not failed, if it
  cannot be.
- The NetBeans module ships as a `.nbm` beside the `.vsix`: `ant nbm` in
  `editors/netbeans` produces `org-netbeans-modules-oskel.nbm`, and
  `artifacts.yml` builds it on the Linux runner with the same
  `install-netbeans` action the `netbeans` CI job uses, so the platform the
  module is compiled against and the one it is packaged with cannot drift. The
  file is unsigned on purpose (a release has no signing key); NetBeans asks for
  confirmation on install, which is the documented path in
  `docs/RELEASING.md` and `editors/netbeans/README.md`.
- `oskelc` (the host compiler) is the second entry point over the same front
  end: `oskel` links the runtime on top of it (VM, JIT, builtins, FFI
  marshalling) and `oskelc` links the front end alone, so the shipped compiler
  carries no interpreter.
- **The engine does not build, and the compiler does not run.** `oskel build`
  starts `oskelc` in a child process (`runCompiler` in `src/frontend/cli.cpp`:
  `posix_spawn` on POSIX, `CreateProcessA` on Windows) and returns its exit
  status unchanged, so a usage error is still 64, a lowering error 65 and a
  write failure 74. The artifact path -- `runBuildCommand`, `buildBinary`, the
  lowering driver, the object writers, the host link and the linkers -- lives in
  `src/frontend/cli_emit.cpp`, which only `oskelc` links; a single reference
  from `cli.cpp` pulls that object into `oskel` and the whole AOT backend with
  it. `CodeGen` is the exception and stays: the JIT and the FFI trampoline emit
  machine code at run time and share the assembler, so only the lowering and the
  containers are forbidden. `oskel_has_no_aot_backend` checks the symbol table
  and `oskel.build_forwards` checks the forwarding (the binary, the propagated
  code, the missing-compiler message). `$OSKELC` names the compiler, otherwise
  it is the `oskelc` beside the executable and then `PATH`; a missing one is
  exit 69, never an in-process fallback. The directory a file lives in decides which library it
  belongs to: `src/core/`
  (Value, cycle collector, platform layer), `src/frontend/` (lexer, parser,
  bytecode compiler, AOT backend) and `src/runtime/` (VM, JIT, builtins,
  operators, FFI marshalling). There is no hand-maintained list, so a new file
  cannot silently default to the front end; the configure step refuses a `.cpp`
  dropped straight into `src/`. `build.sh` and `build.bat` glob the same three
  directories. `oskel build` and `oskelc` both call `runBuildCommand` in
  `src/frontend/cli.cpp`, so they cannot drift: `tests/oskelc_parity.cmake`
  compares the two images byte for byte and against the VM's output, and
  `tests/check_oskelc_no_vm.cmake` fails when `nm` finds `VM::`, `jitCompile`,
  `Jit::`, `registerBuiltins`, `ops::binary` or `Runtime::fail` in the compiler
  **or in `liboskel_frontend.a`** — the archive matters because an unreferenced
  object never reaches the binary, so a binary-only check cannot see it.
  Every packaging format ships `oskelc` beside `oskel`, `oskelp` and `bindgen`.
- **A builtin must exist in both engines.** `tests/check_builtin_parity.cmake`
  reads `addNative(...)` out of `src/runtime/builtins.cpp` and the `builtins`
  map out of `src/frontend/native/lower.cpp` and compares the name sets. Each
  engine is self-consistent, so a builtin only the VM has is invisible to every
  other test: it runs in `oskel` and fails `oskel build` with "global 'X' is
  read but never assigned". The names that are VM-only on purpose live in a list
  in that script and in BACKLOG §6 item 41; the check also fails when a listed
  exception stops being one, because a stale exception hides the next real gap.
  The list is empty today: PHASE 15.2a seeds the hosted thread base and the
  `Mutex`/`Channel` stubs, so every name `addNative` registers is seeded by the
  AOT backend on at least one target
  (BACKLOG §6 item 25 landed the pointer, file, `clock`, `args` and
  `std.fs.dir` builtins). Several names
  are seeded per target rather than everywhere, and each has a lowerer gate with
  its own message: the streaming file builtins on anything but bare metal,
  `args` on a bare-metal boot, which has no command line (every other prelude
  provides one). The gate matters because
  the fallback message --
  "global 'X' is read but never assigned" -- is what a *typo* produces, so a
  program that spelled a real builtin correctly must not see it. A `native fn`
  used as a rejection fixture therefore has to be a symbol the backend has *no*
  binding for (`getpid`, not `clock`) -- `clock` became a builtin and stopped
  working as that fixture. `input()` is the exception to the per-target gates:
  every prelude binds `entry.read` now (bare metal the keyboard, the rest a line
  reader over standard input), so `emitLineReader` is emitted only when the
  program mentions the name, and an image that does not call it stays byte for
  byte. The reader answers -1 at the end of the input, which the builtin turns
  into `nil`; `tests/build_binary.cmake` feeds the same `OSKEL_STDIN` file to
  the VM and the image, and `native_build_input` is out of the VM glob because
  the glob would block on a terminal.
- **A native never owns its argument vector.** The VM keeps one vector per
  native call depth (`VM::nativeArgsSlot`, a `std::deque` so a deeper call never
  moves the slot a live one is reading), `CALL` refills it and `callNativeAt`
  clears it on the way out, so a builtin in a loop allocates nothing
  (BACKLOG §1 #4, closed). A builtin must therefore copy anything it keeps, and
  a builtin that re-enters the VM (`map`, `filter`, a comparator) runs one depth
  deeper and takes the next vector -- that is what keeps the arguments its
  caller is still reading valid. `nativeArgsSlot` grows *to* the depth in use,
  not by one: a call reached from C++ (`map` invoking a VM closure) skips the
  depths below it, and indexing past the end there corrupted the heap
  (`tests/vm_test.cpp::testNativeCallReusesOneBufferPerDepth`).
- A check that reads the source tree must name the *basename* of the file it
  wants, never a fixed `src/<name>.cpp` path, and must fail loudly when the file
  is missing. `tests/check_vscode_grammar.cmake` reads the keyword table, the
  type vocabulary, the builtin registry and `isAssignOp` out of the sources so
  the grammar cannot drift; when the split moved those files it failed on all
  eight runners with "missing src/lexer.cpp". The same trap sits in the include
  guards: `check_compiler_boundary.cmake` matched a bare `vm[.]h`, which stops
  matching the moment an include gains a directory prefix — it silently passed a
  front-end file that included `runtime/builtins.h`. Both patterns now take an
  optional directory prefix, and `runtime/runtime.h` is spelled with its
  directory so `include/native/runtime.h` (the AOT freestanding runtime) stays
  allowed. When you move a file, grep for its old path across `tests/`,
  `CMakeLists.txt`, the build scripts and the workflows, then plant a violation
  and watch the check fail before trusting it.
- `oskelint` (the linter, `docs/oskelint.md`) is a sixth executable, and the
  one tool that *does* link the engine: it constructs a `VM` to read
  `globals()` after `registerBuiltins`, so `builtin-shadow` has no second list
  of builtin names to drift. It never runs a program, so `oskelc` stays
  interpreter-free. The walker is the part that rots: it must visit every
  variant of `StmtNode` and `ExprNode`, and a variant that binds a name must be
  reported. Two gaps shipped in #420 and were fixed in #422 — `EnumDeclStmt`
  was never visited (an `enum len { A, B }` shadowed `len` silently), and an
  `extern "C"` block reported its *parameters* (the C side's names, binding
  nothing) while staying silent on the declaration's own name. A bodyless
  declaration (`extern "C"`, `native fn`) reports its name and skips its
  parameters. When you touch the walker, check it by running `oskelint` on a
  program per node kind rather than by reading it: both gaps survived a review
  and only showed up under execution.
- `bindgen` (the C binding generator, `docs/bindgen.md`) is a second executable
  shipped beside `oskel`. It is standalone — it links no engine code — and its
  sources live under `tools/`, outside the three `src/` globs, so it is never
  pulled into `oskel`; `nm build/oskel | grep bindgen` must stay empty. Every
  packaging format must ship it (`/usr/bin/bindgen`, `/usr/local/bin/bindgen`,
  `{app}\bin\bindgen.exe`) or the three platforms drift apart. It reuses
  `isKnownTypeName`/`isIntegerTypeName` from `src/frontend/ast.h` so the vocabulary it
  emits cannot drift from the compiler's; keep that the single source of truth.
  It must never emit a declaration the compiler rejects — an unsupported type
  becomes a `// skipped:` comment, and a shape the *destination* ABI cannot
  marshal is written commented out. `--target` selects the C data model and
  `--abi` the destination ABI (`build`, `system-v`, `win64`, `aapcs64`, `wasm`);
  `--target llp64` implies `win64`. The destination is asked through
  `ffi::capabilitiesForAbi`, never through the host that runs the tool, so a
  module generated on Linux for Windows does not emit a struct Windows rejects.
  A callback may take or return a struct by value now (PHASE 7f.13): the
  generated signature carries the struct name and its resolved fields, so the
  compiler validates the layout instead of the tool skipping the declaration.
  A nested struct field is emitted too: the compiler lays out the recursive
  shape, and every leaf must still be a scalar.
  Its stdout is byte for byte the same module as its `-o` file, so it is set to
  binary mode on Windows (`_setmode(_fileno(stdout), _O_BINARY)`); a text-mode
  stdout would turn every `\n` into `\r\n` and the piped module would differ
  from the written one. A CMake test cannot see that by capturing stdout with
  `OUTPUT_VARIABLE` — CMake normalizes CRLF to LF there — so a byte-exact
  comparison must go through `OUTPUT_FILE` and `cmake -E compare_files`.
- `bindgen --cxx` (`docs/cxxbind.md`) generates the C++ bridge: a descriptor
  (`.oskelbind`) plus a C++ header become `<stem>_shim.h`, `<stem>_shim.cpp`
  and an Oskel module. It never parses C++; the descriptor is the contract and
  the C++ compiler checks it when the shim is built, so a drifted signature is a
  compile error, not a wrong call. A class becomes an Oskel `class` with an
  opaque `handle`, `init`, `valid`, `close` and one method per descriptor
  entry; a free function becomes a wrapper. The C++ ABI stays in the shim; the
  engine still calls C. Exceptions are caught at the shim boundary (ctor ->
  `nullptr`, scalar -> 0, void -> nothing). `cxxbind.generate` runs everywhere;
  `cxxbind.end_to_end` is Linux-only (compiles the shim with the host `c++`,
  runs the VM with `LD_PRELOAD`, then the hosted AOT binary with
  `LIBRARY_PATH`/`LD_LIBRARY_PATH`) and compares both outputs. A class with a
  `ctor` is constructed with `Class(...)`; a class without one is adopt-only and
  takes `Class(handle, owned)`, which is how a factory, a method or a borrowed
  handle creates it. A factory is an `object` of functions emitted as a map
  (`let Surfaces = { raster: ... };`), and a class return carries `owned`
  (default, raw pointer), `borrow`, `sp` (`sk_sp`/`unique_ptr`, `.release()`) or
  `value` (allocates `new T(result)`). `release "delete"` (the default),
  `"unref"` and `"none"` choose the generated thunk; `close` only releases when
  `owned` is true. A class return needs an adopt-only target, `value` needs
  `release "delete"`, and a ctor with `release "none"` is rejected (exit 65).
  `Class&`/`const Class&` parameters cross as handles and the shim dereferences
  them. `bindings/skia/skia.oskelbind` is the first real descriptor; its shim
  needs a Skia checkout, while `cxxbind.generate` checks generation and
  `oskel -c` on every platform. `bindings/skia/skia_facade.h` keeps the calls
  the descriptor cannot spell: `SkSurfaces::Raster` (the factory moved from
  `SkSurface::MakeRasterN32Premul` at milestone 115), `drawString` (it takes an
  explicit `SkFont`), and the one-pixel and bulk `readPixels` (they take an
  `SkImageInfo`). The generated module is checked in at
  `std/internal/skia.oskl`; `bindings/skia/build.sh` regenerates it and builds
  the shim, and `cxxbind.skia` rejects a descriptor/module drift. The test is
  opt-in through `OSKEL_SKIA_DIR`/`OSKEL_SKIA_LIB`: it compiles the shim against
  a real Skia, then checks drawing, text, the widget display list and the SDL
  window loop on the VM and the hosted AOT binary. The bridge still rejects
  string returns, overload sets, templates, callbacks, default arguments, C++
  enums and `std::` containers.
- `std/ui.oskl` is a widget tree over maps, not a new runtime type:
  `Window`/`Column`/`Row`/`Padding`/`Spacer`/`Text`/`Button`/`Checkbox`/
  `TextField`/`Scroll`/`Image` construct maps, `layout` attaches a frame,
  `commands` returns `rect`/`text`/`focus`/`image`/`clip`/`clipEnd`
  display-list maps and `hitTest` returns the deepest interactive widget. It
  is pure Oskel over the portable primitive surface, so
  `tests/native_build_ui.oskl` and `oskel.build_binary_ui` keep the VM and AOT
  outputs identical. A `Scroll` emits a balanced `clip`/`clipEnd` pair; a
  renderer must save and restore its clip state, and an `Image` carries only
  the source path, so the backend resolves and caches the bitmap.
  `std/ui/window.oskl` is the public presentation entry point: it imports
  `std.internal.skia_window`, which owns the SDL3, Skia and widget backends, so
  `std.ui` itself stays headless and SDL/Skia remain internal. `run` renders,
  bulk-reads, uploads to a streaming `SDL_Texture`, presents, polls events and
  dispatches a left click through `hitTest`; a `maxFrames` bound keeps the
  headless test finite. `docs/ui.md` describes the
  public scope. `layout` keeps a deterministic `0.6 * size` advance for
  headless tests; `layoutWith` takes a renderer measurer and
  `std.internal.skia_window` passes Skia's real font advance, so layout and
  drawing share one metric.
- `oskelp` (the project and package manager, `docs/oskelp.md`) is a third
  standalone executable under `tools/`. It links no engine code and drives
  `oskel`/`oskelc` as child processes; `nm build/oskel | grep oskelp` must stay
  empty. Every packaging format must ship it (`/usr/bin/oskelp`,
  `/usr/local/bin/oskelp`, `{app}\bin\oskelp.exe`). The compiler-side hooks
  are `OSKEL_MODULE_ROOT` and `OSKEL_PACKAGES`, honoured by `resolverFor`: the
  first makes a package's `src/` the module root, the second points at the
  materialised dependency tree, for both engines. `oskelp` generates `oskel.lock`,
  `target/` and `.oskel/deps/`; the last two belong in `.gitignore`, while
  `oskel.lock` is committed. Dependencies are either `path` tables or a
  version requirement string resolved from the **local registry** named by
  `OSKEL_REGISTRY` (`<root>/<name>/<version>/`, holding `oskel.toml` and
  `src/`); a network registry is still BACKLOG §20 work. The semver parser
  accepts an exact version, `^`, `~`, `>=`/`>`/`<=`/`<`/`=`, `*`/`x`
  wildcards and a comma/space-separated conjunction; a prerelease is selected
  only by an exact requirement for it. The lockfile records
  `registry+<name>@<version>` and a normal build prefers that pin while it
  still satisfies the manifest, so `oskelp update [<name>]` is the explicit
  upgrade. The namespace is flat and the resolver does not backtrack: two
  incompatible requirements for one name are an error, not a silent pick.
  `oskelp add` and `oskelp remove` edit `[dependencies]` as text, never by
  rewriting the manifest: comments, blank lines and CRLF survive, a duplicate
  add is a no-op (a new `--version` for the same path updates the entry), and a
  failed add leaves the file untouched because the graph is resolved before
  the write. `add` without `--path` writes a registry requirement; without
  `--version` it takes the highest **release** and writes a caret requirement,
  and a prerelease-only package needs an explicit version. `oskelp outdated`
  reads the lockfile and the registry without writing either and prints the
  highest version still allowed by a direct requirement, plus a note when the
  newest one needs a manifest change. `oskelp update <name> --precise
  <version>` pins one registry version through the resolver's `forced` map:
  the forced branch checks that the version exists and then that it satisfies
  the requirement (so a missing version is not reported as an unsatisfied
  one), and a path dependency is rejected before resolution.
  `remove` refuses an entry that spans multiple lines instead of deleting a
  partial one. `oskelp publish [--registry <dir>]` copies the manifest and
  `src/` into the registry and refuses to overwrite a version or publish a
  package that keeps a path dependency. `oskelp yank <name> --version <v>
  [--undo]` writes or removes `<registry>/<name>/<version>/.yanked`: a fresh
  selection (`add`, `update`, `outdated`) skips a yanked version, but a
  lockfile pin that already names it is still honoured, so withdrawing a
  release does not break an existing build; `--precise` on a yanked version
  fails instead of choosing another. Both directions are idempotent. A
  registry dependency has no `path`,
  so `oskelp tree` must load each child from the **resolution**
  (`ResolvedPackage::dir`), never from `manifest.dir / dependency.path`; the
  latter reads the root manifest again and prints a bogus `(cycle)`.
  `oskelp build` uses
  `oskelc` (falling back to `oskel build`), `oskelp run` uses the VM unless
  `--native` is given, `oskelp test [<filter>]` runs
  `tests/**/*.oskl` (all of them, or those whose path or `@Test` name matches)
  and exits 101 when one fails, `oskelp bench [<filter>]` times
  `benches/**/*.oskl` the same way, and `oskelp metadata` emits the JSON graph
  for tooling without materialising `.oskel/deps`.
  `oskelp build` (and `run --native`) is **cached** in
  `target/.oskelp/<name>/`: the compiler writes the files it read with
  `oskelc --deps-file <file>` (one absolute path per line, the root source
  first, the `std` modules included, deduplicated and in load order) and
  `oskelp` stores a copy of each beside a `manifest` naming the compiler, its
  size and modification time, the target, the mode, the entry and output paths
  and the binary's size. The check compares **contents**, never timestamps: an
  Oskel source is small, and a second-granularity mtime would let an edit that
  keeps the size and lands in the same second serve a stale binary -- the e2e
  case edits `Hello, ` to `Howdy, ` (same length) to pin exactly that. The
  manifest is deleted before the copies are rewritten and written again last,
  so an interrupted store leaves no entry instead of one that describes copies
  it never finished; a missing, unreadable or malformed entry is a rebuild.
  `clean` removes `target/`, and the cache with it. A compiler that answers a
  usage error for `--deps-file` (an older engine named on `$OSKELC`) is retried
  once without it and keeps no entry, and a compiler that cannot be stat'd (a
  bare command name) is never cached: the identity is what makes an entry
  trustworthy. A build that prints
  `built target/<name>` ran the compiler; `up to date target/<name>` did not,
  so the e2e asserts the message, not just the exit code.
  `tests/run_oskelp_case.cmake` drives the real binary through the whole
  workflow, including publish/consume, `add` without
  `--version`, `outdated`, `update --precise`, `yank`/`--undo`, `--locked`, the
  build cache and a `[workspace]`, so a change to the manifest, the lockfile or
  a command must keep that test green. A `[workspace]` root owns one `oskel.lock`,
  `.oskel/deps` and `target/`; `Workspace::root` is a **synthetic** manifest
  (`__oskelp_workspace__`) whose dependencies are the member paths, so the
  existing resolver sees one graph and the members are flagged
  `workspaceMember` to stay out of the lockfile. Path dependencies resolve
  relative to the manifest that declares them (`manifest.dir`), not to the
  workspace root, so a member's `../alpha` is correct as written. `build`,
  `check` and `test` cover every member at the virtual root; `run`, `add`,
  `remove` and `publish` call `selectOneMember` and need `--package`, the
  invoked member, or the only member. A registry requirement that names a
  member is rejected, because the workspace copy is the one the build uses.

## Tooling migration and the front end C ABI

- `include/oskel_frontend_c.h` is ABI version 2 over the C++ front end. It
  exposes `check`, `format`, `complete`, `signature_help`, `hover`,
  `definition`, `prepare_rename`, `rename`, their `_project` cross-file
  variants, `read_stdin` and `version` as opaque
  `oskel_frontend_result` handles whose JSON is read with
  `oskel_frontend_result_json` and released with
  `oskel_frontend_result_free`. Do not return a bare `char *` the caller frees:
  an Oskel `cstring` argument is copied by the FFI thunk, so passing a
  C-owned pointer back to `free` frees a copy. The handle keeps the allocation
  identity in C. `read_stdin` is the one host primitive: it reads exactly the
  requested byte count without iostream buffering, because a JSON-RPC body is
  not newline-terminated.
- `oskel-frontend` (`liboskel-frontend.so`/`.dylib`,
  `oskel-frontend.dll`) is a **shared** library linked from the static
  `oskel_frontend`; it carries the C++ runtime, so a hosted Oskel image can link
  it with `-L <dir> --link-lib oskel-frontend` and stay a plain C-ABI
  consumer. `src/frontend/frontend_c.cpp` is excluded from `oskel_frontend` so
  the compiler does not carry the ABI unused.
- `tests/frontend_c_test.cpp` pins the JSON shape, ownership, navigation
  queries and version; it runs on every platform. The cross-file index is
  `tools/lsp_project.cpp`: it parses the open buffer, resolves each `import`
  with the compiler's `ModuleResolver` and indexes the public names of the
  modules, so definition, hover and rename understand qualified, alias,
  selective and wildcard imports. The resolver helpers (`executablePath`,
  `standardLibraryDir`, `packagesDir`, `resolverFor`) live in
  `src/frontend/module_resolver.cpp`, so the C ABI does not pull `cli.cpp` in
  just to find the standard library.
  `tests/run_frontend_c_spike.cmake` builds `tools/lsp/spike/check.oskl` and
  runs it, and is registered only on x86-64 because the hosted image is
  x86-64. `tools/lsp/src/oskel_lsp/main.oskl` is the Oskel language server:
  it owns JSON-RPC, the document store, capabilities, diagnostics, formatting
  and the dispatch of completion, signature help, hover, definition and rename;
  the language answers
  come from the ABI. The document store advertises incremental sync
  (`change: 2`) and applies every `contentChanges` entry: a range is converted
  from UTF-16 columns to a byte/code-point offset before it is spliced, so an
  emoji before the edit does not shift it. The C++ server and the Oskel image
  share the same session in `tests/lsp_session.py`, including that edit.
  Workspace roots come from `rootUri`/`rootPath`, `initializationOptions` and
  `workspace/didChangeConfiguration` through
  `oskel_frontend_set_project_config`; an empty `moduleRoot`/`packagesDir`
  falls back to the document directory and `$OSKEL_MODULE_ROOT`/`$OSKEL_PACKAGES`.
  `workspace/symbol` scans the same root through
  `oskel_frontend_workspace_symbols`; it parses every `.oskl` file, skips VCS,
  build and dependency directories and caps the answer at 200.
  `textDocument/references` shares the rename resolver through
  `oskel_frontend_references_project`; `includeDeclaration` removes the
  declaration from the answer, and an imported export is searched in its
  defining module as well as the open document. `textDocument/documentSymbol`
  returns the outline through `oskel_frontend_document_symbols`: every
  top-level declaration, private names included, with class/struct/enum
  members as children; `symbolKind` in `lsp_completion.cpp` is the single
  CompletionItemKind -> SymbolKind mapping, shared with `workspace/symbol`.
  `textDocument/documentHighlight` reuses the references resolver through
  `oskel_frontend_document_highlights`; the declaration comes from
  `definition`, not from `prepareRename` (the cursor's own range is the use, so
  that mistake marked the call as a write), and a following assignment
  operator or `++`/`--` is what makes an occurrence a write. `textDocument/foldingRange`
  answers through `oskel_frontend_folding_ranges`: a multi-line brace block
  folds to the line before its closing brace, and consecutive imports fold as
  one `imports` region. It lexes instead of parsing, so a syntax error does not
  disable folding. CMake builds it as `oskel-lsp-oskl` (x86-64 only) and
  `oskel.lsp_oskl` runs the same `tests/lsp_session.py` as the C++ server. On
  those platforms CMake installs the image as `oskel-lsp` beside its private
  `oskel-frontend` library; the image carries an `$ORIGIN` rpath (`@loader_path`
  on macOS), and Windows keeps the DLL in the same `bin`. `oskel.lsp_install`
  runs the session from `cmake --install` output with the library path
  variables unset, so a missing rpath or an unshipped library fails. The Linux,
  Windows and macOS packages ship the pair. The C++ `oskel-lsp` remains the
  fallback on arm64, where the hosted image cannot execute.
- The roadmap, the phase boundaries and the non-goals are in
  `docs/tooling-migration.md`. The rule is one active implementation at a time,
  parity tests before deleting the C++ side, and **no second parser**: a query
  the tool needs is added to the ABI, never answered by a second grammar.

## Commit authorship

The author and the committer of every commit are the repository owner
(`yasmramos <yasmramos95@gmail.com>`). **Never** add AI attribution of any
kind: no `Co-authored-by` trailer for an AI agent, no "Generated by" or
"Created with" line, no AI tool name, and no `openhands` identity. Commits are
made with the owner's name and email only, e.g.
`git -c user.name=yasmramos -c user.email=yasmramos95@gmail.com commit`. This
overrides any default agent commit convention.

---

## Delivery order: the AOT backend first, the VM second

`oskel` (the VM) is the engine you develop against, and its output is the
reference every parity fixture compares with -- but it is **not** where a
feature starts. A new feature is written in the **AOT backend first**, and only
then in the VM. Never the other way round.

- The AOT backend is what a user ships and the destination with the hard
  constraints: no host, no collector, a bump arena, no C library in freestanding
  mode, and byte-for-byte parity with the VM. A design that survives there is
  expressible in the value model; a design that only works in the VM has not
  met the constraints that matter.
- Writing it there first is also what keeps the lowered half from becoming an
  afterthought. "The VM already works, port it later" is exactly how a feature
  reaches `main` with its AOT half missing, refused at build time, or
  mis-compiled for the shapes the corpus does not cover.
- The VM still lands **in the same change**, and it is the reference for
  observable behaviour: the parity fixtures run both engines over one source
  (`tests/build_binary.cmake`), so the VM's output is what says the feature is
  correct. "AOT first" orders the work; it does not make the VM optional.

Concretely:

1. Design against the lowering first: which opcodes, which runtime helpers, what
   the arena does, which runtime-error text (the VM's, from
   `include/native/messages.h`), and how the shape is refused when the backend
   cannot express it -- exit 65 with a dedicated message, never a mis-compiled
   image.
2. Write the AOT half and its fixture (a `tests/native_build_*.oskl` on the
   `oskel_aot_parity_fixtures` list).
3. Write the VM half and compare the two outputs byte for byte. A VM that
   disagrees with the image is the bug to fix, not the acceptance criterion to
   relax.
4. WebAssembly, the arm64 lowering and the JIT come after, in the order the
   feature reaches them.

A feature that is genuinely VM-only -- the cycle collector, the JIT, an FFI
trampoline, behaviour only `pcall` can observe with no image equivalent -- is
the exception, and the checklist below says so and `docs/BACKLOG.md` §6 records
the gap. A feature that exists only in the VM without that entry is unfinished;
one that exists only in the AOT is a bug.

Do not prototype in the VM and plan to port. Do not write the AOT half by
copying what the VM happened to do either: the VM is allowed shortcuts (the
collector, exceptions, C library calls) that the image does not have.

PHASE 14.15 through 14.17 are the reference for this order: each one changed
the AOT lowering first, left the VM implementation untouched because the
observable behaviour did not change, and proved the result with the parity
fixtures and the VM's own output.

## Mandatory checklist for every new feature

Before writing **a single line of code**, the agent must answer and show the
user:

- Do I need a new token in the lexer? → which one
- Do I need a new node in the AST? → which one
- Do I need a new rule in the parser? → which one
- Do I need a new opcode in the bytecode? → which one
- Does the opcode map to 1:1 or 1:2 ASM instructions? → yes/no (if 1:3+, redesign)
- Do I need new logic in the VM? → which one
- Do I need new logic in the compiler? → which one
- Does the feature need AOT support, or is it VM-only? → the AOT backend
  (PHASE 7) is a first-class target and it comes **first**: write the lowering
  before the VM (`Delivery order`, above). A VM-only feature names its reason.
- Which platforms and backends does this touch? → Linux, Windows and macOS;
  the VM, the AOT backend and WebAssembly where they apply; the VS Code
  grammar and snippets for syntax; every packaging format. A feature that
  reaches only some of them is unfinished.

Without this checklist complete and approved, **do not proceed to code**.

### VM/AOT parity is part of every feature

Every new feature lands in the **VM and the AOT backend in the same change**.
The development engine (`oskel`) and a compiled binary (`oskel build`) are two
front ends of one language; a feature that works only in the VM is unfinished,
and a feature that works only in AOT is a bug. Within that change the lowering
is written **first** and the VM second (`Delivery order`, above): the VM is the
reference for behaviour, not the starting point. Concretely:

- A new opcode, builtin or standard-library entry is lowered by the AOT backend
  in the same commit (or, when the backend genuinely cannot support it yet, it
  must **fail cleanly** with a dedicated message and exit 65 — never emit a
  mis-compiled binary and never silently diverge).
- A new standard-library module is written over the portable primitive surface
  so it runs identically on both, unless it deliberately needs a VM-only
  builtin; in that case the gap is recorded in `docs/BACKLOG.md` §6 and the
  module avoids it.
- `std.net` is the network *text* surface -- IPv4 as an `int`, IPv6 as eight
  groups, CIDR, `host:port`, RFC 1918 classification and `defaultPort` -- and
  deliberately carries no socket, DNS or HTTP/TLS (BACKLOG §6 item 40): a socket
  is `extern "C"`, hosted only, and could not be tested against the real
  network in CI. `std.url` owns the RFC 3986 half and imports `std.net` one way
  for its `hostPort`/`defaultPort` bridge (a reverse import would be a cycle),
  so the two compose instead of one growing the other's tables. The fixture
  (`tests/native_build_net.oskl`) rides the `std_module` foreach in
  `CMakeLists.txt`, which registers it for AOT and WebAssembly in one place.
- `std.http` is the HTTP/1.1 *message* surface: `Request`/`Response` classes
  (`std/http/Request.oskl`, `std/http/Response.oskl`), `message` (parsing),
  `status` (reason phrases and the class predicates), `headers` (the
  case-insensitive `{name, value}` list the classes store) and `target` (the
  four request-target forms of RFC 9112 §3.2), with `std/http.oskl` the facade.
  The target classification lives in `target.oskl` because both the builder and
  the parser need it: the builder panics with the message the parser returns as
  `{ok, value, error}`, so `tryParseRequest`/`tryParseResponse` stay total and
  never leak a panic out of a `try` call. `text()` frames the body it carries --
  it adds `Content-Length` from the body's **byte** length (`std.bytes.byteLength`,
  never `len`, which counts code points) when the block declares neither it nor
  `Transfer-Encoding` -- so a message that arrived without framing gains one
  when it is written back; `parseRequest` itself never adds a field of its own
  (the trailers a chunked peer sent are fields of the message and are kept).
  A `Transfer-Encoding` whose final coding is `chunked` is decoded inside
  `tryParseRequest`/`tryParseResponse`: the chunk sizes are hexadecimal **byte**
  counts walked over `std.bytes.fromString`, an `;extension` is ignored, the
  trailers become ordinary fields, `Trailer` and any `Content-Length` are
  dropped, and the `Transfer-Encoding` keeps the codings in front of `chunked`
  (`gzip, chunked` leaves `gzip`). A malformed size, a truncated chunk, a
  missing CRLF or an invalid trailer is an error the `try` forms return. An IPv6
  authority is bracketed even without a port (`Host: [::1]`), which is why
  `Request.authority()` does not simply forward to `std.net.joinHostPort` (that
  brackets only the form carrying a port). Like `std.net` it opens no socket,
  and the TLS half stays BACKLOG §6 item 40; the fixture
  (`tests/native_build_http.oskl`) is registered through the same `std_module`
  foreach, and the VM-only `pcall` block stays in `tests/85_std_http.oskl`.
- `std.internal.net` is the socket binding: `extern "C"` over the host surface
  with a `sockaddr_in` assembled through the pointer builtins, so no struct
  crosses the FFI boundary. Linux and macOS load the POSIX file (`net.oskl`:
  `socket`/`bind`/`listen`/`accept`/`connect`/`send`/`recv`/`getsockname`/
  `shutdown`/`close`); a Windows destination loads `net.windows.oskl`, the
  Winsock variant (`WSAStartup` at module load, a 64-bit `SOCKET`, `int`
  lengths and `closesocket`). The helpers work in **bytes**: `sendAll` walks a
  `std.mem.Buffer` and counts UTF-8 bytes, and `recvExact`/`recvSome`/
  `recvUntilClose` collect the byte values and decode them with
  `std.bytes.toString`, so a multibyte payload round-trips; a stream that is
  not valid UTF-8 is a runtime error naming the helper. The old `chr`-per-byte
  build re-encoded `C3 A9` as `"Ã©"` and made every non-ASCII body wrong. The
  resolver chooses it by target, not by a
  symbol name, so the compiler still says *by module* what the destination
  needs: `std.internal.net` is recorded as a host requirement in `cli.cpp`
  (and as `kOskcNeedsSockets` in a `.oskc` header), so a freestanding or
  WebAssembly destination reports "requires a hosted binary" / "is unavailable
  on WebAssembly" instead of whichever symbol the lowerer reaches first. The
  gate lives in `emitNativeImage`, the mode is **not** switched automatically
  (unlike `std.ui`), and the refusals are
  `oskel.build_net_{freestanding,wasm}_error`, with
  `oskelc.oskc_net_requirement` proving the image records and applies the bit.
  `tests/native_build_net_freestanding.oskl` is the shared input and stays out
  of the script glob. `std.internal.net_async` parks in the same wait hook:
  `poll(2)` on Linux/macOS and `WSAPoll` on Windows, so it runs on all three
  hosted platforms; only freestanding and WebAssembly refuse it.
- A module may carry **platform variants**: `ModuleResolver` tries
  `<stem>.<platform>.oskl` before `<stem>.oskl`, with the host name for the VM
  (`hostPlatformName()`, the same spelling `platform()` reports) and the target
  OS for `oskel build` (`platformNameForTarget`). The module keeps the import
  path as its name, so `import std.internal.net` is `std.internal.net` on every
  target and the host requirements cannot miss the variant.
  `std/internal/net.windows.oskl` is the first user. `oskelc -c` resolves for
  the host, so a `.oskc` compiled on one platform carries that platform's
  binding; building it for another target needs the source path (or a host
  whose platform matches the destination).
- `std.http.client` is the *transport* half and lives in its own module
  (`std/http/client.oskl`) so `std.http` never opens a socket: importing
  `std.http.client` loads `std.internal.net`, which is what makes the program a
  host program, and the refusal above is inherited without a second gate
  (`oskel.build_http_client_{freestanding,wasm,windows}_error` and
  `oskelc.oskc_http_client_requirement` pin that the public module propagates
  it, on the source and the `.oskc` path). Framing is `Connection: close` -- the reply is
  read until the peer closes -- which is what makes `recvUntilClose(fd, limit,
  who)` in the binding take the caller's name: its diagnostics say
  `std.http.client.receive: the reply exceeds N bytes`, not the binding's. A
  failed `recv` is a panic there rather than a short read, because a caller that
  framed the message by EOF cannot tell a truncated body from a complete one. A
  chunked reply is decoded by `tryParseResponse`, so the `Response` body is the
  payload and the trailers are ordinary fields; `receive` returns UTF-8 text,
  not raw bytes. The building blocks (`open`/`sendRequest`/`receive`/`readResponse`/`close`)
  exist because `request`/`get` block until the peer answers: one thread cannot
  play both ends, so `tests/132_http_client.oskl` interleaves the server side
  (VM and hosted AOT parity) while `tests/133_http_client_roundtrip.oskl` puts
  the server in a `std.thread` worker and covers the composed path (VM only,
  because `std.thread` is). `host` is resolved with `getaddrinfo`
  (`std.internal.net.resolveIPv4`), and there is no TLS: the scheme is `http`.
- The tests prove the parity: an AOT fixture (`tests/native_build_*.oskl`,
  built and run by `tests/build_binary.cmake`) compares the compiled output with
  the VM byte for byte, so a divergence cannot ship silently. The harness passes
  the same `-DOSKEL_ARGS` vector to both runs, so a fixture can assert `args()`
  content rather than only its shape -- one element with a space in it is the
  case that catches a naive tokeniser.
- Known VM/AOT divergences live in `docs/BACKLOG.md` §6 and shrink over time;
  do not add a new one without an entry and a reason.

When the feature does break AOT parity, the same change must add the AOT
support (or the clean failure and its fixture). Leaving it for later is not an
option.

### Platform parity is part of every feature

"Supported" means every platform the project ships on, not the machine the
feature was written on. A feature is finished only when it is implemented and
tested on Linux, Windows and macOS, on every engine and backend it applies to
(the VM, AOT freestanding/hosted, WebAssembly), and in every artifact that
exposes it: the CLI, `oskelc`, `bindgen`, the VS Code grammar and snippets, and
the installers. A feature that works only on the author's platform is a bug,
not a partial delivery; do not merge it and plan to port it later.

- The CI matrix must build and test the feature on each platform. A test that
  is skipped because the runner lacks a dependency is not coverage: install the
  dependency on the runner or add a platform-independent fixture that exercises
  the same code path.
- A platform-specific code path (a Windows API, a macOS framework, a Linux
  syscall) gets a test on that platform in the same change. "It compiles
  elsewhere" is not evidence that it works there.
- If a target genuinely cannot host the capability, the feature must **fail
  cleanly** there with a dedicated message and the documented exit code, and a
  fixture must pin that failure. It must never be silently absent or fall back
  to different semantics.
- Record every such gap in `docs/BACKLOG.md` §6 with the reason and the
  platform. Do not leave a platform quietly behind.
- Adding a platform to the matrix means adding its real compiler and the
  fixtures it can run; a matrix entry that only compiles while every execution
  test skips does not make the feature portable.

---

## Agent response style

- ✅ Explain the **concept** before the code.
- ✅ Show the **complete** modified files (not fragments).
- ✅ Include a test `.oskl` program with every new feature.
- ✅ Point out what **NOT** to do and why (avoid Java's mistake).
- ✅ Warn when a decision affects the future design (native compilation).
- ❌ Do not add unrequested features (avoid scope creep).
- ❌ Do not propose solutions outside the current phases.
- ❌ Do not add an AI-attribution footer (or any "created by an AI agent"
  note) to a pull request, its title or its description. The PR is authored
  under the user's name and stays plain: no `Co-authored-by` trailer in
  commits and no attribution line in the PR body either.
- ❌ Some PR tools append such a footer automatically after `create_pr`. Treat
  that as a bug, not as the PR body: **read the PR back and strip the footer**
  (the trailing `---`, the "created by an AI agent" line and the "click here
  to continue refining" line) before considering the PR done. A PR is not
  finished until its body ends on the real content.

---

## Commands the agent must recognize

| User command | Agent action |
|---------------------|-------------------|
| `start` | Begin PHASE 1: show the complete `bytecode.h` and wait for approval |
| `phase N done` | Verify, update the status, propose PHASE N+1 |
| `add <feature>` | Apply the 7-point checklist, then code |
| `review <file>` | Verify against the bytecode rules, point out violations |
| `status` | Show a summary of the phases and the checklist |
| `summary` | Summarize what was done in the session and update the status |

---

## Reference resources

- *Crafting Interpreters* (Robert Nystrom) — fundamentals
- *The Implementation of Lua 5.0* — register VM design
- LuaJIT source code (Mike Pall) — performance reference
- System V ABI AMD64 — calling convention (PHASE 7)
- AXL documentation — arena allocator and low-level utilities
- Cosmopolitan Libc — multi-platform CLI (optional)

---

## First task

When the user types **`start`**, the agent must:

1. Confirm the design of `include/bytecode.h` with the minimum opcodes.
2. Show the **complete file**.
3. Explain why each opcode maps to 1:1 or 1:2 ASM (or 1 call).
4. Wait for **explicit approval** before moving on to the next phase.
