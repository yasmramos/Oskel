# Oskel backlog — things to fix

Consolidated, deduplicated list of known defects, divergences and hardening
gaps, ordered by area. Everything in the active list is a task to resolve, not
a limitation to accept. No active item is "by design, leave it": if it stays, it
must be a deliberate decision recorded in `DEVELOPMENT.md`, otherwise it is
work.

Priority tags: **[P0]** correctness or memory-safety bug, **[P1]** semantic
divergence or robustness, **[P2]** performance, **[P3]** cleanup or tooling.

The active list is open work only. Closed items keep their original numbers in
the index at the end, so existing `§N #M` references still resolve; the full
text is in git history. Item numbers are stable and never reused, so a gap in
a section is a closed item.

---

## 1. VM (`src/runtime/vm.cpp`)

3. **[P2]** `namespaceHint` walks every global on each failed `GETGLOBAL`;
   a repeated typo in a large REPL is slow. Index the global names.

4. **[P2]** `callNative` always copies the arguments for reentrancy safety,
   even when the native never reenters. Let a native declare whether it can
   reenter.

5. **[P2]** `CALL` copies the arguments into a `std::vector` before entering
   the frame, one allocation per call. Pass a view into the register window.

6. **[P2]** `scratchCells_` grows without bound across nested calls and is
   never reclaimed until the next `run()`.

7. **[P3]** `JitFunction* jitFor` is not invalidated if the `Bytecode` changes;
   key the cache on the proto identity/version.

8. **[P3]** `VM::pushOskelFrame` — keep the frame-slot count derived from one
   place so the prologue and the VM agree.

---

## 2. Parser (`src/frontend/parser.cpp`)

6. **[P2] [done]** `warn` deduped its warnings with a linear scan of
   `warnings_` per warning (O(n²) with many overflowing consts). A
   `warningKeys_` set now dedupes in O(log n) and the output order is unchanged.

7. **[P2]** The unary overflow warning uses `expr.line/col` while the binary
    case uses `opLine/opCol`. Make them consistent.

8. **[P3]** `parseRange` rejects chained ranges (`1..2..3`, correctly) but the
    error does not suggest the alternative.

9. **[P3]** `atLambda` cannot distinguish `(a, b) => ...` from a parenthesized
    list followed by `=>` in an ambiguous context; fragile, add lookahead.

10. **[P3]** `parseTypeAnnotation` does not validate that a struct name is
    known at annotation time when the struct is declared later; the pre-scan
    covers structs only, not new FFI type names.

11. **[P3]** `parseFullExpression` accepts an optional `;` then requires `Eof`;
    in the REPL this can mask errors.

---

## 3. Compiler (`src/frontend/compiler.cpp`)

9. **[P2]** `inferExprType` for a `CatchExpr` with one unknown side returns
   untyped, losing check opportunities. Infer the known side when possible.

10. **[P2]** `compileSwitch` emits `EQ` + `JMP_IF_TRUE` + `JMP` for the
    single-literal-case shape; fold it.

11. **[P2]** `checkAssignable` for unions is dense and hard to follow; a typed
    variant would make it safer.

12. **[P2]** `resolveFromFrame` does not detect upvalue cycles between mutually
    recursive functions; the recursion can be deep.

13. **[P2]** `compileFnDecl` for a `native fn` emits a `GETGLOBAL`; a name the
    host never registered fails only at run time. Warn when the host lacks it.

14. **[P3]** `compileModuleBody` exports only names that do not start with `_`;
    there is no way to export such a name.

15. **[P3]** `compileStructLiteral` iterates the declaration's fields (stable
    shape) while the comment can be read as iterating the literal's entries.
    Clarify the comment.

16. **[P3] [done]** `compileReplEntry` handles a comment-only entry (empty
    block, emits `HALT`); `repl_test`'s `testCommentOnlyEntry` pins it.

17. **[P3]** `compileExpression` (REPL) does not handle an entry that is a
    `let`/`fn`; the statement/expression split relies on the heuristic
    `isStatementStart`.

18. **[P2] Unions have no consumer.** A union (`int | error`, `int | string`)
    constrains what may be stored, but nothing consumes it: there is no `match`
    and no flow-sensitive narrowing, so `if (type(x) == "int")` does not make
    `x` an `int` for the checker and a union member cannot be used where the
    narrower type is required. `docs/language.md` §4.5 now says so explicitly
    and points at this item. Closing it means designing a narrowing form (a
    `match` over the alternatives, or narrowing on `isError`/`type` in an `if`)
    with the same VM/AOT/WASM parity every other construct has; until then a
    union stays an assignment-and-documentation aid, which is a deliberate
    decision, not an oversight. The alternative closure — declaring unions
    documentation-only in `DEVELOPMENT.md` and removing this item — is equally
    acceptable and cheaper.

---

## 4. AST (`src/frontend/ast.h`)

1. **[P1] [done]** The iterative teardown (`collectExprChildren` + `collectStmtChildren`
   + the destructor) needs each new node added in three places; a miss is a
   silent leak or a stack overflow. `collectNodeChildren` now names every
   expression and statement node's children in one place, and both destructors
   and `teardownAst` call it through `collectChildren`; a new variant
   alternative without a branch hits a `static_assert`. `YieldExpr` became an
   explicit leaf in the process, and `testDeepAstDestructionDoesNotRecurse`
   drops a 100k-node chain.

2. **[P1]** `TypeRef` is a bag of mutually exclusive fields (`name`,
   `alternatives`, `nullable`, `callbackParams`, `callbackReturn`). Model it as
   a variant.

3. **[P1]** `MapEntry` has mutually exclusive `literalKey`/`keyExpr` with no
   type-level invariant.

4. **[P2]** `InterpPart` stores `ExprPtr` that may be null even though the
   parser never emits null; use a non-null pointer type.

5. **[P2]** `StructField` and `StructLitEntry` are near-identical; unify them.

6. **[P2]** `LambdaExpr::body` is always a `BlockStmt` but the type does not
   guarantee it.

7. **[P2]** `FnDeclStmt::body` is null for a native; `LetStmt::init` is null
   only for `var`; `ForStmt::init/condition/step` are nullable. Use
   `std::optional` to make each explicit.

8. **[P2]** `SwitchCase::values` accepts only literals/ranges but the type does
   not enforce it.

9. **[P3]** `Expr`/`Stmt` carry `line`/`col` but no unified `position()`, while
   nodes that need `opLine`/`opCol` carry extra fields. Unify.

---

## 5. JIT (`src/runtime/jit/jit.cpp`)

1. **[P1]** The JIT compiles only `nil`/`bool`/`int`/`float`/`double`: no
   strings, containers, `CALL`, `GETGLOBAL`/`SETGLOBAL`. It accelerates very
   little. Float `DIV` only accepts a non-zero constant divisor (the leaf body
   has no error path); a variable divisor stays interpreted.

7. **[P2]** `emitProto` does not handle `MOD`/`POW` (`i % 2` in a loop is
   common), a float `DIV` with a variable divisor, `CALL`,
   `GETGLOBAL`/`SETGLOBAL` or `NEWTABLE`/`GETTABLE`/`SETTABLE`; any function
   using a builtin or a collection is not compiled.

8. **[P2] [done]** `emitProto` computes `frameSize = 16 * (numRegs + numLocals +
   1)` and `subRegImm32` takes a signed 32-bit immediate. `analyze` now rejects a
   proto whose frame would not fit, so the interpreter runs it instead of a body
   with a wrapped displacement; `jit_test`'s `testFrameOverflowIsRejected` pins it.

9. **[P2] [done]** `analyze` keeps `numParams <= numRegisters` via
   `numRegs = max(numRegisters, numParams)`; the site now states that invariant
   explicitly instead of leaving it to look accidental.

10. **[P2]** `successors` adds `in.jump` even when it is negative or beyond the
    end; filtered later in the fixpoint, but fragile.

11. **[P2] [done]** `emitProto` for `LOADK` with `Ty::Top` would fall through to
    `tagOf(Ty::Int)`; the verifier rejects it first, and the LOADK case now
    asserts the invariant.

12. **[P3] [done]** `copySlot` copies only the payload word and the tag byte,
    never a refcount; `copySlotValueAt` now asserts the source kind is scalar so
    a refcounted value cannot silently reach it.

13. **[P2]** The 1.0 performance bar is not recorded. The measurements live in
    §6 (PHASE 14): `fib` 22 ms, `arith` 8 ms, a call ~8.4 ns fixed plus
    3.3 ns/arg. Either commit to a target (for example `fib` under 15 ms) and
    close it before 1.0, or record it as post-1.0 in `DEVELOPMENT.md`. Today
    neither document says which, so the plan cannot be called done or deferred.

