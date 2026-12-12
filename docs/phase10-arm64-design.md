# PHASE 10.3f — the arm64 macOS slice (design)

**Status: in progress.** The native backend emits x86-64 machine code. The
arm64 slice has the encoder, the Mach-O container, a structural lowering and
the runtime prelude and entry; the scalar lowering and `print` are the next
piece. The `aarch64-macos-aapcs64` target is still named so a request fails with
a dedicated message and exit 65, and never emits an x86-64 image under an arm64
name, until the lowering covers a real program.

## Why a slice is a backend, not a container flag

The Mach-O arm64 container is the easy half. The hard half is the machine code:
`src/frontend/native/codegen.cpp` emits x86-64 encodings, `runtime.cpp` is a
hand-written x86-64 runtime, and `lower.cpp` assumes the System V register file
(`rbp` as the Oskel register-file base, `rax`/`rdx` as the return pair, `r13`/
`r14` as the arena cursor/end, `r15` as the globals base). Re-labelling the
container would run x86-64 bytes on arm64 and fault on the first instruction.

So the slice is a **new backend**: an AArch64 `CodeGen`, an AArch64 runtime
prelude and an AAPCS64 extern thunk. The lexer, parser, bytecode compiler, value
model and standard library are unchanged.

## 1. Target and container

- `Target::macArm64()` — `aarch64-macos-aapcs64` (done: named, rejected cleanly
  while there is no emitter).
- The object half is done: `buildRelocatableObject(Target::macArm64(), ...)`
  emits `CPU_TYPE_ARM64` and the four AArch64 relocation shapes (`BRANCH26`,
  `PAGE21`, `PAGEOFF12`, `UNSIGNED`) through `ExternalRef::kind`, pinned by
  `arm64_object_test` on every host.
- The lowering starts with `arm64::lowerEmptyMain` (`include/native/arm64_lower.h`):
  a frame record, a zero return value and `ret`. `arm64_lower_test` wraps it in
  an `MH_OBJECT` and links a structural `MH_EXECUTE`, fixing the entry
  convention before any opcode is ported.
- `arm64::lowerArm64Chunk` lowers the scalar surface over a 16-byte register
  file based at x19: `LOADK` (nil/bool/int/float/double/string), `MOVE`, the
  integer arithmetic and comparison opcodes, `UNOP`, the branches,
  `GETGLOBAL`/`SETGLOBAL`, `DECLLOCAL`/`SETLOCAL`/`GETLOCAL`,
  `ARENA_MARK`/`ARENA_RELEASE`, `CALL`, `RETURN` and `HALT`; any other opcode
  throws `LoweringError`.
- The runtime prelude and entry are done (`arm64::emitRuntimePrelude`):
  `oskel_write` and `oskel_exit` call libSystem's `write`/`exit` through
  `BRANCH26` relocations. `arm64::lowerArm64Program` composes a whole image:
  `oskel_fail`, the integer arithmetic and comparison helpers, `oskel_call`, a
  `print` over `str`/`int`/`bool`/`nil`, the globals table (seeded with
  `print`), the locals area and a `main` that preserves the callee-saved `x22`.
  `arm64_runtime_test` checks the words, the object and the image on every host
  and runs a hello, an arithmetic, a loop, a bool/nil/branch, a functions, a
  captures, a float/double arithmetic, a float/double print and a variadic
  fixture on an arm64 macOS host. Closures/user functions, float/double
  arithmetic and printing, string equality, variadic functions (a `rest...`
  parameter packed into a fixed `AotArray`) and arrays (`NEWTABLE` literal,
  indexing with negative counts, append/grow through `SETTABLE`, `for-in`
  through `ITER` and `length`) and maps (`NEWTABLE` literal, string-keyed
  `GETTABLE`/`SETTABLE`, `for` key/value and `length`) are done; the string
  surface (string indexing, iteration and methods) remains.
- The executable half is done structurally: `linkMachOExecutable` accepts
  `aarch64-macos-aapcs64`, writes `CPU_TYPE_ARM64`, a 12-byte
  `adrp`/`ldr`/`br` stub per import, and applies `BRANCH26`/`UNSIGNED`
  relocations (`link_macho_arm64_test`). `PAGE21`/`PAGEOFF12`, arm64 compact
  unwind and arm64 `-r` are rejected until the emitter needs them.
- `macho.cpp`: an `MH_EXECUTE` with `CPU_TYPE_ARM64` / `CPU_SUBTYPE_ARM64_ALL`,
  `LC_BUILD_VERSION` (platform macOS), `LC_MAIN`, `LC_LOAD_DYLINKER`,
  `LC_LOAD_DYLIB` (libSystem), `LC_SYMTAB`/`LC_DYSYMTAB`, `LC_DYLD_INFO_ONLY`,
  `LC_FUNCTION_STARTS`, `LC_UUID` and `LC_CODE_SIGNATURE`.
