# Oskel backlog — closed items

Everything here is finished, decided or out of scope. The active list lives in
`docs/BACKLOG.md`; an item leaves that file when its work lands, so a gap in a
section there is an item that is recorded here. Item numbers are stable and never
reused, so a `§N #M` reference resolves in this file when the item is not in the
active one.

The first part keeps the full text of the items that were closed while they were
still in the active list; the index at the end lists every closed item, including
the ones that only ever had a one-line record.

---

## Full write-ups

### 1. VM (`src/runtime/vm.cpp`)

3. **[P2]** `namespaceHint` walked every global, and descended into every map
   it reached, on each failed `GETGLOBAL`, so a typo repeated in a loop or a
   REPL re-ran the whole walk on every turn. The answer is now cached per
   queried name in `VM::hintCache_`, keyed by a `VMShared::globalsGeneration`
   counter that `defineGlobal`, `clearGlobals` and `SETGLOBAL` bump, so a
   repeated typo costs a hash lookup and any new global invalidates the answers
   that could name it. A map write (`m[k] = v`, `m.field = v` and the
   `map.set`/`delete`/`clear`/`merge` builtins) invalidates them too, because a
   namespace member can appear or disappear without a `SETGLOBAL`: the hook is
   `Runtime::noteMapMutation`, which the VM answers with one relaxed load until
   the first hint is built, so a program that never hits a typo pays nothing.
   The cache stores the empty "no hint" answer too and is bounded at 256 names
   so a long session cannot grow it without limit. The walk itself is unchanged:
   breadth-first, sorted roots, depth cap 8. `VM::hintWalkCount()` exposes the
   number of walks the cache did not serve, and
   `tests/vm_test.cpp::testNamespaceHintIsCachedAndInvalidated` pins a repeated
   hit, a different name, invalidation by both `defineGlobal` and a program
   `SETGLOBAL`, and the three map-write paths.

4. **[P2]** `callNative` always copied the arguments for reentrancy safety,
   even when the native never reenters. `CALL` now fills one argument vector per
   native call depth (`VM::nativeArgsSlot`, a `std::deque` so a growing depth
   never moves the slot a live call is reading) and `callNativeAt` borrows it
   and clears it on the way out, so a builtin in a loop allocates nothing. A
   builtin that re-enters the VM (`map`, `filter`, a comparator) runs one depth
   deeper and takes the next vector, which is what keeps the outer call's
   arguments valid -- the reason the copy existed. `len()` 5M times 1.29 s ->
   1.22 s (82 -> 67 ns per call), a mixed loop of 4M builtin calls 0.71 s ->
   0.66 s. `tests/vm_test.cpp::testNativeCallReusesOneBufferPerDepth` pins the
   arity change (a 3-argument call followed by a 1-argument one) and the nested
   depth (`map` inside `map`); without the depth loop the nested case corrupts
   the heap.

5. **[P2]** `CALL` copies the arguments into a `std::vector` before
   entering the frame, one allocation per call. Pass a view into the register
   window.

   `CALL` now reads `R[a+1 .. a+argc]` in place: `pushOskelFrameFromWindow`
   shares one `pushFrameImpl` body with the vector entry point, and the JIT's
   `jitFor`/`JitFunction::call` take a borrowed `const Value*` window, so only a
   native still takes a vector, and it no longer builds one per call (§1 #4).
   The arguments are *copied* into the new window, so the caller's
   registers keep their values. `fib` (2.7M JIT calls) 847 -> 771 ms, `classes`
   (600k interpreted calls) 1261 -> 1249 ms; `vm_test`'s
   `testCallReadsArgumentsFromTheWindow` pins the copy semantics and the
   variadic packing.

6. **[P2]** `scratchCells_` grew without bound across nested calls and was
   never reclaimed until the next `run()`: each `VM::call` kept the cell that
   carried its result, and the vector kept one slot per depth a program had
   ever reached.

   `VM::call` now clears the cell once it has read the result (the returned
   `Value` is authoritative; the cell is only the fallback for the
   implicit-return edge case) and drops every slot below the current depth,
   keeping this level's cell so a sibling call reuses it instead of allocating
   one. The unwind path does the same after `unwindFramesTo`, so a callee that
   raises does not leave a partial result alive. `VM::scratchCellCount()` and
   `VM::scratchCellValue(depth)` expose the state, and
   `tests/vm_test.cpp::testScratchCellsAreReleasedAfterNestedCall` pins the
   cleared cell after a normal return, a re-entrant `map` callback repeated 50
   times (the vector stays at one slot) and a `panic` unwind.

7. **[P3]** `Jit::get`/`getHot` keyed an entry on the `Bytecode` object alone,
   so a proto edited after it was compiled (an embedder rewriting `code` or
   `constants` and running the chunk again) was served the body compiled from
   the old content.

   `Bytecode` gained a `revision` counter and a `touch()` that bumps it. The
   cache entry records the revision it compiled, and a mismatch recompiles:
   `get` replaces the body in place (the key keeps its single place in
   `order_`, so a stale duplicate cannot evict the fresh entry) and `getHot`
   restarts the call count, so the edited proto gets the same cold calls a
   fresh one would. The compiler and the loader leave the counter at zero;
   `VM::prepareSharedMethodTables` writes `sharedMethodSlot`, which the JIT
   does not read, so it does not bump it. `tests/jit_test.cpp` rewrites
   `add`'s `ADD` into `SUB`, calls `touch()` and checks the recompiled body
   (42 -> -2), the single cache entry and the tiered reset.
8. **[P3]** The frame's register window was derived in two places: the VM's
   `pushOskelFrame` took `max(numRegisters, numParams)` and the JIT's analysis
   took the same max, so a change to the floor had to be made twice and a
   hand-built proto could make one of them disagree with the compiler.

   Both windows now come from `Bytecode::frameRegisters()`/`frameLocals()`, the
   single derivation (the register floor is `numParams`, the local count is
   clamped at zero for a corrupt image). The compiler still records a
   high-water mark that already includes the parameters
   (`maxReg_ = max(maxReg_, numParams)`), so for a compiled proto the accessor
   returns `numRegisters` unchanged; the floor only matters for a proto built
   by hand or loaded from an old image. `tests/compiler_test.cpp::
   testFrameWindowsComeFromOneDerivation` pins the floor, the local clamp and
   the compiled-proto case.

9. **[P1]** The dispatch loop re-read the current frame's chunk, its
   instruction count and its register window once per instruction, and every
   register or local access went through a bounds check that built its failure
   message in line.

   The frame's chunk, `size` and its two windows are now cached and refreshed
   only when the frame count or a shared-stack data pointer changes -- a nested
   `call()` that grows and shrinks the stack leaves the same count behind a new
   `data()`, so the pointer is compared too. The opcodes that cannot call back
   into the VM index the window directly (a debug `assert` re-checks it);
   anything that may re-enter (a native, a builtin, a closure) keeps the
   checked accessor, whose failure path moved out of line so the accessor
   inlines. The `int`/`int` case of `+ - * / %` and of the four comparisons is
   inlined and falls back to `ops::binary`/`ops::lessThan` for every other tag
   pair, so the promotions, the messages and the `INT64_MIN / -1` guards are
   untouched. `classes` 1219 -> 1047 ms, `arrays` 142 -> 122 ms, `strings`
   27 -> 24 ms, and a 20M-iteration `%` loop (which the JIT rejects) 4573 ->
   2429 ms.

10. **[P1]** Every parameter and local of an interpreted call allocated a
    `Cell` (a `makeRef`, so a `malloc` plus a GC registration).

    A finished frame now moves the cells no closure captured into `cellPool_`
    (`Ref::unique()` decides: a captured cell has another owner), and
    `DECLLOCAL` takes one from the pool instead of allocating; a loop body that
    redeclares the same slot reuses its cell in place. A call with no parameters
    ~96 -> ~80 ns, a four-parameter call ~332 -> ~260 ns; `classes` 1057 -> 991
    ms, `arrays` 120 -> 104 ms, `strings` 25 -> 23 ms, `fib` 559 -> 493 ms.

11. **[P1]** Every `GETGLOBAL`/`SETGLOBAL` took the shared-table mutex
    even in a program with no worker thread. The lock is now taken only while
    `runtimeThreadCount() > 0`: the counter is bumped before a worker starts and
    dropped after it stops, so a zero count means the main thread is the only
    one that can reach the table. A global read+write pair costs ~104 -> ~67 ns
    per iteration.

12. **[P1]** `xs.push(i)` allocated a `Function` per call: the member
    read bound a fresh closure (`makeNative` + `trackNativeCapture`), so 300 ns
    of a 300 ns call was the binding.

    The compiler now marks a member access that is only a call callee (the
    `GETTABLE` right before the argument list), and the VM resolves a marked one
    through a small cache keyed by receiver identity and member name; a member
    read as a value is not marked and still binds a fresh closure, which keeps
    `xs.push == xs.push` false, as the AOT backend already does. The cache holds
    the receiver strongly and not just its address: a string's bound method
    *copies* the text, so an entry keyed by address alone outlived the string
    and answered a later string allocated at the same address (which broke
    `padEnd`, `std.toml` and every other text module). A push costs ~296 -> ~69
    ns, a for-in loop over a built array ~120 -> ~75 ns per step, `arrays` 122
    -> 85 ms and `strings` 24 -> 20 ms.

13. **[P1]** Every `Map` carried a `std::unordered_map` name index, so a
    record, a config table or a class instance paid a hash node per key — more
    to allocate than the handful of keys cost to scan.

    A map now scans its `entries` while it holds at most
    `Map::kIndexThreshold` (8) of them and builds the index on the way past it,
    so a small map allocates its entries only and a large one keeps the O(1)
    lookup. `{x: 1, y: 2}` per iteration 233 -> 174 ns, `{}` plus one insert 172
    -> 128 ns, class construction 3843 -> 3390 ns, `classes` 994 -> 904 ms and
    `classes-shared` 867 -> 792 ms.

14. **[P1]** The VM built a method table and one closure per method for
    every instance. `Point(1, 2)` ran three calls (`$class$fields$Point`,
    `$class$methods$Point`, `$setClass`) and, for each method that captures
    `self`, a closure, its cell and a `methods` map, so a two-field class with
    one method cost 3.4 us per instance against 0.8 us without methods and the
    instance became a garbage cycle (map -> methods -> closure -> cell -> map)
    that only the collector could reclaim.

    The VM now shares one table per class, like the AOT backend (PHASE 6.8).
    `analyzeMethodBuilder` (`include/native/method_table.h`) is the single shape
    check both engines read: a `$class$methods$Name` builder with `self` in, a
    fresh map, one `CLOSURE` + `SETTABLE` pair per method and every method
    capturing exactly the builder's `self`. `VM::prepareSharedMethodTables`
    marks those protos at load, the builder's first call caches its table
    (`sharedMethodSlot`), and every later construction of the class answers from
    the cache without a frame. The stored bodies stay unbound: `memberGet` and
    the fused `boundMethodFor` bind the receiver (`ops::bindUserMethod`) and
    `pushFrameImpl` substitutes a cell holding it for upvalue 0 in *that* frame
    only, so the shared closure is never mutated and a reentrant call on another
    instance cannot see the wrong receiver. A reassigned method copies the table
    first, so the class's other instances keep the original.

    The VM shares under the same rules as the AOT, and both read them from
    `memberNamesReadAsValue`/`isShareableTable`: a method name read as a value
    anywhere keeps the class on the per-instance table (a read must answer a
    bound closure, and `p.m == p.m` answers the same one), and so does a
    `$super$Parent` entry or a method that never mentions `self`.

    Measured best of three on the development host: `cls_d` (fields and `init`,
    2M instances) 4650 -> 3190 ms, `cls_b` (plus a method that reads `self`)
    5910 -> 4190 ms, and `benchmarks/classes.oskl` 905 -> 710 ms. The WASM
    backend keeps the per-instance table: its `memberGet` is generic and has no
    per-proto flag to branch on yet (BACKLOG §6).

    Fixture: `tests/102_shared_method_table.oskl` (VM and AOT parity) pins the
    receiver binding, the reentrant `cross` call, the identity of a read, the
    copy-on-write reassignment and a loop over fresh instances.

### 2. Parser (`src/frontend/parser.cpp`)

6. **[P2]** `warn` deduped its warnings with a linear scan of
   `warnings_` per warning (O(n²) with many overflowing consts). A
   `warningKeys_` set now dedupes in O(log n) and the output order is unchanged.

7. **[P2]** The unary overflow warning read its position off the wrapping
   `Expr` while the binary case read the operator's (`BinaryExpr::opLine`/
   `opCol`), so the two agreed only because `parseUnary` happened to build the
   wrapper with the operator's position. `UnaryExpr` now carries `opLine`/
   `opCol` like `BinaryExpr`, `parseUnary` fills them, and both warnings read
   the node instead of the wrapper.
   `tests/filecheck/overflow_warning.oskl` pins the operator column in both
   shapes.