---

## 6. AOT backend (`src/frontend/native/lower.cpp`, `src/frontend/native/runtime.cpp`)

13. **[P2] [done]** `emitArith`'s float path depends on `emitToDouble` not
    clobbering `Rdi`/`Rdx`. The invariant is stated at the call site, together
    with what the helper may touch (its own tag/payload pair and its xmm
    target), which is what a change to it has to keep. There is nothing to
    assert at run time: the dependency is between emitted instructions, not
    between the emitter's own registers.

14. **[P2] [done]** `emitCompare`'s `orderMixed` used `cg.ucomisd(1, 0)`; it
    now spells `cg.ucomisd(Xmm1, Xmm0)`. The arguments are the same integers, so
    the emitted encoding is unchanged.

15. **[P2]** `emitStrBuiltin` for `Float`/`Double` allocates ~1KB of stack per
    interpolation; in a loop that is 1KB per iteration.

16. **[P2] [done]** A range renders as its bounds -- `5..1`, `1..=5` -- in
    interpolation, `str` and `repr`, so a descending range has nothing to
    enumerate and both engines agree on every form.
    `tests/native_build_range_methods.oskl` now pins those three renderings
    ascending, descending, half-open and closed; the descending `toArray`,
    `contains` and `for` cases were already covered there and in
    `tests/05_collections.oskl`.

17. **[P3] [done]** Both slots are documented where they are reserved: the
    `+ 8` alignment word above `frameBytes`, and the `self` slot (plus the mark
    slot) in `emitFunctionPrologue`.

18. **[P3] [done]** Not a divergence. The int path special-cases the value
    because `idiv` faults on it, and it reproduces the hosted engine's answer
    (`a` for `/`, 0 for `%`), which the comment at `intDivCommon` records. A
    float division cannot fault on that operand, so the float path needs no
    guard.

26. **[P1]** WebAssembly backend gaps (PHASE 9). The backend behind
    `Target::wasm32()` (`src/frontend/native/wasm.cpp`) covers the scalar core,
    arrays, maps, slicing, variadic functions, the array/map/string/range
    methods, `random`/`seed`, `std/json`, `std/datetime`, `std/collections`,
    `std/path`, `std/csv`, `std/hash`, `std/uuid`, `std/url`, `std/cli`,
    `std/log`, `std/semver`, `std/toml`, `std/terminal`, `std/mem`,
    `std/regex` and the bound half of `std.math`, and its `double` printing
    is the same shortest round-trip form as `std::to_chars`. What is still
    open:
    - A builtin with no WASM body is seeded as a trapping closure: declaring it
      is harmless, calling it reports the gap. The unbound names are the
      complement of `supportedBuiltins()`; the file builtins are in that set
      today.
    - `memSize` is a host import. `oskel.memSize()` returns the total physical
      memory in bytes, or 0 when the host has no view of the machine; the Node
      runner reports `os.totalmem()`, the browser demo uses
      `navigator.deviceMemory`, and the WASI adapter reports 0.
      `tests/native_build_wasm_memsize.oskl` pins the type, the non-negative
      value and the zero-argument arity; `native_build_wasm_memsize_host.oskl`
      pins the positive Node value.
    - The transcendental builtins (`pow`, `sin`, `cos`, `tan`, `log`, `exp`)
      are host imports, because WebAssembly has no such instructions. The host
      supplies `Math.pow`/`Math.sin`/...; `tests/native_build_wasm_math_builtins.oskl`
      pins the values that are exactly representable and bounds the rest, because
      neither libm nor `Math` is correctly rounded and the two may differ in the
      last bit (the same "agrees to 1 ulp" contract as the AOT musl ports).
    - `input` and `args` are host imports. `oskel.input(promptPtr, promptLen)`
      writes the prompt and returns a string block (or 0 at end of input), and
      `oskel.argc()`/`oskel.arg(index)` build the vector `args()` returns. The
      portable host allocates each block through `__oskel_alloc`, the Node CLI
      feeds the same vector and stdin to the VM and the module, and the WASI
      adapter reads lines with `fd_read`. `tests/native_build_wasm_input.oskl`
      and `tests/native_build_wasm_args.oskl` pin the empty, empty-line and
      end-of-input cases.
    - `pcall` is a host trampoline. The builtin calls `oskel.pcall`, whose host
      invokes the exported `__oskel_invoke` inside a `try`; `oskel.fail` throws
      the runtime error to that host, which rebuilds it as an error value. The
      tried call unwinds, the module continues, and `exit()` still leaves the
      process, as in the VM. `tests/native_build_wasm_pcall.oskl` covers the
      success path, nesting, the strong sort guarantee and a deep unwind.
    - The host surface is reusable: `hosts/wasm/oskel_host.mjs` works in any
      JavaScript runtime, `hosts/wasm/browser.html` is a browser demo and
      `hosts/wasm/wasi.mjs` maps the streams and clocks onto
      `wasi_snapshot_preview1`. `oskel.build_wasm_wasi_host` and
      `oskel.build_wasm_pcall_wasi` run the same fixtures through the adapter.
    - `pcall` makes the WASM runtime messages observable. The three families
      that used to be shorter now match the VM: a math argument of the wrong
      type reports `sin() expects a number argument, got 'string'` (and the
      same shape for `floor`, `ceil`, `round`, `sqrt`, `pow`, `cos`, `tan`,
      `log` and `exp`), an out-of-range array index reports
      `array index <index> out of range (length <length>)`, and an unknown
      class field reports `class '<Type>' has no field '<name>'`. The messages
      are built at run time from `concat`, `fmtInt` and `typeName`, and
      `tests/native_build_wasm_errors.oskl` pins them on the Node and WASI
      hosts. The pointer builtins are pinned there too (PHASE 9.11): a wrong
      type reports `<fn>() expects <what>, got '<type>'`, an arity error
      carries the actual count, and a released handle is rejected by every
      reader. The generic `sBadArity` sentence is gone (PHASE 9.12): every
      builtin, bound method and user function reports `<fn>() expects <n>
      argument(s)[ or more], got <m>`, including `needBetween`'s
      "between L and H" form. `unshift` now requires exactly one argument, as
      the VM does, while `push` stays variadic; `error()`'s second argument
      reports `error() expects an integer code, got '<type>'`. A message that
      still uses a fixed sentence is the remaining per-message parity gap.
    - The pointer builtins (`cstring`, `buffer`, `cstr`, `byteLen`, `loadByte`,
      `storeByte`, `intToPtr`, `ptrToInt`, `free`) are bound since PHASE 9.6.
      A handle is the `AotPtr` layout in linear memory
      (`{kind, data, length, released}`); `type()` reports `cstring` for a
      CString handle, `str`/`repr` render a `cstring` as its text (quoted for
      `repr`) and every other handle as `<ptr>`, and `free` marks the handle
      released without reclaiming the arena. `tests/native_build_wasm_pointers.oskl`
      covers the happy paths; the error paths are pinned by
      `tests/native_build_wasm_errors.oskl` on the Node and WASI hosts. A
      `buffer` size is bounded by the 32-bit address
      space: a larger request fails with `buffer() size is too large`, and
      `alloc` reports `out of memory` on a wrapped cursor or a failed
      `memory.grow`. The VM has no such cap, so it is a WASM-only bound.
      `ptrToInt` returns the token only for a `void *`; a buffer or cstring
      returns `0`, as in the VM.
    - A used `extern "C"` or `native fn` symbol with no builtin stub is a build
      error, mirroring the AOT backend's message.
    Each gap fails cleanly (build error 65 or a runtime error), never a
    mis-compiled module. `tests/native_build_wasm.oskl`,
    `tests/native_build_datetime.oskl`, `tests/native_build_collections.oskl`,
    `tests/native_build_math.oskl`,
    `tests/native_build_wasm_range_methods.oskl`,
    `tests/native_build_wasm_pointers.oskl`,
    `tests/native_build_wasm_math_builtins.oskl`,
    `tests/native_build_wasm_errors.oskl`,
    `tests/native_build_wasm_pcall.oskl` and
    `tests/native_build_double_format.oskl` pin the supported surface against
    the VM byte for byte.

