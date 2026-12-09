# AOT diagnostics: line numbers, snippets and stack traces

Status: all increments shipped (PHASE 7g.3).

A compiled Oskel binary (`oskel build`) reports the position and the call chain
by default. The source snippet is opt-in with `--source-snippet`; it is not
needed for a precise report and costs image bytes. This example shows
the opt-in form:

    oskel: file.oskl:2:10: type 'nil' has no member 'foo'
      |
    2 |   return nil.foo;
      |          ^
    stack trace:
      at inner (9:15)
      at middle (12:16)

The VM prints the same position, snippet and trace, prefixed by its own error
label:

    file.oskl:2:10: runtime error: type 'nil' has no member 'foo'
      |
    2 |   return nil.foo;
      |          ^
    stack trace:
      at inner (file.oskl:9:15)
      at middle (file.oskl:12:16)

This document records why the compiled image could not print that, what a
faithful fix needs, and the increments it is delivered in.

---

## 1. Why the image has no position

Three independent reasons, each of which alone is enough to lose the position:

1. **The lowering never reads it.** `Instruction` carries `line` and `col`
   (`include/bytecode.h`), the compiler fills them on every emission, and the
   comment on the field says "Native codegen in PHASE 7 ignores these fields".
   `src/frontend/native/lower.cpp` contains zero references to `ins.line`.
   The position is dropped at the first step of the backend.

2. **There is no table to look a position up in.** The image is one flat code
   buffer with every `call` resolved through emitter labels; there is no
   table, no section and no relocation the runtime could index by an address.
   The failure path (`emitFailDynamic`, `src/frontend/native/runtime.cpp`) is
   handed constant blobs only, so it can only print text the *compiler* wrote
   into the image.

3. **The call stack is not walked.** Each lowered function does establish a
   frame (`push rbp; mov rbp, rsp` in `emitFunctionPrologue`) and each runtime
   helper does too (`prologue()`), so an `rbp` chain exists through *helper*
   frames -- but a lowered function does not publish where it began, so the
   chain through *program* frames is not walkable. The sink never tries.

## 2. What a faithful fix needs

- **A PC → line table per function**, emitted into the image and reachable from
  the failure path. The lowering knows the offset of every instruction label
  (`cg.labelOffset()`), so the table costs one row per instruction and no
  extra pass over the code.
- **A function table**: entry address, end address, name, and the address of
  its line table. The lowering already materialises each proto's name as a
  static `AotString` for the closure `display` field (PHASE 7f), so the name
  bytes exist; the failure path needs them keyed by *address range* instead.
- **A chain through program frames.** A lowered function must record where its
  caller's frame is. Pushing one extra word per frame is the price; it is what
  turns `rbp` from "a saved value" into a walkable chain.
- **The sink stops being text-only.** `emitFailDynamic` must be able to append
  `:line:col` to the position it is given and to walk the chain after it.

## 3. What increment 1 does

The design in §2 is the destination; increment 1 takes the shortest route that
survives the constraints rather than the one drawn above.

- **A hidden global carries the line, not a PC → line table.** The line is
  written to a global slot the runtime already addresses (`r15` + `16 * slot`)
  before the instruction that needs it, and the one sink reads it. That costs
  one store per *line change* (deduplicated at lowering time) and no table, no
  lookup, and no image section -- none of which the freestanding image has.
- **The lowering publishes only when the line changes, and always at a jump
  target.** Deduplication is per function. Unconditional publication at a jump
  target is not an optimisation detail: the fall-through path may skip the
  instruction that published, so without it an `if` inside a loop can report
  the wrong line. The cost is one store per loop header and merge point.
- **The sink is the only place that changed.** Every runtime error already
  funnels through `emitFailDynamic`; the position is printed there, so none of
  the ~40 `emitFail*` call sites were touched.
- **Opt-in at lowering time, on by default on the command line.**
  `DebugSource{path}` decides whether the slot is reserved and the stores are
  emitted. A caller that passes no path -- every C++ test, the bare-metal and
  freestanding harnesses -- gets the image it always got, byte for byte.
  `oskel build` passes the path, so debuggability is the default; the
  `--no-source-positions` flag passes an empty one and reproduces the frozen
  image exactly. The two paths are the same code, so the frozen guarantee
  cannot rot: `tests/aot_runtime_error.cmake` builds the fixture both ways and
  requires the sizes to differ and the frozen report to carry no position.
- **The path travels in the chunk, not on the command line.** An `.oskc` image
  stores the source path it was compiled from, so building a binary from the
  image names the `.oskl` and emits the *same bytes* as building from the
  source. This is what keeps the `oskc_parity` test honest: without it the
  image build would name the `.oskc` and the two binaries would differ.

The column was deliberately left out of this step: `col` is in the bytecode,
but printing it needs a second hidden slot and a second store. It is a small
follow-up on the mechanism this step establishes.