8. **[P3]** `parseRange` already rejected `1..2..3` with
   `range bounds cannot be ranges (use a variable for a chained range)`, and
   the suggested form (`let first = 1..2; let second = first..3;`) compiles, so
   the item was stale: the suggestion had shipped and nothing pinned it.
   `tests/filecheck/chained_range.oskl` pins the message, the position and the
   caret.

9. **[P3]** `atLambda` answered "is this a lambda head?" with its own scanner,
   which knew only `: Ident [?]`, so `(x: int | string) => ...`,
   `(f: fn(int): int) => ...` and `(b: Box<int>) => ...` were read as
   parenthesized expressions and failed with "expected ')' after the
   expression, found ':'". The head is now parsed with the real grammar
   (`parseParams` for the parenthesized form, `parseTypeAnnotation` for the
   bare one) and the token cursor is restored, so the lookahead cannot drift
   from what the parser accepts. A head that does not parse but is followed by
   a top-level `=>` still answers yes, so `(x: Nope) => x` reports the unknown
   type instead of a stray colon. `tests/09_lambdas.oskl` carries the union,
   callback and bare-union shapes, and
   `tests/compiler_test.cpp::testLambdaHeadIsParsedWithTheTypeGrammar` pins the
   shapes, the plain-parentheses cases and both diagnostics.

10. **[P3]** `parseTypeAnnotation` did not validate that a struct name is known
    at annotation time when the struct is declared later. The pre-scan already
    covered a *local* struct declared further down the file; what it could not
    see was a `struct` declared in another module, because a module's
    declarations are compile-time metadata and the importer never reads them.
    So the documented form `import { now, Date } from std.datetime;` bound `now`
    and failed on `Date` with `unknown type name, found 'Date'`, and the literal
    (`Date { year: 2026, month: 12, day: 11 }`), the wildcard and the qualified
    spellings failed with it. The parser now seeds an imported struct's name,
    type parameters and field names through a `StructScanner` -- the same cached
    per-module probe the enum, interface, class and annotation scanners use --
    in `seedImportedStructs`, which covers the selective, wildcard, qualified
    and aliased import forms. The compiler registers the shapes in
    `registerImportedStructs` from the root chunk and from every block, so
    `compileStructLiteral` validates an imported literal's fields against the
    declaration that lives in the other file, and a selective import accepts a
    struct name as an export (it binds nothing, exactly like an interface or an
    annotation). The FFI half of the item needed no work: those names are a
    fixed vocabulary (`isKnownTypeName`), never a declaration, so there is
    nothing to pre-scan. `tests/151_imported_struct.oskl` covers the four import
    forms, a generic instantiation, a nested literal and the run-time map
    behaviour on the VM and in a native image;
    `tests/errors/imported_struct_missing_field.oskl` pins the field
    validation.

11. **[P3]** `parseFullExpression` consumed an optional `;` before requiring
    `Eof` for every caller, so the terminator was a tolerance of the expression
    itself: string interpolation accepted `"${1;}"` (it compiled and printed
    `1`), where a `${...}` holds an expression and never a statement. The
    terminator is now the caller's decision
    (`parseFullExpression(bool allowTerminator)`): the REPL passes `true`,
    because an entry typed with its `;` (`x + 1;`) must still print its value
    instead of running as a statement that prints nothing, and interpolation
    leaves it off, which makes the `;` an error at its own position.
    `tests/filecheck/interp_semicolon.oskl` pins the message, the column and the
    caret, and `tests/repl/entries.in` gained `2 * 21;` with `42` as its
    expected output so the REPL half cannot regress silently.

### 3. Compiler (`src/frontend/compiler.cpp`)

16. **[P3]** `compileReplEntry` handles a comment-only entry (empty
    block, emits `HALT`); `repl_test`'s `testCommentOnlyEntry` pins it.

### 4. AST (`src/frontend/ast.h`)