30. **[P1]** The own linker (PHASE 10.1/10.2/10.2b) closes one or more x86-64
    Linux objects (and System V/GNU `ar` archives) into a dynamic ELF, and `-r`
    combines them into a new `ET_REL`. It loads `.text*`, `.rodata*`, `.data*`
    and `.bss*` and supports `R_X86_64_64/32/32S/PLT32/PC32/GOTPCREL*`.
    Remaining gaps: TLS (`.tdata`/`.tbss`), C++ runtime sections
    (`.init_array`/`.fini_array`/`.gcc_except_table`) and a copy relocation for
    an undefined data symbol referenced with `PC32` (a C object normally
    resolves that to its own definition; `stdout`-style libc data would need
    it). `.eh_frame`/`.note.*`/`.comment` are ignored (not loaded). Thin
    archives are rejected; only regular System V/GNU `ar` archives are read.
    The macOS Mach-O / Windows PE containers are PHASE 10.3. The image is
    non-PIE (fixed `0x400000`), so PIE/ASLR is later work. The hash is SysV
    `.hash`, not `.gnu.hash` (glibc accepts both). `--link-lib` needs the dev
    symlink (`libSDL3.so`) at link time to read the SONAME, while the binary
    records the SONAME (`libSDL3.so.0`).
    The Windows own linker (PHASE 10.3a) closes COFF objects into a PE32+
    image with a dynamic import table (`kernel32.dll`/`ucrtbase.dll`) and a
    generated `_start`. The `-r` COFF link (PHASE 10.3b.1), MSVC `.lib`
    archives (PHASE 10.3b.2) and `args()` (PHASE 10.3b.3, `__getmainargs`) are
    done; a `.pdata`/`.xdata` input is loaded as read-only data (PHASE 10.3b.4b):
    the exception directory (index 3) points at the `.pdata` RVA and size, and a
    `.tls` input's initial data plus `_tls_used` drive the TLS directory (index
    9), so an MSVC C object links, and the `.CRT$XL*` callback sections are
    concatenated in name order between `__xl_a` and `__xl_z`. The AOT image
    emits a `.pdata`/`.xdata` for the lowered chunk functions, the `main`
    wrapper and every runtime helper that uses the shared `prologue`/`epilogue`.
    The macOS own linker
    (PHASE 10.3d) closes a hosted `MH_OBJECT` into a non-PIE `MH_EXECUTE` with
    libSystem imports, `-r` combines Mach-O objects into a new `MH_OBJECT`, and
    the image carries `LC_FUNCTION_STARTS` rebuilt from the local `__text`
    `N_SECT` symbols with matching `LC_DYSYMTAB` ranges;
    the `LC_DYLD_INFO_ONLY` bind stream used `0x32` for
    `SET_SEGMENT_AND_OFFSET_ULEB`, which is `SET_DYLIB_SPECIAL_IMM`; the low
    nibble of `0x70|segment` carries the segment index, so the correct byte for
    `__DATA` is `0x72`. The stream desynchronised after the first symbol and only
    the symbol *names* (which a `memmem`-style check sees) survived.
    `link_macho_test` walks the stream opcode by opcode and asserts it ends on
    `DONE` with one `DO_BIND` per import, so the container is checked on every
    host instead of only where a Mach-O image can run. A data import is covered
    too (`testDataImport`): a pcrel `X86_64_RELOC_SIGNED` reference reaches the
    import's non-lazy pointer in `__got`, never a stub. That case exposed a
    swapped `reserved1` in the two `S_LAZY_SYMBOL_POINTERS`/
    `S_NON_LAZY_SYMBOL_POINTERS` sections: the indirect symbol table holds the
    stub block first, so `__stubs` starts at index 0 and `__got` at
    `imports.size()`. Both were the other way round, which made dyld resolve
    each GOT slot through the stub block (same symbol, wrong section). The
    container is also checked structurally on every host:
    `testContainerStructure` walks the load commands (`ncmds` and `sizeofcmds`
    must agree with the walk), requires each segment's `fileoff`/`filesize` to
    lie in the file, asserts `__TEXT` is read+execute, `__DATA` read+write and
    `__LINKEDIT` read-only with non-overlapping page-aligned VM ranges, and
    bounds `LC_MAIN`, the `LC_SYMTAB` symbol/string tables, the
    `LC_DYSYMTAB` indirect table and the `LC_DYLD_INFO_ONLY` bind stream to the
    file. The PE side has the matching `testContainerStructure`: section raw
    ranges in the file, page-aligned non-overlapping RVAs inside
    `SizeOfImage`, the entry point in `.text`, every data directory inside the
    image and a NULL-terminated import descriptor array. **Verified end to end**
    on this host (not only in the unit tests): `oskel build --target
    x86_64-macos-sysv --mode hosted --emit-object` writes a valid `MH_OBJECT`
    and `oskelld --target x86_64-macos-sysv` closes it into an `MH_EXECUTE`
    whose 13 load commands walk to exactly `sizeofcmds`; the bind stream is
    `SET_DYLIB_ORDINAL_IMM(1) SET_SYMBOL(...) SET_TYPE_IMM(1) SEG2_OFF(n)
    DO_BIND` per import, 19 `DO_BIND` for 19 imports, ending on `DONE`, with
    `SEG2` (0x72) naming `__DATA`; `__stubs` carries `reserved1 = 0` and
    `__got` `reserved1 = imports.size()`, the correct indirect-table split.
    Segment protections are `__TEXT` 5, `__DATA` 3, `__LINKEDIT` 1, their VM
    ranges do not overlap and every `fileoff`/`filesize` lies in the file. The
    PE side produces a PE32+ whose entry point sits in `.text`, whose section
    raw ranges and RVAs stay inside the file and `SizeOfImage`, and whose
    import descriptor array is NULL-terminated.
    The ad-hoc code signature is PHASE 10.3d.3 and is **done**
    (`native/codesign.h`): the image closes with an `LC_CODE_SIGNATURE` over a
    `CS_SuperBlob` holding a SHA-256 CodeDirectory (version `0x20400`) plus an
    empty requirements blob, exactly the pair `ld64.lld` writes when it signs on
    a non-macOS host. The signature's offset is its own `codeLimit`, so the
    layout is a fixed point that settles in one pass: every table it describes
    is already placed when the page count is known, and nothing below the
    signature depends on its size. The `LC_CODE_SIGNATURE` fields are written
    *before* hashing, because both derive from the image length, so no region is
    zeroed or patched afterwards and the hashed bytes are the bytes in the file.
    This closed a real gap that the test suite was hiding: `build_hosted_own_macos`
    used to run `codesign --force --sign -` before executing the image, i.e. the
    linker never emitted a signature and macOS arm64 could not have started the
    result. It now runs `codesign --verify --strict` and `codesign -d`, which
    recompute every page hash and report an inconsistent one -- the check a
    structural parse cannot make. `testCodeSignature` verifies on every host
    that the superblob, the CodeDirectory magic/version/hash type/page shift,
    the identifier, `codeLimit == dataoff`, `nCodeSlots` and each page hash all
    match the finished file, and `testSha256` pins the hash against three
    FIPS 180-4 vectors (the empty string, `abc` and a two-block message, so the
    padding path is covered). The directory is version `0x20400`, so it carries
    the `execSegBase`/`execSegLimit`/`execSegFlags` triple: base `0` and limit
    `__TEXT`'s file size bound the executable segment, and the flags are
    `CS_EXECSEG_MAIN_BINARY` (`1`) because this image *is* the main binary. An
    independent parser confirms them on a real image (`execSegLimit` equal to
    the `__TEXT` `filesize`, flags `1`). The compact unwind table (PHASE 10.3e)
    is emitted too: `oskel build --emit-object` writes `__LD,__compact_unwind`
    for the bodies a `RBP_FRAME` encoding describes exactly (`push rbp; mov
    rbp, rsp[; sub rsp, N]` with no callee-saved pushes; the root chunk and
    helpers that save registers are left out rather than described wrongly),
    and `oskelld` reads it and synthesises `__TEXT,__unwind_info` (version 1, a
    two-level index with a sentinel and one regular second-level page).
    `testMachOCompactUnwind` and `testUnwindInfo` parse both sections on every
    host, and `build_hosted_own_macos` checks the image with `otool -l` and,
    when present, `unwinddump`. A fixed-width Mach-O name field need not be
    NUL-terminated (`__compact_unwind` is exactly 16 bytes), so the linker
    reads section names with a bounded `fixedString`. Still open here: ARM64,
    which needs its own slice before any of this can be exercised on an Apple
    Silicon host; the plan is in `docs/phase10-arm64-design.md`, and the
    `aarch64-macos-aapcs64` target fails with a dedicated message (exit 65, no
    output) until the emitter exists.

