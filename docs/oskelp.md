# oskelp — the project and package manager

`oskelp` is the Cargo of Oskel. It owns the project: a manifest, a lockfile,
dependency resolution, scaffolding and the build/run/test workflow. It is a
standalone executable, like `bindgen`: it links no engine code and drives
`oskel` (the development VM) and `oskelc` (the host compiler) as child
processes. The language, the bytecode, the VM and the AOT backend are untouched.

```text
oskelp new <dir>        scaffold a project
oskelp init [dir]       add a manifest to an existing directory
oskelp add <name>       add a dependency (latest release without --version)
oskelp remove <name>    remove a dependency from the manifest
oskelp publish          copy the package into the local registry
oskelp yank <name>      hide a published version from new selections
oskelp update [<name>]  move the lockfile to newer registry versions
oskelp outdated         show the registry updates that are available
oskelp build            compile the entry point to target/<name>
oskelp run              run the entry point on the VM (--native: build and run)
oskelp check            compile without running
oskelp test [<filter>]  run the tests under tests/
oskelp bench [<filter>] time the programs under benches/
oskelp metadata         print the project graph as JSON
oskelp clean            remove target/ and .oskel/
oskelp tree             print the dependency tree
```

## Why a separate binary

`oskel` is the development engine and `oskelc` is the compiler; `oskelp` is the
project layer on top, exactly as `cargo` sits on `rustc`. Keeping it separate
means the engine carries no manifest, filesystem-layout or dependency policy,
`oskelc` stays a pure compiler, and the tool can be built and shipped on its
own. The sources live in `tools/`, outside the three `src/` globs, so `oskelp`
never ends up inside the engine.

## Project layout

```text
hello/
  oskel.toml                 the manifest
  oskel.lock                 the lockfile (generated, commit it)
  src/
    hello/
      main.oskl              the entry point
      greeting.oskl          another module of the same package
  tests/
    smoke.oskl               a test
  benches/
    arrays.oskl              a benchmark
  target/
    hello                    the native binary (generated)
  .oskel/
    deps/                    dependencies (generated)
      utils/
        text.oskl
  .gitignore                 /target and /.oskel
```

A workspace keeps one of those layouts per member and moves the generated
directories to the root:

```text
workspace/
  oskel.toml                 [workspace] members = ["alpha", "beta"]
  oskel.lock                 one lockfile for every member
  alpha/
    oskel.toml
    src/alpha/
  beta/
    oskel.toml
    src/beta/
  target/                    one target/ for every member
  .oskel/deps/               one dependency tree for every member
```

Every package lives under `src/<package>/`, and every import is qualified:

```oskel
import hello.greeting;          // src/hello/greeting.oskl
import { message } from hello.greeting;
import utils.text;              // .oskel/deps/utils/text.oskl
import std.math;                // the standard library
```

`oskelp` runs the compiler with `OSKEL_MODULE_ROOT=<project>/src` and
`OSKEL_PACKAGES=<project>/.oskel/deps`, so the two lookups agree on every
engine.

## Workspaces

A manifest may declare members instead of (or in addition to) its own package:

```toml
[workspace]
members = ["alpha", "beta"]
```

The directory that holds this manifest owns one `oskel.lock`, one
`.oskel/deps` and one `target/`; each member keeps its own `oskel.toml` and
`src/<member>/`. A member may depend on another member with a path dependency
(`alpha = { path = "../alpha" }`). A registry requirement that names a member
is rejected: the workspace copy is the one the build uses.

- At a virtual workspace root (no `[package]`), `build`, `check`, `test` and
  `bench` cover every member. Inside a member they cover that member, and
  `--package <name>` (`-p <name>`) selects a named one.
- `metadata` always describes the whole workspace; `--package` narrows the
  package list to one member and its dependency closure, and `--no-deps`
  skips resolution.
- `run`, `add`, `remove` and `publish` need exactly one member. They use
  `--package`, then the member the command was invoked from, then the only
  member; an ambiguous virtual root asks for `--package` instead of picking
  one arbitrarily.
- `update` and `outdated` always operate on the whole workspace graph.
- `clean` removes the workspace `target/` and `.oskel/`.
- A root manifest that has both `[package]` and `[workspace]` is itself a
  member and the default target; `-p <member>` selects another one.
- A member cannot itself be a workspace. Duplicate member names and missing
  member manifests are rejected when the workspace loads.

## The manifest: `oskel.toml`

```toml
[package]
name = "hello"
version = "0.1.0"
entry = "src/hello/main.oskl"
authors = ["Ada <ada@example.com>"]

[dependencies]
utils = { path = "../utils" }
text = "^1.0.0"
```

