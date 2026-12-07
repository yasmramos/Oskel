# Benchmarks

Seven small programs, written once per language (where the shape exists), that
do the same work and print the same checksum. The point is not to win a shoot-out but to have a number to
regress against, and to catch the kind of bug a micro-test misses: the arena
limit that killed `oskel build` on arrays (`docs/BACKLOG.md` §6 item 33) and the
quadratic `join` this suite found (item 36) both showed up here first.

```
python3 benchmarks/run.py                                  # everything installed
python3 benchmarks/run.py --only fib,arrays --reps 7
python3 benchmarks/run.py --output docs/benchmarks.md      # the checked-in table
```

`$OSKEL_EXE` overrides the engine (default `build/oskel`); `$CC` the C driver
(default `cc`). A runtime that is not installed is reported as `n/a` and named
in the footnotes, so a missing column is never silent. `--no-wasm` drops the
WebAssembly column.

## What is measured

| benchmark | work | checksum |
| --- | --- | --- |
| `startup` | print one line | `startup 1` |
| `fib` | naive `fib(30)`, 2 692 537 calls, no memoisation | `fib 832040` |
| `arith` | a 20 000 000-iteration integer loop, no allocation | `arith 399999980000000` |
| `arrays` | append 200 000 integers, then sum them | `arrays 19999900000 200000` |
| `strings` | build 20 000 short strings, join with `,`, split, sum lengths | `strings 208889 20000 188890` |
| `classes` | 200 000 iterations of construct, `add`, `dot` and `shift` on a `Point` with `init` | `classes 2666746669800000 200000` |
| `classes-shared` | the same over a `Point` with no `init` (shared method table) | `classes 2666746669800000 200000` |

Oskel appears four times: `oskel-vm` (the development VM, JIT on),
`oskel-nojit` (`--no-jit`), `oskel-aot` (`oskel build`, the freestanding image)
and `oskel-wasm` (`--target wasm32-freestanding-wasm` under `tests/run_wasm.cjs`).
The other columns are reference points: C (`-O2`), C++ (`-O2 -std=c++17`), Rust
(`rustc -O`), Go, Java, CPython, Node, Lua 5.4 and LuaJIT. A column whose toolchain is not installed is
absent from the table, exactly like a missing `lua`.

`classes-shared` measures an Oskel-specific switch -- a class with no `init`
keeps one method table per class instead of one per instance (PHASE 6.8) -- so
it has no counterpart in the other languages: the row is Oskel-only and every
other column reads `n/a`, with the missing file named in the footnotes. The
runner knows the source suffix each column needs, so a benchmark a language
does not implement is `n/a`, never `fail`.

The algorithm is the same everywhere and so are the sizes; where a language has
no primitive for a step, the step is written by hand and the README says so
(C has no `join`/`split`, Lua has no `split`). Nothing is memoised, nothing is
special-cased.

## Method

- The runner takes the **VM's output as the reference** and refuses to time an
  implementation whose output differs. A benchmark that computes something else
  measures nothing, and a divergence between engines is a bug, not a result.
- One warm-up run, then `--reps` (5 by default) timed runs; the **median** is
  reported.
- The measurement is the **whole process**: wall-clock of `fork`/`exec` to exit.
  That is what a user waits for, and it keeps the languages comparable without
  each one needing its own in-language timer. The `startup` row is the baseline
  to subtract before comparing two runtimes on a short workload -- an empty Node
  process costs ~28 ms against ~0.2 ms for a static Oskel image, which dominates
  every other row that runs in single-digit milliseconds.
- No CPU pinning, no `taskset`: the numbers move a few percent between runs.
  Read them as orders of magnitude and as a trend, not as a measurement of the
  hardware. Re-run with `--reps 9` before quoting a small difference.
- A managed runtime pays its start-up in every row: an empty JVM process costs
  ~33 ms and an empty Node process ~27 ms, against ~0.3 ms for a static Oskel
  image. Subtract the `startup` row before comparing the *work* of two such
  runtimes -- `fib` on Java is 46.7 ms of which 13.6 ms is `fib`.