32. **[P1]** `async`/`await` has a scheduler (PHASE 11.2.2), a resumable
    state-machine splitter (PHASE 11.2.3a/11.2.3b) and a top-level `await`
    (PHASE 11.2.4a). Calling an `async fn` returns a pending future and
    enqueues its task; `spawn` is the explicit enqueue, `yield()` parks the
    task at the back of the ready queue, and `await` suspends the current task
    on the future and resumes it from its `pc` when the future settles. A
    script drains its queue before `HALT`, so `async fn main` runs without a
    top-level `await`; a top-level `await` is also accepted and drains the same
    queue. A suspending body boxes every local in a one-element array, so a
    closure created before the `await` keeps sharing the binding; the pending
    path spills the live registers and the boxed locals into the task frame and
    the dispatch restores them. Loops, `switch`, `defer`, `try` and a ternary
    branch may all contain an `await`. PHASE 11.2.6a adds async lambdas,
    `then`/`catch` chaining and the `joinAll`/`allFutures`/`race` combinators
    (the short names `join` and `all` stay free for `std.path` and
    `std.collections`); there is still no async I/O driver. A pending future
    that can never run reports a deadlock error rather than spinning.
    Cancellation (PHASE 11.2.5b) retires a task that has not started or is
    suspended: `cancel(f)` and `f.cancel()` settle the future with
    `error("async task cancelled")` and mark it handled, so an `await` observes
    the value and the cancellation is not reported as an unhandled rejection.
    `sleep(ms)` is the cooperative timer and the drain loop parks in the host's
    `$wait` hook (PHASE 11.2.6c), so a sleeping task costs no CPU and the wait
    itself is the kernel's. The hook is one call for both halves of the wait:
    an empty descriptor set is the timer and a non-empty one is I/O readiness,
    which is why `awaitReady(f, timeoutMs)` (a descriptor becomes readable)
    shares it. `f` is a file handle or a raw `int` descriptor, so a socket from
    `std.internal.net` uses the same hook. `$wait` is compiler-private and the
    prelude is its only caller; it answers a bool ("something became ready"),
    so the AOT backend does not have to allocate a result array in the middle
    of a park. PHASE 11.2.6d builds `std.internal.net_async` on top:
    `recvSome`/`recvExact` await readiness and then `recv`, so a socket read no
    longer blocks the task (`tests/72_net_async.oskl`). Remaining gaps, all
    recorded here rather than hidden: a freestanding or hosted **Linux** image
    parks in `poll(2)`; a **Windows** image waits on kernel handles with
    `WaitForMultipleObjects` and parks the timer in `Sleep`, answering a disk
    handle through `GetFileType` and mapping a hosted CRT descriptor with
    `_get_osfhandle` first (an invalid or closed descriptor still words its
    error differently: the VM says `wait() needs a file system`, the image
    names the target; only that invalid-input path differs); **bare metal** has
    no descriptor source, so it keeps
    the timer spin and reports a descriptor set as unsupported (exit 70,
    `waiting on file descriptors is not supported on this target`); and a
    **wasm** module parks its timer in the host's `oskel.sleep` import, so it
    no longer spins, but it still has no descriptor binding, so `$wait` with a
    non-empty set fails cleanly. A real `epoll` binding and a Windows socket
    binding are the next slice. PHASE 11.2.1 makes the type checker enforce opacity
    (`tests/errors/async_future_*.oskl`). 11.2.4b adds the deadlock and
    unhandled-rejection diagnostics; 11.2.5 tags the future map as class
    `Future`, so `type(future)` is `"Future"`, indexing an `any`-erased future
    is rejected, and the protocol lives under private `$`-prefixed keys. Tests:
    `tests/65_async.oskl`, `tests/65_async_modules.oskl`,
    `tests/71_async_scheduler.oskl`, `tests/71_async_suspend.oskl`,
    `tests/71_async_suspend_b.oskl`, `tests/71_async_errors.oskl`,
    `tests/72_async_top_level.oskl`, `tests/73_async_event_loop.oskl`,
    `tests/71_net_sockets.oskl`, `tests/72_net_async.oskl`,
    `tests/native_build_async_scheduler.oskl`,
    `tests/native_build_async_event_loop.oskl`, `tests/71_async_surface.oskl`,
    `tests/native_build_async_top_level.oskl`,
    `tests/native_build_async_event_loop_wasm.oskl`,
    `tests/errors/async_{spawn_outside,yield_outside,spawn_non_future,await_nested_fn,future_any_index,unhandled_rejection,deadlock}.oskl`,
    and the `oskel.build_binary_async*`/`oskel.build_wasm_async*` fixtures.
    The design and slice table are in `docs/phase11-async-design.md`.

34. **[P2]** `oskel_alloc`'s contract -- clobber only rax and the r10/r11
    scratch pair, preserve everything else -- is what the emitted helpers are
    written against, and the growth path now enforces it by saving rdi, rsi,
    rdx, rcx, r8 and r9 around `oskel_arena_grow`. The trap is the opposite
    edit: making the allocator follow System V and expecting callers to save
    their own state. `tests/native_build_arena_growth.oskl` is the guard,
    because it allocates past the first chunk in three different shapes (array
    blocks, string concatenation, map inserts) and string concatenation reads
    its operands after the allocation. Any new allocating helper belongs in that
    fixture.

38. **[P1] [done]** AOT runtime errors publish `FILE:LINE:COL:`, the call chain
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

39. **[P2] [done]** The WebAssembly backend bound a closure per method call,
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

40. **[P2] Sockets, DNS and HTTP/TLS are not in the standard library (partial).**
    `std.net` is the *text* half of networking on purpose: IPv4/IPv6 parsing
    and formatting, CIDR arithmetic and `host:port` text, all pure Oskel over
    the portable primitive surface, so the VM, `oskel build` and WebAssembly
    agree byte for byte. The HTTP *message* half landed as `std.http`
    (request/response classes, the wire form and a parser), which is pure Oskel
    and runs on all three engines. The first socket slice is now
    `std.internal.net`: a hosted IPv4 TCP binding over `extern "C"`
    (`socket`/`bind`/`listen`/`accept`/`connect`/`send`/`recv`/`getsockname`/
    `shutdown`/`close`), with a loopback server and client in
    `tests/71_net_sockets.oskl` on the VM and the hosted AOT binary. The
    asynchronous half is `std.internal.net_async`: `recvSome`/`recvExact` await
    descriptor readiness through the event loop instead of blocking
    (`tests/72_net_async.oskl`). The dedicated refusal landed too: the module is a recorded host requirement, so
    `--mode freestanding` and WebAssembly each report
    their own message (exit 65, no binary) instead of an unresolved libc symbol
    (`oskel.build_net_{freestanding,wasm}_error`,
    `oskelc.oskc_net_requirement`). The transport half landed as
    `std.http.client`: `open`/`sendRequest`/`receive`/`readResponse`/`close` over
    the binding, plus the composed `request`/`get`, framed by `Connection:
    close` and capped at `DEFAULT_LIMIT` (8 MiB). It is a separate module so
    `std.http` still opens no socket, and importing it inherits the refusal
    above (`oskel.build_http_client_{freestanding,wasm}_error`).
    Winsock landed: `net.windows.oskl` starts Winsock, uses the 64-bit `SOCKET`
    and `closesocket`, and the hosted/own links reach `ws2_32`. The async half
    parks in `WSAPoll` on Windows through the same `entry.wait` hook, so
    `std.internal.net_async` runs on all three hosted platforms. DNS landed:
    `std.internal.net.resolveIPv4`/`connectHost` call `getaddrinfo` and read the
    `addrinfo`/`sockaddr_in` bytes through a buffer, so `std.http.client`
    accepts a name. Chunked decoding landed in `std.http.message`: a
    `Transfer-Encoding` whose final coding is `chunked` is decoded while the
    message is parsed (hexadecimal byte-counted chunks, `;extension` ignored,
    trailers folded into the fields, `Trailer`/`Content-Length` dropped), and
    the socket helpers count UTF-8 bytes, so a multibyte body round-trips. Still
    open: TLS (a crypto library the project does not vendor), and the async
    `std.internal.net_async.recvExact` still compares `len` (code points) with a
    byte count and decodes each read, so a multibyte stream split across reads
    is a follow-up there (the sync client does not have that gap).
    arm64 macOS is a separate ABI case for the hosted image. A real-network test is still out of scope; the loopback fixture is
    the deterministic harness. `std.net` keeps the address half, so the text
    module never gains a host dependency.