| Key | Required | Meaning |
|-----|----------|---------|
| `package.name` | yes | A valid Oskel identifier; it is the import prefix. |
| `package.version` | yes | `major.minor.patch`, with an optional `-suffix` or `+build`. |
| `package.entry` | no | Defaults to `src/<name>/main.oskl`. |
| `package.authors` | no | An array of strings. |
| `dependencies.<name>` | — | `{ path = "..." }`, optionally `version = "..."`, or a version requirement string. |
| `annotations.processors` | no | Programs run over the project's annotation model before every command that compiles. |
| `annotations.output` | no | Where the processors write generated modules; defaults to `src/generated`. |

The parser is a deliberately small TOML subset: comments, `[section]` and
`[section.sub]` headers, basic strings with the usual escapes, integers,
booleans, arrays and inline tables. A string dependency
(`utils = "^1.2.3"`) is a registry dependency, resolved from
`$OSKEL_REGISTRY`; see below. An unknown key or section is a warning, not
an error, so a manifest written for a later version still loads.

## Dependencies

A path dependency is resolved relative to the manifest that declares it, and
the whole graph is resolved recursively:

- The dependency's own `oskel.toml` must name the same package as the key
  (`utils = { path = "../utils" }` needs `name = "utils"`).
- A `version` in the dependency table must equal the dependency's version
  exactly.
- The graph must be acyclic; a cycle is reported with its path
  (`a -> b -> a`).
- The package namespace is **flat**: one version of a package name per graph.
  Two different locations for the same name are an error, not a silent pick.
- Every dependency must have `src/<its-name>/`; its modules are copied to
  `.oskel/deps/<its-name>/` before the compiler runs.

`oskelp add utils --path ../utils` writes the dependency into
`[dependencies]`, then refreshes `oskel.lock` and `.oskel/deps` in the same
step; `oskelp remove utils` reverses it. `--path` is resolved against the
current directory and stored relative to the manifest, so the same command
works from the project root or through `--manifest-path`. The editor preserves
comments and line endings, refuses a multi-line entry it cannot delete safely,
and validates the dependency's manifest (its name, and `--version` when given)
before writing anything: a failed `add` leaves `oskel.toml` untouched. Adding
a dependency that is already present is a no-op; passing a different
`--version` for the same path updates the entry.

Without `--path`, `--version` names a **registry requirement**:
`oskelp add utils --version "^0.1.0"` writes `utils = "^0.1.0"`, resolves it
from `$OSKEL_REGISTRY` and refreshes the lockfile and `.oskel/deps`. A
registry add needs a name (there is no path manifest to derive it from); an
unsatisfiable requirement fails before the manifest is written. When
`--version` is omitted, `add` reads the registry, takes the highest
**release** and writes a caret requirement (`^0.2.0`). A package that has only
prereleases is not picked implicitly: pass the exact prerelease version
(`--version 0.2.0-beta.1`), because a caret requirement over a prerelease is
ambiguous.

`.oskel/deps` is regenerated on every build, so a dependency that changes on
disk is picked up. It is generated output and belongs in `.gitignore`.

### Registry dependencies

A network registry needs HTTP/TLS, which the project does not carry, and
delegating to `curl`/`git` adds a platform and supply-chain dependency. The
first step is a **local registry directory** named by `$OSKEL_REGISTRY`; a
network one stays a separate decision.

The layout is the same tree `oskelp publish` writes:

```text
$OSKEL_REGISTRY/
  utils/
    0.1.0/
      oskel.toml
      src/utils/text.oskl
    0.2.0/
      oskel.toml
      src/utils/text.oskl
```

A dependency declared as a string is resolved by:

- Reading the requirement: an exact version, `^`, `~`, `>=`, `>`, `<=`, `<`,
  `=`, `*`/`x` wildcards, and a comma- or space-separated conjunction of
  those (`>=1.0.0 <2.0.0`). A prerelease is selected only by an exact
  requirement for it (`1.2.3-beta.1`), never by a range.
- Listing `<registry>/<name>/<version>/` and keeping the highest version that
  satisfies the requirement.
- Preferring the version in `oskel.lock` when it still satisfies the
  requirement and still exists. A normal build therefore **does not** upgrade
  a registry dependency; `oskelp update` moves the pin.
- Loading the entry's `oskel.toml` and checking that it names the dependency
  and the directory version.

The registry is a flat namespace, like the rest of the graph: one version per
package name. If two parents require incompatible versions, the resolver
reports the version it already selected and the requirement that rejects it;
it does not backtrack to a lower version. Publish a compatible version, or
relax the requirements.

`oskelp publish` copies `oskel.toml` and `src/` into
`<registry>/<name>/<version>/`, refusing to overwrite an existing version. A
package with a **path** dependency cannot be published: the consumer would
resolve that path relative to the registry copy. Publish the dependency and
depend on its version first. A package that depends on itself is refused too.

`oskelp yank` writes `<registry>/<name>/<version>/.yanked`, which hides that
version from every new selection: `add`, `update` and `outdated` ignore it. The
files are not deleted, and a lockfile that already pins the yanked version keeps
building, so withdrawing a release does not break an existing project. A
`--precise <version>` that names a yanked version fails instead of silently
choosing another one. `--undo` removes the marker; both directions are
idempotent, so repeating the command is safe.

