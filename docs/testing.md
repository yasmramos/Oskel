# Testing

The suite has five layers. Each one answers a question the others cannot, and a
change is expected to extend the layer that owns the behaviour it touches.

| Layer | Where | Question it answers |
| --- | --- | --- |
| VM scripts | `tests/*.oskl` | Does the language do what the program says? |
| Diagnostics | `tests/errors/*.oskl` | Does a rejected program fail with the right code and message? |
| AOT/WASM parity | `tests/native_build_*.oskl`, `tests/build_*.cmake` | Does the compiled program print the same bytes as the VM? |
| C++ unit tests | `tests/*_test.cpp`, `tests/unit/*.cpp` | Does a component behave at its edges? |
| FileCheck | `tests/filecheck/*.oskl` | Is the compiler's own output (messages, JSON, formatting) stable? |

The libFuzzer harnesses and the benchmark regression are developer and
scheduled tools, not gates on a pull request; the grammar generator's check
(`oskel.generated_programs`) is a gate, because it only needs an interpreter.

## Running

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
cd build && env -u OSKEL_MODULE_ROOT ctest --parallel 4
```

The suite globs `tests/*.oskl`, `tests/errors/*.oskl` and `tests/filecheck/*.oskl`
at **configure** time, so a new file needs `cmake -S . -B build` again before
`ctest` sees it.

## GoogleTest (`tests/unit`)

New C++ unit tests use GoogleTest: a failed check prints the file, the line,
the expectation and both values, and nothing is compiled out in a Release
build. `OSKEL_GTEST=OFF` skips the target; when GoogleTest is not installed,
CMake fetches the pinned v1.15.2 into the build tree.

`tests/unit/gc_test.cpp` and `tests/unit/dtoa_test.cpp` are the migrated
suites; `tests/unit/gc_stress_test.cpp` is the stress half (mass cycles, a long
chain, a ring, a large live set) and `tests/unit/frontend_corpus_test.cpp` runs
the fuzz corpus through the lexer, the parser and the compiler on every job.
A file moves from `tests/<name>_test.cpp` to `tests/unit/` when it is migrated;
the old registration is removed in the same change, because two copies of one
suite drift.

The assert-based suites that remain (`vm_test`, `compiler_test`, `jit_test`,
...) are not a style to copy: a new unit test belongs in `tests/unit/`.

## FileCheck (`tests/filecheck`)

A case is an `.oskl` file whose comments carry the directives:

```oskel
let x = ;

// RUN: %oskel -c %s
// EXIT: 65
// CHECK: error: expected an expression, found ';'
// CHECK-NEXT:   |
// CHECK-NEXT: 1 | let x = ;
```

`%oskel`, `%oskelc`, `%s` (the case) and `%t` (a temporary path) are
substituted; stdout and stderr are merged. `CHECK-NEXT` pins the following
line, `CHECK-SAME` the same line, `CHECK-NOT` forbids a pattern before the next
positive check, and `{{regex}}` embeds a regular expression for a value that
must not be hard-coded (a path, a count). Run one case by hand with:

```sh
python3 tests/filecheck/filecheck.py --oskel build/oskel --oskelc build/oskelc \
    tests/filecheck/parse_error.oskl
```

## Fuzzing (`tests/fuzz`)

`fuzz_lexer` and `fuzz_parser` are libFuzzer harnesses: any input either raises
a `CompileError` or succeeds, and a crash, a hang or an undefined-behaviour
report is the bug. Build them with clang:

```sh
cmake -S . -B build-fuzz -DOSKEL_FUZZ=ON -DOSKEL_GTEST=OFF \
    -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang
cmake --build build-fuzz --target fuzz_lexer fuzz_parser -j4
./build-fuzz/fuzz_parser -max_total_time=60 tests/fuzz/corpus
```

The `.github/workflows/fuzz.yml` job runs both weekly. With any other compiler
the same translation units build as standalone drivers that execute the corpus
(`fuzz_<harness>_standalone`), so the harness is still compiled and a seed is
still run on Linux, Windows and macOS. A crash input belongs in
`tests/fuzz/corpus/` once it is fixed: `frontend_corpus_test` then keeps it from
coming back.

## Generated programs (`tests/fuzz/gen_program.py`)

Byte mutation reaches the parser, but it almost never reaches a *valid*
program: the first mutated byte usually breaks the syntax, so the compiler's
later stages stay unexercised. `tests/fuzz/gen_program.py` walks a grammar
instead and prints a well-typed program from a seed:

```sh
python3 tests/fuzz/gen_program.py --seed 7 > /tmp/seed7.oskl
```

The vocabulary is the portable primitive surface -- ints, doubles, bools,
strings, arrays, annotated functions, `if`/`else` and a `for` over a bounded
range -- so every program terminates and the AOT backend can build it. The
check `oskel.generated_programs` (`tests/check_generated_programs.cmake`) walks
40 seeds and requires each program to be accepted by `oskel -c`, to run to exit
0, and to print exactly what the compiled image prints. A failure names the
seed, so the input is reproducible with `--seed <n>`. The weekly fuzzing
workflow walks 200 seeds with the same script.

The generator keeps a small type model of its own scope, which is what makes a
rejection meaningful: it only emits an assignment to a mutable binding, only
composes two operands of the same type, and divides only by a positive literal.
A construct it cannot type is simply not generated, so the grammar grows as the
language does rather than producing noise.

## Benchmark regression (`tests/bench_regression.py`)

Off by default, because a time is machine-specific. Generate the baseline on the
machine that will run the check:

```sh
python3 tests/bench_regression.py --oskel build/oskel \
    --baseline tests/bench/baseline.json --write-baseline
cmake -S . -B build -DOSKEL_BENCH_REGRESSION=ON
cd build && ctest -R oskel.bench_regression -V
```

The output of every benchmark must be identical to the baseline (a faster
program that prints something else is a divergence) and the median must stay
within `--max-regression` percent (25 by default).

## Numbered files

A `tests/NN_topic.oskl` number identifies one topic. CTest names the test after
the whole stem, so a shared number is invisible to it; `oskel.test_names`
(`tests/check_test_names.cmake`) fails when two files share one. The collisions
that predated the check were renumbered into `111`..`144`, and the list of
exceptions the script carries is empty now: it stays there so a temporary
exception cannot go stale, but a new fixture picks a number no file uses rather
than being listed.
