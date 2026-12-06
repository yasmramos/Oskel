# oskelp, written in Oskel

This is the Oskel implementation of the project and package manager. It is a
package of its own: `src/oskelp/` holds the modules and `tests/` the suite that
`oskelp test` runs.

`tools/oskelp.cpp` is the reference implementation and the bootstrapper: the
project was created with `oskelp new`, and `oskelp.oskl_parity` keeps the two
binaries interchangeable by replaying the same workflow through each and
comparing every line, every exit code and every file they write.

## Building it

```sh
OSKEL_MODULE_ROOT=tools/oskelp/src oskel build --mode hosted \
    tools/oskelp/src/oskelp/main.oskl -o oskelp-oskl
```

`--mode hosted` is required: the tool starts the compiler through
`std.os.process`, and a freestanding image has no host to start. `$OSKEL` and
`$OSKELC` must name the engine it drives (or both must be on `PATH`).

## Running it without building

```sh
OSKEL_MODULE_ROOT=tools/oskelp/src OSKEL=build/oskel OSKELC=build/oskelc \
    build/oskel tools/oskelp/src/oskelp/main.oskl new proj --name demo
```

## The modules

| Module | Contents |
|--------|----------|
| `main.oskl` | The entry point: the dispatch and the usage text. |
| `arguments.oskl` | The option parser (`--name value`, `--name=value`, flags, positionals, `--`). |
| `commands.oskl` | `new`, `init`, `add`, `remove`, `build`, `run`, `check`, `test`, `bench`, `publish`, `yank`, `update`, `outdated`, `metadata`, `tree`, `clean`. |
| `manifest.oskl` | `oskel.toml` loading and validation, including the upward search. |
| `workspace.oskl` | `[workspace]` loading: the synthetic root, the member table and `--package` selection. |
| `lockfile.oskl` | `oskel.lock` rendering and the pins read back from it. |
| `registry.oskl` | `$OSKEL_REGISTRY`: version listing, yanked markers, publishing and yanking. |
| `resolve.oskl` | The dependency graph: path and registry dependencies, cycle and conflict detection. |
| `project.oskl` | Resolving at the workspace root, writing or verifying the lockfile, materialising `.oskel/deps`, and running the compiler. |
| `metadata.oskl` | The `metadata` JSON document. |
| `files.oskl` | Recursive remove, `mkdir -p`, recursive copy and the `.oskl` file listing. |

## What is not here yet

Every command is ported, `[workspace]` included. An option a command does not
declare is rejected with the reference's message and exit 64, and so are a
valued option with no value, a positional argument the command does not take, a
second name or filter and a `--` the command does not forward; `-h` prints the
help and stops. The manifest surface matches too: the warnings, `authors`, the identifier and version
validation, the default entry and the dependency load errors print the same
lines and exit codes. `oskelp.oskl_parity` replays each of them.