- Nothing here runs in CI. It needs `cc`, and optionally `rustc`, `go`,
  `javac`/`java`, `node`, `lua` and `luajit`; a timing test on a shared runner
  is a flaky test. The suite is a developer tool: `python3 benchmarks/run.py`
  after a change that touches allocation, the call path, the method dispatch or
  the arena.

## Reading the table

`docs/benchmarks.md` is the last recorded run, with the machine in its header.
Two things in it are expected and worth knowing before they look like bugs:

- **`strings` is the allocation-heavy row, and it is where the suite earned its
  keep.** Both the AOT and the WASM `join` appended one part at a time and
  allocated quadratically (`docs/BACKLOG.md` §6 item 36): 5 000 parts took
  140.3 ms in the binary and 356.7 ms in the module against 6.7 ms in the VM, and
  20 000 needed ~2 GB. With the linear `join` of that item the binary takes
  6.0 ms at 20 000 parts and the suite runs that size everywhere.
- **`arrays` on `oskel-aot` pays for a closure per `push`.** `xs.push(i)` reads
  the method before every call and the arena never reclaims the closure
  (`docs/BACKLOG.md` §6 item 35). Caching it (`var p = xs.push;`) makes the
  binary faster; the suite measures the code a user writes instead.

- **`classes` is where the map-plus-closures representation shows.** The AOT
  binary takes 70.8 ms for 200 000 constructions and 600 000 method calls
  against 0.7 ms in C++ and 0.9 ms in Rust: an instance is a map with a
  per-instance method table (an `init` keeps the table off the shared path,
  PHASE 6.8), every method call goes through `oskel_bound_call`, and the arena
  never reclaims the instances the loop drops. It is faster than Java (76.6 ms)
  and CPython (101.9 ms) on the same work, and 2x slower than Node (35.8 ms).
  Read this row as the cost of the representation, not as a regression: it is
  the row that measures it. Building the instance map as a literal with one
  entry per field and pre-sizing the entry block (a capacity hint `NEWTABLE`
  now carries) took it from 87.9 ms to 70.8 ms; the rest is the dispatch.
- **`classes-shared` is the same work without `init`.** A class with no `init`
  is the shape the AOT backend gives a shared method table, so an instance is
  a map, a class name and a pointer instead of a map plus a table and three
  closures. It takes 60.8 ms against 70.8 ms: about 14% of the time, and much
  more of the memory, since the table and its closures are built once per class
  instead of once per instance. The checksum is identical, which is the point
  of running the pair.
- **`arith` is the row where the JIT and the AOT meet.** Twenty million
  iterations of `s = s + i * 2` take 12.4 ms in the freestanding image (PHASE
  14.2's register allocator keeps the canonical integer loop in physical
  registers) and 14.4 ms on the VM with the JIT. The JIT used to leave this
  row at 4445 ms -- `--no-jit` still does -- because compilation was tiered on
  a proto's *calls* and `fn arith()` is called once; a proto with a backward
  branch is now compiled on its first call, and the loop repays it immediately.
  The module takes 415.9 ms: WebAssembly has no JIT and no register allocator
  for this loop yet.

## Adding a benchmark

Add `<name>.oskl`, `.c`, `.cpp`, `.rs`, `.go`, `.java`, `.py`, `.js` and `.lua`
beside the others (a benchmark for an engine-specific shape may exist in
`.oskl` alone; the other columns then read `n/a`), print one line whose values
are computed from the same algorithm in every language, and list the name in
`BENCHMARKS` in `run.py`. Keep the sizes small enough that the
whole suite finishes in seconds: the runner multiplies every row by
`--reps + --warmup`, and `oskel-vm` is 350x slower than C on `fib`. A size that
one backend cannot reach is a `fail` cell with its reason, not a smaller number
everywhere -- that is how item 36 was found.

A new language column is one `Implementation` in `run.py` -- a prepare step
that compiles, the argv that runs the program, and the command that names the
runtime version -- plus the `<name>.<ext>` source. `toolchain_impls` holds the
three compiled ones (Rust, Go, Java); each is skipped when `which()` does not
find its compiler, so the suite still runs on a working copy of the engine with
no toolchain beyond `cc`.