42. **[P1] The declared types travel with the proto; no backend consumes them
    yet (partial).** PHASE 7h added `TypeDesc` (`paramTypes`/`returnType`) to
    `Bytecode` and `.oskc` v4 writes it, so the AOT backend and the JIT can see
    the contract the source declared instead of re-deriving it (the JIT's
    dataflow pass only reaches the leaf `nil`/`bool`/`int` subset, and the AOT
    backend had no type at all). Still open: (a) annotated *locals* -- a slot is
    reused by sibling scopes with different types, so the table needs
    scope-aware slots, not a `slot -> type` map; (b) the first consumer -- an
    unboxed prologue for `int`/`double` parameters and a direct call for a proto
    whose whole signature is scalar; (c) the verification the hint requires (the
    JIT's dataflow analysis is the reference), so a hint that a reassignment or
    an `any` invalidates falls back to the generic path instead of mis-compiling.
    Measured target: `fib` below 15 ms from today's 27.8 ms.

    PHASE 14.2 landed the consumer, the verification and the register
    allocation together, for one shape: a canonical integer loop. Every local
    and every live temporary of the body lives in a physical register, a
    constant the body defines is folded into its use, and a comparison that
    only feeds the next branch is one `cmp; jcc`. `arith` goes from 173.8 ms to
    14 ms -- the VM's JIT is 16 ms, and C is 8 ms when the bound keeps the
    compiler from folding the loop away (`arith.c` at `-O2` prints the constant
    and measures 2 ms). The gap that is left is the copies the compiler's
    register reuse forces: it writes `R0` from two different locals in the same
    body, so sharing a local's register needs liveness and renaming, not a
    per-slot alias. That is the next step, together with the parameter prologue.

    What the earlier per-local promotion measured, kept for the record: A forward dataflow over the proto proves
    each local is `int` on entry to every instruction of the body -- per program
    point, so a slot reused by sibling scopes needs no `slot -> type` table --
    and the backend keeps the payload in `rbx`/`r12` for the body, publishing it
    after the exit label. A slot that starts as a `double`, is written with a
    non-int or is captured by a closure stays in the frame. The line is
    published once at the head instead of per instruction, since nothing in the
    body can raise. `arith` goes from 173.8 ms to 138 ms; the remaining cost is
    the virtual register file (every
    operand still round-trips through a 16-byte slot, so the body is ~30
    instructions where C needs four), which needs the whole-body register
    allocation the JIT does, not a per-local promotion. Items (a) and (b) stay
    open for parameters and whole bodies.

    Fusing a comparison into the branch it feeds (`LT; JMP_IF_FALSE` -> `cmp;
    jcc`) was tried and reverted. The boolean's register is still read at the
    branch target -- a `&&` chain does exactly that -- so a linear liveness walk
    either rejects the fusion on the loop that matters or, worse, accepts it and
    mis-compiles: it shipped a wrong `code >= 0xD800 && code <= 0xDFFF` before
    the target was checked too. It needs the JIT's real liveness, and even then
    `arith` measured 128 ms either way, because the boolean was dead only on one
    path. The next real step is the JIT's whole-body register allocation, not
    more peepholes over the virtual register file.

    Renaming per value landed for the range whose body has no branch of its
    own -- the shape `arith` has, back edge included (PHASE 14.3). Each write
    becomes a value, a linear scan gives it a register, and a value that
    overwrites one already dead at that instruction takes its register, which is
    what removes the copy a `SETLOCAL` needs. `arith` compiles to six
    instructions with no slot traffic and measures 8 ms, the same as C with a
    dynamic bound. A range with a branch inside it -- an `if`, or a loop nested
    in the body -- keeps the per-register emitter of PHASE 14.2, because a merge
    point needs phis: the value a local has at the head is the one the previous
    iteration's `SETLOCAL` left, and one linear pass cannot tell that apart from
    the value it had on entry. Three traps cost a day each and will recur: an
    initial value has to start dead at the head or nothing reuses a register; a
    non-constant operand must not be read through an iterator that is `end()`;
    and the emit pass must follow the value each register holds at that
    instruction, never the final map -- reading the final map made a `GETLOCAL`
    name the register the very next instruction was about to overwrite, which
    squared the counter instead of the product and hung the nested loop.

    The call path is the other half of the gap, and it is now measured: 20M
    calls to a function whose body is `return n;` cost 262 ms, and the same
    loop without the call costs 6 ms, so a call is ~13 ns -- ~40 cycles for a
    body that is four bytecode instructions. The cost is fixed, not
    proportional to the body. Two of its pieces are gone: `oskel_call`
    dispatched every call through a runtime function that checked the callee's
    tag and reordered four registers, and a call through a global the chunk
    assigns exactly once now goes straight to the entry (`fib` 29 -> 26 ms,
    the 20M-call loop 262 -> 234 ms, PHASE 14.4). The rest is the boxed frame:
    the arguments land in a 16-byte slot window, the callee copies each one
    into its own register file, and the result comes back through two more
    slots. Removing it needs the unboxed prologue of (b) -- parameters and the
    return in machine registers, and a body that keeps `int` locals there --
    which is the same whole-body allocation item (a) names, applied to a
    function instead of a loop. Until then a call stays ~11 ns whatever the
    body does, which is why `fib` (2.69M calls) sits at 26 ms against C's 5.
    body does, which is why `fib` (2.69M calls) sits at 26 ms against C's 5.

    PHASE 14.5 took two pieces of it. A signature that is all `int` now has a
    second entry that takes the arguments in registers and returns the payload
    in one, so neither side builds or copies a tagged pair (`fib` 26 -> 22 ms);
    and the `DECLLOCAL`/`GETLOCAL` pair the compiler emits for every parameter
    no longer reloads what the register already holds (`fib` 26 -> 23 ms on its
    own). The measurements that sized the work: a call costs 8.4 ns fixed and
    3.3 ns per argument, so the arguments are the smaller half. What is left is
    the frame itself -- 16 bytes per value, prologue and epilogue on every call
    -- which only a body that keeps its locals and temporaries in registers
    removes. That needs a real liveness pass and spill around every `CALL`; it
    is the remaining work, not a peephole.
    PHASE 14.7 removed the `for-in` helper call: an array iterable is walked by
    index inline. With the loop nearly free, the append-and-sum benchmark is
    now dominated by `push` itself -- 200k appends cost 10 ms against C's 1.7 ms
    for the whole program, so ~50 ns per append. The next target is the method
    dispatch: `xs.push(i)` resolves the name at run time on every call.

43. **[P1] The signature rule is the default; the escape is the debt.**
    The language is heading to strong typing with `any` as the only dynamic
    type, so a signature must spell out every type. Every compile now rejects a
    user-written `fn` and lambda that leaves a parameter or return type out, and
    the error names `any` as the escape. The escape from the rule is a
    `// oskel: loose-types` line in the file's leading comment block (per file,
    honored by the import path, so `std` migrates one module at a time) and
    `--loose-types` for one run; `--strict-types` ignores the marker so CI can
    count what is left. Still open: (a) remove the last markers -- done: none
    of the 60 `std` modules carries one (the UI stack, `std.ui`,
    `std.internal.skia_ui` and `std.internal.skia_window`, was the last), and
    no runnable example does either. The 35 `.oskl` files that still carry one
    are loose on purpose: 31 `tests/errors` fixtures, the three `tests/check`
    fixtures and `strict_types`. The legacy corpus outside `std` spells out its
    signatures, including every `native_build_*` parity fixture, the
    class/interface suites and the `tests/ns` and `tests/packages` trees; (b) the same
    rule for *locals*, which needs the scope-aware slot table of item 42 first;
    (c) a mode that also rejects an implicit `any` where the checker can prove
    a narrower type (the "no silent dynamic" half); (d) decide whether `any`
    keeps its current unchecked behaviour or gains a checked downcast at the
    boundary; (e) drop the marker and the two flags once (a) is empty, which is
    the release that makes the rule unconditional.

45. **[P3]** A struct in the fixed prefix of a C variadic is unimplemented
    (PHASE 7f.14). `validateSignature` rejects it with `a variadic 'extern "C"'
    function takes only scalar parameters before the '...'` on both engines, so
    nothing is mis-compiled, but the shape `void f(struct P p, ...)` cannot be
    declared. The fixed prefix is marshalled by the ordinary register path in
    both marshallers (the VM's descriptor stub and the AOT thunk's prefix
    writer), which places scalars; a struct would need the eightbyte
    classification there, plus the `sret` shift when the struct is class MEMORY,
    before the tail walker continues the register allocation. No C library in
    the standard library takes that shape -- a printf-style API takes scalars --
    so the priority is low. `tests/errors/variadic_struct_prefix.oskl` pins the
    refusal -- with the host-ABI clause left open, because an ABI without
    struct-by-value reports that limitation before the variadic rule, while
    `oskel.build_variadic_struct_prefix_error` pins the variadic wording against
    the x86-64 AOT ABI on every host; a slice that lifts the gap must flip the
    fixture into a hosted parity run with a helper that reads both the struct and
    the tail.