`oskelp update` re-resolves without the pin for the named package, or for
every package when no name is given, writes `oskel.lock` and refreshes
`.oskel/deps`. It prints `updated utils 0.1.0 -> 0.2.0` (or
`everything is up to date`). A named package must be a direct dependency or
already present in the lockfile. `--precise <version>` pins that package to
exactly one published registry version (a downgrade inside the requirement is
allowed) and fails when the version is missing, is not a registry dependency,
or falls outside the manifest requirement; it never silently falls back to
another version. `oskelp outdated` reads the lockfile, compares each registry
package with the registry, and prints the highest version still allowed by a
direct requirement plus a note when a newer version needs a manifest change:

```text
utils 0.2.0 -> 0.2.1 (^0.2.0); latest 0.3.0 needs a new requirement
```

It exits `0` whether or not updates exist; a script that wants to fail on an
outdated lock should inspect the output.

## The lockfile: `oskel.lock`

`oskelp build`, `run`, `check`, `test`, `add`, `remove` and `update` write
the lockfile when it is missing or stale:

```toml
# Generated by oskelp. Do not edit by hand.
version = 1

[packages.utils]
version = "0.1.0"
source = "path+../utils"

[packages.text]
version = "1.0.0"
source = "registry+text@1.0.0"
```

Commit it. A `registry+<name>@<version>` source pins the registry version: a
build reuses it while it still satisfies the manifest, and `oskelp update`
moves it. `--locked` makes the commands refuse to change the lockfile: a
missing entry, a version drift, a moved path, a changed registry source or an
entry the manifest no longer needs fails with the exact reason. `--locked`
never writes the lockfile.

## The build cache

`oskelp build` (and `run --native`) does not recompile a program that has not
changed. The compiler writes the files it read (`oskelc --deps-file`): the root
source, every module the program imports and every standard library module those
pull in. `oskelp` keeps a copy of each of them beside the binary, in
`target/.oskelp/<name>/`, together with the entry that describes the build:
the compiler binary, its size and modification time, the target, the mode, the
entry path, the output path and the size of the binary it wrote.

A build is skipped when all of that still matches. It prints

```text
up to date target/hello
```

instead of `built target/hello`. Anything else rebuilds: an edited source, an
edited dependency, an edited `std` module, a different `--target` or `--mode`,
a newer compiler, or a missing binary. `oskelp clean` removes `target/`, and the
cache with it, so it is the way to force a rebuild.

The comparison is on **contents**, not on modification times. An Oskel source is
small enough to compare byte for byte, and a timestamp has one-second
granularity: an edit that keeps the file's size and lands in the same second as
the previous build would pass a timestamp check and leave a stale binary. Two
consequences are worth knowing:

- touching a file without changing it is a cache hit, not a rebuild;
- a `git checkout` that rewrites the same contents keeps the cache valid.

The standard library is covered like any other input, because the compiler lists
the `std` modules it loaded. Rebuilding the engine itself invalidates the cache
too: the compiler's size and modification time are part of the entry.

The cache never decides whether a build succeeds: a program that does not
compile has no entry, so the next build compiles it again and reports the error.

`--deps-file` is part of the compiler's command line, so the `oskelc` (or
`oskel`) that `oskelp` drives has to accept it. Against an older engine the
build answers a usage error, and `oskelp` builds once without the list instead
of failing; no entry is kept, so such a project always rebuilds. The compiler
and the project manager ship together, so this only affects a hand-installed
engine.

## Annotation processing

A user `@interface` is compile-time metadata: the compiler validates every use
and then erases it, so no run time can read it. A project that wants code out
of those annotations declares a processor, and `oskelp` hands it the model the
compiler produced:

```toml
[annotations]
processors = ["processors/routes.oskl"]
output = "src/generated"
```

Before every command that compiles (`build`, `run`, `check`, `test`, `bench`)
`oskelp` does the following, per package:

1. clears `output`, which belongs to the processors;
2. runs `oskel --annotations-json` once per module under `src/`, writing one
   model per file into `target/annotations/` (`src/app/routes.oskl` becomes
   `target/annotations/app/routes.json`);
