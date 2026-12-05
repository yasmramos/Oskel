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
| `lockfile.oskl` | `oskel.lock` rendering and the pins read back from it. |
| `registry.oskl` | `$OSKEL_REGISTRY`: version listing, yanked markers, publishing and yanking. |
| `resolve.oskl` | The dependency graph: path and registry dependencies, cycle and conflict detection. |
| `project.oskl` | Resolving, writing or verifying the lockfile, materialising `.oskel/deps`, and running the compiler. |
| `metadata.oskl` | The `metadata` JSON document. |
| `files.oskl` | Recursive remove, `mkdir -p`, recursive copy and the `.oskl` file listing. |

## What is not here yet

`[workspace]` with its `--package` member selection is still C++-only;
`docs/BACKLOG.md` §20 tracks the port.