46. **[P1] (increment 1 landed) The dynamic-FFI builtins are no longer
    VM-only.** `dlopen`/`dlsym` are AOT builtins in the **hosted** mode on
    Linux, macOS x86-64 and Windows (`emitDlopenBuiltin`/`emitDlsymBuiltin` in
    `src/frontend/native/runtime.cpp`, seeded by `lower.cpp` under
    `extras.dynamicLoader`); `tests/native_build_dyn_ffi_loader.oskl` is the
    VM/AOT parity fixture. Only `cfn` keeps the dedicated refusal, on every
    target — increment 2 (a thunk per literal signature) is still open.
    The original reasoning follows.

    The dynamic-FFI builtins were VM-only, and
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

    1. **The loader.** `dlopen`/`dlsym` become AOT builtins in the hosted mode
       on Linux, macOS x86-64 and Windows (`dlopen`/`dlsym` from libc,
       `LoadLibraryA`/`GetProcAddress` on Windows; `dlopen(nil)` is the process).
       The failure text stays the VM's (`cannot open '<path>'`,
       `cannot resolve '<name>'`), so `pcall` and the parity fixtures see the
       same thing. `cfn` keeps a refusal of its own that says why.

    2. **`cfn` with a literal signature.** `cfn(addr, "double(double)")` names
       its prototype in a constant, so the lowering can emit the same thunk
       `extern "C"` uses and hand it the address through the closure's upvalue
       (`call rax` instead of a link-time relocation). A signature computed at
       run time stays rejected, with the message pointing at `extern "C"`.

    Both increments are the AOT backend's work alone: the bytecode, the VM and
    `std.ffi`'s source do not change.


32. **[P1]** Inline assembly (`asm fn`, PHASE 13) is a first slice. The
    supported surface is straight-line, GPR plus scalar SSE double: `mov`
    (register, immediate, `[base+disp]` or `[base+index*scale+disp]`),
    `add`/`sub`/`and`/`or`/`xor`/`cmp` (register or sign-extended imm32),
    `shl`/`shr` (imm8 or `cl`), `lea`, `push`/`pop`,
    `syscall`, `nop`, `hlt`, `cli`/`sti`/`cld`, `iretq`, `int imm8`,
    `in al, dx`, `out dx, al`, `cpuid`, `rdtsc`, `test` (`test al, imm8`,
    `test ah, imm8`, `test ah, al`, `test r64, imm`, `test r64, r64`), `jmp`
    and the `jcc` family (PHASE
    16.1). The sub-register surface
    covers the 32-bit (`eax`..`r15d`), 16-bit (`ax`..`r15w`) and byte
    (`al`..`r15b`, `spl`/`bpl`/`sil`/`dil`, plus the high-byte
    `ah`/`ch`/`dh`/`bh`) names; a 32-bit write zero-extends into the 64-bit
    register, a 16/8-bit write leaves the upper bits alone, and the two
    register operands of one instruction must have the same width. High-byte
    forms carry no REX prefix, so mixing them with an extended register or a
    REX-requiring memory base/index is rejected. A memory operand may carry an
    explicit `byte`/`word`/`dword`/`qword` width, which a memory-immediate
    `mov` needs; an explicit width on a register form must match the register.
    The SSE surface adds `xmm0`..`xmm15`, `movsd` (xmm/xmm, xmm/[base+disp]
    including the indexed form, and [base+disp]/xmm), `movq` (xmm<->r64),
    `addsd`/`subsd`/`mulsd`/`divsd`, `sqrtsd`, `ucomisd`, `xorps`,
    `cvtsi2sd`, `cvttsd2si`, `cvtsd2ss` and `cvtss2sd`; `jp`/`jnp` expose the
    parity flag for an unordered `ucomisd`. What is still open:
    - An internal `call` to a label and its `ret`: a body is entered and left
      through the compiler's prologue and epilogue, so `ret`/`leave` is still
      rejected. Labels and branches themselves landed in PHASE 16.1, so a poll
      loop no longer needs them.
    - RIP-relative operands and a symbol operand (`call printf`). Indexed
      memory operands (`[rax+rbx*8+16]`) now work in `mov` and `lea`; the
      scale is 1/2/4/8 and `rsp`/`r12` cannot be an index.
    - A struct parameter/return, a callback parameter and a C variadic. The
      compiler rejects them because the asm prologue has no aggregate or
      variadic marshalling. A `float`/`double` parameter or return now travels
      in the XMM registers (`xmm0`, `xmm1`, ... in declaration order) and a
      Win64 build remaps the positional argument registers into that contract.
    - The VM seeds a trap (exit 70) and WebAssembly rejects a used declaration
      (exit 65). A body is x86-64 machine code, so the VM can only grow an
      interpreter for the same instruction list; that interpreter, with a
      virtual port space for `in`/`out`, is PHASE 16.5, and until it lands the
      "one file, three modes" story holds for two.
    - The `.oskc` format is version 9 (version 7 added the asm label
      definitions and the label operand kind; version 8 added the scaled index
      register and scale; version 9 added the optional explicit memory width);
      an older image is rejected rather than decoded with a missing section.
      There is no compatibility reader for older images (the format is still
      pre-1.0).
    Each unsupported shape fails with the instruction's source position and
    exit 65, never a mis-encoded binary. `tests/native_build_asm.oskl`,
    `tests/native_build_asm_branches.oskl`,
    `tests/asm_privileged.oskl`, `tests/asm_bad_mnemonic.oskl`,
    `tests/asm_high_byte.oskl`, `tests/asm_high_byte_spl.oskl`,
    `tests/asm_high_byte_mem.oskl`, `tests/asm_high_byte_mem_store.oskl`,
    `tests/asm_high_byte_index.oskl`, `tests/asm_mem_width_mismatch.oskl`,
    `tests/asm_mem_width_imm.oskl`, `tests/asm_mem_width_lea.oskl`,
    `tests/asm_mem_base32.oskl`,
    `tests/asm_sse_gpr.oskl`, `tests/asm_sse_mix.oskl`,
    `tests/asm_sse_movq.oskl`, `tests/asm_sse_base.oskl`,
    `tests/asm_mem_index32.oskl`, `tests/asm_mem_index_rsp.oskl`,
    `tests/asm_mem_index_scale.oskl`,
    `tests/asm_label_unknown.oskl`, `tests/asm_label_duplicate.oskl`,
    `tests/asm_label_as_data.oskl`, `tests/asm_vm_trap.cmake`,
    `tests/asm_wasm_reject.cmake` and `tests/check/asm_*.oskl` pin the slice.

27. **[P2]** A `cstring` returned by `extern "C"` is copied into an owned
    handle, and the original pointer is lost. There is no way to release an
    allocation the callee made, so `std.internal.sdl.clipboardText` cannot call
    `SDL_free` on what `SDL_GetClipboardText` returns (it would free the owned
    copy instead). The clipboard allocation is therefore released with the
    process. Closing this needs an ownership distinction on the handle
    (borrowed vs owned) or a `cstrFree` that carries the source address, in the
28. **[P2] The library surface is emitted; a shared library is not.** `oskel
    build --mode hosted --emit-object` now turns a module with `export fn` into a
    library object: one C entry point per export, `oskel_module_init`, and no
    `main` (`tests/hosted/export_fn_caller.c` calls every class, driven by
    `oskel.build_library`). The wrapper is `emitCallbackBody` with
    `AotCallbackSignature::libraryState`, so the argument window and the return
    conversion are the callback code, not a second copy of it. The program state
    (global table, arena cursor/end) lives in a 48-byte block in `.data`; the
    module body publishes it on every root exit and each entry reads it back, so
    a `var counter` advances across calls exactly as in the VM. The C arguments
    are staged **before** the first-call module init, because the body clobbers
    every caller-saved register.
    The signature surface is `int`, `double`, `bool`, `cstring` and `ptr` as a
    parameter, and the first four as a return -- a `ptr` return would hand C an
    arena handle instead of its own address
    (`tests/errors/export_fn_return_ptr.oskl`). A freestanding build still
    rejects `export fn` with exit 65.
    What remains: a generated header (the inverse of `bindgen`), the arm64
    Mach-O writer's ADRP/PAGEOFF12 pair for the state block, the Mach-O `-r`
    merge renaming each object's `oskel_data`, and the shared library
    (`--emit-shared` delegating to `$CC -shared`/`cl /LD`/`-dynamiclib` until
    the own linker grows `ET_DYN`, a `SONAME` and GOT-based PIC). Nothing here
    is VM-visible: `export fn` is an AOT build directive, and the VM runs such a
    function as an ordinary one.