1. **[P1]** The iterative teardown (`collectExprChildren` + `collectStmtChildren`
   + the destructor) needs each new node added in three places; a miss is a
   silent leak or a stack overflow. `collectNodeChildren` now names every
   expression and statement node's children in one place, and both destructors
   and `teardownAst` call it through `collectChildren`; a new variant
   alternative without a branch hits a `static_assert`. `YieldExpr` became an
   explicit leaf in the process, and `testDeepAstDestructionDoesNotRecurse`
   drops a 100k-node chain.

### 5. JIT (`src/runtime/jit/jit.cpp`)

8. **[P2]** `emitProto` computes `frameSize = 16 * (numRegs + numLocals +
   1)` and `subRegImm32` takes a signed 32-bit immediate. `analyze` now rejects a
   proto whose frame would not fit, so the interpreter runs it instead of a body
   with a wrapped displacement; `jit_test`'s `testFrameOverflowIsRejected` pins it.

9. **[P2]** `analyze` keeps `numParams <= numRegisters` via
   `numRegs = max(numRegisters, numParams)`; the site now states that invariant
   explicitly instead of leaving it to look accidental.

11. **[P2]** `emitProto` for `LOADK` with `Ty::Top` would fall through to
    `tagOf(Ty::Int)`; the verifier rejects it first, and the LOADK case now
    asserts the invariant.

12. **[P3]** `copySlot` copies only the payload word and the tag byte,
    never a refcount; `copySlotValueAt` now asserts the source kind is scalar so
    a refcounted value cannot silently reach it.

### 6. AOT backend (`src/frontend/native/lower.cpp`, `src/frontend/native/runtime.cpp`)

13. **[P2]** `emitArith`'s float path depends on `emitToDouble` not
    clobbering `Rdi`/`Rdx`. The invariant is stated at the call site, together
    with what the helper may touch (its own tag/payload pair and its xmm
    target), which is what a change to it has to keep. There is nothing to
    assert at run time: the dependency is between emitted instructions, not
    between the emitter's own registers.

14. **[P2]** `emitCompare`'s `orderMixed` used `cg.ucomisd(1, 0)`; it
    now spells `cg.ucomisd(Xmm1, Xmm0)`. The arguments are the same integers, so
    the emitted encoding is unchanged.

15. **[P2]** The measurement was worse than the note: `sizeof(dtoa::Scratch)`
    is 2960 bytes and the caller's text buffer adds 400, so every Float/Double
    interpolation reserved 3360 bytes of stack at its call site -- and `print`
    and the repr builder did the same. The block is now one arena allocation
    (`oskel_dtoa_block`, cached in the hidden global `$dtoaBlock` and created
    the first time a float is formatted), so a conversion costs no stack at
    all; the slot is 16 bytes and a program that never formats a float never
    allocates the block. `tests/native_build_double_format.oskl` formats 500
    values in a loop, and `tests/freestanding_test.cpp` drives the boxed
    printer directly.

16. **[P2]** A range renders as its bounds -- `5..1`, `1..=5` -- in
    interpolation, `str` and `repr`, so a descending range has nothing to
    enumerate and both engines agree on every form.
    `tests/native_build_range_methods.oskl` now pins those three renderings
    ascending, descending, half-open and closed; the descending `toArray`,
    `contains` and `for` cases were already covered there and in
    `tests/05_collections.oskl`.

17. **[P3]** Both slots are documented where they are reserved: the
    `+ 8` alignment word above `frameBytes`, and the `self` slot (plus the mark
    slot) in `emitFunctionPrologue`.

18. **[P3]** Not a divergence. The int path special-cases the value
    because `idiv` faults on it, and it reproduces the hosted engine's answer
    (`a` for `/`, 0 for `%`), which the comment at `intDivCommon` records. A
    float division cannot fault on that operand, so the float path needs no
    guard.

38. **[P1]** AOT runtime errors publish `FILE:LINE:COL:`, the call chain
    (`stack trace:` with `at fn (line:col)` per frame), and the VM's source
    snippet with its caret. The column rides in a second hidden global; the
    chain is a 20-record shadow stack -- ten fixed outer frames plus a ring of
    the innermost ten, so a deep trace elides the middle like the VM -- that
    each lowered function pushes on entry and pops in its epilogue. `pcall`
    rewinds the depth and ring cursor when it catches an error so abandoned
    frames do not leak into a later report. The snippet embeds the source text
    once when positions are enabled, scans it at run time, and counts UTF-8
    code points for the caret; `oskel build` reads the `.oskl` named by an
    `.oskc` image so building from the image still carries the text.
    `tests/aot_runtime_error.cmake` compares the full `LINE:COL`, the whole
    trace and the whole snippet; `tests/native_build_source_snippet.oskl` puts a
    two-byte character before the failing token. The design is in
    `docs/aot-diagnostics.md` §3.2.

39. **[P2]** The WebAssembly backend bound a closure per method call,
    the shape item 35 removed from the native binary: `xs.push(i)` cost ~120 ns
    per call there against ~52 ns through a closure read once into a variable, so
    `benchmarks/arrays.oskl` spent ~30 ms of its 61.8 ms on the binding. The
    method helpers now take the receiver as a parameter instead of reading it out
    of the bound closure's captured cell, so a fused call -- the same
    `fusedMemberCalls` analysis the AOT backend uses, now shared through
    `include/native/lower.h` -- hands the body `(window, argc, recvTag,
    recvPayload)` and allocates nothing; `memberGet` reports through a third
    result whether it already called a method, and a member that is not one
    (`arr.length()`) still takes the ordinary `callValue` path with the same
    error. `methodDispatch` unpacks the cell of a closure for the value path
    (`var f = xs.push`), so a method read as a value still binds one and
    `xs.push == xs.push` stays `false`. Measured on the same host:
    `benchmarks/arrays.oskl` goes from 58.1 ms to 49.1 ms on the module (the
    binary is 12 ms, the VM 115 ms) and a module that uses all four method
    families grows by 309 bytes, because only each branch's tail is duplicated,
    never the name comparisons. `tests/native_build_bound_call.oskl` already
    walked every selector on all three engines; `oskel.build_wasm_bound_call`
    is the module half.

45. **[P3]** A struct in the fixed prefix of a C variadic. The note
    assumed both marshallers would need the eightbyte classification there, and
    that the `sret` shift would have to be folded in before the tail walker
    continues. They did not: `callDynamic` (the VM) and `collectExternThunks`
    (the AOT backend) already place a struct through their ordinary path, one
    `AotThunkParam` per eightbyte -- so the tail's `fixedGpr`/`fixedSse` counts
    were already counting eightbytes -- with a class-MEMORY one in `stackArgs`,
    and a variadic return is a scalar, so there is no `sret`. Lifting the rule in
    `validateSignature` was the whole fix. The real limit is different and older:
    the fixed prefix must stay in the registers, because the tail's outgoing area
    is reserved below the fixed frame, so a prefix that spills is refused. That
    applies to scalars too and now names the rule instead of the generic "cannot
    be resolved by the AOT backend".
    `tests/native_build_variadic_prefix.oskl` covers a one-eightbyte struct, a
    class-MEMORY struct and a scalar-then-struct prefix with an int/double tail,
    all compared with the VM through the preloaded helper
    (`oskel.build_hosted_variadic_struct_prefix`);
    `tests/errors/variadic_prefix_spill.oskl` pins the spill message as a
    build-only test, and `tests/errors/variadic_struct_prefix.oskl` is gone
    because the shape it refused now compiles. A callback in the prefix stays
    refused.