### 3.1 Increments 2 and 3: the column and the shadow call stack

- **The column is a second hidden global.** `emitSourcePosition` publishes the
  line and the column together, deduplicating each. The sink prints
  `FILE:LINE:COL:` before the message; increment 4 adds the VM's caret under it.
- **The inline path keeps a shadow stack.** When `--inline-source-positions`
  is selected, the lowering reserves 20 records (32 bytes each: an
  `AotString*` name, the call-site line and the call-site column), a depth
  counter and a ring cursor. A lowered function pushes its record when its body
  starts and pops it in its epilogue. The default table path does not: it
  reconstructs the same records from the frame chain on the fatal path (§3.3),
  so a normal call writes no trace state.
- **The block has the VM's bounded shape.** Records 0-9 are the ten outermost
  frames and stay fixed. Records 10-19 are a ring: once ten frames are active,
  each new frame overwrites the oldest ring slot, so the ring always holds the
  innermost ten. A trace of at most 20 frames prints in full; a deeper one
  prints the innermost ten, `... N more ...`, then the outermost ten, exactly
  as the VM's bounded trace does.
- **The record keeps the call site, not the function's first line.** The
  caller publishes the position of the instruction that calls the function, so
  the record naturally carries `at inner (9:15)` -- where `inner` was called --
  exactly like the VM.
- **`pcall` restores the depth and the ring cursor.** A caught error abandons
  every frame above the `pcall` without running their epilogues, so the `pcall`
  frame saves both values on entry and rewinds them when it resumes. Without
  that, a later fatal error would print frames that already returned, or read
  the ring from the wrong slot.
- **The opt-in is unchanged.** `--no-source-positions` passes no path, so the
  hidden globals, the stores, the pushes and the trace blobs are all absent and
  the frozen image stays byte for byte what it was.

### 3.2 Increment 4: the source snippet (opt-in)

The sink now quotes the failing line under the position, using the VM's exact
shape:

```
oskel: tests/native_build_source_snippet.oskl:6:26: chr() code point is a surrogate
  |
6 |   print("é"); return chr(0xD800);
  |                         ^
stack trace:
  at fail (8:11)
```

- **The source text is opt-in.** `--source-snippet` makes `oskel build` read
  the original `.oskl` named by the image and embed it once. Without the flag
  the image carries no source text, which is the default: `FILE:LINE:COL` and
  the trace locate the failure without a copy of the program. If the source
  file is gone, the position and trace still work and only the snippet is
  missing.
- **The snippet is computed at run time.** The sink scans the embedded text for
  the failing line, so the image needs no line-offset table and the program's
  own code is unchanged. `\n`, `\r\n` and a lone `\r` all end a line, exactly
  like the VM's `lineText`.
- **The caret uses display columns.** It counts UTF-8 code points before the
  byte column, not bytes, so a multi-byte character before the failing token
  does not shift it. `tests/native_build_source_snippet.oskl` puts a two-byte
  `é` on the failing line and compares the whole snippet with the VM's.
- **`--no-source-positions` still wins.** It embeds no path and no text, so
  the frozen image stays byte for byte what it was.

### 3.3 Increment 5: the PC side table and the stack-scanned trace (default)

The hidden-global store before every instruction is gone by default. The
lowering records a delta-encoded row per source line, plus a row at every jump
target and at every instruction whose execution can raise. Pure data movement
(`LOADK`, `MOVE`, locals, closures, table creation, control flow) on a repeated
line adds no row, so a statement's subexpressions no longer inflate the table.
Keeping the raise-capable rows is deliberate: the VM reports the identifier's
column for `print(first)`, not the statement's, so a statement-only table would
move the caret. The table travels in the image as a read-only data blob, and
`emitFindCurrentPosition` resolves a return address through it only on the fatal
path.

The encoding is the smallest the positions fit:

| Encoding | Row | Condition |
| --- | --- | --- |
| 5 bytes | `u16 pcDelta, u16 line, u8 column` | the normal case |
| 6 bytes | `u16 pcDelta, u16 line, u16 column` | a column above 255 |
| 8 bytes | `u32 pcOffset, u32 packedLineColumn` | a PC gap above 65535 |

The offsets are relative to the chunk entry and sorted; `pcDelta` is the
difference from the previous row. A value that does not fit never wraps: the
whole table falls back to the next encoding, so a report cannot point at a
truncated position.

- **The lookup is a linear scan.** The table is small (tens of thousands of
  rows, not one per instruction after deduplication) and is read once, when the
  program is already aborting. A binary search would cost code size for a path
  nobody measures.