47. **[P3]** An undefined global is a **build** error under `oskel build` and a
    catchable **runtime** error in the VM. `tests/23_pcall.oskl` reads
    `missingName` inside a `pcall` to assert the error value: the VM raises
    `undefined variable 'missingName'` and `pcall` returns a failed map, while
    the lowerer refuses the program with `global 'missingName' is read but
    never assigned` (exit 65). The check is deliberate -- it is what makes a
    misspelled builtin a build error instead of a run-time surprise (item 25)
    -- so the difference stays. A fixture that wants a caught error on both
    engines uses a failure that exists at run time: a division by zero, an
    out-of-range index or `panic`, which is what the thirty
    `native_build_*.oskl` fixtures that call `pcall` do.

48. **[P2]** `asm fn` is x86-64-AOT-only, so a program that uses it is not
    portable across the three engines: the VM traps a call and WebAssembly
    refuses the declaration. The surface is large (GPR, SSE, 32/16/8-bit and
    high-byte sub-registers, indexed memory, explicit widths, labels and
    branches, `syscall`, `in`/`out`, `cpuid`, `rdtsc`), and PHASE 16.5 would
    have to interpret all of it. `docs/language.md` §7.6.1 now states that a
    program using `asm fn` is native-only. The remaining decision is whether it
    stays a language-level escape hatch or moves to a standard-library/native
    build surface; this item tracks that decision, not a missing port.

---

## 7. FFI (`src/runtime/ffi.cpp`)

---

## 8. GC (`src/core/gc.cpp`)

5. **[P2]** `gcCollectIfNeeded` under `OSKEL_GC_STRESS` collects at every safe
   point but is not exercised by any test.

6. **[P2]** `threshold` grows with `trackedCount` without bound.

7. **[P2]** No test drives allocation and release from several workers at once.
    `tests/87_std_thread.oskl` and `tests/88_std_thread_sync.oskl` are
    deterministic by design: they share globals and pass values through a
    `Channel`, but they do not build and drop many values on many threads. The
    atomic reference count and the thread-local deferred-destruction list are
    therefore exercised serially, and the quiescent collector only after the
    joins. Add a stress fixture (workers allocate, publish through a `Channel`
    and release, run under `-DOSKEL_GC_STRESS`) so the contract
    `DEVELOPMENT.md` PHASE 15.1 states is tested, not only written down.

---

## 9. Value (`src/core/value.cpp`, `src/core/value.h`)

1. **[P2]** `Value::equals` for `Array`/`Map` uses a `visited` vector with a
   linear scan, O(n²) for large cycles. Use a set.

2. **[P2]** `Map::erase` calls `rebuildIndex()` (O(n)), O(n²) for many
   deletions. Maintain the index incrementally.

3. **[P2]** `Range::length` saturates to `INT64_MAX`; `toArray` then fails for
   ranges larger than 10,000,000. Decide the materialization policy.

4. **[P2]** `Value::repr` caps depth at 8, so `print` of a deep array loses
   information at level 9.

5. **[P3]** `utf8Chars` does not validate UTF-8; invalid bytes split into
   non-characters.

6. **[P3]** `appendUtf8` does not validate `cp <= 0x10FFFF`; `chr` checks it,
   the helper does not. The helper has no error channel (it is a low-level
   string encoder), so the range check stays at the call sites that do: the
   lexer's `\u` escape and `chr`. `chr` now also rejects a surrogate
   (`0xD800`..`0xDFFF`) — it used to encode CESU-8, invalid UTF-8 — in the VM
   and in the AOT backend, matching the lexer.

7. **[P3]** `quoteString` escapes `\xHH` for bytes < 0x20 but not for bytes
   > 0x7F; a UTF-8 string renders as bytes, not characters.

8. **[P3]** `formatFloat`/`formatFloat32` have no `-0.0` test.

9. **[P3]** `PtrObj::released` is not reset if a handle is reused; impossible
   today (the `PtrObj` is freed), but assert it.

---

## 10. Errors and diagnostics (`src/core/errors.h`, `src/frontend/diagnostic.cpp`)

1. **[P2]** `RuntimeError::stack` is a `vector<Frame>` copied on every raise; a
   deep stack trace copies O(n) per error.

2. **[P2] [done]** `printSnippet` counts the caret column from the **code
   points** of the prefix (`displayColumns` counts non-continuation bytes) while
   `col` is in bytes, so a multibyte character before the token lands the caret
   on the right column. `testDiagnosticSnippetUtf8Caret` pins a two-byte `é`
   before the offending `;`: the caret sits one byte before it, not two past it.

3. **[P2]** `Warning` has no code/id, so warnings cannot be suppressed
   selectively.

4. **[P2]** `CompileError` has no code, so callers must match strings to
   classify errors.

5. **[P3] [done]** `printRuntimeError` elides frames after 10+10; the boundary
   is verified: a 20-frame stack prints whole and a 21-frame stack reports
   `... 1 more ...` with the same 20 frame lines.
   `testRuntimeTraceElision` pins both sides of it.

---

## 11. Lexer (`src/frontend/lexer.cpp`)

2. **[P2] [done]** `skipQuoted` for an interpolated string is not fragile: a
   `${...}` calls `scanInterpolation`, which calls `skipQuoted` again on a
   nested `"`, so a string inside an interpolation that itself contains `${...}`
   stays balanced. `testNestedInterpolation` in `lexer_test` pins it.

4. **[P2]** `readEscape` for `\xHH` does not validate the byte in UTF-8.

5. **[P2] [done]** `lex` validates that the source is UTF-8 before lexing:
   an invalid lead byte, an overlong form, a surrogate half, a code point above
   U+10FFFF or a truncated sequence is `source is not valid UTF-8` at the byte's
   line and column. `tests/lexer_test.cpp` pins every shape and the position;
   an escaped `\xFF` stays valid because it is not a source byte.

6. **[P3]** `Token::intNeedsNegation` exists on every token; an
   `std::optional<int64_t>` would be cleaner.

7. **[P3]** `number` treats `1.` as `1` then `.` (member access); correct for
   the language but surprising. Document or reject with a clear message.