46. **[P1]** The dynamic-FFI builtins are no longer VM-only.
    `dlopen`/`dlsym` are AOT builtins in the **hosted** mode on Linux, macOS
    x86-64 and Windows (`emitDlopenBuiltin`/`emitDlsymBuiltin`, seeded by
    `lower.cpp` under `extras.dynamicLoader`), and `cfn` binds an address to a
    **literal** prototype there: the lowering collects every string constant
    that parses as a signature, builds the same marshalling thunk `extern "C"`
    uses with `AotExternThunk::indirect` set, and the builtin matches the text
    at run time and hands the address to the closure's first upvalue cell, which
    the thunk reads back into `r11` and calls. `r11`, never `rax`: a variadic
    call keeps its vector count in `al`. A prototype computed at run time has no
    thunk and keeps a dedicated message pointing at `extern "C"`; the null
    address keeps the engine's `cannot bind` error. Freestanding (Linux,
    Windows, bare metal) and WebAssembly keep the `dynamicFfiRefusal` message,
    because neither has a loader. Fixtures: `tests/native_build_dyn_ffi_loader.oskl`
    and `tests/native_build_cfn.oskl` (VM/AOT parity; two prototypes, a reuse of
    one, a callable stored in an array and a C variadic),
    `oskel.build_dyn_ffi_cfn_error` (the freestanding refusal). `std.ffi`
    inherits the limit by construction, because it captures the three names when
    it loads (`tests/native_build_std_ffi.oskl`). The original reasoning follows.

    **The dynamic-FFI builtins were VM-only, and
    that is no longer the destination.** `dlopen`, `dlsym` and `cfn` (BACKLOG
    §20 item 10) ask the host for a loader at run time, and a freestanding image
    has none — its C symbols are link-time relocations, which is what an
    `extern "C"` declaration produces. Today the AOT and WebAssembly lowerers
    reject the three names with a dedicated message (`dynamicFfiRefusal` in
    `include/native/lower.h`) instead of the generic "global 'X' is read but
    never assigned" a typo produces, and `tests/check_builtin_parity.cmake`
    lists them in `vm_only`. `std.ffi` is the named layer over the three and
    inherits the limit by construction, because it captures them when it loads
    (`tests/native_build_std_ffi.oskl`).

    A **hosted** image does have a loader, so the limit shrinks in two
    increments. Freestanding (Linux, Windows, bare metal) and WebAssembly keep
    the refusal: neither has a loader to ask.

    Both halves were the AOT backend's work alone: the bytecode, the VM and
    `std.ffi`'s source did not change.

50. **[P2]** `str(array)` was quadratic in the WebAssembly module, in
    time *and* in memory: 211 ms at n = 5 000, 927 ms at 10 000, 7.7 s at
    20 000 and out of memory at 40 000, while the VM and the AOT binary render
    60 000 elements in milliseconds. The `str`/`repr` of an array or a map
    concatenated per element, so every partial string was copied again and the
    arena kept each one.

    Both branches -- and `join`, which had its own copy of the same loop -- now
    go through one emitter, `Runtime::emitAssembleParts`: the caller renders
    each part once into a table and the assembler totals the bytes, allocates
    the result exactly once and copies. 40 000 integers render in 2 ms and the
    module no longer runs out of memory; `oskel.build_wasm_str_repr_large`
    pins a large array, a 2 000-field map, the nested shapes, the empty ones
    and a class instance against the VM.

51. **[P2] A PostgreSQL driver for `std.database`.** The driver landed as
    `std/database/postgres.oskl`, a new module over libpq rather than a change
    to the core: `bindings/postgres/libpq_subset.h` is generated by `bindgen`
    into `std/internal/postgres_bindings.oskl`, `CMakeLists.txt` finds libpq
    and links it into the development engine (`OSKEL_POSTGRES_FOUND`), and the
    driver registers the `postgres`/`postgresql` schemes on import. It maps the
    URL onto a libpq conninfo string, passes parameters as unknown types,
    rewrites `?`/`?n` to `$n` only when the statement has no `$n`, maps
    `bytea` to an array of bytes and `numeric`/date/UUID/JSON to text, and
    reports the server's SQLSTATE on `DbError`. `tests/108_std_postgres.oskl`
    is the VM fixture, `oskel.build_hosted_postgres` the VM/AOT parity run,
    and `oskel.build_postgres_{freestanding,rejects_wasm}` the exit-65
    refusals. CI installs PostgreSQL on every matrix runner and sets
    `OSKEL_TEST_POSTGRES_URL`. The WASM backend gained the AOT read-count check
    for a used `extern "C"` symbol, because an unqualified call through a `.*`
    import left no `nativeUses` entry and bound `nil`. Filed as 50, which
    collided with the closed `str(array)` item 50; recorded as 51 so the two
    numbers stay distinct.

50. **[P2]** `std.zstd` decoded the frame layer only: a compressed block
   (type 2) was refused with `std.zstd.decode: compressed blocks are not
   supported yet`. The block now decodes: the literals section (the Huffman
   tree description, direct or FSE-compressed weights, and the 1- or 4-stream
   backward bitstreams) and the sequences section (the three FSE distribution
   tables in predefined, RLE, compressed or repeat mode, the initial states,
   the interleaved extra bits, the repeat offsets and the sequence execution).
   The FSE and Huffman bitstreams are read backward from the last byte, and
   the sequence values are assembled most-significant-bit first (the
   `BIT_readBits` order) while the Huffman codes use the reversed-code table
   with a least-significant-bit peek; getting those two orders the wrong way
   round decodes the first sequence of every block as a huge literal length.
   A corrupt table, a corrupt stream, an out-of-range offset or a decoded size
   past 100 MB is a dedicated `std.zstd.decode` message, never a guess.
   `tests/100_std_zstd.oskl`, `tests/native_build_zstd.oskl` and
   `oskel.zstd_interop_python` cover it: the fixtures embed a 68-byte frame
   that decodes to the 2 700-byte text, and the interop test decodes Python's
   compressed frames (levels 1..19, 0..100 000 bytes, checksum and content
   size on and off) and re-encodes ours for it to read.

### 8. GC (`src/core/gc.cpp`)

5. **[P2]** `gcCollectIfNeeded` under `OSKEL_GC_STRESS` collected at
   every safe point but no test asserted it. `tests/gc_test.cpp` now has
   `testStressModeCollectsAtEverySafePoint` (compiled only with the option on):
   one call must reclaim a dropped cycle, which is exactly the difference
   between the stress build and the thresholded one.

6. **[P2]** `threshold` grew with `trackedCount` without bound, so a
   program that held N live objects let N garbage ones pile up before the next
   pass and the peak grew with them. The policy is now
   `gcThresholdFor(live) = clamp(live, kGcMinThreshold, kGcMaxThreshold)`
   (10 000 .. 1 048 576): below the cap the cost per allocation stays constant,
   above it a collection costs up to `live / kGcMaxThreshold` per allocation in
   exchange for a bounded peak. The policy is a pure function in `gc.h` so
   `testThresholdPolicyIsCapped` pins it without allocating a million objects.

7. **[P2]** No test drove allocation and release from several workers at
   once, so the atomic reference count and the thread-local deferred-destruction
   list were only exercised serially. `tests/89_std_thread_gc.oskl` runs four
   workers that build and drop a self-referencing array plus a closure over a
   map 200 times each, publish a map per iteration through a `Channel`, and the
   main thread keeps every message past the joins: the totals are exact
   (checksum, count, received) and the file also passes under
   `-DOSKEL_GC_STRESS=ON`, where a wrong quiescence check would collect while a
   worker runs. `oskel.build_hosted_thread_gc` runs it as a hosted image, whose
   arena has no collector, so the totals are the contract both engines share.

### 10. Errors and diagnostics (`src/core/errors.h`, `src/frontend/diagnostic.cpp`)

2. **[P2]** `printSnippet` counts the caret column from the **code
   points** of the prefix (`displayColumns` counts non-continuation bytes) while
   `col` is in bytes, so a multibyte character before the token lands the caret
   on the right column. `testDiagnosticSnippetUtf8Caret` pins a two-byte `é`
   before the offending `;`: the caret sits one byte before it, not two past it.

5. **[P3]** `printRuntimeError` elides frames after 10+10; the boundary
   is verified: a 20-frame stack prints whole and a 21-frame stack reports
   `... 1 more ...` with the same 20 frame lines.
   `testRuntimeTraceElision` pins both sides of it.

### 11. Lexer (`src/frontend/lexer.cpp`)

2. **[P2]** `skipQuoted` for an interpolated string is not fragile: a
   `${...}` calls `scanInterpolation`, which calls `skipQuoted` again on a
   nested `"`, so a string inside an interpolation that itself contains `${...}`
   stays balanced. `testNestedInterpolation` in `lexer_test` pins it.

5. **[P2]** `lex` validates that the source is UTF-8 before lexing:
   an invalid lead byte, an overlong form, a surrogate half, a code point above
   U+10FFFF or a truncated sequence is `source is not valid UTF-8` at the byte's
   line and column. `tests/lexer_test.cpp` pins every shape and the position;
   an escaped `\xFF` stays valid because it is not a source byte.

### 16. ELF and PE emitters (`src/frontend/native/elf.cpp`, `src/frontend/native/pe.cpp`)

4. **[P2]** `buildStaticPe` took an `rdata` block it never used (the
   backend emits its data islands inside `.text`); the parameter is gone and
   every caller is updated, so the signature no longer promises a section the
   emitter cannot produce. `.pdata`/`.xdata` are still generated from
   `FunctionUnwind`.

---

## Closed item index

The one-line record of every closed item, decided or out of scope. They keep
their original numbers so `§N #M` references resolve; the longer write-ups of
the recently closed ones are above, and the rest is in the git history. Item
numbers are stable and never reused.