- **The failing PC is found by scanning the stack, not by walking `rbp`.** The
  emitted helpers save callee-saved registers *after* `mov rbp, rsp`, so
  `[rbp]` in those frames is a saved register, not the caller's frame. Walking
  that chain stopped in a saved value and reported `0:0`. The sink instead
  reads words upward from `Rsp` and takes the first one inside
  `[codeBase, codeBase + programBytes)`; that word is the return address of the
  call that reached the failing helper, exactly the call site the report wants.
  A hidden stack-top slot written at the root prologue bounds the scan so a
  shallow stack cannot walk past the used region, and the scan is capped at
  1024 words.
- **The trace is built from the frame chain, not pushed per call.** A hidden
  function-range table maps a PC to an `AotString*` name. On the fatal path
  `emitBuildTrace` walks `[rbp]`, reads each frame's return address and fills
  the same 20 bounded records the shadow stack used: ten fixed outer frames and
  a ring of the innermost ten. The root frame is only a call site, never a
  named frame. A `pcall` that catches an error leaves no stale record because
  nothing was written on entry, which is what the `recovers` fixture pins.
- **`--inline-source-positions` keeps the old path.** It restores the
  before-each-instruction stores and the shadow stack for comparison and for a
  caller that wants the older image shape. `--source-table` remains accepted
  and is now a no-op; the table is the default. `--no-source-positions` still
  wins over both and emits neither stores, table, ranges nor trace blobs,
  preserving the frozen image byte for byte.
- **Measured effect:** `examples/osklog` goes from 1,277,689 to 950,958 bytes
  (-326,731, 25.6%) with the table, the reduced rows, the stack-scanned trace
  and the default no-snippet image. With `--source-snippet` it is 961,134
  bytes, so the embedded text costs 10,176 bytes on this program. The previous
  per-position table was 1,027,121 bytes, so the reduced rows and the
  stack-scanned trace save another 65,987 bytes with the snippet (6.4%). A
  statement-only table reached 998,985 bytes, but it lost the exact column for
  a same-line failure; keeping rows at raise-capable instructions costs 20,728
  bytes and restores VM parity. The 5-byte delta form alone saved 31,264 bytes
  over the first 8-byte table (1,058,385 bytes). A tiny program can be a few
  bytes larger than the inline form because the table has a fixed header, but
  the gap turns negative as soon as the program has more than a few dozen
  positions.

## 4. Increments

Each increment is independently shippable and adds its own fixture under
`tests/native_build_*` so the VM/AOT parity contract covers it. Increments 1-4
left the program's own code unchanged; increment 5 removes the per-instruction
position stores from it and changes the default image by design.

| # | Increment | Ends when |
|---|-----------|-----------|
| 1 | Position on the sink: `oskel: file.oskl:LINE: <message>` | **shipped**: `tests/aot_runtime_error.cmake` compares the binary's line with the VM's; `tests/lower_test.cpp` pins the byte-for-byte opt-in |
| 2 | Column, from the same mechanism | **shipped**: the same harness now compares `LINE:COL`, and `tests/aot_runtime_error.oskl` pins `8:10` |
| 3 | Function frame chain: `stack trace:` with `at fn (line:col)` per frame | **shipped**: `tests/native_build_stack_trace.oskl` catches the error once with `pcall` and then raises it, and `tests/native_build_stack_trace_deep.oskl` pins the elided form; `oskel.build_stack_trace` and `oskel.build_stack_trace_deep` compare the whole trace with the VM's |
| 4 | Snippet (pipe gutter and caret) | **shipped**: `tests/native_build_source_snippet.oskl` puts a multi-byte character before the failing token, and the same harness compares the whole snippet with the VM's |
| 5 | PC → line/column side table instead of per-instruction stores | **shipped**: the table is the default; `--inline-source-positions` keeps the old path, and `tests/aot_runtime_error.cmake` builds both and compares the whole report, exit code and image hashes |
| 6 | One row per line plus every jump target and every raise-capable instruction | **shipped**: pure same-line subexpressions add no row, while the exact VM column and every call site survive; the harness compares every trace and position with the VM |
| 7 | Stack-scanned trace and no embedded source text by default | **shipped**: `emitBuildTrace` reconstructs the bounded trace from the frame chain and a function-range table; `--source-snippet` restores the quoted line |

## 5. Non-goals

- **DWARF.** A debugger needs line *sections* a linker understands, which the
  freestanding path deliberately does not have (no linker, no sections). The
  table in §2 is for the program's own error report, not for `gdb`. A DWARF
  emitter belongs to the hosted mode, where an object with sections already
  exists (`native/object.h`), and is a separate piece of work.
- **Recovering a position the image never had.** If a runtime helper faults
  without the sink (`ud2`, a CPU exception, the bare-metal fault handler), the
  report stays what it is today. Only an error that reaches the sink carries a
  position.
- **Making the table the frozen image.** The table is the default diagnostic
  image, but `--no-source-positions` still emits none of it; the frozen image
  contract in AGENTS.md is about that flag, not about the default. The default
  image is expected to change when diagnostics do.