8. **[P3]** `operatorToken` does not handle `....` (fails with "unexpected
   character").

---

## 12. Builtins (`src/runtime/builtins.cpp`)

1. **[P3]** `registerBuiltins` for `random`/`seed` share one global engine, so
    two programs in the same process share state; correct in a REPL, document
    it. The engine is `std::mt19937_64`, whose stream the standard specifies;
    the *reduction* is a stated formula in `builtins.cpp` (not a library
    distribution) so it matches the AOT backend bit for bit.

---

## 14. dtoa (`src/frontend/native/dtoa.cpp`)

4. **[P2]** `emitBnShl` uses `r9` as scratch in `moveLoop` and reloads it before
   `remLoop`; fragile, assert the invariant.

7. **[P3]** `emitGenerate` is large and complex; needs exhaustive tests.

---

## 15. Codegen (`src/frontend/native/codegen.cpp`)

1. **[P2]** No execution test for `testAhImm8`, `fldM64`/`fstpM64`/`fprem`/
   `fnstswAx` (`test_x87` covers them byte-exactly only).

2. **[P3]** `put8` is a free function, not a member; keep the single byte path
   enforced.

3. **[P3]** `emitBytes` emits byte by byte so fixups keep exact offsets; slow
   for large payloads. Optimize while preserving offsets.

---

## 16. ELF and PE emitters (`src/frontend/native/elf.cpp`, `src/frontend/native/pe.cpp`)

4. **[P2] [done]** `buildStaticPe` took an `rdata` block it never used (the
   backend emits its data islands inside `.text`); the parameter is gone and
   every caller is updated, so the signature no longer promises a section the
   emitter cannot produce. `.pdata`/`.xdata` are still generated from
   `FunctionUnwind`.

5. **[P3]** `writeProgramHeader` hardcodes `p_align = 0x1000`; make it a
   parameter for other page sizes.

6. **[P3]** `padTo` assumes a power-of-two alignment; assert it.

---

## 19. Tests

12. **[P2]** Add `repl_test.cpp` for "import X, fail, import X again runs the
    body once".

13. **[P2]** Add `elf_test.cpp` for non-empty `rodata`, `entryOffset != 0` and
    the error paths.

15. **[P2]** Add `codegen_test.cpp` for `callRel`, `emitBytes`, `ucomisd`,
    all-register `push`/`pop`, and execution of the x87 ops.

16. **[P3]** Remove the debug `printf`s in `vm_test.cpp`
    (`testRegisterCount`), `pe_test.cpp` and `compiler_test.cpp`
    (`testLeftAssociativePrecedence`).

---

## 20. Tooling and project

2. **[P1]** Widen `OSKEL_WERROR` to MSVC (`/W4`) and AppleClang. The Linux
   gcc and clang Release jobs and the ASan/UBSan job already build warning-free
   with it.

8. **[P3]** Add a "hello world with UI" tutorial. The widget layer
   (`std/ui.oskl`) and the public window loop (`std.ui.window`) exist now, so
   the tutorial can use `examples/ui/window.oskl` as its starting point.

9. **[P2]** UI input is incomplete. The SDL3 bindings, the Skia bridge,
   `std/ui.oskl` and the window loop landed, including text wrapping, keyboard
   focus, a single-line `TextField` with SDL text input, inline IME composition
   (with selection, commit, cancel, candidate-window placement, SDL composition
   reset and focus-loss handling), Home/End caret movement, Shift selection,
   mouse click/drag selection and Ctrl+A/C/X/V clipboard editing, window-resize
   handling, a clipped `Scroll` with vertical and opt-in horizontal scrolling
   and draggable scrollbars, an `Image`
   widget, and `Slider`, `List` and `Menu` widgets (Home/End/PageUp/PageDown page
   a focused list or menu, and PageUp/PageDown page the enclosing `Scroll` when
   a descendant has focus); image fitting (`fill`, `contain`, `cover`) and the
   dirty-region redraw are done. See `docs/sdl.md` and `docs/ui.md`.

13. **[P2]** `oskelp`: add build profiles. `target/<name>` is the only output
    today because the AOT backend has no optimization level to select; a
    `--release` that changes nothing would be a cosmetic lie.

16. **[P2]** `oskelint` has `builtin-shadow`, `unused-declaration` and
    `var-never-reassigned`; the `[lint]` table of the nearest `oskel.toml`
    turns a rule off per project (`--disable`/`--enable` override it); and
    `--fix` rewrites a never-reassigned `var` as `let` and deletes an unused
    declaration whose initializer has no observable effect (a literal, an
    aggregate of those, a lambda, or none), when it occupies its line alone.
    The ~300 `var`s the rule found in `std`, `examples` and `tools/oskelp/src`
    are now `let`, and `oskelint.clean_tree` fails the suite on a new
    `var-never-reassigned` or `unused-declaration` anywhere in those trees, so
    the debt cannot come back.
    `@MustUse` stays a compiler warning, not a lint rule: `oskel` already
    reports a discarded call, and a second copy could disagree with it.

17. **[P2]** `oskel fmt` is the highest-ROI tooling gap before 1.0. The
    formatter can reuse the rewrite infrastructure `oskelint --fix` already has:
    parse, render a canonical layout, write only when the text changes. Closure:
    `oskel fmt [--check] <path>` is idempotent on `std`, `examples` and
    `tools/oskelp/src`, and `oskel fmt --check` gates the suite. Without it,
    style wars start with the second contributor.

18. **[P2]** `oskel check --json` for editors. Emit
    `{file, line, column, severity, code, message}` once `CompileError` and
    `Warning` carry a stable code (§10 #3/#4). The VS Code extension already
    parses stderr on save (`editors/vscode/src/diagnostics.js`); a JSON mode
    removes the string matching and is the prerequisite for an LSP. Closure:
    `--json` reports a parse error, a compile error and a warning, and the
    extension consumes it in a test.

19. **[P2]** Decide whether `oskelp` has a public registry. If it does, the
    lockfile must record a content hash per package before `oskelp` is called
    stable, or two builds of one lockfile can resolve to different bytes. If it
    does not, say so in `docs/oskelp.md` and keep `OSKEL_REGISTRY` explicitly
    local. The local registry already publishes and yanks; the missing decision
    is the trust model, not the code.

20. **[P3]** `oskelp build` has no debug/release distinction because the AOT
    backend has no optimization level (item 13), and a `--release` that changed
    nothing would be a cosmetic lie. State it prominently in `docs/oskelp.md`: a
    Cargo user expects `--release`, and an absent flag is better than a silent
    no-op one, but only if the absence is documented.

21. **[P2]** The §6 async, JIT (PHASE 14) and own-linker (PHASE 10.3) items are
    design diaries -- measurements, reverted experiments, traps and future work
    -- not actionable backlog entries. Move the narrative to `docs/` (the
    `phase10-arm64-design.md`/`phase11-async-design.md` pattern) and leave
    atomic, tagged items with closure criteria. Until that split lands, keep an
    "atomic follow-ups" list at the top of each essay so a contributor can act
    without reading the whole history.

---

## Closed items

The items below are closed, decided or out of scope. They keep their original
numbers so existing `§N #M` references still resolve; the full text is in the
git history. Item numbers are stable and never reused.

### 1. VM (`src/runtime/vm.cpp`)

- #1 — `ITER` over a map yielded only the key; `for k, v` then did a `$mapValue` lookup per iteration. (closed).
- #2 — `ITER` (and `compileForIn`) used `instruction.jump` as the output register. (closed).

### 2. Parser (`src/frontend/parser.cpp`)

- #1 — `resolveTopLevelConsts` builds `reordered` but it is identical to the input: the hoisting the comment promises is not implemented, and the inline... (closed).
- #2 — `parseStructLiteralBody` does not support the shorthand `Point { x, y }`. (closed).
- #3 — `parseSwitch` accepts only literals and ranges as `case` labels; a `const` label (`case FOO:`) fails. (closed).
- #4 — `parseImport` did not reject `from` being a user variable, so `import { x } from from;` was ambiguous, and `import m.from;` silently resolved a... (closed).
- #5 — `parseProgram` pre-scanned `structNames_` without requiring `struct` to be followed by `{`, so a malformed declaration was either registered... (closed).
- #17 — User-defined annotations landed (`@interface`, docs/language.md §7.8): named fields with an optional type and default, validated against each use (unknown field, duplicate, missing required field, non-constant value, wrong type), compile-time metadata only so the bytecode is identical with and without them. (closed).

### 3. Compiler (`src/frontend/compiler.cpp`)

- #2 — `compileBlockBody` split into `registerBlockMetadata`, `hoistBlockFunctions` and `compileBlockStatements`. (closed).
- #3 — the predeclared local slot now lives on `LetStmt`/`FnDeclStmt` (`predeclaredSlot`) instead of two `unordered_map`s keyed by node address. (closed).
- #4 — `compileWhile`/`compileDoWhile`/`compileFor`/`compileForIn` now use one `LoopScope` guard for `loops_.push_back`, `deferMinDepth`, body compilation and `pop`. (closed).
- #1 — `checkAssignable` and `assignError` duplicate logic; a change in one can be missed in the other. (closed).
- #5 — `compileImport` does not reject an alias that collides with a declared struct (an alias `Point` and a `struct Point` coexist; the winner is... (closed).
- #6 — `compileTry`/`compileReturn` emit `emitDeferredBlocks(1)` before `RETURN`; the interaction of `try` inside a block with a `defer` was untested. (closed).
- #7 — `compileCatch` does not emit `emitDeferredBlocks` on the fallback path; whether a fallback block's `defer` runs was undefined. (closed).
- #8 — `compileExternBlock` does not reject a symbol that collides with a builtin (`print`, `len`, ...), which then shadows it silently. (closed).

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

- #1 — Widen the curated AOT parity list. A sweep of the 108 `tests/*.oskl` scripts no CMake target named found 96 that already agreed with the VM and three that did not (`44_range_length`: `len(range)` overflowed where `.length` saturated; `58_classes` and `61_class_field_typo`: the class-field error was a fixed "class instance has no such field"). All three are fixed, and all 96 are registered through `oskel_aot_parity_fixtures` in `CMakeLists.txt`, which is what makes the sweep a gate instead of an exercise. The thirteen scripts that stay unregistered, and why: `29_extern_c`, `31_ffi_struct`, `32_ffi_callback`, `33_extern_single`, `53_ffi_variadic`, `54_extern_float_args` and `54_ffi_win32` are freestanding `extern "C"` programs (their hosted counterparts are `native_build_extern_*`, and `oskel.build_extern_error` pins the refusal); `72_net_async` and `72_http_client_roundtrip` import modules that need a hosted binary, and `87_std_thread` does too; `import_short_name_conflict` is a compile-error fixture with no program to run; `std_test_failure` exits 1 on purpose (it drives the framework's failure path); and `23_pcall` reads a never-assigned global, which the AOT backend rejects at compile time instead of raising at run time, so `pcall` cannot catch it -- a deliberate static check, documented in `DEVELOPMENT.md`. `73_async_event_loop` is registered now that Windows waits on real descriptors.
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
  `var` and a function body, and §4.5 states that a union is not narrowed.
- `DEVELOPMENT.md` PHASE 6.8 said two instances compare unequal; the
  implemented rule (and `docs/language.md` §3.2) is structural over the declared
  fields, with the class name in the identity. The development note is corrected
  and the decision is recorded there.