### 1. VM (`src/runtime/vm.cpp`)

- #1 — `ITER` over a map yielded only the key; `for k, v` then did a `$mapValue` lookup per iteration. (closed).
- #2 — `ITER` (and `compileForIn`) used `instruction.jump` as the output register. (closed).
- #6 — `scratchCells_` grew without bound across nested calls and was never reclaimed until the next `run()`; `VM::call` now clears its cell and drops the slots of calls that already returned. (closed).
- #7 — `Jit::get`/`getHot` keyed on the `Bytecode` object alone; `Bytecode::revision`/`touch()` now makes an edited proto recompile (and restart the tier). (closed).
- #8 — the frame window was derived in the VM and in the JIT's analysis; `Bytecode::frameRegisters()`/`frameLocals()` is now the one derivation. (closed).

### 2. Parser (`src/frontend/parser.cpp`)

- #1 — `resolveTopLevelConsts` builds `reordered` but it is identical to the input: the hoisting the comment promises is not implemented, and the inline... (closed).
- #2 — `parseStructLiteralBody` does not support the shorthand `Point { x, y }`. (closed).
- #3 — `parseSwitch` accepts only literals and ranges as `case` labels; a `const` label (`case FOO:`) fails. (closed).
- #4 — `parseImport` did not reject `from` being a user variable, so `import { x } from from;` was ambiguous, and `import m.from;` silently resolved a... (closed).
- #5 — `parseProgram` pre-scanned `structNames_` without requiring `struct` to be followed by `{`, so a malformed declaration was either registered... (closed).
- #7 — the unary overflow warning read the wrapper's position while the binary case read the operator's; `UnaryExpr` now carries `opLine`/`opCol` like `BinaryExpr`, and a FileCheck case pins both columns. (closed).
- #8 — `parseRange` already suggested the alternative ("use a variable for a chained range") and the suggested form compiles; the item was stale, and `tests/filecheck/chained_range.oskl` pins the message. (closed).
- #17 — User-defined annotations landed (`@interface`, docs/language.md §7.8): named fields with an optional type and default, validated against each use (unknown field, duplicate, missing required field, non-constant value, wrong type), compile-time metadata only so the bytecode is identical with and without them. (closed).
- #10 — An imported `struct` is a type name and a literal in the importing module: the parser seeds its shape through the module probe and the compiler validates the literal's fields against the declaration, so `import { Date } from std.datetime;` plus `Date { year: 2026, month: 12, day: 11 }` works in all four import forms. (closed).
- #11 — `parseFullExpression` swallowed an optional `;` for every caller, so `"${1;}"` compiled; the terminator is now the caller's choice (the REPL keeps it, interpolation does not), pinned by `tests/filecheck/interp_semicolon.oskl` and `tests/repl/entries.in`. (closed).

### 3. Compiler (`src/frontend/compiler.cpp`)

- #2 — `compileBlockBody` split into `registerBlockMetadata`, `hoistBlockFunctions` and `compileBlockStatements`. (closed).
- #3 — the predeclared local slot now lives on `LetStmt`/`FnDeclStmt` (`predeclaredSlot`) instead of two `unordered_map`s keyed by node address. (closed).
- #4 — `compileWhile`/`compileDoWhile`/`compileFor`/`compileForIn` now use one `LoopScope` guard for `loops_.push_back`, `deferMinDepth`, body compilation and `pop`. (closed).
- #1 — `checkAssignable` and `assignError` duplicate logic; a change in one can be missed in the other. (closed).
- #5 — `compileImport` does not reject an alias that collides with a declared struct (an alias `Point` and a `struct Point` coexist; the winner is... (closed).
- #6 — `compileTry`/`compileReturn` emit `emitDeferredBlocks(1)` before `RETURN`; the interaction of `try` inside a block with a `defer` was untested. (closed).
- #7 — `compileCatch` does not emit `emitDeferredBlocks` on the fallback path; whether a fallback block's `defer` runs was undefined. (closed).
- #8 — `compileExternBlock` does not reject a symbol that collides with a builtin (`print`, `len`, ...), which then shadows it silently. (closed).
- #18 — Unions have no consumer: flow-sensitive narrowing landed on `type`/`isError`/`nil` checks in an `if`, so a union alternative can be used where a single type is required (docs/language.md §4.5). (closed).
- #14 — `@Public` exports a top-level `_`-prefixed name: the module table, the symbol list a selective import validates and the `@Deprecated` propagation all honour it (docs/language.md §7.7.2). (closed).
- #15 — The `compileStructLiteral` comment now says the map follows the declaration order, not the literal's order. (closed).
- #17 — The REPL entry split is structural (try an expression, fall back to a program) instead of the `isStatementStart` keyword heuristic; `repl.entries` covers declarations and expressions. (closed).

### 5. JIT (`src/runtime/jit/jit.cpp`)

- #2 — `Jit::get` cached failures (a null function) with no size cap, so a long REPL session held every entry's `Bytecode` and executable mapping alive... (closed).
- #3 — `JitFunction::call` did not validate `args.size() == numParams`; `jitFor` checks first, but a direct `call` did not, so a shorter vector was an... (closed).
- #4 — `Jit::get` keys on `proto.get()`; if a `Bytecode` is freed and another lands at the same address the cache returns the wrong JIT. (closed).
- #5 — `jitHostSupported()` does not cover macOS. (closed).
- #6 — On Windows `JitCode::assign` always returns false; the user gets no JIT and no message. (closed).

### 6. AOT backend (`src/frontend/native/lower.cpp`, `src/frontend/native/runtime.cpp`)

- #1 — VM/AOT divergence in collection methods: the array methods bind in AOT (`push`/`pop` in PHASE 7c.3c, `shift`/`unshift`/`insert`/... (closed).
- #2 — VM/AOT divergence in structural equality: `[1,2] == [1,2]` is true in the VM (content) and false in AOT (identity). (closed).
- #3 — VM/AOT divergence in `try`/`catch`: `$isError` in AOT used to always return false, so `try`/`catch` never caught. (closed).
- #4 — `pcall` is implemented in AOT (BACKLOG §6 item 4): the builtin calls the callee and turns a raised runtime error into a value, so `pcall` returns... (closed).
- #5 — `error()`/`makeError` is now implemented in AOT (PHASE 7c.5c): `error(message, code?)` builds a real error value, and `type(err)`, `isError`,... (closed).
- #6 — The AOT map has a lazy hash index; `map.get` is O(1) like the VM. (closed).
- #7 — VM/AOT divergence in string iteration: AOT allocates one `AotString` per character; a 1M-char string means 1M arena allocations. (closed).
- #8 — `emitContains` for arrays uses `AotCompareOp::Eq`, which used to be identity for arrays/maps; now that equality is structural, `in` over an array... (closed).
- #9 — `emitMemberGet` for a string binds every string method the VM exposes (`upper`, `lower`, `trim`, `trimStart`, `trimEnd`, `split`, `lines`,... (closed).
- #10 — `emitIterNext` for `str` allocates a string per character — same as item 7, and blocked on the same arena limit. (closed).
- #11 — `collectGlobals` does not detect name-resolution cycles: a `GETGLOBAL` of a name assigned only inside a never-called function is accepted and... (closed).
- #12 — `collectGlobals` pre-assigns builtin slots in first-read order; a `var print` then overwrites the builtin. (closed).
- #19 — AOT FFI landed for scalars, `cstring`, `ptr`, structs by value and callbacks; callbacks now also cross the boundary on Windows (Microsoft x64) and x86-64 macOS (System V), in both engines. (closed).
- #20 — VM/AOT divergence in string iteration: `emitIterNext`'s `str` branch built the character but fell through into the `range` block, which overwrote... (closed).
- #21 — VM/AOT divergence in negative string indexing: `"abc"[-1]` is `"c"` in the VM (`ops::normalizeIndex` rebases a negative index against the... (closed).
- #22 — VM/AOT divergence in a function's text representation: `repr`/`str` of a named function is `<fn name>` in the VM (`<native fn name>` for a host... (closed).
- #23 — VM/AOT divergence in the value of a returned `cstring` (PHASE 7f.6). (closed).
- #24 — Silent memory corruption when a rendered collection crossed the string builder's 64-byte initial capacity. (closed).
- #25 — The fourteen host-dependent builtins were seeded in AOT; no builtin is VM-only. (closed).
- #27 — A callback stored by C for a later call worked in AOT but not in the VM. (closed).
- #28 — A callback returning a struct by value was supported by the VM (the descriptor/closure stub) and rejected by the AOT backend. (closed).
- #29 — A callback stub occupied one `mmap` page per registration. Both engines now fill 512-byte slots in a shared page (eight per 4096-byte page), make the page writable only while a slot is copied, and keep it executable afterwards; the page still lives for the process lifetime because C may store the pointer. `tests/native_build_extern_callback_pool.oskl` checks that twelve registrations share at most two pages and that the first and last callbacks still run. (closed).
- #31 — VM/AOT divergence in reading a global before it is assigned: the VM fails with `runtime error: undefined variable '<name>'` and exit 70, while the... (decision).
- #33 — The emitted arena was one fixed 1 MiB region, mapped at entry and never grown, so a program that allocated more -- 10 000 `arr.push` calls, a 20... (closed).
- #35 — A bound method read no longer allocates; the AOT fuses the call. (closed).
- #36 — `join` is linear in AOT and WASM. (closed).
- #37 — The WASM host harness truncated a linear-memory address above 2 GiB: the JS API passes an `i32` parameter as a *signed* number, so the `ptr` the... (closed).
- #41 — `std.thread` has a hosted AOT thread entry (PHASE 15.2a) and a hosted
  AOT `Mutex` (PHASE 15.2b): `threadStart`/`threadJoin`/`threadIsAlive`/
  `threadCurrentId`/`threadSleep`/`threadYield` run on real OS threads, each
  worker gets its own arena and the global table stays shared, and `Mutex` is a
  `pthread_mutex_t`/`SRWLOCK` behind a 64-slot handle table whose ids are
  1-based indices, so a forged id is a clean error and never a wild read. Two
  threads calling `Mutex()` for the first time at the same instant can race on
  the table (the VM serializes its registry), so create mutexes before starting
  workers; the table holds 64 mutexes. `Channel` (PHASE 15.2c) is a real OS
  queue behind the same kind of handle table: a record holds the host mutex and
  condition variable plus head/tail/count/capacity/closed, the queue is a
  singly-linked list of 24-byte arena nodes recycled through a per-channel
  free-list, `send` parks while a bounded channel is full and `receive` parks
  while it is empty, and every mutation broadcasts so the opposite waiter
  wakes. `send` on a closed channel raises and `receive` returns an error value
  once the queue drains, which is the VM's asymmetry. The table holds 64
  channels and its first-use allocation races the same way the mutex table
  does. Freestanding and WASM keep rejecting the module with exit 65. The
  VM-side GC is quiescent while workers run, so worker-created cycles are
  reclaimed after the last join.