- `__TEXT`/`__DATA`/`__LINKEDIT`; `__stubs` entries are `adrp x16, ...;
  ldr x16, [x16, #...]; br x16`; a non-lazy `__got`; the same dyld bind stream
  (the opcodes are CPU-independent).
- `__unwind_info`: arm64 has its own compact encodings (`UNWIND_ARM64_MODE_*`).
  A frame-based function is `stp x29, x30, [sp, #-16]!; mov x29, sp; sub sp, ...`,
  which maps to `UNWIND_ARM64_MODE_FRAME`; a leaf with no frame maps to
  `UNWIND_ARM64_MODE_FRAMELESS`.
- The ad-hoc signature (`codesign.h`) is CPU-independent and is reused as is.

## 2. ABI (AAPCS64)

- Arguments in `x0`–`x7`, return in `x0`/`x1`, callee-saved `x19`–`x28` plus
  `x29` (fp) / `x30` (lr), `sp` 16-byte aligned at every call, `bl`/`ret`,
  `stp`/`ldp` for pairs.
- Oskel's register file keeps the same virtual convention, remapped: the
  register-file base to `x19`, the arena cursor/end to `x20`/`x21`, the globals
  base to `x22`, scratch to `x9`–`x15`.
- Extern thunk: `x0`–`x7` integer, `v0`–`v7` FP, `x8` for an indirect result
  (struct return), stack arguments from `sp + 0` (no shadow space), 16-byte
  alignment. The struct-by-value and callback surface follows AAPCS64's
  homogeneous floating-point aggregate rules.

## 3. Codegen

- `arm64::Encoder` (`include/native/arm64.h`, done in step 1): a standalone
  encoder that mirrors the x86-64 `CodeGen` API (`movImm`, loads/stores,
  arithmetic, branches, calls). The x86-64 `CodeGen` interface is x86-specific,
  so this is a parallel encoder, not a re-parameterised one; a common lowering
  interface is a later refactor.
- `lower.cpp` is mostly target-agnostic (it emits through `CodeGen`); the parts
  that hand-encode x86-64 (`divUnsigned` zeroing `rdx`, `sqrtsd`, the SSE
  rounding stubs, `mt19937_64` draws) need arm64 equivalents (`udiv`/`msub`,
  `fsqrt`, `frint*`).

## 4. Runtime

- `runtime.cpp` is a large hand-written x86-64 blob; the arm64 runtime is a
  parallel implementation of the same helpers (print, `toStr`, `repr`, the
  operators, iteration, member access, the collection methods and builtins).
- The entry prelude reaches libSystem; the C runtime supplies `_start`.

## 5. Testing

- Structural, on every host: extend `link_macho_test` for the arm64 header, load
  commands, stubs, bind stream, `LC_FUNCTION_STARTS` and `__unwind_info`.
- Execution, on `macos-latest` (arm64): `arm64_runtime_test` runs the prelude
  image and checks stdout; `build_hosted_own_macos` runs a real program and
  compares it with the VM once the scalar lowering lands. Until then it only
  checks `file` on the arm64 runner.
- Parity: an AOT fixture (`tests/native_build_*.oskl`) compared with the VM,
  byte for byte, like the x86-64 ones.

## Order of work (each its own PR)

1. (done) `arm64::Encoder` plus encoding unit tests (no runtime yet).
2. (done) arm64 Mach-O container plus structural tests (still not executable).
3. (done) The runtime prelude and entry: `arm64::emitRuntimePrelude` emits
   `oskel_write`/`oskel_exit` over libSystem, and `arm64::lowerArm64Program`
   composes the whole image (helpers, `oskel_call`, `print`, the globals table,
   the locals area and `main`). `arm64_runtime_test` checks the words, the
   object and the image on every host and runs a hello, an arithmetic, a loop
   and a bool/nil/branch fixture on `macos-latest` (arm64).
4. Builtins/operators/collections parity fixtures (float/double arithmetic and
   printing, string equality, closures/user functions, collections).
5. FFI: AAPCS64 extern thunk, callbacks and struct-by-value.
6. Unwind and function starts for arm64.
7. Re-enable execution on the arm64 runner.

## Invariants

- The x86-64 paths stay byte-identical; the arm64 work is additive and gated by
  `Arch::Aarch64`.
- Never emit an arm64 container around x86-64 bytes. The current clean failure
  (exit 65, no output) is the contract until the emitter exists.