3. merges them into `target/annotations/annotations.json`, a document with
   `formatVersion`, `package` and `modules` (each module's own model, verbatim);
4. runs each processor in order, with the same `OSKEL_MODULE_ROOT` and
   `OSKEL_PACKAGES` the compiler gets, and fails the command if one exits
   non-zero.

A processor is an ordinary Oskel program -- top-level code, not a `main`
function -- that receives two arguments:

```oskel
let argv = args();   // argv[0]: the model, argv[1]: the output directory
```

It reads the JSON with `std.json` and writes the modules it generates into
`argv[1]`. Because `output` lives under `src/`, those modules are ordinary
modules of the package: with the default, `src/generated/routes.oskl` is
imported as `import generated.routes;`. A module file name in PascalCase is a
class module and must export exactly one public name, so a generated namespace
module uses a lowercase name.

A package that another package imports must generate **inside `src/<name>/`**
(`output = "src/annlib/generated"`): a dependency exposes exactly its own
`src/<name>/` directory, materialised as `.oskel/deps/<name>/`, so a module
outside it never reaches a consumer. The default suits an application, whose
modules no one imports. `oskelp publish` runs the processors before copying, so
the published `src/` carries current generated modules, and it ships the
processor files with them, so the published package still builds on its own; a
processor outside the package directory cannot travel and is refused.

The query is available on its own, which is how a processor is debugged:

```sh
oskelp annotations                # the merged document on stdout
oskelp annotations --output m.json
oskelp annotations --package beta
```

Nothing is generated when the section is absent, so a project that does not use
annotations behaves exactly as before. The output directory must be strictly
inside `src/`: it is the only module root, so a generated module anywhere else
could not be imported, and a value naming `src/` itself would be deleted
wholesale by the refresh. There is one processing round per invocation: a
generated module's own annotations are visible on the next command, not during
the same one.

## Commands

Every project command -- `build`, `run`, `check`, `test`, `bench`, `metadata`,
`clean` and `tree` -- accepts `--locked`, `--package`, `--target`, `--mode` and
`--manifest-path`, and each uses only what it needs: `check`, `clean`, `tree` and
`metadata` ignore `--target` and `--mode`, so one command line can be reused
across commands. An option a command does not accept at all is an unknown
option.

### `oskelp new <dir>`

Creates the layout above: a manifest, `src/<name>/main.oskl`, a
`src/<name>/greeting.oskl`, a `tests/smoke.oskl` and `.gitignore`. The package
name comes from the directory: `-`, `.` and space become `_`, other invalid
characters are dropped, and a result that starts with a digit is rejected
(pass `--name` to choose one). `--vcs git` runs `git init`.

### `oskelp init [dir]`

Adds the same layout to an existing directory. It refuses to overwrite an
existing `oskel.toml` and leaves existing source files alone. It takes the same
`--name` and `--vcs git` as `new`, and the name otherwise comes from the
directory.

### `oskelp add <name> --path <path> [--version <v>] [--package <name>]`

### `oskelp add <name> [--version <requirement>] [--package <name>]`

Adds a dependency to `[dependencies]`, creating the section when the manifest
has none. With `--path`, the name may be omitted
(`oskelp add --path ../utils`) and is then read from the dependency's
`oskel.toml`; `--version` asserts the dependency's exact version. Without
`--path`, `--version` is a registry requirement (`^0.1.0`, `~1.2.3`,
`>=1.0.0 <2.0.0`, `1.2.*`, …) and the package is resolved from
`$OSKEL_REGISTRY`. Without `--version`, the latest published release becomes
the requirement (`utils = "^0.2.0"`); a prerelease-only package needs an
explicit version. Adding a registry dependency that is already present
refreshes its requirement to the latest release, as `cargo add` does. The
command resolves the new graph before it writes, then
refreshes `oskel.lock` and `.oskel/deps`; a name mismatch, a self-dependency,
a cycle, a missing manifest or an unsatisfiable requirement fails without
touching `oskel.toml`. In a workspace, `--package <name>` chooses the member
to edit; without it the command uses the member it runs in, or the only
member, and asks for `--package` when the root has several.

### `oskelp remove <name> [--package <name>]`

Removes the dependency from `[dependencies]` and refreshes `oskel.lock` and
`.oskel/deps`. It refuses a dependency that is not declared, and refuses to
delete an entry that spans multiple lines (edit that one by hand). A package
still required transitively by another dependency stays in the lockfile.
`--package` selects a workspace member exactly as it does for `add`.

### `oskelp publish [--registry <dir>] [--package <name>]`

Copies `oskel.toml` and `src/` to
`<registry>/<name>/<version>/`, where `<registry>` is `--registry` or
`$OSKEL_REGISTRY`. It refuses an existing version (versions are immutable), a
package with a path dependency, a package that depends on itself, and a
missing entry or `src/<name>/` directory. The registry directory is created
on demand. In a workspace, `--package` selects the member to publish.

A package with annotation processors is processed before it is copied, so the
published `src/` carries the generated modules a consumer imports, and the
processor files are copied beside them (see
[Annotation processing](#annotation-processing)).

### `oskelp update [<name>] [--precise <version>]`

Re-resolves the graph without the lockfile pin for `<name>`, or without any
pin when no name is given, then rewrites `oskel.lock` and refreshes
`.oskel/deps`. It prints each change (`updated utils 0.1.0 -> 0.2.0`) or
`everything is up to date`. `<name>` must be a direct dependency or already
present in the lockfile. `--precise <version>` requires `<name>` and pins it
to exactly that published registry version; the version must exist and satisfy
the manifest requirement, and a path dependency is rejected because it has no
registry version. `--precise` never falls back to another version, so a typo
or an out-of-range version fails instead of silently picking the newest one.
In a workspace, `update` rewrites the one root `oskel.lock` and accepts a
name declared by any member; `--precise` still rejects a path dependency,
including a workspace member.

### `oskelp outdated [--manifest-path <file>]`

Compares the lockfile with `$OSKEL_REGISTRY` and prints every registry
dependency that can move. A direct dependency shows the highest version still
allowed by its requirement, plus the newest version when that one needs a
manifest change:

```text
utils 0.2.0 -> 0.2.1 (^0.2.0); latest 0.3.0 needs a new requirement
helper 1.0.0 -> 1.1.0
```

A transitive dependency has no requirement in the root manifest, so it shows
the registry's latest version. When everything is current it prints
`All registry dependencies are up to date.` The command only reads the
manifest and the registry; it does not write the lockfile. It exits `0` in
both cases. In a workspace it reports the whole graph; a direct requirement
comes from the member that declares it (distinct requirements are listed
together).

### `oskelp yank <name> --version <version> [--undo] [--registry <dir>]`

Writes or removes a `.yanked` marker in `<registry>/<name>/<version>/`. A
yanked version is skipped by `add`, `update` and `outdated`, while an existing
lockfile pin keeps working; `update --precise` that names a yanked version
fails instead of silently choosing another.

### `oskelp build [--target <name>] [--mode <name>] [--locked] [--package <name>]`

Resolves the graph, writes or checks the lockfile, materialises
`.oskel/deps`, and runs `oskelc` on the entry point. The binary is
`target/<name>` (`target/<name>.exe` for a Windows target). `--target` and
`--mode` are passed through to the compiler; see `oskelc`'s flags.

If `oskelc` is not installed, `oskelp` falls back to `oskel build`, which starts
`oskelc` with the same arguments (so `$OSKELC` names the compiler either way).
At a virtual workspace root it builds every member into the shared `target/`;
`--package` narrows it to one.

A build whose inputs did not change is not run again: it prints
`up to date target/<name>` instead of `built target/<name>`. See
[the build cache](#the-build-cache).

### `oskelp run [--native] [--target <name>] [--mode <name>] [--locked] [--package <name>] [-- <args>...]`

Runs the entry point on the VM (`oskel`), which is the fast development loop.
`--native` builds first and runs the native binary. Arguments after `--` are
passed to the program. In a workspace it needs one member: `--package`, the
member it runs in, or the only member.

### `oskelp check [--locked] [--package <name>]`

Runs `oskel -c` on the entry point, so syntax, type and import errors are
reported without executing anything. At a virtual workspace root it checks
every member.

### `oskelp test [<filter>] [--native] [--target <name>] [--mode <name>] [--locked] [--package <name>]`

Runs every `.oskl` file under `tests/`, recursively, in sorted order. A file
that declares `@Test` functions is a **test module**: each function is one test,
run in its own process, so a panic in one test does not stop the others and the
file's top-level setup is re-run for every test. A file without `@Test`
functions keeps the original whole-program contract: it passes when its process
exits with `0`.

```oskel
// tests/smoke.oskl
import { message } from hello.greeting;

@Test
fn greets() {
  let text = message("test");
  if (text != "Hello, test!") {
    panic("expected 'Hello, test!', got '${text}'");
  }
}
```

`@Test` is a built-in attribute, not a user annotation. It is accepted only on
a top-level `fn` with no parameters and a `void` (or omitted) return type; the
name `Test` is reserved and cannot be declared with `@interface`. The function
is ordinary code, so the VM and the AOT backend compile the same call.

The output names the source and the function, which is what a CI log needs to
identify a failure:

```text
test tests/smoke.oskl::greets ... ok
test tests/attributes.oskl::fails ... FAILED (exit 70)
test result: FAILED. 3 passed; 1 failed
```

`oskelp test <filter>` runs only the tests whose file path or `@Test` name
contains `<filter>` (a case-sensitive substring), like `cargo test <filter>`. A
filter that matches a file path selects every `@Test` in that file; a file
without `@Test` is one whole-program test selected by its path. The summary
reports how many tests were left out, and a filter that matches nothing exits
`0`:

```text
test tests/smoke.oskl::greets ... ok
test result: ok. 1 passed; 0 failed; 3 filtered out
```

A file can also use the `std.test` framework instead of `@Test`. It is an
explicit runner written in Oskel, so it needs no annotation processor: `run`
registers the suites and cases, `std.test` catches each failure with `pcall`,
prints the per-case report and exits `1` when something failed.

```oskel
// tests/arithmetic.oskl
import { run, test, beforeEach, assertEqual } from std.test;

run("arithmetic", () => {
  var value = 0;
  beforeEach(() => { value = 1; });

  test("adds", () => {
    assertEqual(2, value + 1);
  });
});
```

A file that uses `run` has no `@Test` functions, so `oskelp test` runs it as a
whole program; its exit code is the result. A filter selects the file by its
path but cannot select its internal cases, which exist only at run time.
`std.test` also provides nested `suite`, `beforeAll`/`afterAll`,
`beforeEach`/`afterEach`, `assertTrue`, `assertFalse`, `assertNotEqual`,
`assertNil`, `assertNotNil`, `assertContains`, `assertNotContains`,
`assertPanics` and `fail` (see `docs/language.md` §12.29). Do not mix `@Test`
and `run` in one file.

`--native` compiles each generated runner with `oskelc` and runs the binary,
which is the AOT parity check. At a virtual workspace root it tests every
member; `--package` narrows it.

A test imports the package under test, not a sibling test file:
`import { message } from hello.greeting;` works because the module root is
`src/`.

`oskelc --list-tests <file.oskl>` prints the same names for tooling; `oskelp`
uses it to discover tests without linking the engine. A file with no `@Test`
functions prints nothing.

### `oskelp bench [<filter>] [--native] [--iterations <n>] [--target <name>] [--mode <name>] [--locked] [--package <name>]`

Runs every `.oskl` file under `benches/`, recursively, in sorted order, and
reports the best wall-clock time of `--iterations` runs (default `1`). A bench
file is an ordinary whole program: there is no `@Bench` annotation and no
harness API, so the compiler and the VM stay untouched. The harness times the
process, including the VM or binary startup; a benchmark that needs a tighter
measurement can time its own loop with `clock()` and print the result.

```oskel
// benches/arrays.oskl
var total = 0;
for i in 0..100000 {
  total += i;
}
print("sum=${total}");
```

```text
sum=4999950000
bench benches/arrays.oskl ... ok (42.17 ms)

bench result: ok. 1 benchmark; 0 failed
```

A benchmark that exits non-zero is reported as `FAILED (exit <code>)`, the
remaining files still run, and the command exits `101`; a compile failure in
`--native` is reported the same way with `compile exit <code>`. `--native`
compiles each file once with `oskelc` (falling back to `oskel build`) into
`target/benches/` and times the binary, not the compiler. The filter is a
case-sensitive substring of the file path, like `oskelp test`; a filter that
matches nothing exits `0` and the summary reports `N filtered out`. At a
virtual workspace root the command covers every member; `--package` narrows it
to one.

### `oskelp metadata [--no-deps] [--format-version 1] [--locked] [--package <name>]`

Prints a stable JSON description of the project for editors, scripts and other
tools. The schema is deliberately small:

```json
{
  "version": 1,
  "workspace_root": "/work/ws",
  "target_directory": "/work/ws/target",
  "workspace_members": ["alpha", "beta"],
  "packages": [
    {
      "name": "beta",
      "version": "0.1.0",
      "manifest_path": "/work/ws/beta/oskel.toml",
      "source": null,
      "dependencies": [
        {
          "name": "alpha",
          "version": "0.1.0",
          "path": "/work/ws/alpha",
          "requirement": null,
          "source": "path+alpha"
        }
      ],
      "targets": [
        {"kind": "bin", "name": "beta", "src_path": "/work/ws/beta/src/beta/main.oskl"},
        {"kind": "test", "name": "smoke", "src_path": "/work/ws/beta/tests/smoke.oskl"},
        {"kind": "bench", "name": "arrays", "src_path": "/work/ws/beta/benches/arrays.oskl"}
      ]
    }
  ],
  "resolve": {
    "root": "beta",
    "nodes": [
      {"name": "alpha", "version": "0.1.0", "dependencies": []},
      {"name": "beta", "version": "0.1.0", "dependencies": ["alpha"]}
    ]
  }
}
```

The example is `oskelp metadata --package beta`; `packages` shows only
`beta` for brevity, and the real array also contains `alpha`, its dependency.
Every path uses forward slashes, so the output is the same shape on Linux,
Windows and macOS. `source` is `null` for a workspace member; with resolution
enabled it is `path+<path relative to the workspace root>` for a path
dependency and `registry+<name>@<version>` for a registry package.
`--no-deps` leaves dependency sources `null` because it does not resolve. A
`test` or `bench` target's `name` is its path under `tests/` or `benches/`
without `.oskl`; `bin` uses the package name.

Without `--no-deps`, the command resolves the dependency graph, writes
`oskel.lock` when needed and never materialises `.oskel/deps`. `--locked`
verifies the lockfile instead of writing it. With `--no-deps` it only reads
the manifests: no registry access, no lockfile change, no `.oskel/deps`, and
`resolve` is `null`. With resolution enabled, `--package` keeps the named
member and its dependency closure in `packages` and sets `resolve.root` to it
(with `--no-deps`, just the named member); `workspace_members` still lists
every member. `--format-version` currently accepts only `1`; another
value is a usage error (`64`). A manifest or lockfile that cannot be read is
`66`, and an unresolved dependency is `1`.

### `oskelp annotations [--package <name>] [--output <file>]`

Prints the project's annotation model: one document with `formatVersion`, the
package name and every module's own model (`annotations` and `uses`), in source
order. It is the exact input a processor receives, so it is the way to debug
one. The per-module models and the merged document are written under
`target/annotations/`; `--output` also writes the document to a file. The
command resolves the dependency graph like a build but runs no processor, and
it needs `--package` in a workspace with several members. A module that cannot
be compiled is reported and the command exits with the compiler's status.
See [Annotation processing](#annotation-processing) for the manifest table and
the processor contract, and [annotations.md](annotations.md) for the schema.

### `oskelp clean`

Removes `target/` and `.oskel/`. In a workspace it removes the root copies.
`target/` holds the build cache as well, so a `clean` is also the way to force
a rebuild.

### `oskelp tree [--package <name>]`

Prints the dependency tree:

```text
hello v0.1.0
`-- utils v0.1.0
```

At a virtual workspace root it prints every member under one header; in a
member or with `--package` it prints that member's tree.

### `--manifest-path <file>`

Every project command accepts `--manifest-path <file>` and runs from the
manifest's directory, so a script does not have to `cd` first:

```sh
oskelp build --manifest-path ../hello/oskel.toml
```

## Worked example: `examples/ledger`

The repository ships a complete project built with `oskelp new`:
`examples/ledger` is a double-entry accounting command line. It has a manifest,
a lockfile, `src/ledger/` modules and a `tests/` suite, and it uses only the
standard library.

```sh
oskelp run --manifest-path examples/ledger/oskel.toml      # the demo
oskelp test --manifest-path examples/ledger/oskel.toml     # the project's tests
oskelp build --manifest-path examples/ledger/oskel.toml    # target/ledger
```

The demo prints a trial balance, an income statement and a balance sheet. The
commands add accounts, post balanced entries, import and export CSV, and
persist the ledger as JSON; `examples/ledger/README.md` documents them. The
same project has a second manifest, `oskel.ui.toml`, for the windowed dashboard
(`oskelp run --manifest-path examples/ledger/oskel.ui.toml`); the CLI manifest
never imports SDL or Skia, so the freestanding build is unchanged. The
`oskelp.example_ledger` CTest drives the real binary through the same workflow
and compares the VM and native trial balances byte for byte; it also checks
that both manifests compile.

## Worked example: `examples/baremetal-hello`

A second complete project, also created with `oskelp new`, is a multiboot
kernel for the bare-metal target:

```sh
oskelp build --target x86_64-freestanding-sysv \
  --manifest-path examples/baremetal-hello/oskel.toml
cd examples/baremetal-hello && ./scripts/run-qemu.sh
```

The Oskel code reads the multiboot memory map, CPUID, the TSC and the CMOS
real-time clock, waits for the PIT interrupt and prints a boot report over
COM1. `oskelp test` still runs the pure formatting tests on the development
VM; only `oskelp build --target x86_64-freestanding-sysv` produces the kernel.
The `oskelp.example_baremetal` CTest checks and tests the project, builds the
image and boots it under QEMU when `qemu-system-x86_64` is available. See
`examples/baremetal-hello/README.md` for the hardware details.

## The implementation (`tools/oskelp`)

The project manager is an Oskel program: `tools/oskelp` is a package of its own
(`src/oskelp/*.oskl`, `tests/*.oskl`). The `oskelp` executable is a small
launcher that finds `oskel` and this source tree and runs it on the VM; the
installed package ships the sources under `share/oskelp/src`. The program can
also be built with the engine it drives:

```sh
OSKEL_MODULE_ROOT=tools/oskelp/src oskel build --mode hosted \
    tools/oskelp/src/oskelp/main.oskl -o oskelp-oskl
```

It covers `new`, `init`, `add`, `remove`, `build`, `run`, `check`, `test`,
`bench`, `tree`, `clean`, `publish`, `yank`, `update`, `outdated`, `metadata`
and `annotations`, including `--locked`, `--precise` and the `[workspace]`
member selection. It reads and writes `oskel.toml` through `std.toml` (edited as
text, so comments and ordering survive), `oskel.lock` (version 1,
`[packages.<name>]` with `version` and `source`, where the source is
`path+<as written>` or `registry+<name>@<version>`), and `.oskel/deps/<name>`
holding the contents of each dependency's `src/<name>/`. The resolution prefers
a pinned version while it still satisfies the manifest, a path dependency is
loaded where it lives, and a registry dependency comes from `$OSKEL_REGISTRY`.

`oskelp.oskl_suite` runs the package's own suite through the launcher;
`oskelp.oskl_native` builds the same program with `oskel build --mode hosted`
and runs the suite through that image where the AOT backend can run; and
`oskelp.end_to_end` drives the launcher through the whole user workflow -- a
path dependency, a published registry dependency, `--locked`, `update`,
`update --precise`, `yank`, `outdated`, `metadata`, `bench`, the build cache, a
two-member workspace with its error paths, annotation processors (the model,
the generated modules, the stale-output refresh, the failure paths and
publish/consume), `-p` and `--help`. The native test keeps the
tool a VM/AOT fixture for the engine: `std.toml`, `std.semver`, `std.fs`,
`std.fs.dir`, `std.os.process`, `std.path` and the process helpers all have to
behave identically for it to pass.

Annotation processing is `annotations.oskl`: it collects the model, merges the
per-module documents by concatenation (there is no second JSON writer) and runs
the processors; `commands.oskl` and the publish path call it. `manifest.oskl`
owns the `[annotations]` table, so its validation and warnings live with the
rest of the manifest.

The build cache is `cache.oskl`: it keeps the entry under
`target/.oskelp/<name>/` and answers whether a build can be skipped. Its unit
tests live in `tests/cache.oskl`; they pin the rules the end-to-end case cannot
state directly -- an identical rewrite stays valid, a same-size edit does not,
a deleted input or binary does not, and a malformed entry is a rebuild rather
than a crash.

Two details are visible in the source and worth knowing:

- The environment travels on the shell command line (`VAR=value cmd` under
  POSIX, `set "VAR=value" && cmd` under cmd.exe) because Oskel has no
  `setenv`; `$OSKEL_MODULE_ROOT` and `$OSKEL_PACKAGES` reach the child that
  way and nothing leaks into the parent.
- A native binary cannot read its own `argv[0]`, so the tool does not probe
  for a sibling `oskel`/`oskelc`: `$OSKEL`/`$OSKELC` win, then `PATH`.

`[workspace]` is covered too: `workspace.oskl` loads the root, the synthetic
root manifest and the member table, and every command resolves at the workspace
directory, so one `oskel.lock`, one `.oskel/deps` and one `target/` are shared.
The command line covers the option sets: a valued option with no value, a
positional argument a command does not take and a second name or filter are
reported consistently, `--` is an unknown option to the hand-written commands,
an unexpected argument to the project ones and forwarded by `run`, and
`-h`/`--help` prints the help and stops. The manifest surface covers the
warnings, `authors`, the identifier and version validation, the default entry
and the dependency load errors.

## Environment variables

| Variable | Meaning |
|----------|---------|
| `OSKEL` | Path to the `oskel` binary (default: a sibling of `oskelp`, then `PATH`). |
| `OSKELC` | Path to the `oskelc` binary (same rule). |
| `OSKELP_SOURCE_DIR` | Overrides the directory holding the Oskel `oskelp` sources (default: `share/oskelp/src`, then the build tree). |
| `OSKEL_MODULE_ROOT` | Overrides the module root for `oskel`/`oskelc`; `oskelp` sets it to `<project>/src`. |
| `OSKEL_PACKAGES` | The installed-packages root; `oskelp` sets it to `<project>/.oskel/deps`. |
| `OSKEL_REGISTRY` | The local registry root: `<root>/<name>/<version>/`. Required by a registry dependency, by `add` without `--version`, by `outdated`, by `update --precise`, and by `publish` unless `--registry` is given. |

`OSKEL_MODULE_ROOT` and `OSKEL_PACKAGES` are the two compiler-side hooks the
tool relies on. Both engines go through `resolverFor`, so the VM and the AOT
backend resolve a package's own `src/` and its materialised dependencies
identically.

## Exit codes

| Code | Meaning |
|------|---------|
| `0` | Success. |
| `1` | A dependency, lockfile or build failure. |
| `64` | Command-line usage error. |
| `65` | Compile error (propagated from the compiler). |
| `66` | A manifest or project file could not be read or parsed. |
| `70` | Runtime error (propagated from the VM). |
| `101` | At least one test failed. |

## Current limitations

- A local registry directory only (`$OSKEL_REGISTRY`); no network registry,
  checksums or signatures.
- A flat package namespace: one version per package name. The resolver does
  not backtrack; two incompatible requirements for one name are an error.
- A published package cannot keep a path dependency, including a dependency
  on another workspace member.
- No build profiles and no debug/release distinction: `target/<name>` is the
  only output and `oskelp build` always emits the same image. The AOT backend
  has no optimization level to select, so a `--release` flag would change
  nothing; adding one before it does something would be a cosmetic lie. Read
  this as "there is one profile", not "the release profile is missing".
- No expected-failure tests or parallel test execution; a test is a `@Test`
  function or a whole file that exits `0`.
- Annotation processing is one round per command: a processor cannot declare a
  new annotation for a later round, and a generated module's own uses are read
  on the next invocation.

These are tracked in `docs/BACKLOG.md` §20.