- #43 — VM/AOT divergence in the *value* of a thread, mutex or channel handle:
  the VM numbers all three surfaces from one `nextId_` counter, while a
  compiled image keeps one table per surface, so `thread.start(...)` followed
  by `Mutex()` yields `2` for the mutex in the VM and `1` in the image. The
  handle is still usable on both engines and every operation behaves
  identically; only the printed number differs. A fixture must therefore never
  print a handle, and the error messages that name one (`channel 3 does not
  exist`) are only comparable by their tail. Unifying the numbering would mean
  one shared counter in the image across three tables; (open, deliberate).
- #42 — the AOT register file lives in the frame, so a pure integer loop
  reloads and stores every operand per operation. `arith` (20 000 000
  iterations of `s = s + i * 2`, no allocation) takes 173.8 ms in the
  freestanding image against 13.9 ms in the VM with the JIT and 47.8 ms on
  Node, the one row of the suite where the JIT beats the binary. `emitIntArith`
  already inlines the `int op int` case, so the gap is the memory traffic and
  the tag checks per operation, not a helper call; `fib`, `arrays` and
  `strings` stay ahead of the JIT because their per-item cost is a call or an
  allocation, which dominates. The loop itself is the cost: a variant that
  only increments `i` still takes 125.1 ms (6.3 ns per iteration, ~19 cycles),
  and `s = s + i` adds 24.7 ms. The emitted loop moves every operand through
  16-byte frame slots -- load into `-0x10`, compare, store the `Bool` result,
  reload it, convert to truthiness -- so each iteration is a chain of
  store-to-load forwards (~5 cycles each) instead of `inc`/`cmp`/`jl` on a
  register. (open: register allocation for hot loops).
- #44 — A Windows freestanding image that raised a runtime error from inside an
  async step exited with an access violation (`0xC0000005`) instead of 70. The
  `$wait` builtin's descriptor frame was 536 bytes (8 mod 16), so its calls ran
  misaligned for the Win64 ABI and the fail sink's `ExitProcess` faulted inside
  kernel32; the frame is 528 bytes and `sbAppendEscaped` is 48. The reproducer
  was `awaitReady` on a file handle, which the Windows prelude refused; the
  Windows descriptor binding (item 32) now waits on kernel handles, so
  `tests/73_async_event_loop.oskl` passes there and is registered in
  `oskel_aot_parity_fixtures`. Bare metal still has no descriptor source;
  item 32 tracks that capability gap. (closed).
- `std.clib` is portable across the three hosted destinations (was open §6 item
  41, a number that collided with the closed `std.thread` entry above): the
  `cErrno()`/`cSetErrno()` builtins bind the accessor the target's C library
  names -- `__errno_location` on glibc and musl, `__error` on macOS, `_errno` on
  the UCRT -- so `std/clib.oskl` is a thin wrapper with no `extern "C"`
  declaration of an accessor, no `buffer(4)`/`memcpy` dance, and no Linux-only
  refusal. `oskel build` still refuses a freestanding image and WebAssembly,
  which have no C library, and `oskel.build_clib_hosted` runs the fixture on the
  VM and as a hosted image on Linux, macOS and Windows. The `E*` constants that
  differ per C library (`EAGAIN`, the socket and name errors) are resolved when
  the module loads through `platform()`, so a macOS or Windows program compares
  `errno()` against the right number; a constant the target does not define
  keeps the Linux value. `tests/native_build_clib.oskl` pins all 50 on the three
  hosted platforms. (closed).

- #46 — The dynamic-FFI builtins are no longer VM-only: a hosted image seeds `dlopen`/`dlsym`, and `cfn` binds an address to a literal prototype through a per-signature thunk, so `std.ffi`'s `bind`/`bindNamed`/`resolve` work; freestanding and WebAssembly keep the loader refusal. (closed).

- #51 — A PostgreSQL driver for `std.database`: `std.database.postgres` over libpq, `bindgen`-generated bindings, `?`/`$n` rewrite, SQLSTATE, hosted parity and the two exit-65 refusals; CI installs PostgreSQL on every runner. (closed).

- #50 — `std.zstd` decodes compressed blocks: Huffman literals (direct and FSE-compressed weights, 1 and 4 streams) and FSE sequences (predefined/RLE/compressed/repeat tables, repeat offsets), with the frame layer and the interop test. (closed).

### 7. FFI (`src/runtime/ffi.cpp`)

- #1 — `extern "C"` does not support variadics; `printf` cannot be declared. (closed).
- #2 — `extern "C"` does not support structs larger than 16 bytes by value (System V passes them via a hidden pointer / `sret`). (closed).
- #3 — `extern "C"` does not support callbacks returning structs (scalars only). (closed).
- #4 — `extern "C"` does not support nested callbacks (a callback that takes another callback). (out of scope).
- #5 — `extern "C"` does not support `long double`. (out of scope).
- #6 — `extern "C"` does not support `__int128`. (out of scope).
- #7 — `extern "C"` does not support arrays by value. (out of scope).
- #8 — `extern "C"` does not support C unions. (out of scope).
- #9 — `extern "C"` does not support bitfields. (out of scope).
- #10 — `extern "C"` does not support C enums (only `int`). (not a bug).
- #11 — `installExtern` does not detect two `extern "C"` declarations of the same name in different modules; the last wins silently. (closed).
- #12 — `wrapPointerValue` for `cstring` calls `strlen`, which reads past the buffer if the pointer is not NUL-terminated — UB from a host that returns a... (closed).
- #13 — `oskellCallbackTrampoline` catches `std::exception` with a generic message; a non-`RuntimeError` type is lost. (closed).
- #14 — `CallbackObj::pendingError` is not reset between invocations; a second call sees the first call's pending error. (not a bug).
- #15 — `makeExternNative` does not validate `address != nullptr` (the caller does). (closed).
- #16 — `makeCallback` does not validate that the value is a `Func` before building the `CallbackObj` (the caller does). (closed).
- #17 — `dispatch` for callbacks is limited to `kMaxExternArgs = 6`; the error message does not say so. (not a bug).
- #18 — `pointerAddress` for a `str` used `asStr().c_str()`, so a C function that
  wrote through a `cstring`/`ptr` argument could mutate the Oskel string. The
  VM now copies each string into a per-call buffer, matching the AOT backend's
  arena copy; the mutation is visible only through the returned handle. (closed).
- #19 — `installExterns` recurses over children; make it iterative for deep module trees. (closed).
- #20 — FFI under `oskel build` is hosted-only. (decision).
- #21 — A callback returning a `cstring`/`ptr` stored a pointer into the
  temporary `Value` the callback returned; C could keep it after the callback
  returned. The development engine now retains the value in the `CallbackObj`,
  matching the AOT arena. (closed).
- #22 — A callback with a struct parameter was rejected by both engines. The
  VM and the AOT backend now rebuild the map from the register eightbytes or
  the incoming stack area (class MEMORY), and `bindgen` emits the declaration
  instead of skipping it. Nested struct fields followed in PHASE 7f.18: the
  layout is recursive, so a callback, argument or return may carry one. (closed).

### 8. GC (`src/core/gc.cpp`)

- #1 — `gcCollect` did not run at `SETTABLE`/`GETTABLE` safe points, only at `CLOSURE` and `NEWTABLE`, so a loop that only mutated self-referencing... (closed).
- #2 — `gcCollect` is not reentrant; the `collecting` flag silently ignored a nested call. (closed).
- #3 — `GcNode::track()` does not validate that the object is not already tracked (`link()` does). (not a bug).
- #4 — `gcCollect` does not handle objects created during collection: a `clear` that creates an object moves `registryHead` and can invalidate the... (closed).

### 11. Lexer (`src/frontend/lexer.cpp`)

- #1 — `normalizeNewlines` rewrites the whole source before lexing, so `col` counts the normalized source, not the original (`\r\n` is 2 bytes but 1 column). (not a bug).
- #3 — `readEscape` for `\uXXXX` does not handle surrogates (`\uD800` becomes invalid UTF-8). (closed).

### 13. Ops (`src/runtime/ops.cpp`)

- #1 — Integer arithmetic wraps; the overflow warning is compile-time only. (decision).
- #2 — `binary` `StarStar` with an int base and a negative exponent falls to `std::pow` and yields a double, not an int. (closed).
- #3 — Shift counts outside 0..63 raise the same message in the VM and AOT. (closed).
- #4 — `indexGet` for a map with a missing key returns `nil` (JS-style) while Python raises; the language rule is now settled: a *map* read of a missing... (closed).
- #5 — `indexSet` for an array with `index == length` pushes (Lua-style); the rule is kept and pinned: `a[len] = v` appends, anything beyond raises... (closed).
- #6 — `memberGet` for a map with a missing non-method member returns `nil`; the AOT path matches, and so does writing through a member (`m.c = 3` adds... (closed).
- #7 — `binary` `Plus` on two arrays concatenates; done in PHASE 7c.3b (`oskel_array_concat`); the VM is the reference and the AOT path matches it. (closed).
- #8 — `lessThan` for bool (`!left && right`) is correct but subtle. (closed).

### 14. dtoa (`src/frontend/native/dtoa.cpp`)

- #1 — No NaN/Inf tests; the special path in `emitFormatDouble` is uncovered. (closed).
- #2 — No explicit subnormal tests; the `fSub` path (`(2^52 + frac52) >> (926 - be)`) is delicate. (closed).
- #3 — No stability test across invocations; if the scratch is not cleaned the second call can return garbage. (closed).
- #5 — The fixed-vs-scientific rule in `emitFormatDouble` is undocumented (`1e6 -> 1e+06`, `1e4 -> 10000`, `1e-4 -> 1e-04`). (closed).
- #6 — `emitFormatDouble` returns `-0` for `-0.0`; matches `std::to_chars`. (closed).

### 16. ELF and PE emitters (`src/frontend/native/elf.cpp`, `src/frontend/native/pe.cpp`)

- #1 — `buildStaticElf` never received `rodata` (always `{}`); either use it or drop the parameter. (closed).
- #2 — `buildStaticElf` did not set `p_memsz` for `.rodata` when its size is not a page multiple. (closed).
- #3 — `buildStaticElf` error paths (`text.empty()`, `entryOffset` out of range) throw `std::runtime_error` but had no tests. (closed).

### 17. Arena (`src/frontend/native/arena.cpp`)

- #1 — Arena allocation returns null on invalid alignment; that is the error signal by design. (decision).
- #2 — A zero-size arena allocation consumes one aligned slot so live pointers stay distinct. (decision).
- #3 — `Arena` has no `reset()` that keeps the block (`PlatformFreestanding` does); add one for symmetry. (closed).

### 18. Platform

- #1 — `PlatformPosix::lookupSymbol` on Windows did not search `kernel32.dll`, so an `extern "C"` to the Win32 API (`GetTickCount`, `Sleep`, ...) failed... (closed).
- #2 — `PlatformPosix::lookupSymbol` on POSIX relies on `dlsym(RTLD_DEFAULT)`, which needs the executable's symbols in its dynamic symbol table. (closed).
- #7 — `PlatformPosix::lookupSymbol` on Windows does not search the other DLLs the process has loaded, so a `std.internal.sdl` program linked against... (closed).
- #3 — `PlatformFreestanding::alloc` rejects a zero or non-power-of-two
  alignment instead of rounding to a wrong address; `tests/freestanding_test.cpp`
  pins both refusals and a 64-byte request. (closed).
- #4 — `Platform::open` takes the creation mode (default `0644`);
  `PlatformPosix` passes it to `::open` and maps the write bit to `_S_IWRITE`
  on Windows, and `PlatformFreestanding` passes it to `openat`. `vm_test`
  creates a `0600` file and reads the mode back. (closed).
- #5 — verified: `print`, `writeErr` and the diagnostics flush after every
  write, so a later error cannot overtake buffered output;
  `PlatformPosix::flush` forwards to the stream. (closed).
- #6 — noted at `rawSyscall`: MSVC does not accept the inline asm, so the path
  is GCC/Clang on Linux x86-64 and every other host uses the stub. (closed).
- #8 — `input()` was bare-metal only in AOT. `emitLineReader` binds `entry.read`
  on every prelude (fd 0 on POSIX and hosted Windows, `GetStdHandle` +
  `ReadFile` freestanding Windows, the keyboard bare metal), the builtin maps a
  negative read to `nil`, and `tests/build_binary.cmake` feeds
  `native_build_input.stdin` to both engines through `OSKEL_STDIN`;
  `oskel.build_binary_input` and `oskel.build_hosted_input` are the coverage.
  (closed).

### 19. Tests

- #1 — Widen the curated AOT parity list. A sweep of the 108 `tests/*.oskl` scripts no CMake target named found 96 that already agreed with the VM and three that did not (`44_range_length`: `len(range)` overflowed where `.length` saturated; `58_classes` and `61_class_field_typo`: the class-field error was a fixed "class instance has no such field"). All three are fixed, and all 96 are registered through `oskel_aot_parity_fixtures` in `CMakeLists.txt`, which is what makes the sweep a gate instead of an exercise. The thirteen scripts that stay unregistered, and why: `29_extern_c`, `31_ffi_struct`, `32_ffi_callback`, `33_extern_single`, `53_ffi_variadic`, `54_extern_float_args` and `114_ffi_win32` are freestanding `extern "C"` programs (their hosted counterparts are `native_build_extern_*`, and `oskel.build_extern_error` pins the refusal); `134_net_async` and `133_http_client_roundtrip` import modules that need a hosted binary, and `87_std_thread` does too; `import_short_name_conflict` is a compile-error fixture with no program to run; `std_test_failure` exits 1 on purpose (it drives the framework's failure path); and `23_pcall` reads a never-assigned global, which the AOT backend rejects at compile time instead of raising at run time, so `pcall` cannot catch it -- a deliberate static check, documented in `DEVELOPMENT.md`. `73_async_event_loop` is registered now that Windows waits on real descriptors.
  `export_fn` is unregistered too: the AOT backend has no C entry point for it
  yet, and `oskel.build_rejects_export_fn` pins that refusal instead. (closed).
- #2 — Add an AOT test that `try`/`catch` catches an error, `pcall` recovers, `error()` works and structural equality matches the VM. (closed).
- #4 — Add `map`/`filter`/`reduce` tests with a VM closure callback. (closed).
- #5 — Add an `ITER`-over-a-non-iterable test. (closed).
- #6 — Add dtoa NaN/Inf, explicit subnormal and cross-invocation stability tests. (closed).
- #7 — Add an `OSKEL_GC_STRESS` test run. (closed).
- #8 — Add `lower_test.cpp` cases for `RETURN` in the root chunk and for a `JMP` to exactly `size`. (closed).
- #9 — Add `vm_test.cpp` cases for `GETUPVAL`/`SETUPVAL` with a null cell, `runFrames` with `fail()` outside `call()`, and `RETURN` in the root chunk. (closed).
- #10 — Add `compiler_test.cpp` cases for a `Point` alias plus a `struct Point`, `try` inside a block with a `defer`, and `catch` with a fallback block... (closed).
- #11 — Add `module_test.cpp` cases for two `extern "C"` of the same name in different modules and for `import` with `from` as a user variable. (closed).
- #14 — Add `pe_test.cpp` error-path tests. (closed).

### 20. Tooling and project

- #1 — Add `clang-format` with a committed config and a check in CI. (closed).
- #3 — `Env` was deleted; the VM keeps locals in reference-counted `Cell`s. (closed).
- #4 — The JIT stays on by default in the development engine and is never in `oskelc` or `oskel build`. (decision).
- #5 — `CHANGELOG.md` exists and follows Keep a Changelog; keep it updated before each tag (see `docs/RELEASING.md`). (closed).
- #6 — Add `CONTRIBUTING.md` (the rules now live only in `DEVELOPMENT.md`/`AGENTS.md`). (closed).
- #7 — Add an `oskel.toml` for native dependencies. (closed).
- #10 — `dlopen`, `dlsym` and `cfn` landed as builtins: a shared library is
  opened at run time, a symbol is resolved in it, and `cfn(address, signature)`
  binds the address as an ordinary function value. The signature is the C
  prototype the compiler reads from a declaration (`"double(double,double)"`,
  with `...`, `"(int)"` for a `void` return and `"int(void)"` for no
  parameters), so it goes through `validateSignature` and the same marshalling
  thunks a declared symbol does; `dlopen(nil)` is C's `dlopen(NULL)`, the
  running process. A failure raises with the loader's own message, so `pcall`
  can recover. `oskel build` rejects the three names on every target: a native
  image has no loader, and its C symbols are link-time relocations.
  `tests/90_dyn_ffi.oskl` covers the calls and the rejections.
- #11 — `oskelp`: the local registry (`$OSKEL_REGISTRY`) landed with semver requirements (exact, `^`, `~`, comparators, wildcards and a conjunction), so a... (closed).
- #12 — `oskelp`: `add`, `remove`, `publish`, `update` and `outdated` landed. (closed).
- #14 — `oskelp`: multi-member workspaces landed. (closed).
- #15 — `oskelp`: the built-in `@Test` attribute landed; `oskelp test` discovers the marked functions through `oskelc --list-tests` and runs each in its own process, while a file without `@Test` keeps the whole-program contract. (closed).
- #17 — `oskelp test <filter>` landed: a case-sensitive substring selects tests by file path or `@Test` name, the summary counts the filtered-out tests, a no-match filter succeeds, and `--native` follows the same selection. (closed).
- #18 — `oskelp bench [<filter>]` landed: the ordinary programs under `benches/` are timed over `--iterations` runs, the filter selects by path, `--native` times the compiled binary, a failure exits `101`, and the workspace root covers every member. There is no `@Bench` annotation and no compiler change. (closed).
- #19 — An unknown type name names what the import pre-scan probed
  (`this file imports: mod.Dog`), and the three module probes keep the
  `CompileError` they used to swallow, so a type a *broken* module should have
  declared is reported with that module's own file, line and reason instead of
  `unknown type name`. `tests/run_import_diagnostic_case.cmake` pins both
  messages and the import that works. `installModuleProbes` installs the probes
  and their failure log in one call. (closed).
- #30 — `oskelp metadata` landed: a stable JSON view of the workspace root, target directory, packages, `bin`/`test`/`bench` targets and resolved graph. `--no-deps` reads only manifests, `--package` narrows to one member and its closure, `--format-version` accepts `1`, and the full form refreshes `oskel.lock` without materialising `.oskel/deps`. (closed).
- #31 — **macOS x86-64**: a hosted image that starts and joins threads dies
  with `SIGBUS` *after* printing its whole, correct output, so
  `oskel.build_hosted_thread_mutex`, `_channel`, `_sync`, `_pcall` and
  `oskel.build_hosted_sqlite` fail on `macos-15-intel` while every one of them
  passes on Linux. The crash is at process exit: the last line the fixture
  prints is present, `pthread_join` has returned, and nothing of the program is
  left to run. The same set is red on `develop` (PR #662's macOS job failed on
  it, 13 tests red, before the branch that found it existed), so it is not a
  regression from the loader work. Ruled out locally on Linux: valgrind reports
  no invalid access, and the binary still passes with `ulimit -s 512`, so a
  shallow worker stack is not it. Next step needs a macOS host: run
  `tests/native_build_thread_mutex.oskl` as a hosted image under `lldb` and
  read the faulting frame, which the CI log cannot show. `build_hosted_thread`
  (start/join only, no primitive to create or destroy) passes, so the search
  starts at what the failing fixtures do on top of it.
- #32 — **Windows**: `cxxbind.skia` failed `measureText` (the assertion read 0)
  while drawing worked, the signature of a null platform font manager:
  `SkFontMgr_New_DirectWrite()` returned nothing, `SkTypeface::MakeEmpty()`
  took over and every advance read 0. The vcpkg port is built with its `core`
  feature, which drops the port's defaults, so the DirectWrite manager can be
  absent even though COM is initialized. The shim now falls back to
  `SkFontMgr_New_GDI()` (compiled on every Windows target) when DirectWrite
  returns null, and the fixture names the advance it measured. Linux and macOS
  measure text correctly. (closed).

- #48 — The Oskel `oskelp` matches the reference on the command line and on the
  manifest surface. `arguments.parse` takes the valued options and the flags a
  command declares and rejects anything else with
  `oskelp <command>: unknown option '<arg>'` and exit 64 (`outdated` keeps
  "unexpected argument", as its reference does). The manifest loader collects
  the reference's warnings (`[package] unknown key`, `dependency '<n>' unknown
  key`, `unknown section`) and `workspace.reportWarnings` prints them from the
  same commands (not `tree` or `clean`); `authors` is validated and kept; a
  package or dependency name must be an Oskel identifier; `entry` defaults to
  `src/<name>/main.oskl`; a path dependency's `version` is validated and
  compared; a dependency is loaded from `<dir>/oskel.toml` exactly, with its
  `dependency '<n>':` prefix, name check and version check; and a missing
  manifest reports `cannot read '<file>'`. A dependency whose `src/<name>/` is
  missing reports `cannot read '<dir>': No such file or directory` and exit 1
  (a path that exists but is not a directory keeps the package-shaped message
  and exit 1). The rest of the command line matches too: a valued option with
  no value is `oskelp: option '--target' needs an argument`, a positional
  argument a command does not take is an unexpected argument, a second name or
  filter is rejected, `--` is an unknown option to the hand-written commands, an
  unexpected argument to the project ones and forwarded by `run`, and `-h`
  prints the help and stops (the reference's project commands printed it and
  then ran the command, which they no longer do). `--name=value` is accepted
  here and rejected by the reference, which spells only `--name value`: a
  deliberate superset. `oskelp.oskl_suite` and `oskelp.end_to_end` replay one
  fixture per message.
- #49 — The C++ `oskelp` reference implementation was deleted. The Oskel
  program in `tools/oskelp` is now the only implementation: `oskelp` is a
  launcher that runs it on the VM, the installed package ships the source under
  `share/oskelp/src`, and `oskelp.oskl_suite`, `oskelp.oskl_native` and
  `oskelp.end_to_end` replace `oskelp.oskl_parity` and `tests/oskelp_test.cpp`.

### Documentation

These were spec/compiler contradictions rather than numbered backlog items, so
they have no `§N #M` reference; they are recorded here so the close is
traceable.

- `docs/language.md` §4.3 assigned `2` to a `let` binding, which the compiler
  rejects (`cannot assign to immutable variable 'x'`), and §4.5's union example
  used `try` at the top level, where it is also rejected. Both examples now use
  `var` and a function body, and §4.5 states that a union is not narrowed
  (superseded: unions narrow along an `if` now; see §4.5).
- `DEVELOPMENT.md` PHASE 6.8 said two instances compare unequal; the
  implemented rule (and `docs/language.md` §3.2) is structural over the declared
  fields, with the class name in the identity. The development note is corrected
  and the decision is recorded there.
