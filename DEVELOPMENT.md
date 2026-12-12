# DEVELOPMENT.md — Oskel Project

Development guide for **Oskel**, a compiled programming language with a
Lua-style internal architecture: the language specification, the
architecture rules and the development phases.

The system-level description -- the value model, the runtime contract, the
module ABI and the portability strategy -- is
[`docs/architecture.md`](docs/architecture.md). This file is the phase plan and
the conventions that go with it.

---

## 1. Project identity

| Field | Value |
|-------|-------|
| **Name** | Oskel |
| **Extension** | `.oskl` |
| **Philosophy** | Simple like Python, fast like Lua, compiles to native, no runtime to install |
| **Implementation** | C++17 (standard library only; no host FFI library) |
| **Platforms** | Linux x86-64, Windows x64, macOS x86-64 (hosted), bare metal x86-64 and WebAssembly |
| **Architecture** | Register-based bytecode + VM (dev engine) + AOT backend (production) |
| **Niche** | Desktop apps, CLI, UI (not systems, not backend, not data science) |

**Oskel is a general-purpose language** with a clear focus: desktop apps, CLI,
and UI. It **can** do backend, data science, games, or mobile (with FFI), but
those are not priorities.

---

## 2. Mandatory architecture

```text
.oskl → LEXER → PARSER → AST → COMPILER → BYTECODE ─┬─→ VM (dev engine)
                                                     └─→ AOT BACKEND → native binary
```

The VM is a development tool (REPL, fast iteration, differential testing).
oskelc produces a self-contained native binary (freestanding by default:
no libc and no runtime to install, or hosted when FFI/UI needs the host); end users never install Oskel or any runtime.

The bytecode is designed from day one to be compiled to native. It is
low-level (41 active opcodes under a hard ceiling of 50, 1:1 or 1:2 lowering to
x86-64) so the AOT backend can generate efficient native code. Do NOT repeat Java's mistake (high-level
bytecode that later turns out to be impossible to compile efficiently).

### Modules and responsibilities

| Module | Input | Output | Status |
|--------|-------|--------|--------|
| `core/value.cpp` | `Value`, tagged union | shared vocabulary | ✅ |
| `core/gc.cpp` | tracked `GcNode`s | cycle reclamation | ✅ |
| `core/platform_posix.cpp` | `Platform` ops (dev engine) | libc-backed I/O | ✅ |
| `frontend/lexer.cpp` | source text | `Token[]` | ✅ |
| `frontend/parser.cpp` | `Token[]` | `Node*` (AST) | ✅ |
| `frontend/bytecode.cpp` | `Bytecode` | basic operations | ✅ |
| `frontend/bytecode_io.cpp` | `Bytecode*` | `.oskc` reader/writer | ✅ PHASE 6i |
| `frontend/compiler.cpp` | `Node*` | `Bytecode*` | ✅ |
| `frontend/module_resolver.cpp` | dotted module path | source file path | ✅ |
| `frontend/diagnostic.cpp` | `CompileError`, `Warning`, `RuntimeError` | stderr output | ✅ |
| `frontend/cli.cpp` | shared CLI plumbing | module resolution, `std/` lookup, AOT pipeline | ✅ |
| `frontend/native/codegen.cpp` | x86-64 instructions | machine-code bytes | ✅ PHASE 7a/7b |
| `frontend/native/lower.cpp` | bytecode | x86-64 (boxed `Value`) | ✅ PHASE 7c.3 (all opcodes) |
| `frontend/native/runtime.cpp` | boxed values | runtime helpers as machine code | ✅ PHASE 7c.3 |
| `frontend/native/dtoa.cpp` | float/double | shortest round-trip text | ✅ PHASE 7c.1b |
| `frontend/native/elf.cpp` | text + rodata | static ELF64 bytes | ✅ |
| `frontend/native/pe.cpp` | text + unwind records | static PE32+ bytes (imports) | ✅ PHASE 7e |
| `frontend/native/arena.cpp` | block + size | aligned allocations | ✅ PHASE 7c.0 |
| `frontend/native/platform_freestanding.cpp` | `Platform` ops | direct Linux syscalls | ✅ PHASE 7c.0 |
| `frontend/native/entry.cpp` | program entry label | `_start`/entry + prelude (Linux syscalls, Windows kernel32, hosted libc, Mach-O) | ✅ PHASE 7c.0/7e |
| `frontend/native/link.cpp` | relocatable objects | own ELF executable / `-r` relocatable | ✅ PHASE 10.1/10.2 |
| `frontend/native/pe_link.cpp` | COFF objects / archives | own PE32+ executable / `-r` COFF | ✅ PHASE 10.3a/10.3b |
| `frontend/native/macho.cpp` | Mach-O object | hosted Mach-O executable | ✅ PHASE 10.3d |
| `frontend/native/object.cpp` | target container | ELF/Mach-O/COFF relocatable object | ✅ PHASE 7f.4/10.2 |
| `frontend/native/wasm.cpp` | bytecode | WebAssembly module | ✅ PHASE 9 |
| `frontend/native/mathlib.cpp`, `parse_float.cpp` | math and float parsing | machine-code helpers | ✅ PHASE 7 |
| `frontend/native/bare_metal.cpp` | code + entry | multiboot ELF32/i386 kernel (bare-metal prelude + trampoline) | ✅ PHASE 7g |
| `runtime/vm.cpp` | `Bytecode*` | execution | ✅ |
| `runtime/builtins.cpp` / `runtime/ops.cpp` | native builtins, shared operators | runtime library | ✅ |
| `runtime/ffi.cpp`, `runtime/ffi_trampoline.cpp` | `extern "C"` declarations | marshalling natives and x86-64 stubs | ✅ PHASE 6.6/7f |
| `runtime/jit/jit.cpp` | integer/float leaf proto | native x86-64 (dev engine only) | 🔶 slices 1-6 |
| `main.cpp` | CLI | full pipeline | ✅ (VM as dev engine, PHASE 4) |
| `oskelc.cpp` | CLI | full pipeline, AOT only | ✅ (host compiler, no VM) |

### Toolchain binaries and the compiler boundary

Two binaries share one front end. The engine's sources live in three directories
and **the directory a file lives in is its classification** — there is no
hand-maintained list to forget:

- **`src/core/`** (shared, no engine state): `Value`, the cycle collector, the
  platform layer, `util.h` and `errors.h`. Both binaries need it.
- **`src/frontend/`** (`oskel_frontend`, on top of core): lexer, parser,
  bytecode compiler, module resolver, diagnostics, the shared CLI and the whole
  AOT backend (`src/frontend/native/*`). A compiler needs exactly this.
- **`src/runtime/`** (`oskel_lib`, on top of the front end): `vm.cpp`, `ops.cpp`,
  `builtins.cpp`, `ffi.cpp`, `unicode_case.cpp` and `jit/jit.cpp`.

The binaries:

- `oskel` development engine (run, REPL, -c, `build`). Links the runtime on top
  of the front end, so it can interpret. Includes the JIT (the JIT uses the
  project's own `native/codegen.h` emitter, not AsmJIT).
- `oskelc` host compiler (`oskelc file.oskl -o app`). Links core + front end
  alone, so the shipped compiler carries no VM, no JIT and no builtins. Reads
  sources and writes the target's container (ELF, PE, hosted Mach-O or WASM)
  with the project's own `native/codegen.cpp` and container writers (no AsmJIT,
  no ELFIO).
- `oskelld` standalone linker (PHASE 10). It links the relocatable objects
  `--emit-object` writes and shares the one implementation with
  `oskel build --linker own` and `oskelc --linker own`.
- `oskel build` is a thin alias: both commands call `runBuildCommand` in
  `src/frontend/cli.cpp`, so their flags, defaults, diagnostics and exit codes
  cannot drift. `oskelc` is the same AOT pipeline with a shorter command line.

`oskelc -c` writes a portable `.oskc` image (`frontend/bytecode_io.cpp`), and
`oskelc app.oskc -o app` lowers it. `-pkg` (`.oskpkg`) is still refused by name
with exit 64 instead of being read as a typo; the package format is planned.

A fourth, standalone binary ships alongside them: `bindgen`, the C binding
generator (`docs/bindgen.md`). It reads a C header and writes an Oskel
`extern "C"` module. It is a pure text transformation, so it does not link
`oskel_lib` (or the runtime, the compiler, the VM or a host FFI library): its sources live
under `tools/`, outside the three `src/` globs that build the engine, so it can
be built and shipped on its own.

A fifth standalone binary is `oskelp`, the project and package manager
(`docs/oskelp.md`). The implementation is the Oskel program in
`tools/oskelp/src`; the `oskelp` executable is a small launcher that finds
`oskel` and runs the VM on that source, so it links no engine code and works on
every host the engine runs on. The installed package ships the source under
`share/oskelp/src`. It owns the manifest (`oskel.toml`), the lockfile,
path-dependency resolution and the
`new`/`build`/`run`/`check`/`test`/`bench`/`metadata` workflow. The
compiler-side hooks are `OSKEL_MODULE_ROOT` and `OSKEL_PACKAGES`: `resolverFor`
honours them so a package's `src/` is the module root and its materialised
dependencies are reachable, and both engines resolve imports identically.

A sixth binary is `oskelint`, the linter (`docs/oskelint.md`). It lives under
`tools/` too, but unlike the other two it links `oskel_lib`: its first rule
(`builtin-shadow`) asks the engine which names `registerBuiltins` installs, so
the rule cannot drift from the standard library. It never runs a program, so the
boundary rule below is untouched and `nm build/oskel | grep oskelint` stays
empty.

Shadowing a builtin is a deliberate language rule, not a gap: a builtin is an
ordinary global, so any declaration of the same name (`let`, `var`, `const`,
`fn`, an import, an `extern "C"` or `native fn` name) replaces it for its scope,
in both engines. The standard library relies on it, and
`tests/native_build_builtin_shadow.oskl` and its `_error` fixture pin the
behavior. The compiler therefore never rejects a collision; the `builtin-shadow`
lint rule is the single place that reports one, including the name an `extern`
block declares.

Boundary rule: no source in `src/frontend/` may include `vm.h`, `jit/jit.h`,
`builtins.h`, `ops.h`, `ffi_marshal.h` or a host FFI library, and `src/frontend/compiler.*`
plus `src/frontend/native/*` must also stay clear of `interpreter.h`. Enforced
three times, because each check sees something the others cannot:

1. `tests/check_compiler_boundary.cmake` walks the include graph of every source
   `oskelc` compiles (CMake passes the exact `OSKEL_CORE_SOURCES` +
   `OSKEL_FRONTEND_SOURCES` list, so a new front-end file is checked
   automatically).
2. `tests/check_oskelc_no_vm.cmake` checks the **archive**, not just the binary:
   `nm` must not show `VM::`, `jitCompile`, `Jit::`, `registerBuiltins`,
   `ops::binary` or `Runtime::fail` in either `oskelc` or
   `liboskel_frontend.a`. The binary alone is not enough — a static library only
   pulls in the objects a reference needs, so an unreferenced runtime object
   sits in the archive without ever reaching the executable, and `nm oskelc`
   stays clean while the compiler's input is dirty.
3. The configure step refuses a `.cpp` dropped straight into `src/`: every
   source must be in one of the three directories, so the classification is
   never skipped by default.

All three exist because the previous single list was only checked in one
direction: it failed when a listed runtime source did not exist, but a new
runtime source that nobody listed silently defaulted to the front end.

---

## 3. Bytecode rules (CRITICAL)

### 3.1 Representation

1. **Register-based**, NOT stack-based. Registers are an array of dynamic
   values. All registers, globals, frames and temporaries use the same `Value`
   type. `Bytecode::constants` is a single tagged constant pool shared by the
   compiler and the VM. Arithmetic operations include fast paths for `int` and
   `float`. `Value` is a 16-byte tagged union with non-atomic reference
   counting (single-threaded). Strings are immutable and shared.

### 3.2 Lowering tiers

2. **Every opcode has exactly one direct lowering**, but not every lowering is
   a single machine instruction. Two tiers:

   | Tier | Lowering | Opcodes |
   |------|----------|---------|
   | **Inline** | 1–3 instructions, no call | `LOADK`, `MOVE`, `ADD`–`POW` (int/float fast paths), `UNOP`, `BAND`–`SHR`, `EQ`–`GTE`, `JMP`, `JMP_IF_FALSE`, `JMP_IF_TRUE`, `GETLOCAL`, `SETLOCAL`, `ARENA_MARK` |
   | **Runtime primitive** | 1 call to a named helper | `CALL`, `RETURN`, `CLOSURE`, `GETUPVAL`, `SETUPVAL`, `NEWTABLE`, `GETTABLE`, `SETTABLE`, `IN`, `ITER`, `PRINT`, `DECLLOCAL`, `GETGLOBAL`, `SETGLOBAL`, `ARENA_RELEASE` |

   **Rule 1:1 / 1:2**: every opcode lowers to **1 instruction** (inline) or
   **2 instructions** (inline + fallback) or **1 call** (runtime primitive).
   **Never 3+ instructions.**

   A runtime primitive is **one small typed operation** (e.g.
   `oskel_table_get`), never the compiler, the AST or `eval`.

### 3.3 Opcode budget

3. **At most 50 opcodes** in total. **50 is a hard ceiling, not a target.**
   Enforced at compile time: `static_assert(kOpcodeCount <= 50)`. The ceiling
   was raised from 40 when the arena scope landed (`ARENA_MARK`/`ARENA_RELEASE`,
   PHASE 14.1): a memory hint that had to be a call instead would have cost the
   interpreter two global lookups and two calls per loop iteration and would
   have made the JIT refuse every loop it wrapped, which is the opposite of what
   the opcode is for. The retirement ladder below is unchanged: it is still the
   price of going past 50.

   **Retirement ladder** (if a new opcode is needed):
   | Rung | Consolidation | Saves |
   |------|---------------|-------|
   | 1 | `EQ` `NEQ` `LT` `LTE` `GT` `GTE` → `CMP` | -5 |
   | 2 | `JMP_IF_FALSE` + `JMP_IF_TRUE` → `JMP_IF` | -1 |
   | 3 | `BAND` `BOR` `BXOR` `SHL` `SHR` → `BITOP` | -4 |
   | 4 | `ADD` `SUB` `MUL` `DIV` `MOD` `POW` → `ARITH` | -5 |

   **`PRINT` deletion (6f) freed one slot, and the arena scope took two back:**
   the set is 41 of 50 today. That does not postpone rung 1.

### 3.4 Forbidden instructions

4. **Forbidden**: `OP_EVAL_EXPR`, `OP_EXECUTE_STATEMENT`,
   `OP_CALL_METHOD_DYNAMIC`, `OP_IF`, `OP_WHILE`.

### 3.5 Allowed instructions (the complete set)

5. **Allowed**:
   - Load: `LOADK`, `MOVE`
   - Arithmetic: `ADD`, `SUB`, `MUL`, `DIV`, `MOD`, `POW`, `UNOP`
   - Bits: `BAND`, `BOR`, `BXOR`, `SHL`, `SHR`
   - Comparison: `EQ`, `NEQ`, `LT`, `GT`, `LTE`, `GTE`
   - Variables: `GETGLOBAL`, `SETGLOBAL`, `DECLLOCAL`, `GETLOCAL`, `SETLOCAL`
   - Control: `JMP`, `JMP_IF_FALSE`, `JMP_IF_TRUE`
   - Functions: `CALL`, `RETURN`, `CLOSURE`, `GETUPVAL`, `SETUPVAL`
   - Arena scope: `ARENA_MARK`, `ARENA_RELEASE`
   - Collections: `NEWTABLE`, `GETTABLE`, `SETTABLE`, `IN`
   - Iteration: `ITER`
   - End: `HALT`

### 3.6 `PRINT` is retired

`PRINT` was the only opcode that touched the outside world. It was retired in
PHASE 6f: every `print` arity (including the single-argument form) compiles to
`CALL` to the `print` builtin. The opcode is gone from the enum, the VM and the
compiler.

Removing `PRINT` freed one slot, and the arena scope took two back, so the set
is 41 of 50 today. The next opcode request (if any) still starts at rung 1 of
the §3.3 ladder.

### Explicit anti-goal

> **Do NOT repeat Java's mistake**: high-level bytecode that later turns out
> to be impossible to compile to native code efficiently. Oskel's bytecode
> must be born with future native compilation in mind.

### Design rules for the AOT backend

1. **No VM-only features.** Every language feature must be compilable by the
   AOT backend. Runtime `eval`/`load` of bytecode is forbidden unless the
   produced binary embeds the compiler itself (same pitfall as GraalVM: a
   dynamic escape hatch that defeats static compilation).
2. **The bytecode must carry enough information for AOT.** Instructions stay
   annotatable with provable types so the backend can emit typed fast paths
   instead of falling back to full dynamic dispatch.
3. **The embeddable runtime cannot call libc.** The runtime that ships inside
   AOT binaries may only reach the outside world through the `Platform`
   interface (see PHASE 7): write, read, alloc, exit and file I/O go through
   it, never through libc or libstdc++ symbols.

### Expected bytecode → native lowering

This table is normative for PHASE 7. **Sequence** means inline instructions;
**call** means one call into the embedded runtime. The instruction count is a
budget, not a promise that every opcode is one instruction.

| Bytecode | Lowering |
|----------|----------|
| `LOADK R0, K1` | sequence: write tag + payload (2–3 insns) |
| `MOVE R0, R1` | sequence: tagged move (2 insns) |
| `ADD R2, R0, R1` | sequence: int/float fast path; generic path calls `oskel_add` |
| `SUB`–`POW` | sequence: same fast-path shape as `ADD`; generic path calls `oskel_arith` |
| `UNOP R0, R1, op` | sequence: 1–2 insns (negate/not/bit-not) |
| `BAND`–`SHR` | sequence: 1–2 insns (integer only) |
| `EQ`–`GTE` | sequence: `cmp` + `setcc`; generic path calls `oskel_compare` |
| `JMP +n` | sequence: `jmp rel32` |
| `JMP_IF_FALSE R2, +2` | sequence: `test`; `jz .label` |
| `JMP_IF_TRUE R2, +2` | sequence: `test`; `jnz .label` |
| `GETGLOBAL R0, K1` | call: `oskel_global_get` until globals are fixed slots |
| `SETGLOBAL R2, K3` | call: `oskel_global_set` until globals are fixed slots |
| `DECLLOCAL R0, 3` | call: `oskel_cell_new` (arena alloc) |
| `GETLOCAL R1, 10` | sequence: cell load + tagged load |
| `SETLOCAL R0, 10` | sequence: tagged store into the cell |
| `CALL R0, 2` | call: `oskel_call` (frame setup + dispatch) |
| `RETURN R0` | call: `oskel_return` (frame teardown) |
| `CLOSURE R0, 1` | call: `oskel_closure` (capture cells) |
| `GETUPVAL R0, 0` | call: `oskel_upval_get` (shared cell deref) |
| `SETUPVAL R0, 0` | call: `oskel_upval_set` (write barrier + cell store) |
| `NEWTABLE R0, 8` | call: `oskel_table_new` (arena alloc) |
| `GETTABLE R0, R1, R2` | call: `oskel_table_get` (bounds/hash/type checks) |
| `SETTABLE R1, R2, R0` | call: `oskel_table_set` (grow + write barrier) |
| `IN R0, R1, R2` | call: `oskel_contains` |
| `ITER R0, R1` | call: `oskel_iter_next` (writes the map value and the done flag) |
| `PRINT R3` | call: `oskel_print` → `Platform::write` (temporary, §3.6) |
| `HALT` | sequence: frame epilogue + `ret` |


---

## 4. Development phases (strict order)

You cannot move on to the next phase without completing and testing the
previous one.

### PHASE 1 — `include/bytecode.h` ✅
- Define `enum class OpCode` with the opcodes listed in §3.5
- Define `struct Instruction { OpCode op; int a, b, c; int jump; int line, col; }`
- Define `struct Bytecode` with `code`, a tagged `constants` pool and `numRegisters`
- `constants` is a `std::vector<Value>` so `int`, `float`, strings, booleans and
  nil keep their type
- `LOADK` loads any constant (`nil`, booleans, numbers and strings)
- Functions: `bytecodeInit`, `bytecodeEmit`, `bytecodeFree` (declared in
  `include/bytecode.h`, implemented in `src/frontend/bytecode.cpp`)

### PHASE 2 — `src/frontend/compiler.cpp` (AST → bytecode) ✅
- Literals: every literal → `LOADK` with the value in the tagged pool
- `VariableExpr` → `GETGLOBAL`
- `BinaryExpr` with `+`, `-`, `*`, `/`, `%`, `**` and comparisons (`==`, `!=`,
  `<`, `<=`, `>`, `>=`) → compile left, compile right, emit the opcode
- `UnaryExpr`: `-` → `UNOP` negate, `!` → `UNOP` not, `+` emits no
  instruction, `~` → `UNOP` bit-not
- `&&`, `||`, `in` and bitwise operators → PHASE 5
- `AssignExpr` on a global variable → compile the expression, emit `SETGLOBAL`
- Compound assignment (`+=`, `-=`, `*=`, `/=`, `%=`, `**=`) → `GETGLOBAL`,
  operation, `SETGLOBAL`
- `LetStmt` → compile the initializer; if there is none, load an explicit nil
  constant; then `SETGLOBAL`
- Compile-time immutability tracking (`isImmutable` on locals and globals):
  assigning to a `let` binding throws a
  `CompileError` with the same message as the retired AST oracle
- `print(expr)` → compile the expression, emit `PRINT` (temporary; see §3.6;
  every arity becomes a `CALL` to the builtin at 6c/6e); in the current AST
  `print` is a call, so it is detected as a `CallExpr`
- Register allocation with a counter that goes up and down
- Update `numRegisters` when reserving registers
- Reuse of constants in the tagged pool; `int` and `float` are distinct
  constants
- Nodes not yet supported throw `CompileError` with line/column

### PHASE 3 — `src/runtime/vm.cpp` (run bytecode) ✅
- Loop `while (pc < count)` + `switch` on the opcode
- `std::vector<Value> registers_` sized by `numRegisters`
- Global variable table `std::unordered_map<std::string, Value>`
- Numeric fast paths in `ADD`, `SUB`, `MUL`, `DIV` without walking variants
- `ADD` also concatenates strings; `DIV` and `MOD` detect division by zero
- `POW` replicates `intPow` for `int ** int` with a non-negative exponent and
  uses `std::pow` in every other case
- `UNOP` respects the retired oracle's semantics (`0` is truthy) for negate, not
  and bit-not
- Comparisons with `EQ`/`NEQ`/`LT`/`LTE`/`GT`/`GTE` and the same ordering
  relation the oracle used (`lessThan`)
- `PRINT` uses `Value::toString()` (temporary; removed at the 6f gate, see
  §3.6)
- Runtime errors through `RuntimeError`
- `run()` resets the registers and keeps the globals between executions
- Each opcode: 2-3 lines of C++

### PHASE 4 — `src/main.cpp` (VM as the dev engine) ✅
- Lua/LuaJIT model: `oskel`, `oskel -e` and the REPL **always** compile to
  bytecode and run on the VM as the **development mode**. The AST is never
  executed in production.
- REPL with **a single persistent VM**: each input is compiled to a chunk and
  run on the same globals.
- The temporary `--ast` differential flag was removed from the binary once
  VM/AST parity was reached; it is gone.
- `oskel -c file.oskl` compiles without running.
- `oskel build file.oskl` → PHASE 7 AOT backend: freestanding static native
  binary (no libc), no Oskel installation needed by end users.
  `--target x86_64-windows-win64` emits a Windows PE32+ (PHASE 7e) and
  `--target x86_64-freestanding-sysv` a bare-metal multiboot kernel (PHASE 7g);
  the default target follows the host.

### PHASE 5 — Control flow and locals ✅
- Opcodes: `JMP`, `JMP_IF_FALSE`, `JMP_IF_TRUE`
- Jumps with backpatching (absolute target inside `code`)
- `if`/`else` (including `else if`), `while`, classic `for`, `break` and
  `continue` (compile-time error outside a loop)
- Block scopes and local variables with slots (`DECLLOCAL`, `GETLOCAL`,
  `SETLOCAL`); `Bytecode::numLocals`
- Locals live in reference-counted `Cell`s so the PHASE 6 closures capture the
  variable, not just its value. A closure owns a reference to every cell it
  captures (`Function::upvalues`), so a cell lives exactly as long as its frame
  or a closure that captured it: the VM keeps no registry of captured cells
- Top-level `var`/`let` remain globals (they persist in the REPL); `const`
  bindings are folded to literals by the parser and never reach the bytecode
- `&&`, `||` with real short-circuiting (jumps), ternary with jumps
- Bitwise operators: `BAND`, `BOR`, `BXOR`, `SHL`, `SHR`, `BNOT`
- `+x` emits no instruction; `~x` requires an integer
- Do **NOT** add `OP_IF` or `OP_WHILE` (high level)
- `in` and `for-in` are left for PHASE 6 (they depend on collections)

### PHASE 6 — Functions, collections and library ✅
- `CALL`, `RETURN`, `CLOSURE`, `GETUPVAL`, `SETUPVAL`
- Call stack in the VM and registers per frame
- `Bytecode` evolves into **per-function protos** with child protos (Lua style)
- Closures with upvalues over `Cell` (locals are already cells)
- Shared `Runtime` interface so that the builtins (`map`, `filter`, `sort`) can
  invoke VM functions without re-entering a separate engine
- Arrays, maps, indexing, members, ranges, interpolation and `for-in`
- `in` for arrays, maps, strings and ranges
- Retire the temporary `PRINT` opcode: from 6c/6e every `print` arity compiles
  to `CALL`, and the opcode is deleted at the 6f gate (§3.6)
- Already in the tree: the shared `Value` (`value.cpp`) plus the cycle collector in `gc.cpp`. Slice 6a is done: top-level `fn` declarations, parameters, `return`, recursion and general calls compile and run on the VM. Slice 6b is done: `GETUPVAL`/`SETUPVAL`, upvalue descriptors, lambdas and closures that escape their defining scope (verified by `examples/closures.oskl` and `tests/09_lambdas.oskl`). The compiler still rejects collections and `for-in` with a `(Phase 6)` message; those land in 6c.
- Memory in the VM: closures that capture each other's variables, and tables that contain themselves (directly or through a closure stored in them), form cycles that reference counting cannot free. A `Cell` registers with the cycle collector when a closure captures it, and `Function` must report its `upvalues` (the captured cells) as well as `capturedGcNodes` from `visit`; a missing edge makes every cycle through a cell immortal. The VM runs `gcCollectIfNeeded()` at `CLOSURE` and `NEWTABLE`, the instructions that create the objects cycles are made of, so a program that never creates a closure is still collected. Regression tests: `testCapturedCellsAreNotRetainedByTheVM`, `testClosureCyclesAreCollected`, `testTableCyclesAreCollectedWithoutClosures` and `testClosureStoredInTheTableItCapturesIsCollected` in `tests/vm_test.cpp`; build it with `-DOSKEL_GC_STRESS` to collect at every safe point.
- **6f done**: `PRINT` retired. Every `print` arity compiles to `CALL`. The
  opcode count was 39 of 40 then (41 of 50 today).

### PHASE 6.5 — Types and nullability (1.0)

- Optional types: `let x: int = 5` — **done**: annotations on declarations,
  parameters and return types, checked at compile time and then **erased**
  (identical bytecode with or without the annotation, so the VM and the AOT
  backend never see a type). Accepted names are the `type()` primitives plus
  `any`; `int` widens to `float`. See `docs/language.md` §4.5 and
  `tests/16_types.oskl`.
- Local type inference: `let x = 5` (x: int) — **done**: the type is inferred
  from literal initializers and from other typed bindings, and later
  assignments are checked. A `nil` initializer stays untyped; an expression
  whose type is not evident is left unchecked.
- Nullability: `string?` — **done** as an annotation (a `?` type accepts
  `nil`). The expression forms are **done** too: `a ?? b` (null coalescing,
  short-circuiting), `a?.b` (safe access, read-only) and `a!!` (non-null
  assertion). Only `nil` triggers them (not truthiness), and none adds an
  opcode: `??`/`?.` lower to `EQ`/`JMP_IF_*`/`GETTABLE`/`MOVE`, `!!` to a call
  to the hidden `$nonNull` helper. See `docs/language.md` §4.5 and §5.8.1 and
  `tests/17_nullability.oskl`.
- `defer { ... }` — **done**: the deferred block is inlined at every exit from
  its scope (fall-through, `return`, `break`/`continue`), LIFO order, no new
  opcode and no VM support. `defer` is rejected outside a function, and a
  `return`/`break`/`continue` that would leave the deferred block itself is
  rejected. See `docs/language.md` §6.11 and `tests/15_defer.oskl`.
- **Modules: Java-style `import`** — **done** (`import std.math;`,
  `import std.math.*;`, `import std.math as m;`,
  `import { sqrt } from std.math;`) with compile-time
  conflict detection across every import form (not only two `.*` imports: an
  alias or a namespace root that collides with another import is reported too)
  and a reserved `std.` prefix. A qualified import also binds the last segment
  (`math` in `import std.math;`) when that name is free, so the module is
  reachable without repeating the path; an explicit alias suppresses it, a
  top-level declaration wins over it, and two imports that would claim the same
  short name are a compile error. A module is loaded
  once, eagerly; a cyclic import (`a -> b -> a`, including a self-import) is a
  compile error rather than a stack overflow. A module's own imports are
  private to it: a namespace, alias or wildcard name it creates never reaches
  the importing program's globals, and never collides with the importer's own
  wildcard bindings. A module whose last path segment is PascalCase is a
  **class module**: it exports exactly one public name (the file name), and a
  qualified import binds that class instead of the module table, so
  `import std.io.StringReader;` makes `StringReader(...)` callable. Lowercase
  modules keep the namespace semantics. Resolution tries the project directory
  first, then the packages root (`$OSKEL_PACKAGES`, else `~/.oskel/packages`), so
  a project module shadows an installed package of the same path. `require`
  (Lua-style) is **dropped**: `import` is the only module form. See
  `docs/language.md` §18, `tests/13_modules.oskl` and `tests/module_test.cpp`.
- **`struct`** (data only, no methods) — **done**: a named, module-level map
  shape with optional field types. The declaration emits no bytecode and adds
  no opcode; a `Point { x: 1, y: 2 }` literal is checked against the
  declaration (unknown, missing, duplicate or mistyped field is a compile
  error) and then lowered to the same `NEWTABLE`/`SETTABLE` sequence as a map
  literal, so a struct value is a plain map at runtime. A field may use the
  shorthand `Point { x, y }` (sugar for `Point { x: x, y: y }`, from the
  variables in scope), a parser-only desugaring. A struct name is a valid
  annotation and is visible to the whole file (like a hoisted `fn`). See
  `docs/language.md` §4.6 and `tests/18_structs.oskl`.
- `switch` simple (literals and ranges) — **done**: no fallthrough, labels are
  literals, integer ranges or `const` names (a top-level `const`, or a local
  `const`/`let` in the same frame; the compiler rejects any other name, so a
  label stays a fixed value), optional single `default`; compiles to the
  existing `EQ`/`IN`/`JMP` opcodes (no new opcode). See `docs/language.md` §6.10.
- **`match` / pattern matching** (PHASE 6.10.1) — **done**: a statement that
  dispatches on the *shape* of a value, evaluated once, with the first matching
  arm (and a true guard) running and no fallthrough. Patterns are literals,
  `const`/enum values, integer ranges (`1..=5`), type names (`int`, `error`,
  `array`, ...), `error(e)`, struct/class destructuring (`Point { x, y }`,
  nested), array destructuring with `...rest`, `let name` and `_`; several
  patterns may share an arm, and an arm may carry a guard (`case int if n > 0`).
  A type pattern narrows the subject inside the arm through the existing
  `NarrowingState`, so a `int | error` value is usable as each alternative. The
  match must be **exhaustive** (a `default`, a `let`/`_`, every enum member,
  both `bool` literals, or every union alternative plus `nil` when nullable),
  and a pattern after a catch-all is rejected. It compiles to the existing
  `EQ`/`IN`/`GETTABLE`/`LT`/`JMP` opcodes plus the `type`/`len`/`$slice`
  builtins, so it adds no opcode and runs identically on the VM, the AOT backend
  and WebAssembly. The same node in **expression** position (`return match (...)`,
  `let x = match (...)`, an argument) answers the expression of its first
  matching arm instead of running a block; `MatchArm` carries the `body` of the
  statement form and the `value` of the expression form, and the two forms share
  `checkMatchArms`/`checkMatchExhaustive`, the narrowing and the code layout
  (`compileMatch` / `compileMatchExpr`). A `{ ... }` in an expression arm is a map
  literal, so a block written there is reported by `looksLikeBlock` rather than by
  the map grammar. The suspension analysis (`exprContainsAsync` /
  `exprContainsSuspension`) walks the new node, and its `else` is now a
  `static_assert`: an expression that hides an `await` used to leave the body
  unsplit, and the arm's registers were clobbered on resume.
  `match` is a keyword, so the standard library's matchers are
  now `std.glob.matches` and `std.regex.matches`. See `docs/language.md`
  §6.10.1, `tests/149_match.oskl`, `tests/150_match_expr.oskl` and
  `tests/errors/match_*.oskl`.
- **`native fn`** for internal FFI (stdlib in Oskel) — **done**: a bodyless,
  module-level declaration (`native fn sqrt(x: float): float;`) that binds a
  name to a function the host provides. It emits no bytecode and adds no
  opcode (the binding is a `GETGLOBAL` of the host function); the signature is
  checked at call sites (arity and argument types) and the declared return type
  feeds inference. A parameter with no annotation (or `any`) turns the check
  off for that argument. See `docs/language.md` §7.6 and
  `tests/19_native_fn.oskl`.
- **`void` return type** — **done**: `fn f(): void` and `native fn free(p):
  void;` declare a function that produces no value, mapping directly to C's
  `void` in the FFI (PHASE 6.6). It is a return-only annotation (rejected on
  variables, parameters and fields), compile-time metadata only: a `void`
  function still returns `nil` at run time, so no opcode and no runtime type is
  added. `return expr;` is rejected in a `void` function (use a bare
  `return;`), and a `void` expression cannot be used as a value. See
  `docs/language.md` §4.5 and `tests/27_void.oskl`.
- **Variadic parameters** — **done**: a trailing `rest...` parameter
  (`fn sum(first, rest...)`) binds an array holding every extra argument; the
  `...` follows the optional element type (`rest...` or `parts: int...`) and
  must be the last parameter. A variadic function accepts `n - 1` or more
  arguments; the VM packs the extras into an array, so no opcode is added and
  the bytecode count stays unchanged. The same rule applies to `native fn`
  signatures. See `docs/language.md` §7.1 and `tests/20_variadic.oskl`.
- **Standard library: `std.math`** — **done**: the primitives that need C++
  (`sqrt`, `pow`, `sin`, `cos`, `tan`, `log`, `exp`, `floor`, `ceil`, `round`)
  are declared `native fn` in `std/math.oskl` and bind to the host builtins of
  the same name; `abs`, `min`, `max` (variadic) and `clamp` are plain Oskel, and
  `PI`/`E` are constants. Moving the four C++ builtins out keeps the host
  registry small while the standard library stays mostly Oskel. See
  `docs/language.md` §12.3/§18 and `tests/21_std_math.oskl`.
- **Standard library: `std.json`** — **done**: a pure-Oskel module for parsing
  and serializing JSON. It maps JSON onto Oskel's own values (null → `nil`,
  number → `int`|`double`, object → `map`, array → `array`), so no new runtime
  type, opcode or builtin is added, and exposes `parse`, `isValid`, `tryParse`
  and `stringify` (compact or indented). The module is written over the portable
  primitive surface (indexing, slicing, `len`, `ord`/`chr`,
  `int`/`double`/`str`/`type`, `panic`, `for ... in`, closures), avoiding the
  collection/string methods so it also runs on WebAssembly; it behaves
  identically on the VM and under `oskel build`.
  See `docs/language.md` §12.9/§18, `tests/55_std_json.oskl` and the AOT
  fixture `tests/native_build_json.oskl`.
- **Standard library: `std.datetime`** — **done**: a pure-Oskel module for civil
  dates and wall-clock times. A `Date`/`DateTime` is an ordinary map built by
  the exported constructor functions (`date`, `datetime`), so no new runtime
  type, opcode or builtin is added beyond `time()` (below). It offers the
  `days_from_civil` algorithm, epoch conversion, calendar arithmetic,
  differences, components, a `strftime`-like `format` and ISO-8601
  `parse`/`iso`/`isValid`/`tryParse`. The module is written over the portable
  primitive surface, avoiding the collection/string methods so it also runs on
  WebAssembly; it behaves identically on the VM and under `oskel build`. See
  `docs/language.md` §12.10/§18, `tests/56_std_datetime.oskl` and the AOT
  fixture `tests/native_build_datetime.oskl`.
- **Builtin `time()` and the AOT wall clock** — **done**: `time()` returns the
  seconds since the Unix epoch as an `int` (`clock()` stays monotonic and
  untouched). The AOT runtime binds it as the `now` handle on every path — a
  syscall on Linux, `time(NULL)` hosted, `GetSystemTimeAsFileTime` on Windows
  (a new kernel32 import), and the CMOS real-time clock in a bare-metal kernel
  (the RTC's BCD/binary fields converted to a Unix timestamp in assembly) — so
  `std.datetime.now()`/`today()` work everywhere. See `docs/language.md` §12.4
  and `tests/bare_metal_test.cpp` (`test_qemu_wall_clock`).
- **Standard library: `std.path`** — **done**: a pure-Oskel module for
  filesystem paths. A path is an ordinary string, not a new type, so a result
  feeds the file builtins directly and no new runtime type, opcode or builtin is
  added. It offers `join`, `basename`, `dirname`, `extension`, `stem`,
  `withExtension`, `withBasename`, `split`, `isAbsolute`/`isRelative`,
  `normalize` and `relative`. The separator is `/` on every platform and a `\`
  is folded to `/`, so the results are deterministic across Linux, macOS and
  Windows; `normalize`/`relative` match `posixpath.normpath`/`relpath` exactly,
  with three documented deviations elsewhere (`basename`, `dirname`, `join`).
  The module is written over the portable primitive surface, avoiding the
  collection/string methods so it also runs on WebAssembly; it behaves
  identically on the VM and under `oskel build`.
  See `docs/language.md` §12.11/§18, `tests/57_std_path.oskl` and the AOT
  fixture `tests/native_build_path.oskl`.
- **Standard library: `std.collections`** — **done**: a pure-Oskel module of
  functional helpers over arrays. It offers `map`, `flatMap`, `filter`,
  `reject`, `each`, `fold`, `scan`, `sum`, `sumBy`, `minimum`/`maximum`,
  `minBy`/`maxBy`, `count`, `find`/`findIndex`, `findLast`/`findLastIndex`,
  `any`/`all`/`none`, `take`/`drop`, `takeWhile`/`dropWhile`, `partition`,
  `chunk`, `sliding`, `zip`, `zipWith`, `flatten`, `intersperse`, `reverse`,
  `unique`/`uniqueBy`, `groupBy`, `countBy` and `sort`/`sortBy`/`sortByKey`.
  Every function returns a new array or map and never mutates its input; `sort`
  is a stable merge sort. No new runtime type, opcode or builtin. The module
  stays on the portable primitive surface, so it also runs on WebAssembly; the
  VM, the AOT backend and the WASM backend bind the array methods, so either
  form works there.
  See `docs/language.md` §12.12/§18, `tests/115_std_collections.oskl`
  and the AOT fixture `tests/native_build_collections.oskl`.
- **Standard library: `std.strings`** — **done**: a pure-Oskel module of text
  helpers that the string methods do not express: `words`, `isBlank`, `countOf`,
  `indexOfAll`, `containsAll`, `containsAny`, `padBoth` and `truncate`. Every
  length and index is a code-point count; occurrences are non-overlapping. The
  module stays on the portable primitive surface (indexing, slicing, `len`,
  `for ... in`, closures, `panic`), so it behaves identically on the development
  VM, under `oskel build` and on WebAssembly. Case mapping stays with the
  Unicode `upper`/`lower` methods. No new runtime type, opcode or builtin. See
  `docs/language.md` §12.13/§18, `tests/59_std_strings.oskl` and the AOT/WASM
  fixture `tests/native_build_strings.oskl`.
- **Standard library: `std.bytes`** — **done**: byte strings as ordinary
  arrays of `int` in `0..255`, with UTF-8 conversion, hexadecimal, standard and
  URL-safe Base64, fixed-width little-/big-endian 8/16/32-bit codecs and the
  sub-array helpers. Every public function validates its input; `isValid` is
  the non-raising check. The module stays on the portable primitive surface,
  so the VM, `oskel build` and WebAssembly agree. No new runtime type, opcode
  or builtin. See `docs/language.md` §12.17, `tests/67_std_bytes.oskl` and the
  AOT/WASM fixture `tests/native_build_bytes.oskl`.
- **Standard library: `std.decimal`** — **done**: Java-style arbitrary-precision
  `BigDecimal` as a pure-Oskel class. An arbitrary-precision signed unscaled
  integer plus an `int` scale gives exact `add`/`subtract`/`multiply`, exact
  terminating `divide`, `divide(divisor, scale, mode)` with the Java rounding
  modes, `setScale`, `compareTo`, scale-sensitive `equals`,
  `stripTrailingZeros`, `pow` and the conversion methods. The class module is
  `std.decimal.BigDecimal`; the facade exposes `decimal(value)`. No runtime
  type, opcode or builtin is added, so the VM, `oskel build` and WebAssembly
  agree exactly. See `docs/language.md` §12.18, `tests/68_std_decimal.oskl`
  and the AOT/WASM fixture `tests/native_build_decimal.oskl`.
- **Standard library: application modules** — **done**: eight pure-Oskel
  modules over the portable primitive surface. `std.hash` (SHA-256, SHA-1,
  HMAC-SHA256, CRC-32 and `constantTimeEqual`), `std.uuid` (v4 and v5, the
  accepted input forms and the namespace constants), `std.url` (RFC 3986
  parsing, relative resolution, percent codecs and query strings), `std.cli`
  (flags, typed options, lists, positionals, clusters and help), `std.log`
  (levels, fields, child loggers and a pluggable sink), `std.semver` (SemVer
  2.0.0 precedence and npm-style ranges) and `std.terminal` (SGR/OSC 8
  styling, stripping and visible length). No new runtime type, opcode or
  builtin is added; each module has a VM test and an AOT/WASM fixture.
  `std.regex` is the eighth: a backtracking engine with classes, groups,
  named captures, backreferences, lazy quantifiers, `i`/`m`/`s` flags,
  replacement templates and splitting. See `docs/language.md`
  §12.20-§12.26 and §12.32, `tests/136_std_hash.oskl` through
  `tests/79_std_terminal.oskl`, `tests/93_std_regex.oskl` and the matching
  `tests/native_build_<module>.oskl` fixture.
- **Standard library: `std.io`** — **done**: in-memory text streams built on
  classes. `StringReader` walks a string by code point (`readLine`, `read`,
  `readChar`, `readToken`, `readWhile`, `lines`, ...); `StringWriter`
  accumulates chunks (`write`, `writeln`, `writeAll`, `writeLines`, `toString`).
  `splitLines`/`joinLines` are the free-function line helpers. The module is
  split into class modules (`std/io/StringReader.oskl`,
  `std/io/StringWriter.oskl`), namespace modules (`std/io/reader.oskl`,
  `std/io/writer.oskl`, `std/io/text.oskl`) and the `std/io.oskl` facade, so
  `import std.io.StringReader;` binds the class and `import std.io.*` keeps the
  grouped surface. File access deliberately stays with the
  `readFile`/`writeFile`/`fileExists` builtins: the freestanding AOT backend
  does not seed them, so a module that mentions one fails `oskel build` even
  when the function is unused. No new runtime type, opcode or builtin; classes
  are maps with closures, so the VM, the AOT backend and WebAssembly agree. See
  `docs/language.md` §12.14/§18, `tests/116_std_io.oskl` and the AOT/WASM
  fixture `tests/native_build_io.oskl`.
- **Standard library: `std.csv`** — **done**: RFC 4180 comma-separated values
  as ordinary arrays of field strings, so no new runtime type, opcode or
  builtin is added. `parse`/`parseWith` read records (quoted fields, doubled
  quotes, embedded delimiters and newlines, `\r\n`/`\n`/`\r` separators),
  `stringify`/`stringifyWith` write them back with the quoting a round trip
  needs, `tryParse`/`tryParseWith`/`isValid` expose malformed input as a value
  instead of an abort, and `toMaps`/`fromMaps` treat the first record as a
  header and convert between rows and maps. The reader rejects a character
  after a closing quote instead of silently accepting `"a"b`. The module is
  pure Oskel over the portable primitive surface and assembles its output with
  `std.io.StringWriter`, so the VM, `oskel build` and WebAssembly agree byte
  for byte. See `docs/language.md` §12.19, `tests/135_std_csv.oskl` and the
  AOT/WASM fixture `tests/native_build_csv.oskl`.

### PHASE 6.6 — FFI with C (1.0)

- `extern "C" { ... }` blocks, and the single-line `extern fn ...;` form
  (implicit `"C"` ABI); both are sugar for the same representation.
- Compile-time stubs (like Zig/Rust).
- **No host FFI library in either engine.** The development engine (`oskel`)
  uses compile-time thunks for fixed signatures and a small x86-64 descriptor/
  closure stub (emitted with the AOT `CodeGen`) for a C variadic, a class-MEMORY
  struct and a callback; the freestanding AOT runtime never links one. This is
  also why the compiler validates a declaration against the *destination*: an
  engine without the x86-64 stub still accepts, for `oskel build`, every shape
  the backend marshals itself.
- Support for ints, floats, strings, structs, callbacks.
- **Out-of-scope C shapes.** `long double`, `__int128`, an array by value (it
  decays to a pointer at the ABI, so `ptr` spells it), a union and a bitfield
  have no Oskel spelling; `docs/language.md` §4.5 records the reasons. A nested
  callback is out of scope; a struct parameter inside a callback is supported
  since PHASE 7f.13.
- **FFI type vocabulary (done)** — the type names needed to *spell* a C
  signature: `ptr` (`void *`), `cstring` (`const char *`), the fixed-width
  integers (`int8`/`16`/`32`/`64`, `uint8`/`16`/`32`/`64`), `uint` and
  `size_t`. The integer family is a compile-time annotation erased before the
  bytecode: the runtime value stays an `int` and `type()` keeps reporting the
  primitive name. `checkAssignable` knows `nil` is NULL for a pointer (even
  without a `?`), `cstring` upcasts to `ptr`, and the integer family is
  mutually assignable and widens to `float`/`double`. See
  `docs/language.md` §4.5 and `tests/28_ffi_types.oskl`.
- **Pointer runtime representation (done)** — `ptr`/`cstring` is the one FFI
  type with a runtime value of its own: `VType::Ptr` backed by a
  reference-counted `PtrObj` (`PtrKind::Void`/`CString`/`Buffer`). It is an
  *opaque handle*, never a machine address, so a program can pass it to a
  native and read it back but can never dereference arbitrary memory (Oskel is
  memory-safe) and the allocation stays visible to the collector. `PtrObj`
  holds only raw bytes, so — like `StringObj`/`ErrorObj` — it is **not** a
  `GcNode` and can never sit in a cycle. `typeName()` reports `cstring` or
  `ptr` from the handle's kind, a `cstring` upcasts to `ptr` keeping its kind,
  and pointers compare by identity. The development engine exposes the
  storage through the builtins `cstring`, `cstr`, `buffer`, `byteLen`,
  `loadByte`, `storeByte`, `intToPtr`/`ptrToInt` and `free` (a released handle
  is a clean runtime error, not a use-after-free). No new opcode: these are
  ordinary host natives. The AOT backend (PHASE 7) lowers the same handles to
  real C pointers. See `docs/language.md` §4.5, `tests/30_ffi_ptr.oskl` and
  `tests/value_test.cpp`.
- **`extern` declarations and marshalling (done)** — a C function is declared
  with an `extern "C" { fn ...; }` block or the single-line `extern fn ...;`
  form. The single-line form is sugar for a one-entry block with an implicit
  `"C"` ABI, so both spellings parse into the same `ExternBlockStmt` (no new AST
  node and no new opcode). The block's ABI is a plain string literal and only
  `"C"` is accepted. Each entry is a bodyless `fn ...;` stored as a `FnDeclStmt`
  with `isNative`, so it follows exactly the `native fn` path: the name binds to
  the host function of the same name and the signature is checked at the call
  site. A declaration emits no bytecode (it compiles to the bytecode of the
  equivalent `native fn`), the declarations are hoisted, and they are
  module-level metadata (nesting one is a compile error). The engine resolves
  each declared name through `Platform::lookupSymbol` and binds it to a
  marshalling native that passes the arguments and reads the result across the
  host C ABI **without a host FFI library** (the fixed scalar/register-struct
  path uses compile-time thunks; a variadic, a class-MEMORY struct and a
  callback use the x86-64 descriptor/closure stub): integers, bools and pointers
  in general-purpose registers,
  `float`/`double` in SSE registers, and the result read back at the exact
  declared width. A parameter may be spelled `string` as well as `cstring`: a
  Oskel string is NUL-terminated and alive for the whole call, so it is a valid
  `const char *`; a `string` is not a valid *return* type (C returns a
  `cstring`). See `docs/language.md` §4.5 and `tests/29_extern_c.oskl` /
  `tests/33_extern_single.oskl`.
- **Structs by value (done)** — a `struct` (see `docs/language.md` §4.6) crosses
  the C boundary as a parameter and as a return value. The compiler resolves the struct's fields
  from its declaration into a `ffi::TypeSpec` on the proto's `ExternSymbol`, and
  `ffi_types.h` computes the C layout (natural alignment, field offsets) and the
  System V classification into up to two eightbytes, each INTEGER (a GPR) or SSE
  (an xmm register). A struct argument is flattened to those eightbytes and
  passed in the registers the ABI assigns them (an INTEGER eightbyte as an
  `int64_t`, an SSE eightbyte as a `double`, both bit-for-bit), so the callee
  reads back the exact bytes; a struct return is captured through a fixed POD
  whose members land in `rax`/`rdx`/`xmm0`/`xmm1` and rebuilt as a map. A
  nested (non-scalar) field is rejected. No new opcode and no compiler-side ABI
  logic: the layout is the single source of truth in `ffi_types.h`, shared by
  the compiler and the runtime across the §2 boundary. Struct-by-value crosses
  both x86-64 ABIs: System V flattens up to two eightbytes into the registers it
  assigns, while Microsoft x64 passes a 1/2/4/8-byte aggregate in one integer
  register and every other size by reference with a hidden `sret` return
  (`kStructByValueSupported` in `ffi_types.h`; `OSKEL_FFI_STRUCT_BY_VALUE` in
  CMake gates the script test). A non-x86-64 host rejects the declaration, so it
  fails cleanly at compile time instead of crashing at the call. Scalars stay
  portable because the call is a typed function pointer. See
  `docs/language.md` §4.5 and `tests/31_ffi_struct.oskl`.
- **Class-MEMORY structs by value (done, PHASE 7f.7)** — a struct larger than
  two eightbytes (more than 16 bytes) is class MEMORY: it travels in the
  outgoing stack-argument area and is returned through a hidden `sret` buffer the
  caller supplies in `rdi`, which shifts every integer argument one register
  along. The development engine expresses both directions through its x86-64
  descriptor stub (`kMemoryStructsSupported`, so it needs System V AMD64;
  elsewhere the declaration is rejected at compile time). The validation is per *destination*,
  not per build: the compiler asks `validateSignature` with the ABI the target
  marshals (`Compiler::setAbiCapabilities`), so `oskel build` accepts a MEMORY
  struct with `ffi::kAotAbiCapabilities` even on an engine without the x86-64
  stub, while the interpreter keeps `AbiCapabilities{}`, this build's. The hosted AOT
  backend expresses them in its register thunks: a MEMORY argument is written
  field by field straight into the outgoing area, the `sret` pointer is staged with the other
  integer arguments, and the returned bytes are read back out of the buffer and
  boxed into a map, exactly like a register-class return. The thunk frame keeps
  the outgoing area, the `sret` buffer, the register-class staging buffers and
  the integer staging slots in disjoint regions so nothing overlaps. Each field
  is boxed from the `AotMap` and back: an integer field is normalized to its
  declared width, a `float` field is narrowed to binary32 on the way out and
  widened on the way back, a `cstring` field is NUL-terminated in the arena on
  the way out and copied into an `AotString` on the way back (NULL is nil, and
  `type()` reports `"string"` for a non-NULL one -- the same documented VM/AOT
  divergence as a `cstring` scalar return, BACKLOG §6 item 23), and a `ptr`
  field boxes a NULL as nil and any other address as the integer it is. See
  `tests/native_build_extern_struct.oskl` (registers) and
  `tests/native_build_extern_memory_struct.oskl` (MEMORY, with
  `tests/hosted/memory_struct_helper.c`, which also covers the narrow,
  mixed-class, `ptr` and `cstring` field cases).
- **Callbacks (done in both engines)** — a parameter typed `fn(P...): R` is a
  C function pointer. The closure stub below is the *development engine*
  implementation; the AOT backend lowers the same declaration to a generated
  stub (PHASE 7f.8). `fn` is a keyword, so `parseTypeAnnotation` reads the signature before
  the ordinary type-name path; each parameter and the return is a scalar FFI
  name or a struct by value (a nested callback is out of scope). A callback is
  only meaningful as a parameter: a `fn` type as the *return type of the
  `extern "C"` function* is rejected at compile
  time, as is a callback parameter that is neither scalar nor a declarable
  struct. In the development engine the
  callback is an x86-64 closure stub (System V AMD64 on Linux/macOS, Microsoft
  x64 on Windows):
  the stub re-enters the VM through `Runtime::call`, boxing the C
  arguments as Oskel values and writing the result back in the declared C type
  (a struct return is serialised field by field into the return storage using
  its layout, and needs the by-value struct marshalling, plus the System V
  descriptor stub for a class-MEMORY struct).
  The stub lives in a reference-counted `CallbackObj` held for the whole
  extern call, so the trampoline address stays valid while C runs. A callback C
  stores for a later call is out of scope in the development engine (the
  stub is released when the extern call returns); the AOT backend's
  stub/context lives in the arena and supports it (BACKLOG §6). An error raised
  inside a callback cannot unwind through the C frame, so the extern call
  captures it and re-raises it once C returns; `pcall` catches it like any other
  runtime error. `nil` is the NULL function pointer. The closure stub is an
  x86-64, **development-engine-only** mechanism (§5.1/§6): the AOT backend
  lowers callbacks to its own generated stubs and neither links a host FFI
  library. The boundary check (`tests/check_compiler_boundary.cmake`) forbids
  the compiler and the native backend from including `ffi_marshal.h` or a host
  FFI library, so the split cannot regress. See `docs/language.md` §4.5, `tests/32_ffi_callback.oskl` and
  `tests/vm_test.cpp`.
- **C variadics (done)** — a trailing bare `...` declares a C variadic
  (`extern "C" { fn printf(fmt: cstring, ...): int; }`): the named parameters
  are the fixed prefix and every extra argument is passed through the default
  argument promotions (`float` widens to `double`, `bool` to `int`, a string to
  `const char *`). The spelling is a bare `...`, told apart from the Oskel
  `rest...` parameter pack (which collects into an array and cannot cross the
  boundary, so it is rejected in an `extern` declaration). A variadic
  declaration is recorded on the `ExternSymbol` (`variadic`), and the compiler
  checks only that the fixed prefix is present — the tail is not type-checked,
  because C promotes and consumes it at run time. The call always goes through
  the x86-64 descriptor stub, which builds the outgoing register/stack layout
  per call, so it needs `kCVariadicSupported` (System V AMD64 or Microsoft
  x64); off that the declaration is rejected at compile time
  (`OSKEL_FFI_VARIADIC` skips the script test). `oskel build` does not consult
  that flag: the AOT backend lowers the variadic itself on System V and Win64
  (7f.10). See `docs/language.md` §4.5 and
  `tests/53_ffi_variadic.oskl`.

### PHASE 6.7 — Error handling ✅

Value-based error handling, no catchable exceptions: the AOT runtime has no
unwinding, so a feature the freestanding backend cannot compile would be
forbidden by the "no VM-only features" rule (§3). The design combines Rust
(propagation, must-use) and Zig (local recovery) with a Oskel syntax that does
not collide with the existing ternary `?` or bitwise `|`.

Slices, each independently shippable:

- **6.7.1 `pcall` (done)** — `pcall(fn, args...)` calls `fn` and returns a map
  `{ok, value, error}` instead of aborting. It is a plain builtin: no new
  token, node, parser rule or opcode, and no new VM logic (it reuses
  `Runtime::call` and the unwinding `catch(...)` already in `VM::call`). This
  is the value-based core; the rest is sugar over it.
- **6.7.2 dedicated `error` value type (done)** — `VType::Error` is a real tag
  (10 types), so `isError` is exact instead of the `ok == false` heuristic: a
  user map with `{ok: false}` is never mistaken for an error. An `ErrorObj`
  carries `message` and `code`; it holds no references, so like a string it
  cannot sit in a cycle and is not a `GcNode`. Touches `Value` (the union,
  the three private `switch`es), `typeName`/`equals`/`writeValue`, the GC
  (no new edge, so no change), and `ops.cpp` (`err.message`/`err.code`).
  Builtins `error(message, code?)` and `isError(value)`. `pcall` now returns
  an error value in `result.error` instead of a string. There is no `.oskc`
  serializer in the tree, so serialization is out of scope. Tested by
  `tests/24_error_type.oskl` and the C++ `testErrorValues` in `vm_test.cpp`.
- **6.7.3 `try expr catch default` (done)** — prefix `try` (propagation) and postfix
  `catch` (local recovery), Zig-style. Prefix `try` is chosen over postfix `?`
  because `?` already starts the ternary `a ? b : c`. Compiles to
  `CALL isError` + `JMP_IF_FALSE` + `RETURN`/`MOVE`: no new opcode. `try` obeys
  the `return` rules (a function is required, `defer` is rejected), runs the
  deferred blocks on the propagation path, and its conditional `RETURN` is
  tracked so a trailing `return try f();` still emits the normal return. The
  hidden `$isError` helper keeps the lowering independent of a shadowed public
  `isError`. Tested by `tests/25_try_catch.oskl`, the `try_*` error cases and
  `testTryCatchBytecode`/`testTryCatchErrors` in `compiler_test.cpp`.
- **6.7.4 unions `T | E` (done)** — `|` is accepted only in type position; in
  expression position it stays `BOR`, so no token changes. `TypeRef` gains an
  `alternatives` list; `nil` is **not** stored as a member, it folds into the
  existing `nullable` flag, so `int | nil` is exactly `int?` and the two
  spellings stay interchangeable. Assignment applies the single-type rule per
  alternative: a value fits the union when it fits **at least one** member
  (`int` still widens to `float`), and a union source fits the target only when
  **every** member fits. `catch` now infers the union of its two sides, which
  is what makes a fallback of a different type check without a cast. A union is
  compile-time only and has no C representation, so it is rejected in `extern
  "C"`/`native fn` signatures and in struct fields (`void` cannot be a member
  either). A union is consumed by flow narrowing: `if (type(x) == "T")`
  narrows `x` to `T` in the branch that proves it and to the union without `T`
  in the `else`, `isError`/`!isError` and `x != nil` narrow the same way,
  `&&`/`||` narrow both operands in the branch that proves them, and a `then`
  branch that cannot fall through keeps its negation on the code after the
  `if`. The state lives on the compiler (`NarrowingState`, keyed by local slot
  and global name), never in the bytecode, so VM/AOT/WASM parity holds by
  construction; a slot is cleared when its scope exits and a fresh binding
  owns it. Tested by `tests/34_unions.oskl`, `tests/110_union_narrowing.oskl`,
  the `union_*` error cases and `testUnionTypes`/`testUnionNarrowing` in
  `compiler_test.cpp`.
- **6.7.5 `@MustUse` (done)** — a warning (never a hard error) when a
  `@MustUse` return is discarded, matching Rust `#[must_use]` and Kotlin
  `@CheckReturnValue`. A hard error would violate the `docs/language.md` §4.5
  principle that inference never rejects a program that would have run. `_ = expr`
  acknowledges a discard. `@` is a new lexer token (`Tok::At`), the only
  grammar change: `@MustUse` precedes a `fn` or `native fn` and sets a
  `mustUse` flag on the node, so it emits no bytecode. The compiler collects
  warnings (`errors.h` `Warning`, `printCompileWarning` in `diagnostic.*`,
  `Compiler::warnings()`), and the CLI prints them to stderr while the program
  still runs. Tested by `tests/35_must_use.oskl`, the `unknown_attribute` and
  `attribute_before_let` error cases and `testMustUse` in `compiler_test.cpp`.
- **6.7.6 user-defined annotations (done)** — `@interface Name { field: type =
  default; ... }` declares an annotation; `@Name(field = value, ...)` before a
  top-level `fn`/`async fn`/`native fn`/`struct`/`class`/`enum` attaches it.
  `@interface` reuses the `interface` keyword of PHASE 12.1 after the `@`, so
  no lexer token is added. The parser pre-scans annotation names (a use may
  precede its declaration), parses the declaration into `AnnotationDeclStmt`
  and stores it in `annotationDecls_`, then validates every use after
  `resolveTopLevelConsts` so a value may name a top-level `const` or an enum
  member. Uses ride on the declaration node
  (`FnDeclStmt`/`StructDeclStmt`/`EnumDeclStmt.annotations`, and the desugared
  class constructor). No opcode, compiler, VM or AOT change: the declaration
  and its uses emit nothing, so the bytecode is identical with and without
  them. `@MustUse` keeps its built-in flag; `MustUse` is reserved as an
  annotation name. Tested by `tests/83_annotations.oskl` and `testAnnotations`
  in `compiler_test.cpp`.

### PHASE 6.8 — `class` (sugar over the map-plus-closures idiom) ✅

A `class` is a named shape **with methods**, and it is **pure parser sugar**:
the parser rewrites the declaration into an ordinary top-level constructor
function, so a class adds no AST node, no opcode, no compiler path and no VM
logic. This is what keeps it inside the "no VM-only features" rule (§3): the
desugared program is plain Oskel that the AOT backend already lowers, so the
feature is identical on the VM and in a native binary with zero backend work.

The desugaring of

```oskel
class Point {
  x: int;
  y: int;
  fn init(x: int, y: int) { self.x = x; self.y = y; }
  fn lenSquared(): int { return self.x * self.x + self.y * self.y; }
}
```

is the equivalent of

```oskel
fn Point(x: int, y: int) {
  let self = { x: nil, y: nil };
  self.init = (x: int, y: int) => { self.x = x; self.y = y; };
  self.lenSquared = () => { return self.x * self.x + self.y * self.y; };
  self.init(x, y);
  return self;
}
```

A method's declared return type rides on the desugared lambda (a lambda the
user writes has no return-annotation position), so the body's `return` is still
checked.

Design decisions, all enforced by the parser:

- **No `new`.** The class name *is* the constructor (`Point(3, 4)`), and the
  class name is a value of type `function`.
- **Explicit `self`.** A method reaches its receiver through `self`; the name is
  reserved inside a class body (a field, a method or a parameter may not use it).
- **Inheritance is opt-in.** A class may extend one parent with `extends` and
  reach it with `super` (PHASE 12.3); without `extends` a class is a flat shape
  and composition is how one class reuses another. Multiple inheritance is not
  supported; a class may implement several interfaces.
- **`init` is optional** and defines the constructor's parameters. A variadic
  `init` is rejected (the constructor forwards its arguments one by one). Without
  `init` (and no parent `init`) the constructor takes no arguments and the
  fields keep their initial `nil`; a child without `init` inherits the nearest
  parent `init` (PHASE 12.3).
- **A class name is a valid type annotation.** `classNames_` is pre-scanned in
  `parseProgram` (like `structNames_`) so an annotation written before the
  declaration is accepted, and the compiler records the name of every desugared
  constructor (`FnDeclStmt::isClassConstructor` → `Compiler::classNames_`) so
  the REPL seeds it across entries (`Parser::seedClassNames`).
- **Rejected at parse time:** a nested class (not top level), a duplicate class
  name, a class/`struct` name collision, a duplicate field or method, a field
  and a method sharing a name, `self` as a member name, and a variadic `init`.
- **A field may carry a default** (`n: int = 5;`, PHASE 6.8.1). The desugaring
  seeds the instance map with the default expression instead of `nil`, so it is
  evaluated per instance and `init` may still override it.
- **An `init` must set every non-nullable annotated field that has no default**
  (PHASE 6.8.1). `Parser::collectSelfWrites` walks `init`'s body collecting
  `self.<field> = ...` targets and reports a field it never reaches. The walk
  covers the nested statement forms (`if`, loops, `switch`, `defer`) and
  deliberately does not descend into a nested function or lambda, whose body runs
  later, if at all. The check is syntactic: it catches a forgotten field, not
  every path through `init`.
- **Only `=` and `??=` count as setting a field** (PHASE 6.8.1). `??=` falls back
  to its right operand when the field is still `nil`, so it initializes. Every
  other compound *reads* the field first: `self.n += 1` on a field that is still
  `nil` faults at run time, so counting it would pass the check and then crash
  the constructor. `SelfWrites::readFirst` records those, and the diagnostic says
  the field is only updated in place instead of claiming it was never assigned.
  A compound on a field that *has* a default is fine.
- **A method may be replaced, but only by a function of the declared arity**
  (PHASE 6.8.1). A method is a map key holding a closure, so a non-function
  value would make it silently uncallable and another arity would be a latent
  crash (the body reads its parameters positionally). A lambda written at the
  assignment site is checked directly, including its parameter types; any other
  value only has to be known to be a function. A receiver of unknown type stays
  unchecked, as everywhere else.
- **A field name within two edits of a declared one is a warning** (PHASE 6.8.1).
  An instance is a map, so writing a new key is allowed and must keep working;
  but a near miss silently adds a field while every read of the real one keeps
  returning its old value, so `Compiler::checkFieldAssign` reports it through
  `Compiler::warn` and the program still runs.

Consequences of the desugaring, documented so they are not surprises:

- An instance **is a map at runtime** (`type(p)` is `"map"`), so the map surface
  applies (`in`, `len`, `for ... in`, indexing, nesting, collections).
- Two instances of the same class compare **structurally over their declared
  fields** (§3.2): the method table lives outside the map entries, so the
  per-instance method closures never take part in `==`. The class **name** is
  part of the identity, so an instance is never equal to a plain map or to an
  instance of another class, including a subclass instance against its parent.
  A class of the same name declared in another module is the same class. This
  is deliberate: two `Point(1, 2)` values are the same point, while a class
  instance and a plain map with the same keys stay distinct. The VM, the AOT
  backend and WebAssembly implement the same rule; `tests/58_classes.oskl`,
  `tests/84_class_inheritance.oskl`, `tests/43_cyclic_equality.oskl` and
  `tests/native_build_wasm_classes.oskl` pin it.
- A class name **is** a module's public name, because a class desugars to a
  top-level constructor `fn`: `geom.Point(3, 4)` reaches it through the qualified
  form and the value is a `function`. (A `struct` name, by contrast, is not a
  value and stays local to its file.) A module that wants the class private
  exports a plain constructor function instead.
- A **field** annotation is enforced on assignment, like a `struct` literal's
  field: `self.field = value` inside a method and `instance.field = value`
  through a receiver whose type is known statically are checked against it
  (`Compiler::checkFieldAssign`). The declared type is carried to the compiler on
  the constructor declaration (`FnDeclStmt::classFields`) and on each method
  lambda (`LambdaExpr::ownerClass`), which is what types `self`; a lambda written
  *inside* a method inherits that owner, because it captures the same `self`. A
  receiver is statically known when it is an annotated binding, a constructor
  call, a call to a function with a declared return type, or a field of another
  statically known instance (`inferExprType`, PHASE 6.8.1). Three cases stay
  unchecked: an unannotated field, a receiver whose type is not known statically
  (an array or map element, an unannotated parameter or function), and a
  compound assignment (`self.x += 1`), whose result type is not tracked
  statically.
- `class` is a **reserved word** from 0.1.0 on.

**Shared method tables (AOT only).** The VM and WebAssembly run the desugared
program literally: every instance allocates its own method table and one closure
per method. The AOT backend builds a class's method table **once** and points
every instance at it. The table lives in the instance's methods field, not in
the entries, so `type`, `len`, `in` and `for ... in` see exactly the same
instance as before; only the allocation disappears.

The sharing is decided statically, and conservatively. A class qualifies when:

- its constructor body is exactly the desugared shape -- `NEWTABLE` (entries),
  `NEWTABLE` (methods), `SETTABLE self.<name> = CLOSURE` for each method, and
  the return -- so a class with an `init` (which adds calls and field writes),
  `extends`/`super` or any other body keeps the per-instance path;
- every method body's only upvalue is `self`, captured from the builder's
  local 0 (a nested closure inside a method may also capture `self`, but
  nothing further out, because the receiver travels in the hidden slot);
- no method name is read as a **value** anywhere. A fused `obj.name(...)` is the
  only use the sharing can serve: `let f = obj.name`, `super.name` and a
  reassignment all need the bound closure the per-instance table stores, so any
  such use excludes the class.

The table's entries are the method bodies tagged `AotTag::Unbound` rather than
`AotTag::Func`. A `bound_call` that finds an `Unbound` entry appends the
receiver to the argument window (a fresh stack window, the original is not
modified), calls the body directly, and returns its result -- no closure, no
cell, no `oskel_call`. The body receives its receiver as the trailing argument
and keeps it in a hidden local slot (a cell when a nested closure captures
`self`), so `GETUPVAL 0` reads it exactly as the per-instance body's upvalue did.

A method **reassignment** (`obj.name = fn ...`) copies the table and writes into
the copy, so the write stays on that instance; the copy is unconditional because
a reassignment is rare and the cost is one table per written instance. The table
is also copied by `map.clone()`, so a clone shares the table until it is
written.

Measured on a million instances: an empty class went from 109 MB to 55 MB (the
same as an empty map), and a class with two fields and two methods from 578 MB
to 242 MB. A class that does not qualify keeps the per-instance table and its observable behaviour.

The VM and the WebAssembly backend still allocate per instance; a shared table
is an AOT image property, not a runtime type, and the two engines agree because
the sharing is invisible.

Tested by `tests/58_classes.oskl` (VM), the `tests/errors/class_*.oskl` cases
(parse-time rejections), `tests/60_class_hardening.oskl` and
`tests/61_class_field_typo.oskl` (the PHASE 6.8.1 surface, registered as
`oskel.build_binary_class_hardening` for the AOT parity check) and
`tests/native_build_classes.oskl` (the AOT parity
fixture, registered as `oskel.build_binary_classes`, which asserts the native
binary prints byte for byte what the VM prints). The shared-table optimization
is pinned by `tests/native_build_shared_methods.oskl`
(`oskel.build_binary_shared_methods`), which exercises a method that reads and
mutates `self`, a method with parameters, a method that calls another method, a
nested closure that captures `self`, a method that shadows `length`, a method
reassignment and a class whose method is read as a value (not shared).

### PHASE 6.9 — `enum` (compile-time integer constants) ✅
- `enum Name { A, B = 5, C }` declares a scoped set of integer constants. The
  declaration is **compile-time metadata**: it emits no bytecode, adds no
  opcode and needs no VM or AOT change. Each member is folded by the parser to
  an `int64_t`, and a use compiles to a `LOADK` of that value.
- **Numbering** starts at `0` and continues from the previous member. An
  explicit `= <constant>` restarts the sequence; the next member follows it.
  The value is folded by the parser's `foldConstant`, so it may be an integer
  literal, a unary/binary constant expression, an earlier top-level `const`, or an
  earlier member (`B = A + 1`). A float, a string, a call or a cycle is
  rejected. Auto-numbering past `INT64_MAX` is an error, never a wrap-around.
- **Member access** is `Color.RED`. The compiler records the enum's members
  (`enumMembers_`) and resolves the qualified form to a constant; an unknown
  member is a compile error that names the enum and the member. The value is an
  ordinary `int` at run time, so `Color.RED + 1`, `int(Color.RED)` and
  comparisons work.
- **Bare members** are accepted in two places: a `case` label (`case RED: { ... }`)
  and a constant initializer (`const X = RED;`). Anywhere else the qualified
  form is required, because a bare member is not a runtime binding. A bare
  member is allowed only when exactly one enum declares it; otherwise the
  compiler reports the ambiguity and names the qualified choices. A declared
  binding (`let`, `var`, `const`, `fn`, an import) of the same name shadows the
  member, and a mutable binding in a `case` label is rejected as before.
- **The enum name is a namespace**, not a value binding: `let Color = ...`,
  `fn Color()`, a parameter named `Color`, a `struct`/`class` named `Color`, and
  an import that would bind `Color` are all rejected. A member name may repeat
  across enums (`Color.RED` and `Shape.RED`); only the bare form is ambiguous.
- **`enum` is a type annotation.** `let c: Color = Color.RED;` is checked, and
  `Color` is assignable only to `Color` (or to `any`/an untyped slot). Mixing
  two enums, or an enum and an `int`, is rejected with a message that points at
  `int(...)` for an explicit conversion; a nullable `Color?` accepts `nil` and
  a `Color` value, and a `Color?` does not fit a non-nullable slot.
- **Scope**: `enum` is top-level only, like `struct` and `class`. A module
  **exports** its own enums as compile-time metadata, not as a value in its
  module table. An importer names one with a qualified path (`geom.Color`), a
  selective import (`import { Color } from geom;`) or a wildcard import
  (`import geom.*;`); a dotted path also exposes its short last segment, and a
  `switch` over the imported enum is exhaustive against its members. An
  imported enum is not a value: `geom.Color` alone is an error.
- **Imports**: the parser pre-scans imports (`prescanImportedEnums`) and the
  compiler registers the imported enums before hoisting
  (`registerImportedEnums`), both through a resolver-backed, cached
  `EnumScanner`. The compiler reads a module's enum metadata without loading
  it, so a module imported only for its enum still runs at its `import`
  statement and the chunk that names the module binds its `$module$...` global.
  `importModule` carries a module's own declarations in `ImportedModule::enums`;
  an enum the module imported is not re-exported.
- The parser pre-scans enum names (`enumNames_`) so an annotation, a qualified
  access or a `case` label may appear before the declaration; the compiler
  pre-registers the members (`registerEnumDecls`) before hoisting functions, so
  a hoisted function that reads `Color.RED` sees them. The REPL seeds the
  parser with the session's enum names and folded values, and `:clear` forgets
  them.
- Tested by `tests/62_enum.oskl` (VM and the `oskel.build_binary_enum` AOT
  parity fixture, which also runs on WASM), the cross-module fixtures
  `tests/117_enum_switch.oskl`, `tests/63_enum_import.oskl` and
  `tests/64_enum_wildcard.oskl` (with `tests/modules/enum_geom.oskl`; the
  import forms also run as `oskel.build_binary_enum_import` and
  `oskel.build_binary_enum_wildcard`), and the `tests/errors/enum_*.oskl`
  cases (nested, duplicate, duplicate member, unknown member, non-constant,
  float, int assignment, different enum types, member assignment, shadowing,
  ambiguity, overflow, plus the import mismatch, unknown member and
  non-exhaustive cases).

### PHASE 7 — Bytecode → native backend (AOT) ✅
- New module `src/frontend/native/` + `include/native/`: lowering of every opcode to
  x86-64 following the bytecode → native lowering table of §3.
- **Own machine-code and static ELF executable emitter** (~500-1000 lines:
  ELF header, program headers, `.text`, `.rodata`, entry point), keeping the
  zero-dependency rule of §5.1/§6. LIEF, AsmJit and LLVM were evaluated and
  rejected: LIEF is built to parse/modify binaries (not generate them), and
  AsmJit/LLVM break the no-external-dependencies rule.
- **Freestanding**: its own `_start` entry point (argc/argv read from the
  stack, `exit` via syscall), direct syscalls (`write`, `read`, `openat`,
  `close`, `mmap`, `brk`, `exit_group`), a custom arena/bump allocator on top
  of `mmap`, and no libc or libstdc++ linked into the generated binary —
  `ldd` must report "not a dynamic executable". Custom dtoa/formatting for
  printing floats in the `print` builtin.
- **Platform layer**: extract a minimal `Platform` interface from
  `vm.cpp`/runtime (write, read, alloc, exit, file I/O) with two
  implementations: `PlatformPosix` (dev engine; may use libc) and
  `PlatformFreestanding` (AOT; direct syscalls only). The `Runtime` of slice
  6a.0 (PHASE 6) must be built on this interface from the start.
- **Target descriptor from day one**: `include/native/target.h` defines
  `Target { arch, os, abi }` and every backend entry point takes one.
  `CodeGen` validates it and accepts `x86_64-linux-sysv`,
  `x86_64-windows-win64` and `x86_64-freestanding-sysv`, so adding macOS or
  WebAssembly is a new backend behind the same descriptor instead of a driver
  rewrite.
- Initial targets: Linux x86-64 (direct syscalls), Windows x86-64
  (kernel32 through the Microsoft x64 ABI) and bare metal x86-64 (multiboot,
  no operating system). All three share the x86-64 lowering and the embedded
  runtime byte for byte; only the entry prelude differs, because each reaches
  the outside world differently.
- Subslices:
  - **7a** — "hello world" spike: hand-written `_start` + `write` syscall →
    static freestanding ELF → `./hello` runs, no libc.
  - **7b** — lowering of the opcodes that need no runtime, integer-only:
    `LOADK` (int/bool), `MOVE`, `ADD`/`SUB`/`MUL`, `BAND`/`BOR`/`BXOR`,
    `UNOP`, `EQ`–`GTE`, `JMP`, `JMP_IF_FALSE`, `JMP_IF_TRUE` and `HALT`.
    R0–R11 map to x86-64 registers (r15 is the scratch); comparisons and
    `!x` take three instructions (`cmp`/`test` + `setcc` + `movzx`) because
    x86-64 cannot materialize a full-width 0/1 in one instruction — the
    documented exception to the 1:1/1:2 budget. Floats need value tags and
    move to 7c; `SHL`/`SHR` need `cl` (R1) and would clobber the window;
    `DIV`/`MOD`/`POW` need the error path and libm.
  - **7c** — freestanding embedded runtime calls (strings, the `print`
    builtin, collections on top of the custom allocator) and the boxed
    `Value` representation that unlocks floats and the rest of the opcodes.
    - **7c.0** (done) — the freestanding substrate: the static ELF64 emitter
      (`include/native/elf.h`, `src/frontend/native/elf.cpp`) and the PE32+ emitter
      (`include/native/pe.h`, `src/frontend/native/pe.cpp`); the bump allocator
      (`include/native/arena.h`, `src/frontend/native/arena.cpp`); `PlatformFreestanding`
      (`include/native/platform_freestanding.h`,
      `src/frontend/native/platform_freestanding.cpp`), the second `Platform`
      implementation, reaching the kernel through direct Linux x86-64 syscalls
      (`write`, `read`, `openat`, `close`, `lseek`, `mmap`, `exit_group`) with
      no libc; and the entry point (`include/native/entry.h`,
      `src/frontend/native/entry.cpp`), which appends the `_start` and the runtime
      prelude (`oskel_write`, `oskel_exit`) to the same code buffer as the
      program so every `call` resolves through the emitter's labels, with no
      relocations and no linker. Verified end to end in
      `tests/freestanding_test.cpp`: the test emits a program, wraps it in an
      ELF, writes it to disk, runs it and checks its stdout, exit code and
      that `ldd` reports no dynamic dependencies.
    - **7c.1a** (done) — the boxed value model. A bytecode register is no
      longer a physical CPU register: it is a 16-byte slot in a register file
      on the stack (`[rbp - 16*(i+1)]`), holding an `AotValue { tag; payload }`
      (`include/native/value.h`). Sixteen bytes is the System V ABI's
      two-register size (rdi:rsi in, rax:rdx out), so a helper takes and
      returns a value without touching memory, and the old 12-register ceiling
      is gone. The embedded runtime (`include/native/runtime.h`,
      `src/frontend/native/runtime.cpp`) emits, as machine code in the same buffer as
      the program, the helpers the opcodes call: integer arithmetic
      (`+`/`-`/`*`), bitwise (`&`/`|`/`^`), unary (`-`/`!`/`~`), comparison
      (equality for any pair, ordering for int/int and bool/bool, all
      type-aware) and truthiness. `oskel_print_value` renders int/bool/nil with
      an integer-to-text routine of our own (no libc); a type mismatch reports
      "unsupported operand types" on stderr and exits 70, matching the
      development engine. `lowerToX64` now returns a `LoweredChunk` (the code
      image plus the chunk and `_start` offsets) and emits the entry prelude
      and the runtime alongside the program. Verified in `tests/lower_test.cpp`
      (execution: loads, arithmetic, bitwise, comparisons, truthiness, jumps,
      a backward loop, 40 registers) and end to end in
      `tests/freestanding_test.cpp` (a real static ELF that prints
      `42`, `-7`, `true`, `false`, `nil`, and a type error that exits 70).
    - **7c.1b** (done) — floats and integers division/shift over the boxed
      model. The `AotValue` gains the `Double` tag next to `Float`
      (`include/native/value.h`); a float/double payload is the IEEE-754
      bit pattern of a binary64 value, so a `Float` stores a binary32 value
      widened exactly the way the hosted `Value` does. `LOADK` of a
      float/double constant now lowers to a `movabs` of the bit pattern.
      `oskel_arith` implements `+`/`-`/`*`/`/`/`%` with the int/float/double
      promotion of `ops::binary`: int/int uses 64-bit wrapping arithmetic
      (with the `INT64_MIN / -1` overflow special-cased), anything with a
      float promotes to double and a float/float result rounds back to
      binary32, so `0.1f + 0.2f == 0.3f` holds. Division by zero (int and
      float) reports an error and exits 70. `oskel_shift` lowers `SHL`/`SHR`
      (arithmetic `>>`, count range-checked to 0..63), `oskel_pow` lowers
      integer `**` with a non-negative exponent (`intPow`), and `oskel_negate`
      negates a float by flipping the sign bit. Numeric equality and ordering
      are numeric across int/float/double (`1 == 1.0` is true), matching
      `Value::equals`/`lessThan`. Float `%`, float `**` (libm `fmod`/`pow`)
      and float-to-text for `print` stay deferred to 7c.1c.
    - **7c.1c** (done) — strings over the arena. The `Str` tag
      (`include/native/value.h`) carries the address of an `AotString`, an
      8-byte length followed by the bytes (no NUL terminator, so an embedded
      NUL survives, like `std::string`). `LOADK` of a string constant no
      longer throws: `lowerToX64` collects the bytes as data islands at the
      end of the image and lowers the load to a `lea` of the header.
      `oskel_print_value` writes a string's bytes verbatim; equality is content
      equality (`oskel_str_equals`) and ordering is lexicographic over unsigned
      bytes with a proper prefix smaller (`oskel_str_order`), both matching
      `ops::binary`/`lessThan`. `_start`/the chunk map a 1 MiB anonymous
      private region (`oskel_init_arena`) and keep the bump cursor/end in
      `r13`/`r14`; `oskel_alloc` bumps it and `oskel_concat` joins two strings
      with `rep movsb`. `oskel_arith` concatenates when both operands are
      strings and the op is `+`. Float `%` lands in 7c.1d.1 (x87 `fprem`);
      float `**` and float-to-text for `print` (own dtoa) follow in 7c.1d.2/3.
    - **7c.1d.1** (done) — float `%`. `oskel_arith` implements `Mod` for
      float/double operands with the x87 unit: SSE has no remainder
      instruction, so the operands cross through the stack (`movsdFromXmm` /
      `fldM64`) and `fprem` reduces them in a loop until its C2 (incomplete)
      bit clears, which is exactly `std::fmod` (the truncated remainder, sign
      following the dividend) — bit-for-bit, unlike x87 `pow`. A zero divisor
      reports the same "division by zero" error as `/`. The x87 stack is
      drained on every path, so the rest of the backend stays SSE. `codegen`
      gains `fldM64`/`fstpM64`/`fstpSt0`/`fprem`/`fnstswAx`/`testAhImm8`,
      covered byte-for-byte in `tests/codegen_test.cpp`; `tests/lower_test.cpp`
      runs the remainder and `tests/freestanding_test.cpp` checks it inside a
      real static ELF.
    - **7c.1d.3** (done) — float-to-text for `print`/`str` (own dtoa). The
      hosted engine prints a `double` with the shortest text that round-trips
      through binary64 (`std::to_chars`, e.g. `0.1 + 0.2` → `"0.3"`) and a
      `float` with the shortest binary32 round-trip (`0.1f` → `"0.1"`,
      `1.0f/3.0f` → `"0.33333334"`). `src/frontend/native/dtoa.cpp` implements a
      freestanding Dragon4 (Steele & White free-format) over a small fixed
      bignum (32-bit limbs in 64-bit slots), emitted as x86-64 through the
      shared `CodeGen` — no libc, no `printf`, no table of powers of ten. It
      handles both widths, including subnormals (a widened binary32 subnormal
      is a *normal* double, so the float path rebuilds the original 23-bit
      fraction from the double significand) and reproduces the
      fixed-versus-scientific choice of the hosted formatter. The emitter gains
      32-bit load/store, immediate `and`/`imul`, immediate shifts, `bsr` and a
      raw `div`. `oskel_print_value` routes `Float`/`Double` through
      `oskel_format_double` into a stack `Scratch` block plus text buffer and
      writes the returned bytes. `tests/dtoa_test.cpp` maps the emitted code and
      compares it with `std::to_chars` over millions of random values;
      `tests/codegen_test.cpp` covers the new encodings byte for byte, and
      `tests/freestanding_test.cpp` prints doubles and floats from a real static
      ELF.
    - **7c.1d.2** (done) — `**` on floats. `std::pow` is *correctly rounded*
      (glibc, ~0.5 ulp) and the hosted engine calls it. `oskel_pow` now takes
      the same int/float/double promotion as `ops::binary`: int/int with a
      non-negative exponent keeps the wrapping integer loop (`intPow`), and
      every other numeric pair (a float/double operand, or a negative exponent)
      converts to binary64, calls the embedded musl `pow` already used by the
      `pow` builtin, and re-tags the result with `makeNumeric`'s rank rule —
      binary32 only when at least one operand is a float and none is a double,
      binary64 otherwise. The result type is decided *before* the call, since
      `mathlib::pow` clobbers the volatile registers holding the operand tags.
      `mathlib::pow` is correctly rounded to under 1 ulp, so the printed values
      match glibc on the fixtures. `tests/lower_test.cpp` runs the four
      promotion cases and `tests/native_build_pow.oskl` checks a real static
      ELF against the VM, `type` included.
    - **7c.2a** (done) — globals. `GETGLOBAL`/`SETGLOBAL` lower to a flat
      `AotValue` table the chunk allocates from the arena once at entry (its
      base lives in r15, a callee-saved register no helper touches, so no
      writable data segment is needed). The compiler names a global by a string
      constant; the lowerer derives the name-to-slot map from the code in
      first-assignment order, so the `Bytecode` structure and the `.oskc` format
      are unchanged and the binary carries no global names. `oskel_init_globals`
      clears every slot to nil (the hosted engine's "unset" state),
      `oskel_global_set`/`oskel_global_get` are one shift and a store/load. A
      `GETGLOBAL` of a name the chunk never assigns is a `LoweringError` naming
      the variable -- the compile-time counterpart of the hosted engine's
      run-time "undefined variable". `tests/lower_test.cpp` runs globals
      (assign, reassign, distinct slots, a string global) and drives the real
      compiler into the lowerer; `tests/freestanding_test.cpp` exercises the
      table inside a real static ELF. Locals and calls stay for 7c.2b/7c.2c.
    - **7c.2b** (done) — locals. `DECLLOCAL`/`GETLOCAL`/`SETLOCAL` lower to a
      second region of the chunk frame, right below the register file: a local
      is a plain 16-byte `AotValue` slot at `[rbp - 16*(numRegisters + b + 1)]`,
      so `DECLLOCAL`/`SETLOCAL` are a tagged store and `GETLOCAL` a tagged load,
      with no `Cell`, no arena and no helper. This is sound while closures are
      absent: a local is only captured through `CLOSURE`, which is still a
      `LoweringError` (7c.2c), so a captured local cannot reach the backend. The
      hosted engine's "undefined local variable" check needs a null cell, which
      a stack slot cannot express; a well-formed chunk (the compiler always
      emits `DECLLOCAL` first) is assumed, and that is the one semantic
      difference. The frame grows to `16*(numRegisters + numLocals)` bytes, still
      a multiple of 16. Locals appear even without a call: a nested block or a
      classic `for` header at the top level is a local scope, so `lower_test.cpp`
      runs them directly and drives the real compiler into the lowerer (a nested
      block, a `for` loop), and `freestanding_test.cpp` runs a locals chunk
      through the real `_start`. Calls and closures stay for 7c.2c.
    - **7c.2c.1** (done) — calls to bytecode functions. Every proto in the tree
      is emitted as its own machine function with the lowering's own convention
      `AotValue entry(AotValue* args, long argc, AotClosure* self)`, which the
      `CALL` opcode dispatches through `oskel_call`. `CALL` passes the callee
      (rdi:rsi), the argument count (rdx) and the address of its argument window
      (rcx, a `lea` of `R[a+1]`); `oskel_call` checks the callee is a `Func` and
      indirect-calls its code with (args, argc, self). The callee copies its
      arguments into its own register file -- consecutive registers sit 16 bytes
      *below* each other, so `args[i]` is at `args - 16*i` -- and checks `argc`
      against its declared arity at run time (the compiler does not), reporting a
      mismatch through `oskel_arity_error`. A non-function callee is
      `oskel: cannot call a non-function value` (exit 70). `CLOSURE` allocates an
      `AotClosure` (`code`, `arity`, `upvalueCount = 0`) with `oskel_closure`;
      `RETURN` publishes `R[a]` and drops the frame. Globals are keyed by *name*,
      not constant index, because each proto has its own constant pool: a
      recursion (`fact` reading `fact`) resolves to one slot across protos. The
      root frame saves rbx/r12-r15 and maps the arena; a function frame saves only
      rbp, because the arena cursor/end (r13/r14) and the global base (r15) are
      the program's state, not the call's -- an allocation inside a function must
      advance the shared cursor. Covered by `tests/lower_test.cpp` (add, `fact`
      recursion, mutual recursion, a capture-free lambda) and
      `tests/freestanding_test.cpp` (a call through the real `_start` and the
      non-function error).
    - **7c.2c.2** (done) — closures with upvalues. A local a child proto
      captures lives in a shared *cell* (a 16-byte `AotValue` in the arena)
      instead of an inline frame slot, so the closure and the defining frame
      mutate the same variable, exactly like the hosted engine's `Cell`. A slot
      no child captures stays inline, so an ordinary local still costs no
      allocation. `oskel_cell_new` allocates the cell; `DECLLOCAL` allocates a
      fresh cell and stores the value, `SETLOCAL`/`GETLOCAL` store/load through
      it, and a plain slot keeps the direct 16-byte store/load. `oskel_closure`
      now takes `(code, arity, upvalueCount)` and reserves the capture slots;
      the lowering writes each captured cell pointer with a plain store, reading
      it from a local slot of this frame or, for a re-exported capture, from this
      frame's own `self`. The frame reserves one extra slot below the locals for
      the `AotClosure*` (`self`, passed in rdx) that `GETUPVAL`/`SETUPVAL` and a
      nested `CLOSURE` resolve through. A frame no longer saves the arena state:
      the root owns rbx/r12-r15, a function frame saves only rbp. Covered by
      `tests/lower_test.cpp` (escaping closure, a shared-cell counter, two
      closures over one variable, nested capture through two frames, a captured
      parameter, creation-time independence) and `tests/freestanding_test.cpp`
      (a captured local read through the real `_start`).
    - **7c.2d** (done) — the `print`/`write`/`eprint` builtins. The backend had
      no builtins, so a call to `print` was a lowering error ("global 'print'
      is read but never assigned") and a compiled binary could not print. The
      lowering now seeds each builtin the program reads as an `AotClosure` in
      its global slot, so a `CALL` reaches it through the ordinary `oskel_call`
      path. A builtin is a machine-code function with the proto convention
      `AotValue entry(AotValue* args, long argc, AotClosure* self)`; it joins
      its arguments with single spaces, `print`/`eprint` add a trailing newline
      (`write` does not) and `eprint` writes to stderr. The printer is factored
      into one core parameterised by fd and newline. Covered by
      `tests/lower_test.cpp` (a `print` call lowers and returns nil) and
      `tests/freestanding_test.cpp` (a compiled program prints through `print`
      and `write` under the real `_start`).
    - **7c.3** (done) — collections and `for-in`. `NEWTABLE` allocates an array
      (`c == 0`) or a map (`c == 1`) header in the arena; `GETTABLE`/`SETTABLE`
      cover both the dynamic-index form (`R[b][R[c]]`) and the constant-member
      form (`R[b].name`, the name encoded as `-c - 1`) through `oskel_table_get`/
      `oskel_member_get` and their setters, mirroring `ops::indexGet`/
      `ops::memberGet` (negative array indices from the end, appending at the
      length, maps keyed by string with content comparison via `oskel_str_eq`).
      `IN` lowers to `oskel_contains` (array value equality through
      `oskel_compare`, map keys, string substrings) and `ITER` to
      `oskel_iter_next`, which advances a `for-in` cursor over an array, a map's
      keys or a string's UTF-8 code points; for a map it also writes the paired
      value straight into the loop variable's slot (the `valueOut` argument), so
      the key/value form (`for k, v in map`) needs no helper call. Growth goes
      through a shared
      `oskel_block_ensure` (next power-of-two capacity, arena copy). Printing a
      container uses a recursive `oskel_print_repr` (`[1, 2]`, `{"k": 1}`,
      quoted strings, `<fn name>`), depth-capped at 8 so a self-referential
      structure prints `...` instead of recursing forever; nested strings reuse
      the interpreter's escapes through `oskel_print_str_escaped`. Covered by
      `tests/freestanding_test.cpp` (arrays, maps, indexing, `.length`, `in`,
      `for-in` and container printing under the real `_start`) and
      `tests/lower_test.cpp` (the collection opcodes now lower instead of
      raising).
    - **7c.3b** (done) — array concatenation (`a + b`). The hosted `binary`
      `Plus` on two arrays builds a fresh array with A's items followed by B's
      items and leaves both operands unchanged; `oskel_arith` rejected the pair
      as "unsupported operand types", so a compiled binary disagreed with the
      VM (the VM concatenated, the AOT binary exited 70). `oskel_arith` now
      dispatches `+` on two arrays to the new helper `oskel_array_concat`,
      which allocates an `AotArray` of `lenA + lenB` items, grows its block
      once through `oskel_block_ensure` and copies both runs in with two
      element loops (the operands are read only). No new opcode: it is the
      `ADD` path the string concatenation already uses, extended to the array
      tag. Covered by `tests/lower_test.cpp` (empty and non-empty operands,
      operand immutability, a growing accumulator) and the `oskel build`
      fixture.
    - **7c.3c** (done) — bound array methods `arr.push`/`arr.pop`. The hosted
      engine binds both to a native closure that captures its receiver:
      `push` appends its arguments in place and returns the array, `pop`
      removes and returns the last item (or nil when empty). The AOT
      `oskel_member_get` only knew `.length`, so `a.push` failed at run time
      with "value has no such member". `oskel_member_get` now builds a bound
      method exactly like the hosted `bindArray`: the receiver goes into a
      16-byte cell (`oskel_cell_new`, the same shared cell a captured local
      uses) and the method is an ordinary `AotClosure` whose single upvalue is
      that cell, so a `CALL` reaches the body through the existing
      `oskel_call` path. No new opcode and no compiler change: the member form
      of `GETTABLE` plus `CALL` already carries it, so the `.oskc` is
      untouched. Covered by `tests/lower_test.cpp` (push/pop as calls and as
      detached first-class values, an empty-array `pop`, a growing/draining
      accumulator) and the `oskel build` fixture.
    - **7c.3d** (done) — negative string indexing. `ops::indexGet` normalizes a
      string index like an array index (`normalizeIndex`): a negative index
      counts UTF-8 code points from the end, so `"abc"[-1]` is `"c"`. The
      string branch of `oskel_table_get` passed the raw index straight to
      `utf8CharAt`, which only walks forward, so a compiled binary reported
      "index out of range" and exited 70 on a program the VM accepts. The
      branch now rebases a negative index against the code-point length
      (`oskel_utf8_len`) before the lookup; a positive index skips the rebase
      and an out-of-range index still reports the error, so the VM and the AOT
      backend agree. No new opcode: it is the `GETTABLE` path the array branch
      already normalizes. Covered by `tests/freestanding_test.cpp`
      (`test_negative_string_index`, both the values and the error).
    - **7c.3e** (done) — the remaining in-place and query array methods:
      `shift`, `unshift`, `insert`, `removeAt`, `contains`, `indexOf` and
      `clear`. They bind exactly like `push`/`pop` (PHASE 7c.3c): the receiver
      goes into a shared cell and the method is an `AotClosure` over that one
      upvalue, so a `CALL` reaches the body through `oskel_call`. None of them
      allocates a new array, so they need no new runtime helper beyond the
      arena the array already lives in. `shift`/`removeAt` return the removed
      item (or nil when empty), `unshift`/`insert`/`clear` return the receiver,
      and `contains`/`indexOf` scan with structural equality
      (`oskel_value_equal`), so an array or map needle compares by content, as
      in the VM. A negative index counts from the end
      (`ops::normalizeIndex`). `oskel_member_get` dispatches the nine bound
      names through a selector-indexed table instead of one branch per name,
      and the failure paths report the same messages as the hosted binder
      (bad arity, `insert()/removeAt() index out of range`) and exit 70. No
      new opcode and no compiler change: the member form of `GETTABLE` plus
      `CALL` already carries it, so the `.oskc` is untouched. Covered by
      `tests/lower_test.cpp` (`testExecArrayMethodsInPlace`), the freestanding
      `test_array_methods_inplace` (values and the error paths) and the
      `oskel build` fixture.
    - **7c.3f** (done) — the allocating array methods: `slice`, `concat`,
      `reversed` and `clone`. Each returns a *new* array and leaves the receiver
      untouched, so unlike 7c.3c/7c.3e they need to allocate a fresh
      `AotArray` header plus its items block from the arena. The binding is the
      same as the other methods (the receiver captured in a shared cell, the
      body reached through `oskel_call`), with four new selectors (9..12) in
      `bindArrayMethod`'s table. A shared `emitArrayAlloc` helper allocates the
      header and the block once, sized to the exact item count, so no method
      grows a block incrementally. `slice(start?, end?)` follows the hosted
      `bindArray`: both bounds are optional (defaults `0` and the length), a
      negative bound counts from the end, every bound is clamped to
      `[0, length]` and `end < start` is raised to `start`. `concat(other)`
      copies the receiver's items then `other`'s and fails with
      "concat() expects an array" for a non-array. `reversed()` copies the
      items in reverse; `clone()` copies them in order (a shallow copy, so the
      copy shares any nested arrays, as in the VM). The methods read the
      receiver through the same cell as the in-place ones, so a detached binder
      (`var s = a.slice;`) still works. The emitters keep every live value in a
      stack slot and never touch r13/r14 (the allocator's cursor and end), as
      the other arena helpers do. No new opcode and no compiler change: the
      member form of `GETTABLE` plus `CALL` already carries it, so the `.oskc`
      is untouched. Covered by `tests/lower_test.cpp`
      (`testExecArrayMethodsAlloc`), the freestanding `test_array_methods_alloc`
      (values and the error paths) and the `oskel build` fixture.
    - **7c.3g** (done) — the bound map methods: `keys`, `values`, `entries`,
      `has`, `get`, `set`, `delete`, `clear`, `merge` and `clone`. They are the
      map twin of the array methods and bind the same way (the receiver captured
      in a shared cell, the body reached through `oskel_call`), with ten
      selectors (0..9) in `bindMapMethod`'s table and a shared
      `emitLoadMapReceiver`. `keys`/`values`/`entries` materialise a fresh array
      through `emitMapListMethod` + `emitArrayAlloc`: `keys` yields the key
      strings, `values` the value slots and `entries` a two-element `[key,
      value]` array per entry. `has`/`get`/`delete` share a one-string-key
      preamble (`emitMapKeyQueryMethod`) and a `mapFind` that probes a hash
      index when one is valid (see below); `set` upserts
      and `merge` folds another map in (last writer wins), both returning the
      receiver, and `delete`/`clear` mutate it in place. The list loop keeps its
      state in stack slots, never in r13/r14 (the allocator's cursor and end),
      because the entry filler allocates and an allocation clobbers every
      caller-saved register. An unknown map member is `nil`, matching the hosted
      `ops::memberGet`, which returns `Value()` for a map rather than failing
      (arrays still fail with "value has no such member"). No new opcode and no
      compiler change: the member form of `GETTABLE` plus `CALL` already carries
      it, so the `.oskc` is untouched. Covered by the freestanding
      `test_map_methods` (values, mutation and the error paths) and the
      `oskel build` fixture `tests/native_build_map_methods.oskl`.
      The AOT map keeps an insertion-ordered entries array, and `mapFind` used
      to be a linear scan over it (BACKLOG §6 item 6), so a loop over a large
      map was O(n²) against the VM's `unordered_map`. The header now carries a
      fourth word pointing at a lazily built open-addressing index (FNV-1a,
      linear probing), which `mapFind` builds on the first lookup above
      `kMapIndexMinEntries` and every append keeps in step; `delete` and
      `clear` drop it because the entries move. The entries stay the only
      source of truth: the index is trusted only while its recorded count
      matches the map's length, so a stale index costs a rebuild and never a
      wrong answer. An array header stays 24 bytes and a map header is 32, so
      `emitTableNew` sizes by kind -- writing the index word into an array
      would land in the next allocation. 120k lookups over 300 keys measure
      0.006s against 0.053s for the scan; `tests/native_build_map_index.oskl`
      pins the parity with the VM byte for byte.
    - **7c.3h** (done) — the callback-taking and folding array methods:
      `map`, `filter`, `each`, `find`, `any`, `all`, `reduce`, `sum` and `join`.
      The first six are the first emitted helpers that call *back* into the
      program: each invokes the closure it is handed through `oskel_call`, once
      per item, so a callback runs real Oskel code (allocating, recursing,
      capturing locals) inside the helper. The binding is the one 7c.3c/7c.3e
      already use (the receiver captured in a shared cell, the body reached
      through `oskel_call`), with nine new selectors (13..21) in
      `bindArrayMethod`'s table. `map` stores the callback's result and
      `filter` the item it was given; `each` returns the receiver, `find` the
      matching item or `nil`, and `any`/`all` short-circuit to a boolean.
      `reduce` is the first helper to hand its callback *two* values: a callee
      reads `args[i]` at `args - 16*i` (the register file grows down), so the
      argument window is built with the accumulator at its highest address --
      the ordering a stack-slot mix-up silently breaks. `sum` mirrors the
      hosted all-int fast path (a wrapping integer add until the first
      float/double, then a binary64 total seeded from the integer one); `join`
      renders every item, and the separator, through `$str`, since the hosted
      `join` calls `toString` on whatever it is given. Only rbx and r12 are
      saved around a callback: r13/r14 are the arena cursor and end and must be
      left advanced by whatever the callback allocated, and r15 (the global
      table) is never written. No new opcode and no compiler change: the member
      form of `GETTABLE` plus `CALL` already carries it, so the `.oskc` is
      untouched. Covered by the `oskel build` fixtures
      `tests/native_build_array_callbacks.oskl` and
      `tests/native_build_array_folds.oskl`. `sort`/`sorted` remain open (they
      need a stable sort that calls a comparator), as do the string methods.
    - **7c.4a** (done) — the hidden `$nonNull` and `$isError` helpers. The
      compiler emits `$nonNull` for the non-null assertion `a!!` and `$isError`
      for `try` / `x catch y` (PHASE 6.5/6.7); the AOT backend had no binding
      for them, so a program using either failed to build with
      `lowering: global '$nonNull'/'$isError' is read but never assigned`. They
      are now seeded builtins like `print`:
      `oskel_builtin_non_null` returns its operand or calls `fail` with the
      hosted helper's message, and `oskel_builtin_is_error` returns `false`
      (the AOT runtime has no error values yet, so the success path of `try`/
      `catch` runs; a real failure still exits 70). Covered by
      `tests/freestanding_test.cpp` (both helpers under the real `_start`, plus
      the failing `!!` exiting 70) and the `oskel build` fixture.
    - **7c.4b** (done) — the hidden `$str` helper for string interpolation and
      computed keys. It renders the operand to an `AotString` in the arena,
      byte-identical to the hosted `Value::toString` for nil, booleans,
      integers (with the sign), floats/doubles (through the embedded dtoa) and
      strings (returned unchanged, so a string interpolates without quotes);
      a collection or function operand fails with a clear message instead of
      producing different text (deferred to 7c.4b.2). Covered by
      `tests/freestanding_test.cpp` and the `oskel build` fixture.
    - **7c.4b.2** (done) — `$str` for collections and functions (recursive
      repr). The printer's traversal is factored into `oskel_repr_into`, which
      appends the representation of a value to a string builder; `print` and
      `$str` both go through it, so `"${[1, 2]}"` and `print([1, 2])` agree
      byte for byte (nested strings quoted, maps as `{k: v}`, functions as
      `<fn>`, depth capped at 8). `oskel_print_repr` renders into a stack
      builder and writes once; `oskel_repr_to_string` renders into an arena
      `AotString`. The string builder (`oskel_sb_*`, `AotStringBuilder`) grows
      by doubling in the arena. A `Func` renders the text its closure's
      `display` field points at (`<fn name>`, `<native fn name>`), so
      `$str`/`print` agree with the VM; a closure built with no name falls
      back to the literal `<fn>` (BACKLOG §6.22). Covered by
      `tests/freestanding_test.cpp` and the `oskel build` fixture.
    - **7c.4c** (done) — the hidden `$range` helper for the range literals
      `a..b` / `a..=b`. A new `AotTag::Range` names a three-word arena header
      (start, end, inclusive). `oskel_builtin_range` builds it from two integer
      bounds (a non-integer bound fails with the hosted message). The value is
      wired through the runtime: `for-in` (`oskel_iter_next` walks the range up
      or down, inclusive or exclusive, stepping with unsigned arithmetic so
      INT64_MIN/MAX stay defined), `in` (`oskel_contains`, including the
      "descending exclusive matches neither bound" rule), `.length`
      (`oskel_member_get`, saturated at INT64_MAX) and printing/interpolation
      (`oskel_print_repr`/`oskel_builtin_str` render `<start>..<end>` or
      `<start>..=<end>`). Covered by `tests/freestanding_test.cpp` (print,
      iterate both directions, `.length`, membership, interpolation and the
      failing bound) and the `oskel build` fixture.
    - **7c.4d** (done) — the hidden `$slice` helper for
      `obj[start:end:step]`. `oskel_builtin_slice` slices an array by element
      and a string by UTF-8 code point, following the hosted rule: an omitted
      bound is a step-aware default (`0`/`length` for a positive step,
      `length-1`/`-1` for a negative one), a negative bound counts from the
      end, and both clamp to `[-1, length-1]` so a reverse slice never wraps.
      It builds a fresh array/string over the arena (two passes: measure then
      copy), and fails on a non-integer start or end, a zero step and a
      non-sliceable operand. Covered by `tests/freestanding_test.cpp` (array
      and string slices, both step signs, negative and out-of-range bounds,
      UTF-8, the error cases) and the `oskel build` fixture.
    - **7c.5a** (done) — the public standard-library builtins. A compiled
      binary could print and use collections, but a call to `len`, `type`,
      `str`, `repr`, `bool`, `ord`, `chr`, `assert`, `panic` or `isError` was
      still a lowering error ("global 'len' is read but never assigned"), so a
      program using them could not build. Each is now a machine-code function
      with the proto convention, seeded into its global slot as an `AotClosure`
      like `print`, so a `CALL` reaches it through the ordinary `oskel_call`
      path and the compiler is unchanged. `len` counts UTF-8 code points,
      array/map entries or a range's span (saturated at INT64_MAX); `type`
      returns the hosted type-name string (`nil`, `bool`, `int`, `float`,
      `double`, `string`, `array`, `map`, `function`, `range`); `str` reuses
      the `$str` renderer and `repr` the recursive `oskel_repr_to_string`
      (`Value::repr()` semantics, so a top-level string is quoted); `bool` is
      `oskel_truthy`;
      `ord`/`chr` decode and encode a UTF-8 code point; `assert`/`panic` fail
      through a new dynamic-failure helper (`oskel_fail_dynamic`) that prints
      "oskel: " + the caller's message and exits 70, matching the hosted engine;
      `isError` reuses `$isError`. Every builtin is pure -- no libm, no libc --
      so it links into the freestanding binary. Covered by
      `tests/freestanding_test.cpp` (each builtin and every failure path under
      the real `_start`) and the `oskel build` fixture.
    - **7c.5b** (done) — the remaining builtins, including the host-backed
      file, clock, args and raw-memory families (BACKLOG §6 item 25). **7c.5b.1** (done) adds
      the numeric conversions `int`/`float`/`double` for a numeric or boolean
      operand: `int` truncates toward zero (returning an int unchanged, a bool
      as 0/1, and a float/double after a finiteness and a `-2^63 <= x < 2^63`
      range check that matches the hosted bound), `float` rounds to binary32
      and stores the widened value (`cvtsd2ss` + `cvtss2sd`, as the hosted
      `Float` holds), and `double` is the binary64 form. All three are pure SSE
      -- no libm, no libc -- so they link into the freestanding binary.
      **7c.5b.2a** (done) adds the `int(string)` parse, matching the hosted
      `int` byte for byte: it trims ASCII whitespace, accepts a `+`/`-` sign
      and a `0x`/`0X`, `0b`/`0B` or `0o`/`0O` base prefix (a plain leading zero
      keeps base 10), and reproduces `strtoll`'s second `0x`/`0b` prefix
      detection inside the body (`"0x0x10"` is 16, `"0b0b101"` is 5) and its
      overflow rules (`-2^63` is accepted, `2^63` is not). The parser is pure
      integer code -- no libm, no libc -- so it links into the freestanding
      binary. **7c.5b.2b** (done) adds the `float(string)`/`double(string)`
      parse: a freestanding decimal/hex text to binary64 parser that is
      correctly rounded, matching the hosted `strtod` bit for bit. It keeps the
      exact value in a fixed bignum (32-bit limbs, the `dtoa` representation)
      and rounds once, so subnormals, ties to even and the `1e400` overflow
      edge all agree with the host; a silent overflow is a clean error, and
      `inf`/`infinity`/`nan` (case-insensitive, optional sign) are accepted.
      `float` parses to binary64 and narrows, exactly as the hosted `float`
      does. It reuses the `bn_*` primitives `dtoa.cpp` already emits and needs
      no libm or libc, so it links into the freestanding binary. The algorithm
      was prototyped and validated against `strtod` over hundreds of thousands
      of random inputs (binary64, subnormals, hex floats) before being emitted.
      Covered by `tests/parse_float_test.cpp` (the emitted code called through
      a function pointer against `strtod`, 500k random cases plus the edges)
      and `tests/freestanding_test.cpp` (the builtin paths under the real
      `_start`) and the `oskel build` fixture. **7c.5b.2c** (done) makes the
      three conversions report a failed conversion with the hosted engine's
      exact text. The parsers now return *why* they failed -- 1 malformed, 2
      out of range, 3 empty after trimming -- and the builtin assembles
      `cannot convert '<operand>' to <target>` plus an optional cause
      (` (out of range)`, ` (use inf, -inf or nan)`) in the arena, so a string
      operand quotes its own bytes and a non-string one quotes its type name.
      The whole-string cases keep their own text (`cannot convert an empty
      string to int`, `cannot convert a non-finite float to int`, `float is out
      of the integer range`). The builder and the operand live in stack slots,
      never in r13-r15: those three registers are the arena cursor, the arena
      end and the global table, and clobbering them silently breaks every later
      allocation. The parser checks "empty" on the trimmed text *before* it cuts
      at the first NUL, so `float("\u0000abc")` is malformed rather than empty,
      matching the hosted `strtod` path. **7c.5b.3** (done) adds the exact
      math builtins `floor`, `ceil`, `round` and `sqrt`. They need no libm:
      `floor`/`ceil`/`round` are `cvttsd2si` (truncate) plus a correction
      (`floor` subtracts one when `trunc(x) > x`, `ceil` adds one when
      `trunc(x) < x`, and `round` moves one away from zero when the exact
      remainder `|x - trunc(x)| >= 0.5`, which avoids the double rounding that
      `trunc(x + copysign(0.5, x))` suffers for `0.49999999999999994`), and
      `sqrt` is the SSE `sqrtsd`, correctly rounded for every input. Every
      result matches the hosted engine (glibc) bit for bit, including the sign
      of a zero result (`floor(-0.3)` is `-0`) and the `|x| >= 2^63`, inf and
      NaN passthrough; a negative `sqrt` fails like the hosted one. Covered by
      `tests/codegen_test.cpp` (the `sqrtsd` encoding and its execution) and
      `tests/freestanding_test.cpp` (the builtins and the failure paths under
      the real `_start`), plus a 11k-case differential run against the hosted
      engine.
      **7c.5b.4a** (done) adds the transcendental builtins `exp`, `log` and
      `pow`. Unlike the exact builtins above, these need libm in the hosted
      engine and glibc is not correctly rounded there, so no independent
      implementation can match it on every input. The freestanding runtime
      embeds its own copy of the musl routines (`native/mathlib.*`), emitted as
      x86-64 by `CodeGen` the same way `dtoa` and `parse_float` are: `exp` and
      `log` are the musl kernels with their 256-entry tables, and `pow` is
      `exp(y * log(x))` built from the same `log_inline` plus the `exp_inline`
      core (special cases included: `pow(1, y)`, `pow(x, 0)`, the negative-base
      integer-exponent path, `0^0`, inf/NaN). The result agrees with glibc on
      ~99.9% of inputs and every disagreement is a single ulp, so the contract
      is "correctly rounded to 1 ulp" -- validated against a bit-exact musl
      reference, not "byte-identical to glibc". The wrappers do the arity and
      type checks (an int operand is converted to binary64; `log` rejects a
      non-positive operand) and are seeded into their global slots like the
      other builtins. Covered by `tests/mathlib_test.cpp` (the emitted routines
      called through function pointers against libm over 175k/100k/200k random
      inputs) and the `oskel build` fixture.
      **7c.5b.4b** (done) adds the trigonometric builtins `sin`, `cos` and
      `tan`, which need the Payne-Hanek argument reduction (`__rem_pio2` and its
      large-argument helper `__rem_pio2_large` over the two `ipio2`/`pio2`
      tables) plus the `__sin`/`__cos`/`__tan` kernels, all ported from musl and
      emitted by `CodeGen`. The large-argument branch is exercised by the tests
      with inputs above `2^20 * pi/2` (a small random input never reaches it),
      and the diff against a bit-exact musl reference is zero. Like the other
      transcendentals the contract is "agrees to 1 ulp"; `sin`/`cos`/`tan`
      resolve from these ports in a freestanding binary, so `std.math`'s libm
      surface is now complete.
      **7c.5b.5** (done) adds the last three public builtins: `range`, `assertEq`
      and `exit`. `range` builds the same exclusive `Range` value as the hidden
      `$range` helper, with one bound meaning `0..end` and both bounds checked to
      be integers (the failure names `start` or `end`, matching the hosted
      message). `assertEq` compares with the shared `oskel_compare` (the same
      structural equality `==` lowers to) and returns nil on a match; on a
      mismatch it renders the hosted `"<msg>: expected A, got B"` text -- the
      optional third argument, `assertion failed` by default, then the two
      operands through the recursive `repr` -- into a string builder and fails
      through `oskel_fail_dynamic`, so the message and the exit code (70) match
      the VM. `exit` leaves through the entry prelude's `oskel_exit` with the
      integer code (`0` when omitted), so it never returns to the caller. All
      three are seeded into their global slots like the other builtins and are
      covered by `tests/freestanding_test.cpp` (the values and every failure
      path) and `tests/native_build_builtins.oskl` (the `oskel build` fixture).
    - **7c.5c** (done) — error values. `error()`/`isError` were previously
      unbound in AOT (`isError` returned a constant `false`), so `try`/`catch`
      never caught and an error was not a value. The AOT runtime now has a real
      `error` tag: an `AotError` header (`AotString* message` + `int64 code`)
      over the arena. `error(message, code?)` mirrors the hosted builtin (the
      message is a string taken verbatim or any other value through `$str`; the
      optional code is an integer, `0` by default; one or two arguments, else the
      wrong-arity error). The tag flows through every shared helper: `type`
      reports `"error"`, `isError`/`$isError` see it (so `try` propagates and
      `catch` recovers), `==` compares by message *and* code, `print`/`toString`
      render the message alone and the recursive `repr` renders the
      `error("message")` / `error("message", code)` debug form (the code only
      when non-zero), `$str` interpolation renders the message, and
      `err.message`/`err.code` read the fields (`oskel_member_get` gained the
      two member-name islands; any other name is the "no such member" error).
      No new opcode and no bytecode change -- it is a runtime value like the
      others. Covered by `tests/native_build_error.oskl` (built and run against
      the VM by `tests/build_binary.cmake`), which is what makes value-based
      `try`/`catch` work in a native binary.
    - **7c.5d** (done) — `pcall` in AOT, the one non-local return in the call
      ABI. Value-based recovery (`try`/`catch` over a returned error) needed no
      unwinding, but `pcall` calls a function the program chose at run time and
      must catch a `panic` raised *inside* it, and the AOT runtime reports a
      failure by writing to stderr and exiting. The builtin now installs a
      handler record in its own frame and publishes the record's address in the
      hidden `$pcallHandler` global; `oskel_fail_dynamic` checks that slot before
      printing and, when it is set, stores the message in the record, restores
      the `pcall` frame's `rsp`/`rbp` and jumps to the resume address the record
      saved. The record carries the previous handler, so a nested `pcall` and a
      normal return both restore the chain. The slot, the builtin body, the three
      result keys and the sink's handler check are emitted only when the program
      calls `pcall`, so every other image is byte for byte what it was. Covered
      by `tests/native_build_pcall.oskl` (built and run against the VM by
      `tests/build_binary.cmake`): a success, a caught failure, a nested catch
      and a closure. What stays out of scope is the *other* direction: a raised
      runtime error with no active `pcall` still exits 70.
    - **7c.6** (done) — variadic parameter packs. A function with a trailing
      `rest...` parameter was a lowering error ("variadic function",
      `PHASE 7c.3`); it now compiles. The child proto's prologue checks the
      argument count against `numParams - 1` (a variadic function accepts that
      many or more, unlike the exact match a fixed function needs), copies the
      fixed arguments into R0..R(n-2) and calls the new runtime helper
      `oskel_pack_rest(first, count)` to build an array from the extras and
      bind it to the last slot. The caller's argument window grows *down*, so
      `first` is `args - 16 * (numParams - 1)` and item `i` sits at
      `first - 16 * i`; the helper allocates an array header, grows its block
      once and copies the extras in order, yielding an ordinary `Array` value
      (the VM's packed `rest` binding). No new opcode and no bytecode change:
      `Bytecode::variadic`/`numParams` already carried the information. Covered
      by `tests/freestanding_test.cpp` (zero, one and many extras, `for-in`
      over the pack, `len`, the arity error) and the `oskel build` fixture.
    - **7c.1+** — boxed `Value` over the arena, `print`/`toString` (own dtoa),
      collections and functions. The AOT runtime has its own boxed value and
      its own arena-backed objects, sharing *semantics* with `ops.h` but not
      code, because the hosted `Value` is reference counted and cycle
      collected (`gc.cpp`), which cannot live in a no-libc binary.
  - **7d** (done) — `oskel build` wired into the CLI. `oskel build <file.oskl>
    [-o <out>]` (default output: the script's base name without extension)
    runs the whole AOT pipeline and writes the static executable. See the
    `oskel build` paragraph above for the details.
  - **7e** (done) — Windows x86-64 as a second AOT target. The `Target`
    descriptor gains `Target::winX64()` and `isSupportedTarget` accepts
    `x86_64-windows-win64`; `oskel build --target x86_64-windows-win64` (the
    default follows the host, and a Windows output name gets `.exe`) selects
    it. The lowering and the embedded runtime are shared with Linux unchanged:
    the Microsoft x64 ABI lives only in the entry prelude
    (`emitWindowsRuntime` in `src/frontend/native/entry.cpp`), which reaches kernel32
    instead of issuing syscalls — `oskel_write` marshals `GetStdHandle` +
    `WriteFile` (retrying for a full write, with the mandatory NULL
    `lpOverlapped` and shadow space), `oskel_exit` calls `ExitProcess` and
    `oskel_init_arena` calls `VirtualAlloc`. `src/frontend/native/pe.cpp` emits a static
    PE32+ with a real import table built from a fixed list
    (`WriteFile`, `GetStdHandle`, `ExitProcess`, `VirtualAlloc`), a `.idata`
    section pinned at RVA 0x1000 so the IAT slots are constant and the prelude
    calls through them RIP-relative, and `IMAGE_FILE_RELOCS_STRIPPED` so a
    Windows with "Force ASLR" maps the non-PIE image instead of aborting it.
    The image reserves 8 MiB of stack (`kPeStackReserve`), matching the Linux
    default: the AOT runtime has no call-depth guard, so the recursion a native
    binary reaches is bounded only by the OS stack, and the 1 MiB Windows
    default killed a program Linux ran. Covered by `tests/pe_test.cpp`
    (structure and, on Windows, execution) and the same `oskel.build_binary*`
    CTest cases Linux runs (`tests/build_binary.cmake` builds the host's target,
    so the whole fixture list exercises the PE on Windows too); the stack
    reserve is guarded by `tests/native_build_deep_recursion.oskl`
    (`oskel.build_binary_deep_recursion`).
  - The AOT parity gate. `tests/build_binary.cmake` builds a fixture with
    `oskel build` and runs both engines, comparing stdout and exit code; the
    fixtures it drives come from `oskel_aot_parity_fixtures` in
    `CMakeLists.txt` rather than one `add_test` per script. Every `tests/*.oskl`
    script that compiles is on that list, so a construct the backend diverges on
    fails the suite instead of shipping. A sweep of the scripts the list did not
    name found three that no test covered: `44_range_length` (the AOT `len`
    builtin took the exclusive branch straight to the result and skipped the
    saturation `.length` already had, so `len(huge)` read `-2`), `58_classes` and
    `61_class_field_typo` (the class-field error was a fixed "class instance has
    no such field" where the VM words `class '<Type>' has no field '<name>'`).
    The thirteen scripts that stay off the list are named in `docs/BACKLOG.md`
    §19 #1. The one that is a *behaviour* difference rather than a missing host
    is `23_pcall`: `pcall(() => missingName)` raises at run time in the VM and is
    a compile error in the AOT backend, which is the deliberate static check --
    a read of a never-assigned global is what a typo looks like.
  - **7f** (done) — FFI in the AOT backend. An `extern "C"` symbol (and a
    `native fn`) is a host binding, and a freestanding image -- the default,
    which stays self-contained (`ldd` reports "not a dynamic executable") --
    cannot resolve it: the lowerer reports `extern "C" symbol 'X' cannot be
    resolved by the AOT backend` (exit 65, no image written), while an *unused*
    declaration is harmless (7f.1). The `hosted` link mode is what makes FFI
    work: the emitter writes the target's own object (ELF `ET_REL`, Mach-O
    `MH_OBJECT`, COFF) and the host C compiler closes it, so the symbol
    resolves to the real C function. Slices 7f.1 through 7f.16 land the whole
    vocabulary: scalars (integer, `float`/`double`, `bool`), `cstring`/`ptr`, a
    struct by value in both ABI classes (register and class MEMORY, with the
    `sret` shift), a callback (including a struct parameter and a struct
    return), a C variadic with a mixed fixed prefix, and the same surface on
    Microsoft x64, including a callback (7f.15); callback stubs share a page
    of fixed slots (7f.16). The one shape left unimplemented -- a struct in the
    *fixed prefix* of a variadic -- is rejected by both engines with a
    dedicated message, never mis-compiled (7f.14).
    - **7f.1** (done) — tolerance of an unused host declaration plus the first
      curated stub. A `native fn`/`extern "C"` declaration binds a name to the
      host function the host registered; the compiler emits one read of the name
      for the declaration itself, so the lowerer counts reads against
      declarations and treats only a *used* binding as a failure. This fixes the
      original gap: `import std.math` declares ten `native fn` (`pow`, `sin`,
      ...), and the build no longer fails when the program calls none of them
      (only the pure Oskel `abs`/`min`/`max`/`clamp`). A used declaration
      without a stub is a real limitation, so it fails with a dedicated message
      (`native fn 'X' cannot be resolved by the AOT backend (PHASE 7f)`), while
      `var x = x;` keeps the generic unassigned-global error. `sqrt` joins the
      exact math builtins PHASE 7c.5b.3 already provides (`floor`, `ceil`,
      `round`): `sqrtsd` is correctly rounded, so the hardware result and the
      hosted `std::sqrt` agree bit for bit. This slice tightens that stub to the
      hosted semantics (a NaN operand is not "negative", and the arity message
      matches `sqrt() expects 1 argument, got N`). The libm primitives
      (`exp`, `log`, `pow`, `sin`, `cos`, `tan`) resolve from the embedded musl
      ports PHASE 7c.5b.4 adds, so a program that calls them now builds; a
      `native fn` still without a stub (for example `clock`) is rejected instead
      of compiling to a binary that disagrees with the VM.
      `tests/native_build_math.oskl` and `tests/native_build_math_pure.oskl`
      build and agree with the VM; `tests/native_build_native_error.oskl`
      pins the rejection. The fixture declares `getpid` rather than `clock`:
      `clock` became an AOT builtin (BACKLOG §6 item 25), so it no longer
      exercises a stub-less binding.
    - **7f.2** (done) — a qualified access to a module's native export is a use
      too, and a qualified *call* is checked at compile time. `std.math.pow(...)`
      reads the module table with `GETTABLE`, not `GETGLOBAL`, so the lowerer
      never saw the use: a program that called a host binding through its
      namespace compiled to a binary that faulted at run time (`cannot call a
      non-function value`) instead of failing the build. The compiler now
      propagates each public native export's *signature* on the `ImportedModule`
      (`nativeSigs`), records the qualified access when it emits the member read,
      and resolves it once the chunk is compiled — deferred, because a hoisted
      function is compiled before the `import` statement that loads the module.
      Resolution both records the use for the AOT backend (so the rejection
      matches the direct form) and checks a call site against the export's
      signature, so `std.math.pow(2.0)` fails at compile time with `'std.math.pow'
      expects 2 arguments, got 1`, exactly like `pow(2.0)`. Propagating the
      signature (not just the name) is what makes the qualified and direct forms
      agree; before, `tests/modules/hostmath.oskl` declared `sqrt` as `float` and
      was called with a `double`, a mismatch the qualified form silently
      accepted. The argument types are captured at the call site, not at flush
      time: a local that shadows a global is gone by then, and inferring late
      resolved it to the global. Covered by
      `tests/native_build_qualified_error.oskl` (the build rejection; the
      `std.math` libm surface resolves from the embedded musl ports and `clock`
      is an AOT builtin since BACKLOG §6 item 25, so the rejection is exercised
      with `modules.hostclock.getpid`, a libc call with no stub),
      `tests/errors/native_qualified_arity.oskl` and
      `tests/errors/native_qualified_arg_type.oskl` (the compile-time checks).
    - **7f.3** (done) — the two link modes as a CLI concept. The AOT backend
      gains `LinkMode` (`include/native/target.h`): `Freestanding`, the default,
      is the self-contained image every target already emits; `Hosted` is the
      mode that will link against the host C library so an `extern "C"` symbol
      resolves to the real C function. The mode is a deployment choice, never
      language syntax: the same source compiles in either mode and the choice
      lives on the command line (`oskel build --mode freestanding|hosted`,
      default `freestanding`). `isSupportedLinkMode`/`requireSupportedLinkMode`
      pin the (target, mode) matrix — freestanding for Linux, Windows and bare
      metal, hosted for Linux, Windows and macOS x86-64 (macOS has no
      freestanding image) — so an unsupported pair is reported instead of
      emitting bytes. This slice changes no code path for freestanding: the
      emitted binary is byte for byte identical to before. Covered by
      `tests/build_mode.cmake`.
    - **7f.4** (done) — the hosted image: a relocatable object plus a link
      against libc. The emitter gains external references (`ExternalRef` in
      `include/native/codegen.h`): `callExternal` emits `call rel32` to an
      undefined symbol and records the displacement slot, and `leaRipExternal`
      does the same for an address; `exportSymbol` records a defined symbol
      (the program's `main`). `src/frontend/native/object.cpp` wraps the code
      buffer in the target's container: ELF64 `ET_REL` on Linux (`.text`,
      `.rodata`, `.rela.text` with `R_X86_64_PLT32` for a call and
      `R_X86_64_PC32` for an address, both addend `-4`), Mach-O `MH_OBJECT` on
      macOS (`__text`/`__const`, `X86_64_RELOC_BRANCH`/`X86_64_RELOC_SIGNED`,
      `LC_SYMTAB`, underscore-prefixed names) and COFF
      `IMAGE_FILE_MACHINE_AMD64` on Windows (`.text`/`.rdata`,
      `IMAGE_REL_AMD64_REL32`, an 18-byte symbol table and its string table).
      `emitHostedRuntime` (`src/frontend/native/entry.cpp`) binds the same entry
      handles the runtime already references but reaches the system through the
      host C library (`write`/`exit`/`malloc` on Linux and macOS,
      `_write`/`exit`/`malloc` plus `_open`/`_read`/`_close` and
      `GetTickCount64` on Windows) instead of a raw syscall, and exports the
      program entry as the C `main` the C runtime calls — the lowering's `main`
      already has the `int main(void)` shape, so no thunk is needed. `oskel
      build --mode hosted` writes the object beside the output and links it with
      the host C compiler (`$CC`, otherwise the first available host compiler:
      `cc`, `clang`, `gcc` on POSIX and `clang-cl`, `cl`, `clang`, `gcc`, `cc`
      on Windows; `-no-pie -lm` on Linux, `-arch x86_64 -lm` on macOS,
      `cl /Fe:...` on Windows), removing the temporary object either way. The freestanding path is untouched and its
      binary is byte for byte identical; a hosted binary agrees with the
      development VM byte for byte. Covered by `tests/object_test.cpp` (all
      three containers) and `tests/build_mode.cmake` (the hosted build runs and
      is dynamically linked). General `extern "C"` marshalling is 7f.5.
    - **7f.5** (done) — scalar `extern "C"` resolution in the hosted backend.
      With the object emitter and the hosted link in place, an `extern "C"`
      symbol can now resolve through the system linker instead of failing the
      build. The lowerer narrows each declaration to an `AotExternThunk`
      (`include/native/runtime.h`): one `ffi::ParamClass` per parameter and one
      `ffi::ReturnClass`, i.e. the register-level shape only, so the runtime
      never reaches into the compiler's FFI type tables. Only a *scalar*
      signature is narrowed (an integer/bool/float/double parameter or return);
      a `ptr`/`cstring`, a struct, a callback or a C variadic is left out and
      keeps the build rejection, because the thunk's register marshalling cannot
      express it. `collectExternThunks` builds the list in the hosted mode and
      seeds each thunk into the symbol's global slot as an `AotClosure`, exactly
      like a builtin, so a `CALL` reaches it through the ordinary `oskel_call`
      path. The thunk itself (`emitExternThunk`, `src/frontend/native/runtime.cpp`) has
      the lowering's own function shape and reproduces the hosted
      `ffi_marshal.h` conversions: a bool is 0/1, an integer is the payload, a
      number is truncated toward zero for an integer parameter and widened for a
      `double`; the result is boxed, an integer normalized to its declared width
      (a C `int` leaves the upper half of `rax` undefined, so a `shl`/`sar`
      pair — the new `sarImm8` — re-extends it). The C symbol is called through
      a `callExternal` relocation the linker resolves. The freestanding path is
      untouched: it passes no thunks, so an `extern "C"` use still fails the
      build and its image is byte for byte identical. Fixing this slice also
      surfaced two latent bugs: `cvttsd2si` swapped the REX `R`/`B` bits (only
      reachable from an r8-r15 destination or an xmm8-15 source, which no prior
      caller used), and the hosted float/double printer restored `rsp` before
      the write, leaving the text buffer in the dead zone where libc's `write`
      clobbered it (the first `print` of a double came out as NUL bytes). The
      printer now keeps its frame allocated across the write in the hosted mode
      only, so the freestanding image stays byte-identical. Covered by
      `tests/build_hosted_extern.cmake` and `tests/native_build_extern_hosted.oskl`
      (a program calling `abs`/`labs`/`getpid`/`fabs`/`fmod`, built hosted and
      checked against the VM), and `tests/codegen_test.cpp` pins the extended
      `cvttsd2si` encodings. A `ptr`/`cstring` parameter or return, a struct, a
      callback and a C variadic remain 7f work.
    - **7f.6** (done) — `cstring`/`ptr` parameters and a `cstring` return in the
      hosted backend. The scalar thunk of 7f.5 is extended to the pointer
      register class, so a program can pass text to a C function and read text
      back. A `cstring`/`ptr` *parameter* travels in a general-purpose register
      as a machine address: `nil` marshals to C's NULL (0) and a Oskel string is
      copied into a fresh, NUL-terminated arena block whose address is passed,
      because an `AotString` is a length word followed by the bytes and is
      *not* NUL-terminated — exactly the `const char *` a C callee dereferences.
      Marshalling a pointer argument calls `alloc` and `rep movsb`, which
      clobber the integer argument registers, so every integer argument is now
      staged in a small stack frame and loaded into its register only just
      before the call (the SSE arguments are written directly, since nothing
      clobbers an xmm register). A `cstring` *return* comes back in `rax`: NULL
      becomes `nil`, otherwise the bytes are scanned to the NUL (with the hosted
      engine's 16 MiB cap, `src/runtime/ffi.cpp`) and copied into an arena block
      that also holds an `AotPtr` header and the terminator, which the thunk
      returns as a `Ptr` of kind `CString` — the same handle `cstring(text)`
      builds. That is what the VM returns for a `const char *`, so `type()` says
      `"cstring"`, equality is handle identity (never text) and `+` rejects the
      value, all matching the development engine (BACKLOG §6 item 23, closed).
      The parameter side accepts a `Ptr` as well as a `Str`: a handle already
      owns NUL-terminated bytes, so it crosses as its own address with no copy,
      which is how a `cstring` returned by one C function is fed to another. A
      `cstring` field of a returned struct is boxed the same way. No thunk is
      emitted in freestanding mode, so its image stays byte for byte identical.
      An opaque
      `ptr` *return* is still rejected: the AOT runtime has no representation
      for a handle it must never dereference. A struct, a callback and a C
      variadic remain 7f work. Covered by
      `tests/native_build_extern_hosted.oskl`, extended with
      `strlen`/`strcmp`/`strncmp` (a pointer then a `size_t`, exercising the
      staging order) and `strchr` (a `cstring` return, including the NULL
      no-match case), built hosted and checked against the VM.
    - **7f.8** (done) — C callbacks in the hosted backend. A parameter typed
      `fn(P...): R` is no longer left out: `oskel_callback_create` allocates a
      32-byte context (the closure, the Oskel global base and a pointer to a
      shared arena-state block) and a private `mmap` page holding
      `movabs r10, context; movabs r11, body; jmp r11`, so the C callee receives
      a real function pointer. The body saves the C arguments, boxes a
      `ptr`/`cstring` into a handle, calls the closure through `oskel_call`, and
      converts the result to the callback's C return class
      (int/bool/float/double/cstring/ptr). A C caller expects r13/r14/r15
      preserved, but they are the Oskel arena cursor/end and global base: the
      body saves the C values, loads the Oskel ones from the shared state, runs
      the closure, parks the advanced cursor/end back, and restores the C
      values. Every extern thunk in a program with a callback publishes the
      current cursor/end before the call and reloads it afterwards, and the root
      epilogue publishes the final state, so a callback C stores for a later
      call (`atexit`, a setter/invoker pair) resumes from the program's current
      arena. Stubs are pooled (7f.16): a page holds eight 512-byte slots, and
      it is mapped read+write only while a slot is copied, then `mprotect`ed to
      read+execute (W^X); it is never W+X. The page is process-lifetime: C may
      store the pointer, so freeing it when the extern call returns would break
      a stored callback. The development engine now follows the same contract:
      `Runtime` retains each `CallbackObj` and the CLI's `VM` lives until the
      process exits, so a stored callback and an `atexit` handler work on both
      engines (item 27). A C variadic is lowered separately (7f.10), and a
      struct *parameter* is supported on both engines since 7f.13. Covered by
      `tests/native_build_extern_callback.oskl` (`qsort`,
      VM parity), `tests/native_build_extern_callback_stored.oskl`,
      `..._exit.oskl` (an `atexit` handler after the chunk returns),
      `..._wx.oskl` (the stub page is not W+X), `..._many_args.oskl`,
      `..._returns.oskl` and `..._struct.oskl` (the last three with helpers;
      stored, exit and struct also run the VM preloaded),
      `tests/native_build_extern_callback_struct_param.oskl` (struct parameters
      in every System V class) and
      `tests/native_build_extern_callback_nested_struct.oskl` (a nested struct
      parameter and return).
    - **7f.9** (done) — hosted mode on Windows and macOS. The hosted object and
      link were Linux-only because both halves named the platform: the emitter
      always wrote ELF64 and the linker command always drove a POSIX `cc`. The
      container now follows the target: Mach-O `MH_OBJECT` for
      `x86_64-macos-sysv` (one `LC_SEGMENT_64` with `__text`/`__const`,
      `LC_BUILD_VERSION` for macOS 10.15, `LC_SYMTAB`, pcrel
      `X86_64_RELOC_BRANCH`/`X86_64_RELOC_SIGNED` and the leading-underscore
      names the Mach-O ABI expects) and COFF `IMAGE_FILE_MACHINE_AMD64` for
      `x86_64-windows-win64` (`.text`/`.rdata`, `IMAGE_REL_AMD64_REL32`, an
      18-byte symbol table with a string table). `oskel build --mode hosted`
      picks the link line per target: `cc -no-pie -lm` on Linux,
      `cc -arch x86_64 -lm` on macOS (so an arm64 host can cross-link the
      x86-64 object) and `cl /MT /Fe:... /link /SUBSYSTEM:CONSOLE` on Windows.
      `$CC` overrides the compiler on all three; without it the link probes
      `cc`/`clang`/`gcc` on POSIX and `clang-cl`/`cl`/`clang`/`gcc`/`cc` on
      Windows instead of assuming one. The Windows object is
      not produced by `cl`, so it carries no `.drectve` asking for the CRT; the
      link names `libcmt.lib`, `libucrt.lib`, `libvcruntime.lib` and
      `kernel32.lib` explicitly, or every runtime symbol stays unresolved.
      When `$CC` is a wrapper (the Windows test drives `cl` through a
      `vcvarsall.bat` batch file), the file name says nothing about the command
      line, so `$OSKEL_CC_KIND=msvc` (or `posix`) names the dialect explicitly.
      macOS has no freestanding image, so `runBuildCommand` defaults its mode
      to `hosted` when the target is macOS and the user did not pass `--mode`;
      `oskelp build` therefore works there without an extra flag. The Windows
      entry prelude is separate (`emitWindowsHostedRuntime`) because the
      Microsoft x64 ABI uses rcx/rdx/r8/r9 plus 32 bytes of shadow space and
      the UCRT spells the file functions `_open`/`_read`/`_write`/`_close`;
      `time(NULL)` is the wall clock and `GetTickCount64` the monotonic
      counter. `main` moves the CRT's `(argc, argv)` from rcx/rdx to rdi/rsi
      before the chunk, so `args()` works there too. The extern thunk takes the
      ABI as a parameter: four integer and four SSE registers, shadow space,
      stack arguments from offset 32, and a fifth SSE value spilled to the
      outgoing stack area. The scalar, `cstring`, `ptr`, C variadic and struct
      classes are supported on Windows: a struct is passed and returned by
      reference unless it is 1/2/4/8 bytes, which travels in one integer
      register (and `rax` on return); a callback is lowered by the Microsoft
      x64 closure stub (7f.15), and the C variadic is lowered positionally
      (7f.10). macOS uses
      System V, so it shares the existing thunk unchanged. Two Windows details
      are easy to miss: the UCRT opens stdout and stderr in text mode, so
      `oskel_init_arena` calls `_setmode(1/2, _O_BINARY)` before the first
      write -- otherwise every `\n` becomes `\r\n` and the binary disagrees
      with the VM -- and CTest does not inherit the environment `vcvarsall.bat`
      sets, so the test runner reaches `cl` through a generated batch wrapper
      that calls it first (without `LIB`, the link cannot find `libcmt.lib`
      even when `cl` is on `PATH`). The wrapper is derived from
      `CMAKE_C_COMPILER`, falling back to `CMAKE_CXX_COMPILER` when C is not
      enabled; the Visual Studio generator in the artifacts workflow leaves
      the former empty.
      Covered by `tests/object_test.cpp` (all three containers),
      `tests/build_mode.cmake` on Linux, Windows and macOS (the macOS arm64
      runner builds the x86-64 image but skips running it, and checks
      `otool -L` for libSystem), and
      `tests/native_build_extern_hosted_windows.oskl` on Windows.
    - **7f.10** (done) — C variadics on the hosted backend, Windows included.
      System V continues the independent GPR/SSE counters after the fixed
      prefix. Win64 assigns registers by **argument position**, not by class:
      a fixed `double` at position one is xmm1 (not xmm0), and the same rule
      picks the tail registers from `arity` onward. A floating value in a
      register position is duplicated in the integer register of the same
      position (the Microsoft varargs rule), and every position from four
      onward travels on the stack. The fixed frame of a Win64 variadic thunk
      carries no outgoing area; the thunk reserves it at run time as
      `32 + 8*fixedStackCount + 8*stackSlots + 8*tailCount` bytes (aligned to
      16), so the shadow space, the fixed stack arguments and the variable tail
      are one contiguous area and the staging slots sit above it. `%al` counts
      the vector registers actually used. A non-variadic Win64 thunk keeps the
      shadow space plus its fixed stack arguments in the frame, and its
      `gprUsed` mask loads only the integer registers an argument actually
      occupies. The mixed `ldexp`/`modf`/`remquo` calls in
      `tests/native_build_extern_hosted_windows.oskl` pin the positional fixed
      rule. `tests/native_build_extern_variadic.oskl` runs on Windows (AOT-only,
      because the development VM has no libffi variadic path there) and on
      macOS (built and linked on every host, run only on x86-64).
      `tests/native_build_extern_variadic_mixed.oskl` with
      `tests/hosted/variadic_mixed_helper.c` pins a mixed fixed prefix on Linux
      and Windows. The development engine's own variadic path still needs
      libffi plus System V; the AOT destination accepts the declaration through
      `kAotAbiCapabilities`, independent of how the engine was built.
    - **7f.11** (done) — a callback returning a struct by value in the AOT
      backend. The body rebuilds the returned map into the C bytes with
      `oskel_member_get` and loads the System V eightbytes into
      `rax`/`rdx`/`xmm0`/`xmm1`; a class-MEMORY return copies the bytes through
      the hidden `sret` pointer and shifts every declared parameter one integer
      register along. The frame keeps the returned map value, the C buffer, the
      `sret` pointer and the parked closure context disjoint. A non-map result
      and a missing field fail with the VM's wording. Covered by
      `tests/native_build_extern_callback_struct.oskl` (8-byte INTEGER,
      INTEGER+SSE and 24-byte MEMORY, VM and hosted compared).
    - **7f.12** (done) — `std.clib`, the C error surface, and the first host
      requirement recorded from a *plain* libc binding. `errno` is
      `#define errno (*__errno_location ())`, so it is not a symbol: no
      `extern "C"` declaration can reach it and `bindgen` (which reads
      declarations and macros, not the `(*f ())` idiom) has nothing to emit.
      The module declares `__errno_location`, `strerror` and `memcpy` and moves
      the four bytes of the slot through a `buffer(4)`, because `loadByte` and
      `storeByte` take a `cstring` or a `buffer` and never an opaque `ptr`.
      `errno()`, `setErrno()` (the direction a callback needs), `errorText()`
      (copies the static `strerror` buffer into an Oskel string) and the Linux
      `E*` constants. The accessor is per C library (`__error` on macOS,
      `_errno` on Windows) and an unused declaration is still a relocation, so
      the module is a recorded host requirement (`kOskcNeedsClib`, read from
      the import like `std.internal.net`): `--mode freestanding`, WebAssembly,
      macOS and Windows each refuse by name with exit 65 instead of whichever
      libc symbol the lowerer reaches first
      (`oskel.build_clib_{freestanding,wasm,macos,windows}_error`).
      `tests/native_build_clib.oskl` runs on the VM and as a hosted Linux
      image and compares the two byte for byte (`oskel.build_clib_hosted`).
      BACKLOG item 41 keeps the macOS/Windows modules open.
    - **7f.13** (done) — a callback taking a struct by value. The parameter
      spec carries the resolved fields, so the VM and the AOT body rebuild the
      map from the C eightbytes or the incoming stack area; `bindgen` emits the
      callback instead of skipping it. Covered by
      `tests/native_build_extern_callback_struct_param.oskl` (INTEGER,
      INTEGER+SSE, MEMORY and a `cstring` field, VM and hosted compared).
    - **7f.14** (done) — the variadic surface is closed and the one shape it
      cannot carry is pinned. A struct (or a callback) in the *fixed prefix* of
      a C variadic is rejected by `validateSignature` with `a variadic
      'extern "C"' function takes only scalar parameters before the '...'`, on
      the VM and on `oskel build` alike, because the check runs in the compiler
      against the destination ABI. Both marshallers place the prefix from
      scalars and walk only the tail, so supporting it means the eightbyte
      classification in two places (the VM's descriptor stub and the AOT thunk's
      prefix writer), and no C library in the standard library takes that shape:
      a printf-style API takes scalars. `tests/errors/variadic_struct_prefix.oskl`
      pins the refusal, so the gap can never become a mis-compiled call, and
      BACKLOG §6 item 45 records it. The clause that follows the function name
      belongs to the host, because the VM marshals with this build's ABI: an
      ABI without struct-by-value (arm64) reports that limitation first, so the
      fixture pins `function 'printf_like':` and
      `oskel.build_variadic_struct_prefix_error` pins the exact variadic
      wording against the x86-64 AOT ABI on every host.
    - **7f.15** (done) — callbacks on Windows and Intel macOS. The Microsoft
      x64 body saves the four integer and four SSE argument registers, reads a
      struct return's hidden `sret` pointer from `rcx`, passes a 1/2/4/8-byte
      struct in one GPR and a larger one by reference, and reserves the 32-byte
      shadow space. An extern thunk whose own return is by-reference shifts a
      callback argument past the `sret` slot. The POSIX body maps its page with
      `MAP_ANON` on macOS instead of Linux's `MAP_ANONYMOUS`. `capabilitiesForAbi`
      and `targetAbiCapabilities` advertise the full surface on Win64, and
      `bindgen` emits callbacks for `--target llp64`. The callback fixtures run
      on Linux, Windows and Intel macOS; on an arm64 macOS host the helper is
      cross-compiled for x86-64 and the run is skipped. Covered by
      `tests/native_build_extern_callback*.oskl` under Wine on Windows and by
      the same fixtures on Intel macOS.
    - **7f.16** (done) — pooled callback stubs. A registration no longer maps
      a private page: the shared callback state block points at a page of eight
      512-byte slots, and each registration copies its closure stub into the
      next slot. The page is writable only while that slot is copied and
      executable again immediately afterwards, so the W^X invariant holds; a
      full page is kept (C may already store its callbacks) and a fresh one is
      mapped for the next registration. The VM's `CallbackStubPool` and the
      AOT `oskel_callback_create` share the 512-byte slot constant from
      `include/ffi_types.h`. `tests/native_build_extern_callback_pool.oskl`
      registers twelve callbacks, asserts they occupy at most two pages, and invokes
      the first and last after both pages have been made executable.
- **7f.17** (done) — `std.clib` on macOS and Windows, through the
      `cErrno()`/`cSetErrno()` builtins. 7f.12 recorded the module as a host
      requirement *because* the accessor is a per-C-library spelling and an
      unused `extern "C"` declaration is still a relocation, so the module
      declared `__errno_location` and refused macOS and Windows by name. The
      accessor is now the compiler's job: the two builtins read and write the
      per-thread error slot, and each backend binds the name the target's C
      library uses -- `__errno_location` on glibc and musl, `__error` on macOS,
      `_errno` on the UCRT -- with the same OS switch the hosted link already
      carries. `std/clib.oskl` is a thin wrapper (`_cErrno()`/`_cSetErrno()`
      captured at load, so a program-level global of the same name cannot
      shadow the builtin inside the module), the `buffer(4)`/`memcpy`
      marshalling is gone, and the Linux-only refusals in `clibSupportError`
      are gone with it; freestanding and WebAssembly still refuse, because
      there is no C library to ask. `oskel.build_clib_hosted` moved outside the
      x86-64 guard so the macOS image runs there too (an arm64 host links it
      and skips the run), and the fixture now uses `fopen`/`strlen`, which
      every hosted destination exports, instead of the POSIX `open`/`close`.
  - **7g** (done) — bare-metal x86-64 (multiboot). A third target,
    `x86_64-freestanding-sysv` (`oskel build --target
    x86_64-freestanding-sysv`), emits a multiboot 1 kernel that a boot loader
    (QEMU `-kernel`, GRUB, Limine) loads at 1 MiB and enters in 32-bit
    protected mode. Because the CPU starts in 32-bit mode with paging off and
    multiboot leaves a *32-bit* code descriptor in the GDT, the image begins
    with a small hand-assembled 32-bit trampoline (`src/frontend/native/bare_metal.cpp`,
    `include/native/bare_metal.h`): it builds an identity page table with 2 MiB
    huge pages, turns on PAE and long mode (and, in CR4, `OSFXSR` and
    `OSXMMEXCPT`, without which the first SSE instruction the float path emits
    is a `#UD` that, with no IDT installed yet, escalated to a triple fault),
    installs its own
    GDT with a 64-bit code segment and far-jumps into the shared 64-bit
    runtime. From there the program is byte-for-byte the same machine code the
    Linux target emits; only the prelude differs, because a kernel has no
    system calls. `oskel_write` drives the 16550 UART at COM1 directly (the
    entry point first brings the chip up -- mask interrupts, load divisor 1,
    8N1, enable the FIFO -- so a real UART transmits, not just QEMU's; then
    polling the line-status register, `out dx, al`); `oskel_exit` masks
    interrupts, publishes the exit code on
    QEMU's `isa-debug-exit` port and spins in `hlt` (on real hardware the port
    write is ignored and the `hlt` loop is the end of the program); and
    `oskel_init_arena` points the bump allocator at a `.bss` region the loader
    zeroes instead of `mmap`. The entry point also installs an interrupt
    descriptor table (256 gates, one stub per vector) before running the
    program, so a CPU exception reaches a handler that prints `oskel: cpu
    exception 0xVV rip=0x...` over the serial port and halts. Without an IDT a
    `#UD` is a double fault and then a reset: the machine hangs with no trace,
    which is exactly how the missing `CR4.OSFXSR` (above) hid. The IDT backs
    two handlers: the *fault* handler above (every vector but the timer) and a
    *timer* handler for IRQ0 that acknowledges the 8259 PIC and returns with
    `iretq` -- a device interrupt must never be confused with a fault, so a
    `#PF` still halts with a trace. Before enabling interrupts the prelude
    remaps the 8259 PIC off the CPU's exception vectors onto 0x20-0x2F (the
    standard ICW1-ICW4 sequence), programs the 8254 PIT channel 0 in mode 3
    (divisor 11931, 100 Hz), unmasks only IRQ0 and masks the rest, and only
    then executes `sti` -- the last step before the program runs, so no
    interrupt arrives with the IDT or the PIC half-configured. The timer
    handler counts ticks in a `.bss` kernel-data page (added by this slice,
    which shifts the stack and the arena up by one page) and is silent on every
    tick: it acknowledges the PIC and `iretq`s. A per-tick print would
    interleave with the program's own output -- a normal program already spans
    at least one tick -- so the tick count is kernel state and the ceiling is
    the observable: after 500 ticks (five seconds) a program that never returned
    gets one `tick limit` line and the dedicated exit code 0x77. The handler
    saves and restores every register it touches (including `rbp`, since the
    interrupted code may use it as a frame pointer) and forces 16-byte stack
    alignment around the `call` into `oskel_write`, because an interrupt lands
    at an arbitrary instruction, not only at a call boundary. The ELF emitter
    produces an ELF32/i386 image with
    two `PT_LOAD` segments: the code at 1 MiB (R+X) and the `.bss` at 2 MiB
    (R+W, `p_filesz = 0`, `p_memsz` = page tables + kernel data + stack +
    arena). The
    lowering and the embedded runtime are shared with Linux unchanged. Verified
    in `tests/bare_metal_test.cpp`: the structural checks always run, and the
    end-to-end boot (real serial stdout and exit code under
    `qemu-system-x86_64 -kernel`) runs whenever QEMU is on `PATH`. The image is
    x86-64, but QEMU emulates it on any host, so the boot tests run on Linux,
    Windows and macOS alike -- the arm64 macOS image included; the harness picks
    its temp directory and exit-code decoding per platform. CI installs QEMU on
    every runner and sets `OSKEL_REQUIRE_QEMU`, which turns a missing binary
    into a test failure rather than a silent skip, so the boot path cannot
    disappear from the suite unnoticed; on a developer box without the variable
    the boot tests skip, and the structural checks still run. The
    `CodeGen` gained six single-opcode primitives (`cli`, `sti`, `hlt`,
    `iretq`, `out dx, al`, `in al, dx`) plus `test al, imm8`, each byte-checked
    in `tests/codegen_test.cpp`. A complete `oskelp` project,
    `examples/baremetal-hello`, exercises the target end to end: it reads the
    multiboot memory map, CPUID, the TSC and the CMOS RTC, waits for the PIT
    interrupt and prints a boot report over COM1; the
    `oskelp.example_baremetal` CTest builds it and boots it under QEMU when the
    emulator is available.
  - **7g.1** (done) — the `memSize()` builtin. It returns the machine's total
    physical memory in bytes as an `int`, the RAM analogue of `time()`. On the
    development VM it comes from the platform (`Platform::physicalMemory`:
    `sysconf(_SC_PHYS_PAGES)` on POSIX, `GlobalMemoryStatusEx` on Windows, and
    `0` for a platform with no view of the machine, so the value is never
    invented). The AOT backend implements it for the bare-metal target only:
    the multiboot header now sets flag bit 1 (`kMultibootFlagMemory`), the
    prelude captures the multiboot info pointer that the boot loader passes in
    `EBX`, and `oskel_mem_size` walks the memory map (`mmap_addr`/`mmap_length`)
    summing the entries of type 1 (available), with the older
    `mem_lower`/`mem_upper` fields as a fallback. On any hosted target the
    lowerer rejects a call with `memSize() is only available on the bare-metal
    target (x86_64-freestanding-sysv)` instead of emitting a binary that reads
    a nil handle -- but only when the name is the builtin, so a user binding
    (`var memSize = 5`) still shadows it exactly as it shadows `print`. Covered
    by `tests/bare_metal_test.cpp` (`test_multiboot_requests_memory`,
    `test_qemu_mem_size`, which boots `-m 256M` and asserts `255 MiB`),
    `tests/lower_test.cpp` (`testMemSizeTargetGate`) and `tests/vm_test.cpp`
    (`testMemSizeReadsThePlatform`).
  - **7g.2/7g.3** (done) — AOT runtime diagnostics. A generated binary reports
    `oskel: FILE:LINE:COL: <message>`, the VM's `stack trace:` block, and the
    source snippet with its caret. The default carries a PC → line/column side
    table (deduplicated rows in a read-only blob: 5-byte delta rows normally,
    6-byte when a column exceeds 255, and 8-byte absolute rows when a PC gap
    exceeds 65535) instead of storing the position before every instruction.
    Rows are emitted once per line plus every jump target and every
    raise-capable instruction, so pure same-line subexpressions do not inflate
    the table while the VM's exact error column and every call site survive. The fatal path scans the stack for the first return
    address inside the program and resolves it through the table;
    `--inline-source-positions` restores the old per-instruction stores.
    The default trace is reconstructed from the frame chain at fatal time: a
    function-range/name table maps each return address to its function, and a
    bounded 20-record buffer is filled with the ten outer frames and a ring of
    the innermost ten. A normal call therefore writes no trace state, and
    `pcall` cannot leave an abandoned record behind. The inline path keeps the
    older shadow stack. The snippet is opt-in with `--source-snippet`: it
    embeds the source text once, scans it at run time for the failing line and
    counts UTF-8 code points for the caret; `oskel build` reads the `.oskl`
    named by an `.oskc` image so the image build carries the same text.
    `--no-source-positions` leaves all of it out and keeps the frozen image
    byte for byte. Covered by `tests/aot_runtime_error.cmake` (position, full
    trace and full snippet against the VM, the default no-snippet report, plus
    table/inline image parity),
    `tests/native_build_stack_trace.oskl`,
    `tests/native_build_stack_trace_deep.oskl` and
    `tests/native_build_source_snippet.oskl` (multi-byte caret). Design:
    `docs/aot-diagnostics.md`.
- Deferred: per-instruction type annotations for fast paths without dynamic
  dispatch (bridge toward the speculative work in
  `docs/ARCHITECTURE_ANALYSIS.md`); other targets (macOS via libc or stubs;
  ARM64 bare metal).
- Afterwards, LuaJIT's JIT as a reference (see PHASE 8 below).
- **In the tree now**: the `Target` descriptor (`include/native/target.h`) and
  the x86-64 instruction emitter (`include/native/codegen.h`,
  `src/frontend/native/codegen.cpp`): labels with backpatching, `mov`/`lea`, integer
  ALU, shifts, compares, `setcc`/`movzx`, `jmp`/`jcc`, SSE2 float ops,
  `push`/`pop`, `call rel32`, `syscall` and `ret`, covered by the byte-exact
  tests in `tests/codegen_test.cpp` (the mmap/execution checks run on Linux
  x86-64 only). The 7b lowering (`include/native/lower.h`,
  `src/frontend/native/lower.cpp`) turned the runtime-free, integer-only opcodes into
  machine code, and 7c.1a replaced it with the boxed value model; both are
  tested by execution in `tests/lower_test.cpp`.
  7c.0 adds the freestanding substrate: the static ELF64 and PE32+ emitters,
  the arena, `PlatformFreestanding` (direct syscalls, no libc) and the
  `_start`/prelude, exercised end to end (a real generated binary is run) in
  `tests/freestanding_test.cpp`. 7c.1a adds the boxed value model
  (`include/native/value.h`) and the embedded runtime
  (`src/frontend/native/runtime.cpp`): a register is a 16-byte `AotValue` slot in a
  stack register file, and the integer/float arithmetic, bitwise/shift, unary,
  comparison and truthiness helpers plus the int/bool/nil printer are emitted
  as machine code into the program's own buffer. 7c.1b adds floats and doubles
  (`Double` tag, `oskel_arith`/`oskel_shift`/`oskel_pow`), with the int/float/double
  promotion of the hosted engine. 7c.2c.1 lowers calls: each proto becomes a
  machine function, `CALL` dispatches it through `oskel_call` and `CLOSURE`
  allocates an `AotClosure` with `oskel_closure`. 7c.2c.2 adds captured cells:
  a captured local lives in a shared arena cell, `oskel_cell_new` allocates it,
  `GETUPVAL`/`SETUPVAL` and nested `CLOSURE`s resolve through the frame's saved
  `self`, and `oskel_closure` reserves the capture slots the lowering fills.
  7c.2d seeds the `print`/`write`/`eprint` builtins as globals, so a compiled
  program can print. 7c.3 lowers collections: arrays and maps over arena
  headers, indexing/membership/`for-in` through the collection helpers and a
  recursive container printer. 7d wires the backend into the CLI: `oskel build
  <file.oskl> [-o <out>]` runs the whole pipeline (lex, parse, compile,
  `lowerToX64`, `buildStaticElf`) and writes a static executable, defaulting
  the output to the script's base name. The chunk's `processEntry` (`_start`)
  is handed to the emitter, so the binary runs and exits without libc. The
  command reports an unsupported target rather than emitting bytes for an ABI
  the backend cannot produce, and the emitted binary embeds only the runtime,
  never the compiler (DEVELOPMENT.md §3, the GraalVM pitfall).
  **The runtime's text follows the same rule.** `include/native/messages.h`
  owns the 143 sentences and fragments a runtime error is worded with, because
  the three engines must word the same failure identically (a `pcall` handler
  compares what it catches); `message_parity` fails when a quoted copy comes
  back into an engine. **The method vocabulary has one owner too.** `include/native/methods.h` lists
  the 60 `(name, owner, selector)` pairs an array, a map, a string and a range
  answer. The x86-64 backend derives its family gates and its `repr` display
  names from it, WebAssembly pins its own selector-numbered table to it with a
  `static_assert`, and `method_parity` reads the VM's four binders so the fourth
  engine cannot fall behind. A method body stays per engine -- only the set of
  names is shared, because a body is emitted code.
  **The layout has one owner.** `include/native/value.h` is the description of
  the boxed value and of every container header, and it now *derives* the
  offsets and sizes the emitters use (`offsetof`/`sizeof`) and pins them with
  `static_assert`s. The x86-64 lowering and runtime, the arm64 lowering and the
  WebAssembly backend read those names instead of writing `+ 8` or `* 16`;
  `src/core/value.h` does the same for the hosted `Value`, which is what the
  JIT's frame addresses as memory. The WebAssembly map header is the x86-64 one
  (seven words); that backend never builds the lazy hash index, so the two
  index words stay zero. Before this, the same layout was written by hand in
  five files and the WebAssembly map had already drifted to a five-word shape
  while calling itself shared.

### PHASE 8 — JIT for the development VM 🔶 in progress

A JIT for `oskel` only, never for `oskelc` (§6: the product is AOT; the JIT is a
development tool). It follows the Lua/LuaJIT model: the same bytecode the VM
interprets is compiled to native x86-64 for the hot path, and the interpreter
stays the fallback for everything else, so a program's result never depends on
whether the JIT ran. There is **no** inline caching, **no** superinstruction and
**no** runtime specialization (§6): the JIT lowers each opcode 1:1 with the
`include/native/codegen.h` emitter (the project's own, so §5.1 keeps its
zero-external-dependency rule; AsmJIT is not required).

The JIT runs on x86-64 Linux and macOS, which share the System V ABI it emits;
on any other host (Windows, arm64) `jitCompile` returns `nullptr` and the VM
interprets.

Slice 1 (done) is the smallest useful tier: a **leaf proto over the integer
subset**. A proto is compiled when its body only touches `nil`, `bool` and
`int` values, has no calls, no upvalues, no globals, no collections and no
child protos; `Jit::get` verifies that by a small type propagation over the
bytecode (`LOADK`, `MOVE`, `ADD`/`SUB`/`MUL`, the bitwise ops, `UNOP`,
`EQ`–`GTE`, `JMP`, `JMP_IF_FALSE`/`JMP_IF_TRUE`, `DECLLOCAL`, `GETLOCAL`,
`SETLOCAL`, `RETURN`, `HALT`) and rejects anything else, leaving it to the VM.
The generated code keeps the same `Value` layout as the interpreter (a tag
byte plus a 64-bit payload per slot), so the two engines share the value
representation and the differential test is exact. The VM runs it through
`VM::jitFor` at `CALL` and at `Runtime::call`, only when the JIT is enabled
(the CLI turns it on; `--no-jit` turns it off; `oskelc` never sees it) and only
when every argument is an integer and the arity matches, because the compiled
body reads integer slots only. The compiled body also keeps every scalar slot
in a physical CPU register instead of its 16-byte stack slot whenever the
dataflow proves the slot only ever holds `nil`/`bool`/`int`: the register holds
the raw payload and the tag is materialized only at the frame boundary, so a
tight integer loop does almost no memory traffic.

Slice 2 (done) adds a **compile-time optimizer** in front of the same emitter:
a constant propagation over the proto folds any subtree whose operands are
constants (`2 * 3` becomes `6`), and the emitter then applies a constant operand
as a machine immediate (`n + 7` is one `add`, `i * 2` is one `shl` via the
strength reduction, `x & -1` and `x * 1` disappear as identities), computes into
the destination register rather than copying operands through scratch, and turns
a branch on a constant condition into a taken or not-taken edge. A slot no
reachable read materializes loses its `LOADK`, so the constants a folded
expression leaves behind emit nothing. This is still 1:1 with the bytecode — the
optimizer rewrites *how* an opcode is emitted, never *how many* opcodes run, and
no new opcode, superinstruction or runtime specialization appears. A tight
integer loop is about 260x faster than the interpreter, within about 1.7x of a
hand-written `-O2` C++ loop.

Slice 3 (done) adds **compare-branch fusion**. A comparison whose boolean result
only feeds the conditional branch right after it no longer materializes the bool
(`cmp; setcc; movzx; mov; test; jcc`) and jumps straight off the flags
(`cmp; jcc`). A backward liveness pass proves the result dead past the branch and
that the branch is reached by fall-through alone, so the re-test the VM would
perform is never lost; a comparison whose result is reused afterwards stays
unfused and correct. The same loop drops to about 320x the interpreter, within
about 1.4x of the hand-written loop. The fusion rewrites *how* one opcode and its
branch are emitted; the bytecode still executes the same two opcodes, so the
contract below holds.

**What "1:1" means here.** The invariant is about the *bytecode*, not about the
native instruction count: the JIT never adds, removes or merges a bytecode
opcode, and a program's result never depends on which opcodes were compiled.
The optimizer is free to change how an opcode (or an adjacent opcode plus its
branch) is *emitted* — constant folding, strength reduction, compare-branch
fusion are all peephole rewrites of the emission, and none of them introduces a
superinstruction or a runtime specialization. This is why slice 3's fusion is
still within the rule: it emits one `cmp; jcc` where the interpreter would
execute an `EQ` then a `JMP_IF_FALSE`, but the two opcodes still run, and an
unfused comparison (one whose result is reused) stays correct.

Slice 4 (done) replaces the fixed per-slot register map with **web-based register
allocation and copy coalescing**. The emitter used to tie a slot to a register by
index (`R0` to the first pool register, `R1` to the second, ...), so a temporary
reused for two values forced a `mov` at each reuse and every `GETLOCAL`/
`SETLOCAL` copied between the temporary's register and the local's. The emitter
now resolves every read and write through a per-instruction allocation table
(`readReg[i][slot]`/`writeReg[i][slot]`), and `allocateRegisters` fills it: it
builds a *web* per slot (the definitions a single live use can observe, via
reaching definitions unioned over the live points), interferes webs that are live
at the same point, coalesces the copies that do not interfere (a `MOVE`, a local
copy, or an in-place `s = s + x`) after dropping the spurious interference edge
between a pure-copy web and its source, and colors the merged graph greedily over
the seven-register pool. A web the pool cannot cover keeps its 16-byte stack
slot, exactly like the old overflow path, so the code stays correct when the
register pressure exceeds the pool. A liveness pass that mirrors the emitter's
fold decisions also drops a definition no read observes (`deadDef`), which
removes the constant a folded expression left behind. The integer loop falls from
17 instructions to 9 (a hand-written `-O2` C++ loop is 7) and from 0.051s to
0.039s, within about 1.08x of the hand-written loop and about 420x the
interpreter. The allocation rewrites *where* a value lives, never *how many*
opcodes run, so it is still 1:1 with the bytecode.

Slice 5 (done) widens the scalar subset to **`float` and `double`**. A
parameter enters the body as the type its annotation declares (`float` and
`double`; an unannotated or otherwise annotated parameter keeps the integer
entry contract), and `VM::jitFor` only enters the compiled body when every
argument has that exact tag, so a widening call (`int` to `double`) stays
interpreted rather than being misread as bits. `ADD`/`SUB`/`MUL` and `DIV` lower
through `addsd`/`subsd`/`mulsd`/`divsd`, an integer operand widens with
`cvtsi2sd`, and a binary32 result is rounded back with `cvtsd2ss`/`cvtss2sd` so
`float` keeps Java's binary32 semantics. `DIV` is only accepted when the divisor
is a known non-zero constant, because the interpreter raises on a zero divisor
and the leaf body has no error path; integer division without two constants is
likewise left to the VM. Comparisons materialize a bool from `ucomisd` plus the
parity flag, reproducing the interpreter's NaN rules exactly (`<=`/`>=` are true
for an unordered pair, `==` false and `!=` true), and unary `-` flips the sign
bit of the stored binary64 payload. Constant propagation folds float arithmetic
and comparisons with the same promotion and rounding, `!` treats every number as
truthy, and compare-branch fusion is skipped for a float comparison because it
needs more than one condition code. No new opcode or runtime specialization is
involved: the same `ADD`/`DIV`/`EQ` bytecode runs, only its emission changes.

Slice 6 (done) adds the **tiering policy**. `VM::jitFor` no longer compiles on
the first eligible call: `Jit::getHot` counts the calls that match the proto's
parameter tags and keeps the first `kHotThreshold - 1` (three) on the
interpreter, then compiles once and runs every later call natively. The direct
`Jit::get` still compiles immediately, because tools and tests that call it have
already decided to compile; only the VM path is tiered. A proto outside the
subset is analyzed at the threshold, cached as a miss and never recompiled, and
the cache cap still evicts the oldest entry, cold or compiled. The first calls
are ordinary interpreter executions, so tiering cannot change a result; it only
avoids paying the compile cost for a function called once.

Slice 7 (done) lets the body **read a module-level global**. A hot loop whose
bound lives at module level (`const LIMIT = 20000000;` and `while (i < LIMIT)`
inside a function) used to keep the whole function interpreted, which cost two
orders of magnitude: the same loop with the bound declared inside the function
ran in 10 ms against 2.4 s. `collectGlobalKinds` walks the chunk tree and records
the kind of every global it writes with a scalar constant -- a `LOADK` of a
scalar immediately before the `SETGLOBAL`, and not a jump target, since control
could otherwise arrive with the register holding something else -- meeting two
different kinds to `Top`. A proto whose `GETGLOBAL` names a `Top` global stays
interpreted, so a global the program assigns a computed value (`counter =
counter + 1`) or that holds a string is never read by a compiled body. The
emitter stages each such global into a frame slot of its own on entry (the
pointer arrives in `rcx`, which the allocator also uses, so it is saved to a
slot before the argument lift), and `GETGLOBAL` becomes a slot copy. The VM looks
each name up on every call and compares the live value's tag with the kind the
body was compiled for; a mismatch (a later REPL chunk redefining the name) sends
the call to the interpreter, which is what keeps the compiled body from reading a
string's payload as an integer. The loop above now runs in 16 ms, and the
fixtures are `tests/jit_test.cpp`'s module-global block and
`vm_test.cpp::testJitGlobalKindChangeFallsBack`.

Slice 8 (done) teaches the body **integer `POW` with a constant, non-negative
exponent**. The interpreter's `intPow` is exponentiation by squaring over
unsigned 64-bit arithmetic, so the emitter unrolls the same sequence over the
exponent's bits (`x ** 2` is two `imul`s, `x ** 5` is four) and the low 64 bits
wrap identically. A negative exponent answers a double through `std::pow`, and
a variable exponent needs a loop the leaf body does not have, so both stay
interpreted, as does a float or double base. Constant propagation folds a power
whose base is constant too. The fixtures are `tests/jit_test.cpp`'s power block
and its three rejections.

Later slices widen the subset (strings, then the boxed value runtime, then calls
and guards), following LuaJIT as the reference. Everything stays 1:1 with the
bytecode in the sense above; the moment a design needs inline caching or
specialization, it is out of scope (§6).

### PHASE 9 — WebAssembly backend ✅

The same bytecode that the VM runs and the x86-64 backend compiles can also be
emitted as a `.wasm` module. This is a **new backend behind the existing
`Target` descriptor**, not a rewrite: `Target::wasm32()` is
`{Arch::Wasm32, Os::Freestanding, Abi::Wasm}`, `targetName()` already prints
`wasm32-freestanding-wasm`, and `oskel build --target wasm32-freestanding-wasm`
selects it. `isWasmTarget()` gates the dispatch in `src/frontend/cli.cpp`;
`isSupportedTarget()` stays x86-64-only on purpose, because
`requireSupportedTarget` guards the x86-64 emitter and would otherwise emit x86
bytes into a `.wasm` file.

The backend lives in `include/native/wasm.h` and
`src/frontend/native/wasm.cpp`. It shares the **value model** with the AOT
backend but none of its emission code:

- A small module builder writes the LEB128-encoded sections (type, import,
  function, table, memory, global, export, element, data, code).
- A `Runtime` emits a WASM helper per operation the x86-64 runtime implements
  in machine code: allocation, string formatting, `toStr`/`repr`, truthiness,
  iteration, type names, every binary/unary/comparison operator, `in`, member
  access, and the builtins. The helpers are ordinary WASM functions, so the
  engine validates and compiles them; there is no hand-written binary blob.
- Each Oskel register is a pair of WASM locals (an `i64` tag and an `i64`
  payload). The module memory holds the globals table (16 bytes per slot, at
  offset 0), the static string pool and the bump arena; a string is an 8-byte
  length followed by UTF-8 bytes, and a closure is a 40-byte block
  (`table slot`, arity, upvalue count, name address, flags) followed by one
  cell pointer per upvalue.
- Control flow is a `loop` + `br_table` dispatcher over basic blocks: the
  lowering splits each proto into blocks at jump targets and after terminators,
  keeps the program counter in a local, and branches back to the dispatcher.
  Calls go through one `call_indirect` type
  `(i32 args, i32 argc, i32 self) -> (i64, i64)`; the callee's table slot is
  read from its closure, so builtins and program functions share one table.
- The module imports `oskel.write(fd, ptr, len) -> i32`, `oskel.exit(code)`,
  `oskel.fail(ptr, len)`, `oskel.time() -> i64`, `oskel.clock() -> f64`,
  `oskel.memSize() -> i64`, `oskel.input(promptPtr, promptLen) -> i32`,
  `oskel.argc() -> i32`,
  `oskel.arg(index) -> i32`, `oskel.pcall(...) -> i32` and the six
  transcendental functions (`pow`, `sin`, `cos`, `tan`, `log`, `exp`). It
  exports `_start`, `memory`,
  `__oskel_invoke` (the host trampoline entry) and `__oskel_alloc` (a scratch
  allocator for a host that needs an iovec). `hosts/wasm/oskel_host.mjs` is the
  portable host; `tests/run_wasm.cjs` is the Node CLI and `hosts/wasm/wasi.mjs`
  maps the same surface onto `wasi_snapshot_preview1`.

Supported today (PHASE 9.1): `nil`/`bool`/`int`/`float`/`double`/`string`,
ranges, every operator (`+ - * / % ** & | ^ << >>`, unary `- ! ~`, prefix and
postfix `++`/`--`, the six comparisons, `in`),
`for`/`while`/`do`/`switch`/`break`/`continue`, globals,
locals, closures and upvalues (captured locals are boxed in cells), error
values with `message`/`code`, character indexing, arrays and maps (literals,
indexing with negative indices, assignment/append, `length`, `for ... in`
including the key/value form, `in`, structural `==`, array concatenation,
`str`/`repr`), slicing through `$slice` (arrays and UTF-8 strings, positive and
negative steps, Python clamping), variadic functions (`rest...` is packed into
an array), and the builtins `print`, `write`, `eprint`, `len`, `type`, `str`,
`$str`, `repr`, `int`, `float`, `double`, `bool`, `chr`, `ord`, `floor`,
`ceil`, `round`, `sqrt`, `assert`, `assertEq`, `panic`, `error`, `isError`,
`$isError`, `$nonNull`, `range`, `$range`, `$slice`, `time`, `clock`,
`memSize`, `exit`, `cstring`, `buffer`, `cstr`, `byteLen`, `loadByte`, `storeByte`,
`intToPtr`, `ptrToInt` and `free`. Every array method is bound as a
receiver-capturing closure:
`push`, `pop`, `shift`, `unshift`, `insert`, `removeAt`, `contains`, `indexOf`,
`clear`, `slice`, `concat`, `reversed`, `clone`, `sum`, `join`, `map`,
`filter`, `each`, `find`, `any`, `all`, `reduce`, `sort` and `sorted`. The
callback methods build an upward argument window and call back through the
dispatcher; `sort`/`sorted` use a stable insertion sort over a copy and commit
only on success. The map methods (`keys`, `values`, `entries`, `has`, `get`,
`set`, `delete`, `merge`, `clone`, `clear`) are bound the same way, over the
same `mapFind`/`mapSet`/`mapDelete`/`mapClear` runtime helpers as the index
operators. The string methods (`upper`, `lower`, `trim`, `trimStart`,
`trimEnd`, `split`, `lines`, `replace`, `replaceFirst`, `startsWith`,
`endsWith`, `contains`, `indexOf`, `substr`, `chars`, `repeat`, `reversed`,
`padStart`, `padEnd`) and the range methods (`toArray`, `contains`) are bound
the same way; a range's `.length` saturates at INT64_MAX. Pointer handles
(`cstring`, `buffer`, `cstr`, `byteLen`, `loadByte`, `storeByte`, `intToPtr`,
`ptrToInt`, `free`) use the `AotPtr` layout in linear memory
(`{kind, data, length, released}`); `type()` reports `cstring` for a CString
handle and `ptr` otherwise, `str`/`repr` render a `cstring` as its text and
every other handle as `<ptr>`, and `free` only marks the handle released
because the arena never reclaims. `tests/native_build_wasm_pointers.oskl`
covers the happy paths; the error paths are pinned by
`tests/native_build_wasm_errors.oskl` on the Node and WASI hosts. The
standard-library modules stay on the portable
primitive surface: `std/json`,
`std/datetime`, `std/collections`, `std/path`, `std/csv`, `std/hash`,
`std/uuid`, `std/url`, `std/cli`, `std/log`, `std/semver`, `std/toml`,
`std/terminal`, `std/mem`, `std/math` and `std/regex` build and agree with
the VM byte for byte; the host clock is what lets `std/datetime` read
`time()`/`clock()`.

Still open, and each reported rather than mis-compiled:

- The transcendental builtins (`pow`, `sin`, `cos`, `tan`, `log`, `exp`) are
  host imports, because WebAssembly has no transcendental instructions. The
  host's `Math` and the VM's libm both approximate, so the contract is "agrees
  to 1 ulp"; `tests/native_build_wasm_math_builtins.oskl` pins the exactly
  representable values and bounds the rest.
- `pcall` is a host trampoline: the builtin builds the argument window and calls
  `oskel.pcall`, whose host invokes the exported `__oskel_invoke` inside a
  `try`. A runtime error reaches the host through `oskel.fail`, so only the
  tried call is unwound and the module continues. `exit()` is not caught,
  exactly like the VM. `tests/native_build_wasm_pcall.oskl` covers the success
  path, nested calls, the strong sort guarantee and a deep unwind;
  `tests/native_build_wasm_pcall_fatal.oskl` pins the non-function error.
- `input` and `args` are host imports: `oskel.input` writes the prompt and
  returns a string block allocated through `__oskel_alloc` (0 at end of input,
  which the runtime maps to `nil`), and `oskel.argc`/`oskel.arg` build the
  vector `args()` returns. The Node CLI passes the same vector and stdin to the
  VM and the module; the WASI adapter reads lines with `fd_read`.
  `tests/native_build_wasm_input.oskl` and
  `tests/native_build_wasm_args.oskl` cover both hosts, including an argument
  with a space, an empty line and end of input.
- `memSize` is a host import: `oskel.memSize()` returns the total physical
  memory in bytes, or 0 when the host cannot see the machine (the WASI adapter
  reports 0). `tests/native_build_wasm_memsize.oskl` pins the type, the
  non-negative value and the zero-argument arity through `pcall`;
  `tests/native_build_wasm_memsize_host.oskl` pins the positive Node value.
- The runtime errors `pcall` makes observable are assembled at run time from
  `concat`, `fmtInt` and `typeName`, so they carry the VM's detail: a math
  argument of the wrong type reports `sin() expects a number argument, got
  'string'` (and the same shape for `floor`, `ceil`, `round`, `sqrt`, `pow`,
  `cos`, `tan`, `log` and `exp`), an out-of-range array index reports
  `array index <index> out of range (length <length>)`, and an unknown class
  field reports `class '<Type>' has no field '<name>'`.
  `tests/native_build_wasm_errors.oskl` pins the three families on the Node
  and WASI hosts. The pointer builtins are pinned there too: a wrong type
  reports `<fn>() expects <what>, got '<type>'`, an arity error carries the
  actual count, and a released handle is rejected by every reader. The generic
  `sBadArity` sentence is gone (PHASE 9.12): every builtin, bound method and
  user function reports `<fn>() expects <n> argument(s)[ or more], got <m>`,
  including `needBetween`'s "between L and H" form. `unshift` now requires
  exactly one argument, as the VM does, while `push` stays variadic;
  `error()`'s second argument reports `error() expects an integer code, got
  '<type>'`. A message that still uses a fixed sentence is the remaining
  per-message parity gap.
- The file builtins still have no WASM body.
- A builtin the backend does not bind is **seeded as a closure that raises a
  clear runtime error when called**, not left unseeded: a module that merely
  *declares* `native fn input` still builds, while a call to it reports the gap.
  The list of unbound names is the complement of `supportedBuiltins()` in
  `src/frontend/native/wasm.cpp`.
- A used `extern "C"` or `native fn` symbol with no builtin stub is a build
  error, the WASM counterpart of the AOT backend's message.
- `double` printing is the shortest round-trip form the VM emits. The WASM
  backend ports the x86-64 Dragon4 generator (`dtoa.cpp`): a static scratch
  block holds the `r`/`s`/`mp`/`mm`/`t` bignums, the digit buffer and the input
  fields; emitted helpers (`bnSetU64`, `bnSetU32`, `bnCopy`, `bnCmp`,
  `bnMulSmall`, `bnShl`, `bnSub`, `bnAdd`, `bnMulPow10`, `bnDivMod`) implement
  the arithmetic and `generate` fills `digits`, `nd` and `k`. `fmtDouble`
  formats from `nd`/`k` with the same fixed/scientific choice as the x86-64
  backend, including `-0`, subnormals and `e±NN`. `parseDoubleStr` combines the
  fraction into one `mantissa / scale` division and applies the exponent with
  one table multiply/divide. `tests/native_build_double_format.oskl` and
  `tests/native_build_math.oskl` pin it.

Testing: `tests/native_build_wasm.oskl` is compiled to a module and run under
Node by `tests/wasm_case.cmake` (CTest `oskel.build_wasm`), which compares its
output with the VM's byte for byte. The fixture covers the scalar core, arrays,
maps, slicing and variadics; `oskel.build_wasm_datetime`,
`oskel.build_wasm_collections`, `oskel.build_wasm_math` and
`oskel.build_wasm_double_format` add `std/datetime`, `std/collections`,
`std/math` and the full-range double formatter. `oskel.build_wasm_math_builtins`,
`oskel.build_wasm_pcall` and `oskel.build_wasm_pcall_fatal` pin the host math
imports and the `pcall` trampoline, and `oskel.build_wasm_wasi_host` /
`oskel.build_wasm_pcall_wasi` run the same modules through the WASI adapter.
The tests need Node and are skipped where it is absent.

- **7h** (done) — the declared types stop dying in the frontend. AOT and the JIT
  consume a `Bytecode`, never the AST, so an annotation erased at compile time
  was invisible to both: the JIT re-derives types with a dataflow pass and only
  reaches the leaf `nil`/`bool`/`int` subset, and the AOT backend had no type at
  all. `TypeDesc` (name, nullability, union alternatives) now rides on the proto
  as `paramTypes`/`returnType` and `.oskc` v4 writes it, so a backend can
  specialize on the contract the source declared. Three rules make it safe: the
  code is unchanged (the VM ignores the table, so parity is by construction), an
  empty name means *unknown*, never `any`, and the table is a **hint** a backend
  must still prove before specializing — a reassignment or an `any` can break an
  annotation at a point the checker does not see, and a mis-compiled binary is
  worse than a slow one. A variadic's last slot is left empty because it holds
  the packed `array`, not the declared element type.
  `bytecode_io_test.testDeclaredTypesRoundTrip` pins the four cases (plain,
  nullable, union, unannotated) and that a round trip preserves them. Annotated
  *locals* are the next slice: a slot is reused by sibling scopes with different
  types, so they need scope-aware slots rather than a `slot -> type` map
  (BACKLOG item 42).

  The same phase adds the first step of the model the language is heading to
  (strong typing, `any` as the only dynamic type): the signature rule, on by
  default. A user-written `fn` and lambda must spell out every parameter and
  return type, and the error names `any` as the escape.
  `Compiler::requireAnnotations` runs at the two AST sites rather than inside
  `compileFunctionProto`, because that function also builds the synthesized
  `$step`/factory protos of `async`, the `$class$*` builders and the lambda
  behind a class method, and none has a signature the author wrote; a lambda
  also has no `: ret` position in the grammar, so only its parameters are
  checked. Three things keep an old file compiling: the `// oskel: loose-types`
  marker in its leading comment block, `--loose-types` for one run, and
  `Compiler::setStrictTypes(false)` for a test. The marker is per file and the
  import path restores the importing file's answer around each module
  (the `StrictGuard` in `compileImport`), which is how `std` migrates one file
  at a time. A module's marker is read by
  `Compiler::sourceRequestsLooseTypes` from the first few lines only, and it
  must start the comment, so a fixture that merely mentions the marker cannot
  opt out by accident. `--strict-types` ignores the
  marker so CI can count what is left. `compiler_test.testStrictTypes*`,
  `oskel.errors.fn_missing_param_type`, `oskelc.strict_types` and
  `oskel.type_rule` pin the rejection, the escape and the precedence.
  Checklist (AGENTS.md): no new lexer token, AST node, parser rule or opcode --
  the change is a `Compiler` setting, the flags and two calls at the AST sites,
  so the opcode/ASM 1:1 rule and the VM are untouched.

### PHASE 10 — The project's own linker 🔶 in progress

The AOT backend had two ways to close an image: the freestanding emitter wrote
the whole ELF/PE itself, and the hosted mode handed a relocatable object to the
host C compiler. PHASE 10 replaces the second dependency with the project's own
linker. The core is `include/native/link.h` + `src/frontend/native/link.cpp`
(inside `oskel_frontend`, so `oskelc` and `oskelld` carry no interpreter), and
`src/oskelld.cpp` is the standalone entry point. The consolidated reference is
`docs/linker.md`.

- **10.1 (done) — hosted x86-64 Linux.** `oskelld <object.o> -o <out>` and
  `oskel build --mode hosted --linker own` close the object `--emit-object`
  writes. The image is a non-PIE `ET_EXEC` at `0x400000` with four `PT_LOAD`
  segments, `PT_INTERP` (`/lib64/ld-linux-x86-64.so.2`), a SysV `.hash`, a
  `.dynsym`/`.dynstr` of the undefined symbols, a standard PLT and `.got.plt`,
  and a `.dynamic` naming `libc.so.6` (plus `libm.so.6` when a symbol is only
  there, and one `DT_NEEDED` per `--link-lib`). Binding is eager
  (`DT_BIND_NOW` + `DT_FLAGS=DF_BIND_NOW`), so no resolver runs. The linker
  supplies the canonical `_start` (`xor ebp,ebp; ...; call *__libc_start_main`)
  so libc is initialised before the program's `malloc`. `R_X86_64_PLT32` goes to
  a PLT entry and `R_X86_64_PC32` to a `R_X86_64_GLOB_DAT` GOT slot.
- The symbol check is at link time, not at run time: the linker reads the
  `.dynsym` of `libc.so.6`, `libm.so.6` and every `--link-lib` library (found
  through `-L`, `LIBRARY_PATH`, `LD_LIBRARY_PATH` and the system defaults) and
  reports an undefined name with exit 65. A library's `DT_SONAME` becomes its
  `DT_NEEDED`, so `--link-lib SDL3` records `libSDL3.so.0`, not the dev symlink.
- `--emit-object` is the object half of the same feature: it writes the ET_REL
  instead of linking it, which is what `oskelld` consumes. It needs
  `--mode hosted`; the freestanding image is closed by the emitter and wasm has
  no object format here.
- The three entry points are one implementation: `oskel build --linker own`,
  `oskelc --linker own` and `oskelld` all call `linkHostedExecutable`, and
  `tests/build_hosted_own.cmake` compares their images byte for byte and against
  the VM. The output is deterministic (no timestamp, no build id).
- `--linker own` is opt-in and x86-64 only (Linux, Windows and macOS hosted);
  `host` stays the default. A change to the freestanding path must keep its
  bytes identical -- the linker only runs in the hosted mode.
- **10.2 (done) — multiple objects and `ar` archives.** `linkHostedExecutable`
  takes a list of `LinkInput`s, concatenates every object's `.text`/`.rodata`
  (16-byte aligned), builds one cross-object symbol table and resolves a
  relocation against a definition in any input. `linkRelocatable` performs the
  relocatable link (`ET_REL` + `ET_REL` → `ET_REL`): it preserves `.rela.text`
  and leaves undefined symbols undefined, so the result can be linked again.
  `oskelld a.o b.o libfoo.a -o out` accepts several inputs; a System V/GNU `ar`
  archive is scanned for the members that define a still-undefined symbol, and
  a member nobody references is not pulled in (a thin archive is rejected).
  `--link-object <file>` (repeatable) is the same capability through
  `oskel build`/`oskelc`, for both the own and the host linker; it requires
  `--mode hosted` and is mutually exclusive with `--emit-object` (use
  `oskelld -r` to combine objects).
- **10.2b (done) — `.data`/`.bss` and the remaining relocation shapes.**
  `parseObject` classifies every `.text*`/`.rodata*`/`.data*`/`.bss*` section
  (so GCC's `.text.unlikely`, `.rodata.str1.1` and `.data.rel.ro` merge into
  the right output section), loads `.data` and sizes `.bss` (NOBITS), and reads
  `.rela.data`/`.rela.rodata`. A relocation may name a `STT_SECTION` symbol,
  which is how a string literal or a pointer table refers to `.rodata`; the
  section offset and the addend are combined. Supported relocation types are
  `R_X86_64_64`, `R_X86_64_32`, `R_X86_64_32S`, `R_X86_64_PLT32`,
  `R_X86_64_PC32`, `R_X86_64_GOTPCREL`, `R_X86_64_GOTPCRELX` and
  `R_X86_64_REX_GOTPCRELX`; a GOTPCREL reference to a defined symbol gets a
  local GOT slot filled at link time, and one to an undefined symbol uses the
  dynamic GOT. `.data`/`.bss` join the RW `PT_LOAD` (`p_filesz` ends before
  `.bss`, `p_memsz` covers it), and `-r` preserves `.data`/`.bss` and
  `.rela.data`/`.rela.rodata`, mapping an input section symbol to the output
  section symbol and moving the object's section offset into the addend.
  `.tbss`/`.tdata`, `.init_array`/`.fini_array`, `.gcc_except_table` and
  `.eh_frame` stay ignored (TLS and the C++ runtime are not supported); a
  symbol defined there is reported by name.
- **10.3a (done) — Windows PE.** `linkWindowsExecutable`
  (`include/native/pe_link.h`, `src/frontend/native/pe_link.cpp`) parses COFF
  `IMAGE_FILE_MACHINE_AMD64` objects, merges `.text*`/`.rdata*`/`.data*`/
  `.bss*` (ignoring `.pdata`/`.xdata`/`.drectve`/`.debug$*`), resolves
  `REL32`/`ADDR64`/`ADDR32`/`ADDR32NB` and emits a non-PIE PE32+ image. The
  undefined runtime symbols become imports from `ucrtbase.dll` and
  `kernel32.dll`; the import table has one descriptor per DLL, ILT/IAT per DLL
  and a `jmp [rip + IAT]` thunk per import. A generated `_start` calls
  `main(0, NULL)` and then `ExitProcess`. `--linker own` on Windows and
  `oskelld --target x86_64-windows-win64` share the path; `oskelc` stays in
  step because it links the same frontend.
- **10.3b (done) — Windows relocatable COFF and libraries.**
  `linkRelocatableCoff` merges COFF objects into a new COFF object: defined
  symbols at their merged offsets, local symbols renamed uniquely, section
  symbols with their aux record, and section-symbol relocations retargeted to
  the output section symbol with the addend adjusted. `oskelld -r` on Windows
  uses it. MSVC `.lib` archives are handled by `expandCoffArchives`: the first
  and second linker members are skipped, `//` long names and `/N` references
  are resolved, and a short import object is rejected with a dedicated
  message. `args()` is handled too: the generated `_start` calls
  `msvcrt.dll`'s `__getmainargs` and passes `(argc, argv)` to the Windows
  `main` wrapper, which moves `rcx`/`rdx` to the chunk's `rdi`/`rsi`; the
  hosted `cl` path uses the same wrapper. A `.pdata`/`.xdata` input is loaded as
  read-only data (PHASE 10.3b.4b): the RUNTIME_FUNCTION array and the
  UNWIND_INFO travel in the PE `.rdata` and the exception directory (index 3)
  points at the `.pdata` RVA and size, so an MSVC-compiled C object links with
  `oskelld`/`--link-object`. A `.tls` input's initial data is loaded and, when
  the input defines `_tls_used`, the PE TLS directory (index 9) points at that
  `IMAGE_TLS_DIRECTORY`; `_tls_index` and the raw block come from the ordinary
  `ADDR64` relocations. The `.CRT$XL*` callback sections are concatenated in
  name order and bounded by the linker-defined `__xl_a`/`__xl_z`. The AOT image
  emits its own `.pdata`/`.xdata` for the lowered chunk functions
  (`LoweredChunk::functions` -> `buildStaticPe`); the `main` wrapper and every
  runtime helper that uses the shared `prologue`/`epilogue` are recorded too,
  and a helper with a different prologue is left out rather than described
  wrongly.
- **10.3d (done for x86-64) — the macOS Mach-O/dyld container.** It is a separate
  linker, not a generic abstraction: the object format, the loader contract
  and the entry prelude differ. `linkMachOExecutable` closes the `MH_OBJECT`
  into a non-PIE `MH_EXECUTE`: `__TEXT`/`__DATA`/`__LINKEDIT`, `LC_MAIN`,
  `LC_LOAD_DYLINKER`, `LC_LOAD_DYLIB` (libSystem), `LC_SYMTAB`, `LC_DYSYMTAB`
  and `LC_DYLD_INFO_ONLY`; a call import becomes a `__stubs` entry and a
  non-lazy `__got` bind, and `__const` is carried through. The slice takes one
  object and supports external calls; a data import is covered
  (`testDataImport`), `-r` combines the objects (`linkRelocatableMachO`), the
  ad-hoc signature is emitted by `native/codesign.h` (PHASE 10.3d.3), and the
  executable carries `LC_FUNCTION_STARTS` rebuilt from the local `__text`
  `N_SECT` symbols (`oskel_fnN`) with matching `LC_DYSYMTAB` ranges. ARM64 is
  the remaining. The container is pinned by `link_macho_test` on every host;
  `oskel.build_hosted_own_macos`
  runs on `macos-15-intel` (x86-64) and only checks the `file` type on the arm64
  runner.
- **10.3e (done) — macOS compact unwind.** `oskel build --emit-object` writes
  `__LD,__compact_unwind` for the bodies a `RBP_FRAME` encoding describes
  exactly (`push rbp; mov rbp, rsp[; sub rsp, N]` with no callee-saved pushes;
  the root chunk and helpers that save registers are left out rather than
  described wrongly). Each entry's `functionAddress` is a local relocation to
  its `oskel_fnN` symbol. `oskelld` reads it and synthesises
  `__TEXT,__unwind_info` (version 1, a two-level index with a sentinel and one
  regular second-level page). `testMachOCompactUnwind` and `testUnwindInfo`
  parse both sections on every host; `oskel.build_hosted_own_macos` checks
  `otool -l` and, when present, `unwinddump`. `-r` does not carry
  `__compact_unwind` yet.
- **The bind stream is dyld opcodes, not a byte blob.** `LC_DYLD_INFO_ONLY`'s
  bind stream is a sequence of `BIND_OPCODE_*` instructions, and
  `SET_SEGMENT_AND_OFFSET_ULEB` is `0x70` with the segment index in the low
  nibble -- `0x72` for `__DATA`, given `__PAGEZERO`/`__TEXT`/`__DATA`/
  `__LINKEDIT`. Writing `0x32` there means `SET_DYLIB_SPECIAL_IMM`, which
  consumes no ULEB and desynchronises every following instruction. The symbol
  names stay in the bytes either way, so a test that only searches for `_write`
  cannot see it: `link_macho_test` walks the stream the way dyld does and
  requires it to reach `DONE` at the exact end with one `DO_BIND` per import.
  That runs on every host, so the container is checked where a Mach-O image
  cannot even run.

### PHASE 11 — `async` / `await` ✅

Design for the scheduler and suspension: `docs/phase11-async-design.md`.

- **11.1 (done, surface only) — `async fn`, `await` and `Future`.** An `async fn` is a
  function whose call returns a `Future`; the declared return type is the
  payload, so `async fn f(): int` returns `Future<int>` at the type level and
  `await f()` is an `int`. In 11.1 the body ran eagerly; 11.2.2 replaces that
  with a pending future and a cooperative scheduler.
- **11.2.2 (done) — pending futures, `spawn`, `yield`, ready queue.** An async
  declaration compiles to a **factory** and a **step** proto: the factory builds
  a pending future, stores the step closure and the arguments in a task frame,
  enqueues the task and returns the future. `await f` drains the ready queue
  when `f` is pending, then re-reads its state; `spawn f()` is the explicit way
  to enqueue a call, and `yield()` drains the queue before the current body
  continues. A script drains its queue before `HALT`, so `async fn main` runs
  without a top-level `await`; a top-level `await` (11.2.4a) is also accepted
  and drains the same queue. 11.2.2 bodies still ran as one eager step.
- **11.2.3a/11.2.3b (done) — the split at `await`.** A body that can suspend
  (`stmtContainsSuspension`) boxes every local in a one-element array, so a
  closure created before an `await` keeps sharing the binding on all three
  engines, and the step reserves an eight-register scratch window at the bottom.
  The body jumps over a `pc` dispatch and starts at a known offset; `await`
  checks the future's state inline, and the pending path spills every register
  above the window plus the boxed locals into the task frame, publishes `pc` and
  `awaiting`, and returns `{kind: "suspended", future: f}`. The dispatch
  restores the registers, writes the settled value into the await's own result
  register and jumps to the resume offset. `yield` uses the same path with
  `{kind: "yielded"}`; `try`'s error path wraps the error in a `done` status so
  the scheduler never reads an error as a status map. Because the state machine
  resumes at an instruction offset rather than through a continuation closure,
  loops, `switch`, `defer`, `try` and a ternary branch may all contain an
  `await`; the 11.2.3a continuation-closure splitter was replaced by it.
  `tests/129_async_suspend.oskl` pins the straight-line and `if` shapes and
  `tests/130_async_suspend_b.oskl` the loop, `switch`, `defer`, `try`, ternary
  and capture shapes on the VM, the AOT binary and the WASM module.
- **Representation.** A future is an ordinary map built with the opcodes the
  language already has: `{ "$future": true, "$state": "pending", "$value": nil,
  "$error": nil, "$task": <task frame>, "$waiters": [], "$handled": false }`.
  The factory fills it, the generated step returns
  `{ kind: "done", value: <payload> }` or `{ kind: "failed", error: <error> }`,
  and `compileMakeStatus` builds that status map. `compileAwait` reads the
  future with `GETTABLE`/`EQ`/`JMP_IF_FALSE`/`JMP` and calls the scheduler
  helper when the state is `"pending"`. The private `$`-prefixed names keep the
  protocol out of the ordinary member namespace; the scheduler reaches them
  through `__oskel_async_get`/`__oskel_async_set`, which use the map accessors.
  The factory tags the map with `$setClass(future, "Future", {})` (11.2.5), so
  `type(future)` is `"Future"` and indexing it fails like any class instance.
  No opcode is added, so the VM, the AOT backend and the WASM backend share one
  implementation by construction. The scheduler itself is ordinary Oskel
  emitted by `compileAsyncPrelude` once per compilation session (the helpers
  are globals): a ready array, `__oskel_async_spawn`, `__oskel_async_drain`,
  `__oskel_async_await`, `__oskel_async_yield`, `__oskel_async_step`,
  `__oskel_async_settle`, `__oskel_async_reject`, plus the 11.2.4b
  `__oskel_async_finish`, `__oskel_async_awaited`, the 11.2.6a
  `__oskel_async_then`/`__oskel_async_catch`/`joinAll`/`allFutures`/`race`
  helpers and the task/rejection registries. A task frame carries `pc` (the resume point), `regs` and `locals`
  (the spill), `awaiting` (the future it suspended on), `done`, `enqueued`,
  `running` and `waiting`. A program with no async code emits none of them, so
  its image stays byte-for-byte identical.
- **11.2.5b (done) — cancellation and the cooperative timer.** `cancel(f)` and
  `f.cancel()` retire a task and report whether it was still pending;
  `sleep(ms)` is an `async fn` that yields in a loop until `clock()` reaches
  its deadline. Cancellation is cooperative because the scheduler is
  single-threaded: a task is retired while it has not started or while it is
  suspended, never while it runs. The helper takes the task out of the ready
  queue (by `id`), out of the waiters of the future it suspended on and out of
  the task registry, then sets `$handled` **before** settling the future with
  `error("async task cancelled")`. That order is the contract: `await` sees the
  value like any other payload, the waiter resumes with it, and a deliberate
  cancellation is not reported as an unhandled rejection. `__oskel_async_step`
  discards the status a step returns when its future is no longer `pending`, so
  a task that cancels itself terminates. `cancel(future)` is a plain prelude
  function; `f.cancel()` is a bound closure the factory stores in the future
  map (written before `$setClass` tags it, because indexing a class instance is
  a runtime error), which is what makes the method form work whatever the
  receiver's static type is -- and why `f.cancel == f.cancel` is `true`, unlike
  a bound array method. The opacity rule allows those method names and keeps
  rejecting every other member, index, slice and iteration. No opcode and no
  backend change: the settlement reuses the state `compileAwait` already
  understands. `sleep` burns CPU because there is no event loop; a timer that
  does not spin needs a host hook, which is the asynchronous I/O slice.
  `tests/71_async_cancel.oskl`, `tests/126_async_sleep.oskl` and
  `tests/native_build_async_cancel.oskl` pin the surface on the VM, the AOT
  binary and the WASM module.
- **11.2.6a (done) — async lambdas, chaining and combinators.** `async` is
  accepted before a lambda (`async (x: int) => ...`, or the single-parameter
  `async x => ...`), and the lambda body is its own async context: `await`,
  `spawn` and `yield` work inside it, while a non-async lambda still rejects
  `await` across its boundary. The compiler already compiled an async lambda
  through the factory/step pair; the parser now records the flag and the
  lambda's declared parameter types. `future.then(cb)` and `future.catch(cb)`
  are stored closures, like `cancel`: `then` awaits the receiver, propagates an
  error value without calling `cb`, and otherwise calls `cb` and flattens a
  returned `Future`; `catch` calls `cb` only on an error value and also
  flattens a returned future. `joinAll(futures)` awaits every future in order
  and keeps each result (an error value stays in its slot);
  `allFutures(futures)` is its alias; `race(futures)` marks every input
  handled, starts each task, and returns the first settled value. The short
  names `join` and `all` are deliberately not used because an unqualified
  `std.path.join` or `std.collections.all` import already owns them.
  `tests/127_async_surface.oskl` pins the surface on the VM, the AOT binary and
  the WASM module.
- **11.2.6c (done) — the event loop.** The drain loop no longer runs a task
  that is not due. A step clears the running task's `deadline`/`waitFds` at
  entry; `sleep` publishes its deadline and `awaitReady` its descriptor
  immediately before each `yield`; `__oskel_async_ready_due` walks the *ready*
  queue (a `yield`ed task is re-enqueued by the splitter, so the task table is
  the wrong place to look) and answers whether anything is due; and when
  nothing is, `drain` parks the process in `$wait(fds, timeoutMs)` with the
  union of the descriptors and the earliest deadline, then re-checks. `$wait`
  is one compiler-private builtin for both halves of the wait -- an empty
  descriptor set is the timer -- and answers a bool, so the AOT backend never
  allocates a result array inside a park. The host hook is
  `Platform::waitReadable` in the VM and `entry.wait` in the generated image:
  `poll(2)` on Linux in both modes, `WaitForMultipleObjects` for descriptors and
  `Sleep` for the timer on Windows, a monotonic spin on bare metal (a
  descriptor set is a dedicated runtime error there), and the host's
  `oskel.sleep` on WASM (a descriptor set fails cleanly there). The
  step count (`__oskel_async_steps`) is the observable proof that the loop
  parked: `tests/73_async_event_loop.oskl` bounds it, and
  `tests/native_build_async_event_loop.oskl` runs the same scheduler under
  `oskel build` and drives `awaitReady` through a real file handle.
- **11.2.6d (done) — asynchronous socket reads.** `std.internal.net_async`
  exposes `recvSome(fd, maxBytes, timeoutMs)` and
  `recvExact(fd, count, timeoutMs)`. Both are `async fn`s over
  `std.internal.net`: they `await awaitReady(fd, timeoutMs)` and only then call
  `recv`, so an idle socket parks the task in the 11.2.6c event loop instead of
  blocking the process. `$wait` now accepts a raw `int` descriptor as well as a
  file handle, which is what lets the socket binding share the same host hook
  on the VM and the hosted image. The result map is `{ok, data, error}`;
  `error` is `"timeout"` or `"closed"`, and `recvExact` keeps a partial read
  when a later wait fails. `tests/134_net_async.oskl` covers the timeout, a reply
  written in two pieces and EOF, on the VM and as a hosted AOT binary. The
  bare-metal and WebAssembly descriptor bindings remain open (BACKLOG §6 item
  32); Windows waits on kernel handles in both link modes.
- **Opaque at compile time (11.2.1) and at run time (11.2.5).** The compiler
  rejects indexing, slicing, iteration and member access (read or write) on a
  `Future`-typed value, so the `$state`/`$value`/`$error` protocol is not
  user-visible through a typed binding, a parameter or a local alias. The
  factory also tags the map as class `Future`, so `type(f)` is `"Future"` and
  an `any`-erased value cannot index it; its ordinary member names (`state`,
  `value`, `error`) are absent, so they read as nil. The scheduler's private
  accessors are the only normal path to the `$`-prefixed fields.
- **Typing.** `Future` joins the built-in type vocabulary. A call to an async
  function returns `Future`, so `let f: Future = f();` type-checks and
  `let n: int = await f();` checks the payload. `await` is a parser error
  inside any non-async function body, and a lambda does not inherit the
  enclosing function's async context (`() => await x` is rejected): it is not an
  `async fn`. The program or module top level is allowed (11.2.4a); the parser
  tracks it with `functionDepth_`, so a non-async function nested in an async
  one is rejected too.
- **Methods and values.** An `async fn` method is a closure in the instance
  map like any other method, so `await obj.m()` works. The method signature
  records its asyncness and a replacement lambda must match it, or `await`
  would read a payload instead of a future. An async function is an ordinary
  value: `let g = f; await g()` returns the same payload. `async fn init` is
  rejected, because the constructor is called without `await`.
- **The seven-point checklist.**
  - Lexer: four keywords, `async`, `await`, `spawn` and `yield`.
  - AST: `AwaitExpr`, `SpawnExpr`, `YieldExpr`; `FnDeclStmt::isAsync`,
    `LambdaExpr::isAsync`, `ClassMethodSig::isAsync`; `Future` in
    `isKnownTypeName`.
  - Parser: `async` before a top-level function, a class method or a lambda;
    `await`/`spawn` as prefix expressions and `yield()` (or a bare `yield`) in
    `parseUnary`, guarded by `asyncDepth_` so they cannot cross a function
    boundary; `async init` is rejected.
  - Bytecode: **no new opcode**. A future and a task are
    `NEWTABLE`/`SETTABLE`; `await` is `GETTABLE`/`EQ`/`JMP_IF_FALSE`/`JMP` plus
    the existing `CALL` to `panic` or to the scheduler helper; `spawn` and
    `yield` are helper `CALL`s.
  - VM: no new logic; the map operations, calls and `panic` already exist.
  - Compiler: `asyncReturnTypes_` tracks the payload type per function;
    `compileAsyncFunctionValue` emits the factory/step pair and
    `compileFunctionProto(..., asyncBody=true)` wraps every return in
    `compileMakeStatus("done", ...)`; `compileAsyncPrelude` emits the scheduler
    once per session; `inferExprType` gives `spawn` the `Future` type and
    unwraps an `AwaitExpr` over a direct async call; the module session snapshot
    carries `asyncReturnTypes_`. A suspending step also boxes its locals
    (`boxLocals_`), records each suspension point (`suspendPoints_`) and
    `emitAsyncDispatch` restores it; `currentAsyncBody_` (not
    `currentIsAsync_`) drives the status wrapping. 11.2.5b adds the
    `__oskel_async_cancel`/`__oskel_async_untrack_*`/`__oskel_async_future_cancel`
    helpers and `async fn sleep` to the prelude, stores the `cancel` closure in
    the factory's future map, allows that one member name in the opacity check
    and gives `f.cancel()` the `bool` type; a call to `cancel` counts as a use
    of the scheduler in `stmtContainsAsync`.
  - AOT/WASM: no backend change. `tests/65_async.oskl` and
    `tests/119_async_modules.oskl` are compared with the VM byte for byte by
    `oskel.build_binary_async*` and `oskel.build_wasm_async*`;
    `tests/native_build_async_scheduler.oskl` adds the scheduler order, and
    `tests/129_async_suspend.oskl`/`tests/130_async_suspend_b.oskl` add real
    suspension, for the VM, the native binary and WASM
    (`oskel.build_binary_async_suspend*` and
    `oskel.build_wasm_async_suspend*`). 11.2.6c adds the timer park:
    `tests/native_build_async_event_loop.oskl` covers the native image and
    `tests/native_build_async_event_loop_wasm.oskl` the WASM host, which blocks
    in its `oskel.sleep` import instead of spinning on `clock()`.
- **Known limits (BACKLOG §6 item 32).** A pending `await` suspends the current
  task and `yield()` requeues it, so the ready tasks interleave; loops,
  `switch`, `defer`, `try` and a ternary branch may all suspend. Top-level
  `await` landed in 11.2.4a. 11.2.6a adds async lambdas, `then`/`catch`
  chaining and `joinAll`/`allFutures`/`race`; 11.2.6d adds asynchronous socket
  reads. The synchronous socket foundation is `std.internal.net` (hosted POSIX
  TCP, `tests/131_net_sockets.oskl`), the parking event loop is 11.2.6c, and
  `std.internal.net_async` awaits a socket descriptor instead of blocking
  (`tests/134_net_async.oskl`). 11.2.4b reports a deadlock when the ready queue
  empties with a task still waiting, and reports an unhandled rejection when a
  future settles with an error and is never awaited. 11.2.5 tags the future map
  as class `Future`: `type(future)` is `"Future"`, indexing it is rejected on
  all three engines, and the ordinary `state`/`value`/`error` members are absent
  (the scheduler methods `cancel`, `then` and `catch` are the members a future
  exposes). 11.2.5b adds cancellation and a cooperative `sleep(ms)`. The
  bare-metal and WebAssembly descriptor bindings remain open (BACKLOG §6 item
  32); Windows waits on kernel handles in both link modes.

### Post-1.0 — UI library

- **SDL3** for windows, renderer and events: the low-level bindings landed as
  `std/internal/sdl.oskl` (slice 1, `docs/sdl.md`), and a native binary links them with
  `oskel build --mode hosted --link-lib SDL3`.
- **C++ bridge** (`bindgen --cxx`, `docs/cxxbind.md`): a descriptor plus a
  generated C++ shim turns a C++ class into an Oskel class with an opaque
  `handle`, and a free function into a wrapper. A class with a C++ ctor is
  constructed with `Class(...)`; an adopt-only class takes
  `Class(handle, owned)`. Factory objects (`object Surfaces { ... }`) generate a
  map of functions, class returns carry `owned`/`borrow`/`sp`/`value`, and a
  class chooses `release "delete"`, `"unref"` or `"none"`. `Class&` parameters
  are dereferenced by the shim. The C++ ABI stays in the shim; the engine still
  speaks C. `bindings/skia/skia.oskelbind` is the first real descriptor and it
  compiles against a real Skia build; `tests/cxxbind/skia_test.oskl` checks
  drawing and pixel readback on the VM and the hosted AOT binary.
- **Skia** as the rendering backend for the widgets, on top of SDL3's window.
  `std/internal/skia_ui.oskl` renders the `std/ui` display list, and
  `std/internal/skia_window.oskl` bulk-reads the raster surface, uploads it to
  a streaming `SDL_Texture` and presents it. Both SDL3 and Skia stay internal.
- **Declarative UI** (SwiftUI/Flutter style), first slice: `std/ui.oskl` has
  `window`, `column`, `row`, `padding`, `spacer`, `text` and `button`, a
  deterministic layout, a `rect`/`text` display list and button hit testing.
  `std/ui/window.oskl` is the public event loop: it presents the frame, polls
  SDL3 events and dispatches a left click through `hitTest`.
  `tests/native_build_ui.oskl` proves the tree on the VM and under `oskel build`;
  `tests/cxxbind/skia_window_test.oskl` proves the window path on both engines.
  A horizontal `Slider`, a selectable `List`, a vertical action `Menu` with
  separators, checked items, collapsible inline submenus and popup submenus,
  and a general multi-line `Input` are implemented.
  `tests/native_build_ui.oskl` covers the `Input` rows, pointer placement,
  Home/End, Up/Down, PageUp/PageDown, selection, clipboard, IME composition,
  vertical scrolling and disabled state, plus popup placement, hit-test
  priority, keyboard navigation, nested popups and outside-click dismissal,
  on the VM and the hosted AOT binary.

### PHASE 12.1/12.2 — Interfaces and traits ✅

`interface Name { fn method(params): ret; ... }` declares a compile-time
contract; `trait` is a spelling alias. A class opts in with
`class Name implements A, B { ... }`. The parser validates, once the whole
module is parsed (so an interface may follow the class), that every listed
interface exists and that the class provides each method with the declared
arity and variadic shape. A missing method, a wrong arity, a variadic mismatch
or an unknown interface is a compile error (exit 65).

The declaration emits no bytecode and adds no opcode: an instance is still the
class desugaring (a map plus closures), so the VM, the AOT backend and the WASM
backend agree by construction. A method may carry a default body, which the
parser injects into an implementing class that does not override it; two
different defaults for one name are a conflict. Interfaces are not a runtime
type: there is no `instanceof`, and polymorphism remains dynamic through the
receiver's method table. Class inheritance itself is PHASE 12.3.

Imports are compile-time metadata too (PHASE 12.2). A selective or wildcard
import makes an interface visible by its own name, and a qualified import as
`alias.Interface`; the parser prescans the same top-level imports it already
prescans for enums, through a cached `Parser::InterfaceScanner`. `implements`
therefore accepts `Shape`, `geo.Shape` or `modules.geometry.Shape`. No runtime
binding is emitted: the compiler asks the scanner whether a selective name is
an interface and skips its `GETTABLE`/`SETTABLE`, while still accepting it as a
valid export. A module that imports an interface may implement it locally, but
the interface is not re-exported to that module's consumers.

Fixtures: `tests/69_interfaces.oskl`,
`tests/120_interfaces_modules.oskl`,
`tests/121_interfaces_modules_namespace.oskl`,
`tests/122_interfaces_modules_qualified.oskl` and
`tests/123_interfaces_modules_wildcard.oskl` (VM),
`tests/native_build_interfaces.oskl` (AOT and WASM, including a class that
implements an imported interface), `tests/errors/interface_missing_method.oskl`
and `tests/errors/interface_arity.oskl` (rejections). See `docs/language.md`
§4.7.2.

### PHASE 12.3 — Class inheritance (`extends`/`super`) ✅

A class may extend one parent: `class Dog extends Animal { ... }`. The parser
resolves the effective shape (inherited fields, methods and `init` signature),
generates the parent's field and method builders, and rewrites `super(...)` and
`super.method(...)` to the parent's initializer and method table. The hierarchy
is compile-time metadata over the same map-plus-closures desugaring, so it adds
no opcode and behaves identically on the VM, the AOT backend and WASM.

- `super(...)` runs the parent `init`; a child without `init` inherits the
  nearest parent `init`, and a child `init` that omits `super(...)` gets an
  implicit zero-argument call only when the parent `init` takes none. A missing
  required call, an unknown parent and a cycle are compile errors.
- `super.method(...)` is lexical: each class reaches the table of the parent it
  named, even through a grandchild that overrides the same method again.
- An override must keep the parent method's arity and async-ness. `init` may
  change its parameter list because it defines the child's constructor.
- A child may not redeclare a parent field, and a field may not share a name
  with a method anywhere in the hierarchy.
- The compiler records ancestors and interfaces, so a child instance is
  assignable to its base class and to the interfaces its base implements.
- An imported parent works through a selective, qualified or class-module
  import; the scanner parses the module for its effective class shapes, and the
  generated builders stay internal (`$` names) while remaining reachable through
  the binding.

Fixtures: `tests/84_class_inheritance.oskl` and
`tests/137_class_inheritance_modules.oskl` (VM),
`tests/native_build_class_inheritance.oskl` (AOT and WASM, including an imported
parent and a class module), `tests/repl_test.cpp` (a child extends a class from
an earlier REPL entry), and the `tests/errors/class_extends_unknown.oskl`,
`class_inheritance_cycle.oskl`, `class_override_arity.oskl`,
`class_override_async.oskl`, `class_missing_super_args.oskl`,
`class_field_shadow_parent.oskl` and `class_interface_inherited_missing.oskl`
rejections. See `docs/language.md` §4.7.1.

### Post-1.0 — Other features

- **Generics** (type erasure): `fn identity<T>(x: T): T` and
  `struct Box<T> { value: T }`, with explicit (`identity<int>(1)`,
  `Box<int> { ... }`) or inferred (`identity(1)`, `Box { value: 1 }`) type
  arguments. The compiler substitutes and checks the instantiated signature;
  the runtime value stays a closure or a plain map, so no opcode and no AOT
  specialization is involved. `tests/92_generics.oskl` pins the VM/AOT parity.
- **Cosmopolitan (APE)** for CLI multi-platform (optional).
- **Dynamic FFI** (`dlopen`, `dlsym`, `cfn`): landed in a hosted image on
  Linux, macOS x86-64 and Windows. `cfn` binds an address to a literal
  prototype through the same marshalling thunk an `extern "C"` declaration
  uses, with the address in the closure's first upvalue; a prototype computed
  at run time points at `extern "C"`, and freestanding/WASM keep the loader
  refusal.
- **Hot reload** (1.1+).
- **Extended stdlib**: networking (DNS and TLS).
- **Package manager** (`oskelp`, the Cargo-style project layer): the MVP landed
  with `oskel.toml`, `oskel.lock`, path dependencies and
  `new`/`init`/`build`/`run`/`check`/`test`/`bench`/`metadata`/`clean`/`tree`.
  The local registry, `add`/`remove`/`update`/`publish`/`yank`/`outdated` and
  multi-member workspaces landed; a network registry is still pending.
- **Windows and macOS** (1.2+).
- **Embedded VM** (`--embed-vm`): AOT binary + VM for plugins, hot reload.

### Future — Static with `@Dynamic` (2.0)

- Static by default, `@Dynamic` for dynamic parts.
- Type inference, and monomorphization of **concrete, annotated types only**:
  the compiler specializes a call site against the types written or inferred
  there. User-defined generics already exist as **type erasure** (see
  "Post-1.0 — Other features"); 2.0 may add monomorphization on top of the same
  syntax, but the erased form remains the portable baseline.
- Requires: types (6.5), FFI (6.6), AOT (7).

### Current status

Phase 1: ✅ completed and reviewed
Phase 2: ✅ completed
Phase 3: ✅ completed
Phase 4: ✅ completed (VM as the dev engine: `oskel`, `oskel -e` and the REPL compile to bytecode and run on the VM; the AST interpreter and its `--ast` flag are gone)
Phase 5: ✅ completed and tested
Phase 6: ✅ completed (6a-6f done)
Phase 6.5: ✅ completed (Java-style `import`, `switch`, `defer`, type annotations/inference/nullable `T?` and nullability expressions `?.`/`??`/`!!`, `struct`, `native fn`, variadic `rest...` parameters and the `std.math` module). Post-6.5 additions: slicing syntax `obj[start:end:step]` for strings and arrays with an optional step (still one `$slice` helper call, no new opcode), the short-circuiting compound assignments `&&=`, `||=` and `??=` (existing `EQ`/`NEQ`/`JMP_IF_*`/`MOVE` opcodes, no new opcode), the post-test loop `do { ... } while (cond);` (existing `JMP`/`JMP_IF_TRUE` opcodes, no new opcode), optional parentheses in `for ... in` (`for (x in xs)`, told apart from the classic header by a `( name in` lookahead), the key/value form `for k, v in map` (a second loop variable after a comma binds the value of each pair, which `ITER` now yields directly, no new opcode and no helper call) and brace-less single-statement bodies for `if`/`else`/`while`/`for`/`for-in` (a single statement wrapped in a block, so the bytecode is unchanged). The compound bitwise assignments `&=`, `|=`, `^=`, `<<=` and `>>=` close the last gap in the assignment operators: five new tokens in the lexer, one case each in `isAssignOp` and `compoundOpCode`, and the existing `BAND`/`BOR`/`BXOR`/`SHL`/`SHR` opcodes behind the same `GET; op; SET` shape as `+=` (no new opcode, VM and AOT in the same change). Prefix and postfix `++`/`--` use the same `GET; ADD/SUB; SET` shape, yield the old value for the postfix form and the new one for the prefix form, and add only the two lexer tokens plus the parser, AST and compiler update form.
Phase 6.6: ✅ completed (type vocabulary, `extern "C"` declarations + marshalling, pointers, structs by value and callbacks)
Phase 6.7: ✅ completed (6.7.1 `pcall`, 6.7.2 `error` type, 6.7.3 `try`/`catch`, 6.7.4 unions `T | E`, 6.7.5 `@MustUse` and 6.7.6 user-defined annotations done)
Phase 6.8: ✅ completed (`class`: named shapes with methods, desugared by the parser into a top-level constructor function — a map plus closures capturing an explicit `self`; no `new`, no new opcode, and identical on the VM and the AOT backend; single inheritance landed in PHASE 12.3)
Phase 6.9: ✅ completed (`enum`: a scoped set of integer constants, folded by the parser; no opcode, no engine code, and identical on the VM, the AOT backend and WASM)
Phase 11: ✅ completed (11.1 `async fn`/`await`/`Future` surface done; 11.2.1 compiler-enforced `Future` opacity done; 11.2.2 pending futures, cooperative scheduler, `spawn`/`yield` and end-of-script drain done; 11.2.3a/11.2.3b state-machine splitter with real suspension for straight-line bodies, `if`, loops, `switch`, `defer`, `try` and ternary branches done; 11.2.4a top-level `await` done; 11.2.4b deadlock/unhandled-rejection diagnostics done; 11.2.5 runtime `Future` tag done; 11.2.5b cancellation and cooperative timer done; 11.2.6a async lambdas/chaining/combinators done; 11.2.6b hosted POSIX TCP sockets done; 11.2.6c parking event loop done; 11.2.6d asynchronous socket reads done on hosted POSIX; the bare-metal/WebAssembly descriptor bindings are optional and recorded in BACKLOG §6 item 32)
Phase 9: ✅ completed (the scalar core, arrays/maps, the array/string/map/range methods, pointers, `pcall`, the range and pointer builtins, the full-range double formatter and the portable `std` modules, on the Node and WASI hosts; a target that cannot host a feature refuses it by name -- `std.thread`, `std.os.process`, `std.internal.net`, SQLite, a used `extern "C"` or `asm fn` -- and the shared method table stays per-instance there, BACKLOG §6)
Phase 12.1/12.2/12.3: ✅ completed (`interface`/`trait` with default bodies, `class ... implements`, imported interfaces, and `extends`/`super`; see the sections above)
Phase 7: ✅ completed (7a-7g: the register VM lowering, the freestanding ELF and PE images, the embedded runtime with every builtin it can back without the host, bare metal, and FFI in the hosted link mode -- scalars, `cstring`/`ptr`, a struct by value in both ABI classes, a callback with a struct parameter or return, and a C variadic, on Linux, macOS x86-64 and Windows; callback stubs are pooled in shared executable pages (7f.16); a struct in a variadic's fixed prefix is accepted by both engines, and a prefix that spills to the stack is rejected with a dedicated message, pinned by `tests/errors/variadic_prefix_spill.oskl`, BACKLOG §6 item 45)
Phase 8: 🔶 in progress (JIT for the development VM, slices 1-8 done: integer and float/double leaf protos with constant folding, strength reduction, compare-branch fusion, web-based register allocation with copy coalescing, hot-call tiering, scalar module-global reads and integer `POW` with a constant exponent)
Phase 10: 🔶 in progress (10.1, 10.2, 10.2b and 10.3a done: `oskelld`, `--linker own`, `--emit-object`, `-L`, `--link-object`, multi-object/`ar`, `-r`, `.data`/`.bss`, the common x86-64 ELF relocations, and the Windows COFF→PE32+ path with UCRT/kernel32 imports. 10.3b `-r` COFF, `.lib`, `args` and the `.pdata`/TLS rejection done, and 10.3d done for x86-64 (`-r`, ad-hoc signature and `LC_FUNCTION_STARTS`; ARM64 has the encoder, the container, the runtime prelude/entry, the scalar lowering with `print`, and functions and captures; collections/float remain); 10.5 closes the library object into a shared library through the host C compiler (`--emit-shared`; the own linker has no `ET_DYN` yet) and writes its C header (`--emit-header`))
Phase 13: ✅ completed (13.1: `asm fn` declaration, the target-neutral instruction list, the x86-64 mini-assembler, the VM trap, the WebAssembly rejection and the `.oskc` v9 round trip; 13.2 adds the 32-bit sub-registers, 13.3 the 16-bit and low-byte sub-registers, 13.4 the high-byte registers, 13.5 the XMM registers and scalar double arithmetic, 13.6 explicit memory widths, 13.7 floating-point parameters/returns and 13.8 struct/callback parameters plus a C variadic; labels/branches and indexed memory operands landed)
Phase 14: ✅ completed (14.1 `std.mem` `Buffer`/`Span`/`CString` over the portable pointer builtins; 14.2 `Reader`/`Writer` cursors and the `f32`/`f64` bit-cast accessors; 14.3 borrowed pointers for C writes)
Phase 15: ✅ completed (15.1 real OS threads, shared heap and global table, `std.thread` `Thread`/`Mutex`/`Channel`; 15.2a hosted AOT `start`/`join`/`isAlive`/`currentId`/`pause`/`yield`; 15.2b hosted AOT `Mutex`; 15.2c hosted AOT `Channel`; 15.3 `Atomic`/`Condition`/`RwLock`/`thread.scope`; freestanding/WASM reject the module cleanly)
Post-1.0: 🔶 generics (type erasure), package manager (`oskelp`), local registry, UI backend, linter and dynamic FFI (`dlopen`/`dlsym`/`cfn`) landed; Cosmopolitan, network registry and embedded VM pending

2.0: ⬜ future (static with `@Dynamic`)

Bugs are tracked in the git history and the regression tests. `docs/BACKLOG.md`
lists the open work and keeps a compact closed-item index for reference.

Distribution model: freestanding ELF/PE by default (self-contained, no
runtime to install); a hosted build links the host C library. Optional:
newlib (bare metal), WebAssembly (no host C ABI).

VM = dev engine only. The AST interpreter was retired at the 6f parity gate
and is no longer in the tree.


---

## 5. Code rules

1. **Pure C++17**, standard library only. There is **no host FFI library**: the
   development engine emits its own x86-64 descriptor/closure stubs with the
   project's `CodeGen` (development engine only). The machine code, the static
   ELF/PE emitters and the JIT are the project's own (`native/codegen.*`,
   `native/elf.*`, `native/pe.*`): **no AsmJIT and no ELFIO** (LIEF, AsmJIT and
   LLVM were evaluated and rejected, see PHASE 7). Nothing external is linked
   into an AOT product: the freestanding backend lowers callbacks to
   compile-time stubs, so the end-user binary stays dependency free.
2. **Names**: `camelCase` for functions, variables and members (private data
   members end with `_`), `PascalCase` for types, `UPPER_CASE` for opcodes
   and constants.
3. **Structures**: `struct` for data, `class` for data plus methods (sugar over a map plus closures), `enum class` for opcodes.
4. **Memory**: RAII and standard containers (`std::vector`, `std::string`);
   no `malloc`/`free`.
5. **Errors**: diagnostic structs with line/column; the CLI prints them to
   **`stderr`** (via `Platform::writeErr`).
6. **Language**: all code, comments, documentation and commit messages are
   written in **English**.
7. **Every new `.cpp`** has its `.h` in `include/`.
8. **No mutable global variables** except the VM's globals table.
9. **Build with**: `g++ -std=c++17 -Wall -Wextra -O2`.
    Format C++ with the committed `.clang-format` (Google style, 100
    columns). CI (`.github/workflows/format.yml`) checks only the lines a pull
    request changes, so the tree is not reformatted in one go; run
    `git clang-format <base-branch>` before pushing, with the clang-format
    version pinned in that workflow.
10. **Reference cycles**: values are reference counted and `gc.cpp` reclaims
    the cycles counting cannot. Anything that can own a `Value` and be
    reachable from itself is a `GcNode`, and its `visit` operation must report
    every strong reference it holds to another tracked object. **Do not add
    side owners** such as registries or caches of objects that can sit in a
    cycle: the collector sees them as references from outside, which makes the
    cycle immortal. Cells are tracked lazily (`GcNode::track`).

---

## 6. Explicit prohibitions

| Prohibited | Reason |
|-----------|--------|
| Stack-based VM | Oskel is register-based (Lua style) |
| High-level bytecode (`OP_EVAL_EXPR`) | Breaks future native compilation |
| **JIT in the AOT product** (the JIT is for `oskel` only, never for `oskelc`) | The product is AOT; the JIT is a dev tool |
| Migrating the core to pure C | The core stays in C++17 |
| Adding features without testing the previous one | Breaks incremental development |
| Skipping the 7-point checklist | Creates architectural debt |
| **External libraries beyond the standard library** | none; the FFI stubs, the emitter and the JIT are the project's own |
| Superinstructions | Violate the 50-opcode ceiling |
| Inline caching | Changes the bytecode contract |
| Runtime specialization | Changes the bytecode contract |
| Full pattern matching, generators, transactions | Out of scope (2.0 may monomorphize concrete, annotated types on top of the post-1.0 erased generics). `async`/`await` has the PHASE 11.2.3a/11.2.3b state-machine splitter (real suspension for straight-line bodies, `if`, loops, `switch`, `defer`, `try` and ternary branches), the PHASE 11.2.4a top-level `await`, the PHASE 11.2.4b deadlock/unhandled-rejection diagnostics, the PHASE 11.2.5 runtime `Future` tag, the PHASE 11.2.5b cancellation and cooperative timer, the PHASE 11.2.6a async lambdas/chaining/combinators, and the PHASE 11.2.6d asynchronous socket reads on hosted POSIX; the bare-metal/wasm descriptor bindings remain optional. |

**Note**: there is **no** host FFI dependency. The development engine emits its
own x86-64 descriptor/closure stubs; the machine-code emitter, the static
ELF/PE writers and the JIT are the project's own C++ (no AsmJIT, no ELFIO). The
AOT product (`oskelc`) emits the binary itself and the development VM (`oskel`)
never links a host FFI library. **The end-user binary (`hello.exe`) contains
none of them.**

---

## 7. Historical context

- There was a **previous AST interpreter** (MiniLang, renamed Oskel) used as a
  **differential test oracle** while parity with the VM was being reached. It
  has been **retired**: the tree no longer contains `interpreter.cpp`/`.h`.
- The product model is Lua/LuaJIT's: source → lexer → parser → AST → compiler
  → bytecode → VM. The AST is **not executed** in production.
- The "dual" approach (AST interpreter as an alternative engine) was **NOT**
  preserved. Once the VM covered the language (PHASE 4), the AST interpreter
  left the binary and was retired.
- The phases ran in order: 5 ✅, 6, then 4 (VM as the dev engine) and 7 (AOT
  native backend).

---

### PHASE 13 — Inline assembly (`asm fn`) ✅

Oskel has no `asm` statement and no macros. PHASE 13 adds the Rust-style
declaration without the macro layer: `asm fn name(params): ret { ... }` at
module level, beside `native fn` and `extern "C"`. It is a native binding whose
body is a list of target-neutral instructions; the parser keeps them as
mnemonics, registers, immediates and `[base+disp]`/`[base+index*scale+disp]`
operands, plus an optional `byte`/`word`/`dword`/`qword` width on a memory
operand, and the x86-64 AOT backend is the only consumer that turns them into
machine code. The VM and WebAssembly never execute a body.

- **13.1 (done) — the declaration and the x86-64 assembler.** The lexer has an
  `asm` keyword, `AsmStmt` carries the signature and the instruction list, and
  the parser accepts the same `(name: type, ...): ret` signature as `fn`.
  `Compiler::compileAsmSignature` records the function in `nativeSigs_` and in
  the proto's `asmFns`, so a call type-checks like a `native fn` call; the
  compiler rejects a `float`/`double`/`struct` parameter or return, a callback
  parameter and a C variadic, because the body's ABI is the scalar GPR path;
  `ptr`/`cstring` travel as the raw address, and a `void` return is allowed.
  `.oskc` is version 5 and serializes the bodies; `oskelc` and `oskel build`
  reach the same assembler from either a source file or an image.
- The AOT backend builds the ordinary scalar `extern "C"` thunk for each
  declaration and points it at a local label instead of a symbol
  (`AotExternThunk::target`), so both link modes work and no external reference
  is emitted. `native_asm::emitAsmFunction` writes the prologue
  (`push rbp; mov rbp, rsp; push rbx/rdi/rsi/r11/r12/r13/r14/r15`), the body and the
  epilogue; the body sees the System V argument registers (`rdi`, `rsi`, `rdx`,
  `rcx`, `r8`, `r9`), returns in `rax`, and reads the seventh argument onward at
  `[rbp+16]`, `[rbp+24]`, ... The compiler emits the epilogue, so `ret`/`leave`
  in a body is rejected, and so is a write to `rbp`/`rsp`.
- **13.2 and 13.3 (done) — 32-bit, 16-bit and low-byte sub-registers.** The
  operand surface covers `eax`..`r15d`, `ax`..`r15w` and `al`..`r15b`
  (`spl`/`bpl`/`sil`/`dil` included). A 32-bit write zero-extends into the
  64-bit register; a 16-bit or 8-bit write leaves the upper bits alone, which
  is what the ISA does. The two register operands of one instruction must have
  the same width, and `push`/`pop` accept 64-bit and 16-bit registers only.
  The 16-bit forms carry the `0x66` operand prefix; the low-byte forms force a
  REX prefix so `spl`/`bpl`/`sil`/`dil` are reachable. The high-byte registers
  (`ah`, `ch`, `dh`, `bh`) use ModRM codes 4-7 and are encoded without REX, so
  they cannot share an instruction with an extended register, with
  `spl`/`bpl`/`sil`/`dil`, or with a memory base/index that needs REX; that
  combination is rejected with the instruction's position instead of silently
  selecting a different register.
- **13.5 (done) — XMM registers and scalar double arithmetic.** The operand
  surface adds `xmm0`..`xmm15`. `movsd` moves a scalar double between two xmm
  registers or between an xmm register and `[base+disp]` (the indexed
  `[base+index*scale+disp]` form is included); `movq` is the bit-exact bridge
  between an xmm register and a 64-bit GPR, which is how a body gets a
  `float`/`double` payload in and out without a floating-point parameter.
  The arithmetic and conversion mnemonics are `addsd`, `subsd`, `mulsd`,
  `divsd`, `sqrtsd`, `ucomisd`, `xorps`, `cvtsi2sd`, `cvttsd2si`, `cvtsd2ss`
  and `cvtss2sd`. `jp`/`jnp` (and the `jpe`/`jpo` aliases) expose the parity
  flag, so `ucomisd` can distinguish an unordered (NaN) result from equality.
  An xmm register is rejected in a GPR-only instruction, a GPR is rejected
  where an xmm operand is required, `movq` rejects a GPR-to-GPR move, and an
  xmm register cannot be a memory base or index. A `float`/`double`
  parameter or return is still rejected: the body's ABI remains the scalar
  GPR path, and this slice exposes the registers without changing the thunk.
  The register names serialize through `.oskc`, so the image format does not
  change.
- **13.6 (done) — explicit memory widths.** A memory operand may carry
  `byte`, `word`, `dword` or `qword` before the bracket. The width is required
  for `mov [mem], imm` because the immediate alone does not name a size; a
  register operand already supplies it, and an explicit width there must
  match. `byte` uses `C6 /0 ib`, `word` adds `0x66` and `C7 /0 iw`, `dword`
  uses `C7 /0 id`, and `qword` uses the sign-extended `C7 /0 id` form. An
  out-of-range immediate, a width that disagrees with the register, or a width
  on `lea` is rejected with the instruction's position. The width travels
  through `.oskc` (format version 9).
- **13.7 (done) — floating-point parameters and returns.** A `float`/`double`
  parameter travels in the XMM registers by its ordinal among floating-point
  parameters, and a `float`/`double` return comes back in `xmm0`; the AOT thunk
  already marshals those classes. The body keeps naming integer/pointer
  arguments with the System V GPRs on both targets; a Win64 build remaps the
  positional GPR and XMM argument registers into that contract through a
  stack-staged exchange. A floating-point argument that the target passes on
  the stack (the fifth Win64 argument, the ninth System V SSE argument) is
  rejected with a lowering error instead of reading the wrong slot.
- **13.8 (done) — aggregate and variadic parameters.** A struct parameter is
  copied into a private frame buffer and the body receives a pointer in the
  next body GPR; a struct return writes through `r10` (or the hidden `sret`
  pointer the thunk already supplies for a class-MEMORY result). A callback
  parameter is an ordinary C function pointer in a GPR, so a body can `call`
  it with the `call <reg>` mnemonic. A C variadic exposes its promoted tail as
  8-byte slots through `r11`, with the element count in `r12`; the fixed prefix
  keeps the normal body contract. The frame is 16-byte aligned before the
  body runs, including the `call` into a callback. The `.oskc` image carries
  the variadic flag, and a freestanding image creates callback stubs with the
  Linux `mmap`/`mprotect` syscalls instead of unresolved libc calls.

- The supported surface is straight-line, GPR plus scalar SSE double: `mov`
  (register, immediate, `[base+disp]` or `[base+index*scale+disp]`, and
  `byte`/`word`/`dword`/`qword [mem], imm`),
  `add`/`sub`/`and`/`or`/`xor`/`cmp` (register or immediate), `shl`/`shr`
  (imm8 or `cl`), `lea` (64/32/16-bit destinations), `push`/`pop`, `syscall`,
  `nop`, `hlt`, `cli`/`sti`/`cld`, `iretq`, `int imm8`, `in al, dx`,
  `out dx, al`, `cpuid`, `rdtsc`, `movsd`, `movq`, `addsd`/`subsd`/`mulsd`/
  `divsd`, `sqrtsd`, `ucomisd`, `xorps`, `cvtsi2sd`, `cvttsd2si`, `cvtsd2ss`
  and `cvtss2sd`. A mnemonic may be a keyword (`in`, `int`), because the parser
  accepts any word in that position. A memory operand's index is a 64-bit
  register and the scale is 1, 2, 4 or 8; `rsp`/`r12` cannot be an index
  because the SIB field uses that encoding for "no index". An unknown
  mnemonic, a high-byte register mixed with a REX-requiring operand, a 32-bit
  index, an unsupported scale, an immediate or displacement wider than its
  field, an xmm register in a GPR-only instruction, or a `ret` is a
  `LoweringError` with the instruction's line and column and exit 65.
- The VM seeds a native trap for every declaration in the proto tree, so a
  call reports `asm function '<name>' requires a native build` and exit 70
  instead of "undefined variable"; an unused declaration is harmless. The
  WebAssembly backend rejects a *used* one with
  `asm function '<name>' is only available for x86-64 native targets` and exit
  65; an unused one binds `nil` and builds. Both match the rule that a
  target-specific feature must fail cleanly rather than emit a binary that
  diverges. Struct parameters and returns, callback parameters and a C
  variadic use the aggregate prologue described in 13.8; only a callback
  return is rejected, because the body cannot construct one.

Testing: `tests/native_build_asm.oskl` is built and run by
`tests/asm_case.cmake` (CTest `oskel.build_asm`), which compares a golden
output (the nondeterministic `getpid`/`cpuid`/`rdtsc` calls are reduced to a
boolean) and asserts the ELF is static; it covers the 32-bit sub-registers
through `add32`, `add32Ext`, `mask32`, `imm32`, `mem32`, `shl32`,
`add32ImmExt`, `shl32Ext`, `mem32Ext` and `lea32`, and the 16/8-bit forms
through `add16`, `add8`, `imm16`, `imm8`, `mem16`, `mem8`, `shl16`, `shl8`,
`push16`, `lea16` and their extended-register variants. The indexed-memory
forms run through `indexedLoad`/`indexedStore` (64-bit), `indexedLoad2`/
`indexedStore2` (scale 2), `indexedLoad32`/`indexedStore32`, `indexedLoad8`/
`indexedStore8` and `indexedLea`; the same fixture is built from a `.oskc`
image by `oskel.build_asm_oskc`, so the index and scale survive the round trip.
The explicit-width forms run through `storeByteSized`, `storeWordSized`,
`storeDwordSized`, `storeQwordSized` and `storeIndexedSized`; the same `.oskc`
test carries the width through the image.
The SSE forms run through `doubleCopy`, `doubleAdd`, `doubleSub`, `doubleMul`,
`doubleDiv`, `doubleSqrt`, `doubleRoundTrip`, `doubleRoundTripIndexed`,
`doubleRoundTripIndexedExt`, `doubleToInt`, `intToDouble`, `doubleCompare`,
`doubleZero`, `doubleNarrow`, `doubleAddExt` and `doubleUnordered`; the `.oskc`
round trip covers the same bodies.
`tests/native_build_asm_aggregates.oskl` (CTest
`oskel.build_asm_aggregates` and `oskel.build_asm_aggregates_oskc`) covers a
register-class and a class-MEMORY struct parameter, a register and an `sret`
struct return, a callback parameter called from the body, and a C variadic
with integer and double tails.
`tests/asm_privileged.oskl` exercises the privileged emitters and the
32/16/8-bit forms without calling them. `tests/asm_bad_mnemonic.oskl`,
`tests/asm_frame.oskl` and `tests/asm_frame32.oskl` pin the rejection paths
(`asm_frame32` proves a 32-bit `esp` write is still a frame write);
`tests/asm_high_byte.oskl`, `tests/asm_high_byte_spl.oskl`,
`tests/asm_high_byte_mem.oskl`, `tests/asm_high_byte_mem_store.oskl` and
`tests/asm_high_byte_index.oskl` pin the high-byte/REX rejections,
`tests/asm_mem_base32.oskl` the `[eax]` rejection,
`tests/asm_mem_width_mismatch.oskl`, `tests/asm_mem_width_imm.oskl` and
`tests/asm_mem_width_lea.oskl` the explicit-width rejections,
`tests/asm_sse_gpr.oskl`, `tests/asm_sse_mix.oskl`, `tests/asm_sse_movq.oskl`
and `tests/asm_sse_base.oskl` the XMM/GPR boundary, and
`tests/asm_mem_index32.oskl`, `tests/asm_mem_index_rsp.oskl` and
`tests/asm_mem_index_scale.oskl` the indexed-operand rejections.
`tests/asm_vm_trap.cmake` and `tests/asm_wasm_reject.cmake` pin the two engine
rejections.
`tests/asm_parse.oskl` and `tests/check/asm_*.oskl` cover the front end on
every platform, including the ones where the x86-64 backend does not execute.

### PHASE 14 — Safe memory (`std.mem`) ✅

The FFI handle is intentionally opaque: `ptr`/`cstring` cross the C boundary but
a program never dereferences one. PHASE 14 adds the ergonomic layer without a
new runtime type or opcode; 14.2 adds four bit-cast builtins with their VM,
AOT and WASM lowering, and 14.3 adds one borrowed-pointer builtin with the same
three lowerings.

- **14.1 (done) — `Buffer`, `Span` and `CString`.** `std/mem.oskl` is pure
  Oskel over `buffer`, `loadByte`, `storeByte`, `cstring`, `cstr`, `byteLen`
  and `free`. `Buffer(n)` owns a fixed-size allocation, `Span` is a non-owning
  view returned by `Buffer.slice`, and `CString` wraps a NUL-terminated value
  with a known length. A `ByteView` trait supplies the typed 8/16/32/64-bit
  accessors, `bytes`, `toString`, `copy` and `fill`, so `Buffer` and `Span`
  share one surface. Every accessor names its endianness; every index is
  bounds-checked; `close` is idempotent and a byte access after close is a
  runtime error.
  There is deliberately no `Buffer.wrap(rawPtr)`: the VM cannot dereference an
  opaque token while the AOT backend can, so accepting one would diverge. A C
  call writes into a `Buffer` the program owns (`b.ptr()`), and a C string is
  read through `CString`/`fromCString`. The module captures its builtins at load
  time, because a program-level global named `buffer`/`free`/`loadByte` would
  otherwise shadow them inside the module.
  Tests: `tests/139_std_mem.oskl` (VM, including the error paths through
  `pcall`), `tests/native_build_mem.oskl` (the same happy-path surface on the
  AOT and WASM backends, compared byte for byte with the VM).
- **14.2 (done) — `Reader`/`Writer` cursors and `f32`/`f64` accessors.**
  `ByteView` gains `f32LE`/`f32BE`/`f64LE`/`f64BE` and their `set` forms, backed
  by four new builtins: `floatBits`/`bitsFloat` and `doubleBits`/`bitsDouble`.
  A `Float` payload is a binary32 widened to binary64, so `floatBits` narrows
  before reading and `bitsFloat` widens after writing; `doubleBits` and
  `bitsDouble` move the binary64 pattern unchanged. The VM uses `memcpy` on the
  host representation, the AOT backend uses `cvtsd2ss`/`cvtss2sd` around the
  payload, and WASM uses `f32.demote_f64`/`f64.promote_f32` plus the two
  reinterpret opcodes. `Reader(view)` and `Writer(view)` are cursors over any
  `ByteView` with `position`, `remaining`, `isAtEnd`, `seek`, `skip`, the
  `read*`/`write*` families, `readBytes`/`readString`/`readRemaining` and
  `writeBytes`/`writeString`. The range check runs before the cursor moves, so
  a failed read or write leaves `position` unchanged.
  Tests: `tests/139_std_mem.oskl` (VM, including the cursor and type errors
  through `pcall`) and `tests/native_build_mem.oskl` (AOT and WASM parity).
- **14.3 (done) — borrowed pointers for C writes.** `Buffer.ptrAt(i)` and
  `Span.ptr()` return a bounds-checked `ptr` to storage the program already
  owns, so a C function such as `memset` can write a subrange in place without
  a copy. The new `bufferPtrAt(handle, offset)` builtin backs both: the VM
  returns the address of the buffer's bytes, the x86-64 AOT backend allocates a
  `Void` handle carrying the buffer address plus the offset, and WebAssembly
  does the same over linear memory. The returned handle owns nothing, so `free`
  on it only retires that handle; the buffer keeps its storage. This is the
  documented unsafe boundary, not a general dereference operator.
  Tests: `tests/139_std_mem.oskl` (success and error paths on the VM and AOT),
  `tests/native_build_mem.oskl` (AOT and WASM parity) and
  `tests/native_build_mem_ptr_at.oskl` (a hosted `memset` writes through the
  borrowed address and the buffer sees the bytes).
- **14.10 (done) — one allocation per `a + b + c`.** The compiler lowers a
  concatenation left to right and in place, so `a + b + c` is two `ADD`s whose
  first result is an intermediate string that is copied once more and then
  dropped. `concatChains` in the lowering recognises the run and stages each
  part into a stack window at its own `ADD`, checks it against `Str`, and has
  the last one call `oskel_concat_parts`, which totals the lengths and copies
  every part into one allocation. The chain stays unfused unless the run is
  straight line, the previous result is the *left* operand of the next `ADD`,
  nothing between the `ADD`s reads or writes the accumulator, and every
  instruction in between is a `LOADK`, `MOVE`, `GETGLOBAL` or a call to a
  builtin with no observable effect (`str`, `len`, `ord`, `chr`, `repr`,
  `bool`, `type`, none of them reassigned in the proto), which is what the
  fallback may replay. A part whose only producer is `str(<int>)` is rendered
  by the helper itself: the step checks the operand's tag, stages the integer
  instead of the call and leaves the call out, so the temporary the
  concatenation would copy and drop is never allocated. The call is only
  skipped while its slot is read by this chain alone, and a call before the
  first `ADD` widens the range the fallback replays to start at it (which
  requires everything from there to the `ADD` to be pure). On the `memory` row
  this took 19.12 MiB to 15.38 and 49.6 ms to 41.6, and `str(i)` in a chain is
  the shape most string building takes.

  Two rules are what keep the fallback exact: a part that is not a string jumps to
  a replay of the whole range, which is sound because the fused path never
  writes the accumulator until the very end and the instructions it skipped are
  pure. A `SETGLOBAL` of the partial result, a `GETGLOBAL` between the parts or
  a chain over `int`s therefore keeps the old code (an `int` chain is skipped by
  the type analysis, and the tag check catches the rest at run time).
  Measured on `benchmarks/memory.oskl` (200 000 live `"item-" + str(i) +
  "-padpadpad"`): peak RSS 24.62 -> 19.12 MiB and 59.7 -> 48.9 ms, because the
  intermediate string of every iteration is no longer allocated and abandoned.
  Test: `tests/native_build_concat_chain.oskl` (three- and five-part chains, a
  chain in a loop and in a function, and the `int`/array/field shapes that must
  fall back), compared with the VM byte for byte.

- **14.12 (done) — the liveness analysis the register allocation reads.**
  `include/native/liveness.h` (`computeLiveness`) is a backward dataflow to a
  fixpoint over the proto's control-flow graph that answers, per instruction,
  which virtual registers are live on entry and on exit. It is the input a
  register allocation needs and the reason it is a separate piece: the answer
  decides whether a value can leave its 16-byte frame slot, so a wrong answer
  does not fail a build, it drops a value that is still needed.
  `instrUsesWrites` describes every opcode's operands in one switch with **no
  `default`**, so a new opcode fails the build under `-Wswitch` instead of being
  silently treated as pure. Two operand shapes are easy to get wrong and are
  pinned by `tests/liveness_test.cpp`: a `GETTABLE`/`SETTABLE` with `c < 0`
  names a *constant* key and reads no register, and `ITER` writes `a`, `d` and
  `e` (`d` is -1 when the loop has no value variable). `oskelc --dump-liveness
  <file.oskl>` prints the same sets for a real file, and `dump_liveness` checks
  the query writes no image.

### PHASE 15 — Real threads (`std.thread`) ✅

`async fn` stays the cooperative layer: one interpreter thread, tasks that
suspend at `await`. PHASE 15 adds the Java-style layer: OS threads that share
the heap and the global table, with no GIL.

- **15.1 (done) — OS threads, shared heap, `Mutex` and `Channel`.** The VM
  forks itself per worker (`VM::fork`): the child owns its registers, frames,
  locals and debug stack, while the globals, values and thread manager are
  shared. The value graph is safe to move between threads by construction:
  `RefCounted::refs` is a `std::atomic<std::uint32_t>` (increment `relaxed`,
  the decrement that reaches zero `acq_rel`), and `destroyRefCounted` drains a
  `thread_local` intrusive list, so a value can be released on whichever worker
  last held it without a global lock. The cycle collector stays quiescent while
  `runtimeThreadCount() > 0`; its registry is guarded by a recursive mutex for
  `link`/`unlink`, and it reclaims worker-created cycles at the first safe point
  after the last join. This is ownership transfer and a safe collector, not
  synchronization of shared writes: two workers mutating one array or map
  without a `Mutex` is a data race, as in Java.
  `src/runtime/threading.{h,cpp}` owns the thread records, the mutex registry and
  the channel queues. `std/thread.oskl` is a thin Oskel layer over the
  `threadStart`/`threadJoin`/`mutex*`/`channel*` builtins. Data races on a
  shared array/map/global remain the programmer's responsibility, as in Java;
  the runtime guarantees ownership transfer and a safe collector, not
  synchronization. Tests: `tests/87_std_thread.oskl` (VM).
- **15.2a (done) — hosted AOT thread base.** `oskel build --mode hosted` seeds
  `threadStart`/`threadJoin`/`threadIsAlive`/`threadCurrentId`/`threadSleep`/
  `threadYield`. A worker gets its own arena, keeps the program's global table
  and returns its result through the thread record; POSIX uses `pthread_create`
  and Windows `CreateThread`. `import std.thread` builds on a hosted image;
  freestanding and WASM keep rejecting the module with a dedicated message and
  exit 65
  (`tests/aot/thread_requires_vm.oskl`). Test: `tests/native_build_thread.oskl`
  (VM parity, including shared globals, a worker-created array and a worker
  that starts a worker).
- **15.2b (done) — hosted AOT `Mutex`.** `mutexCreate` claims a slot in a
  64-entry handle table kept behind a hidden global and returns a 1-based `int`
  id, like the VM's registry; `mutexLock`/`mutexUnlock` validate that id and then
  take the host mutex, which lives in an arena record the slot points at. The
  storage is a `pthread_mutex_t` on POSIX and an `SRWLOCK` on Windows, both
  non-recursive like the VM's `std::mutex`. Test:
  `tests/native_build_thread_mutex.oskl` (four workers over one critical
  section, an exact total, VM parity).
- **15.2c (done) — hosted AOT `Channel`.** `channelCreate` claims a slot in a
  64-entry handle table of its own (a separate hidden global from the mutex
  table, so a program that uses one surface keeps the other's image byte for
  byte) and returns a 1-based `int` id. The record holds the host mutex and
  condition variable -- `pthread_mutex_t`/`pthread_cond_t` on POSIX, which the
  prelude now exposes as `condInit`/`condWait`/`condBroadcast`, and
  `SRWLOCK`/`CONDITION_VARIABLE` on Windows via `SleepConditionVariableSRW` and
  `WakeAllConditionVariable` -- plus head, tail, a free-list, count, capacity
  and the closed flag. The queue is a singly-linked list of 24-byte arena nodes;
  `receive` recycles its node through the free-list, so a long-lived channel
  allocates at most the peak number of queued values. A capacity of 0 is
  unbounded and a positive one parks `send` while the queue is full; `receive`
  parks while it is empty; every mutation broadcasts and every wait is a
  predicate loop. `send` after `close` raises and `receive` returns an `error`
  value once the queue drains, which is the VM's asymmetry. Test:
  `tests/native_build_thread_channel.oskl` (unbounded FIFO, a bounded
  producer/consumer, the close and error paths, VM parity).
- **15.3 (done) — atomics and condition variables.** `Atomic`, `Condition` and
  `RwLock` are a plain Oskel layer over the mutex and channel surface, so they
  need no new runtime type or opcode and work on the VM and a hosted image.
  `Atomic` serializes `load`/`store`/`exchange`/`compareExchange`/`add`/`sub`
  with a `Mutex`; it is correct but not lock-free. `Condition.wait(lock)`
  releases the caller's mutex, parks on a channel and reacquires the mutex, and
  a generation token keeps a stale signal from waking a later waiter. `RwLock`
  combines a `Mutex` with a `Condition` and a writer-preference count, and
  `thread.scope(threads)` joins every thread in a `defer`, including when the
  block exits through a raised error. Tests: `tests/88_std_thread_sync.oskl`
  (VM) and `tests/native_build_thread_sync.oskl` (hosted AOT parity).

## 8. File extensions and packaging

| Extension | What it is | Java analog |
|-----------|------------|-------------|
| `.oskl` | Source code | `.java` |
| `.oskc` | Bytecode | `.class` |
| `.oskpkg` | Package (ZIP) | `.jar` |
| `.osklib` | Native library | `.dll`/`.so`/`.dylib` |
| `.oskdoc` | Documentation | `.javadoc` |
| `myapp` | Native binary (Linux/macOS) | (GraalVM) `.exe` |
| `myapp.exe` | Native binary (Windows) | (GraalVM) `.exe` |

**`.oskpkg` format** (ZIP) — **planned; not implemented in 0.6.0**:

```text
myapp.oskpkg
├── META-INF/MANIFEST.MF
├── bin/main.oskc
├── lib/mylib.osklib
├── resources/icon.png
└── README.md
```

**`.oskc` format** (binary) — **implemented** (PHASE 6i). The reader and writer
live in `include/bytecode_io.h` and `src/frontend/bytecode_io.cpp`; that header
is the single source of truth for the layout. The commands are:

```sh
oskelc -c app.oskl -o app.oskc    # compile source to an image
oskel app.oskc                    # run the image on the VM
oskelc app.oskc -o app            # lower the image to a native binary
oskel build app.oskc -o app       # the same, through the alias
```

A `.oskc` is the same `Bytecode` tree the compiler builds in memory, with every
field written explicitly little-endian (no `memcpy` of a C++ struct and no
`sizeof`), so a file written on x86-64 reads on arm64. The fixed 20-byte header
is:

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | Magic `OSKC` |
| 4 | 4 | Format version (`kOskcVersion`, currently 9) |
| 8 | 4 | Reserved flags, must be 0 |
| 12 | 4 | FFI capability bits the chunk needs |
| 16 | 4 | Requirement bits (SDL3 / Skia) |

The body is the root proto, recursively: name, frame counts, variadic flag,
instruction stream (with source line and column), constant pool, child protos,
upvalue descriptors, `extern "C"` declarations and the compiler bookkeeping
(`nativeFns`, `nativeUses`, `usedMethods`). Constants are tagged `nil`, `bool`,
`int`, `float`, `double` or `str`; the writer refuses a value `LOADK` could not
rebuild.

The FFI capability bits are derived from the chunk's `extern "C"` signatures,
not from the superset the compiler supports: bit 0 structs by value, bit 1
class-MEMORY structs, bit 2 C variadics, bit 3 callbacks. The loader compares
them with the destination's capabilities and refuses a file that needs one the
target lacks, naming it. The requirement bits record what the chunk needs from
the UI backend (bit 0 SDL3, bit 1 Skia), because the modules that pull it in
cannot be recovered from the chunk alone.

**Bytecode verification** (on `.oskc` load) — **implemented** in
`src/frontend/bytecode_io.cpp`:

- **Level 1 (structural)**: mandatory. Magic, version, non-zero flags, every
  index (opcode, constant, child, upvalue, jump target), frame ranges, nesting
  depth and trailing bytes. A malformed image is a `BytecodeIoError`, never a
  crash.
- **Level 2 (semantic)**: not yet implemented; the compiler is the only writer
  and the loader trusts the structural checks plus the ABI and requirement
  bits.
- **Digital signature**: post-1.0, if the threat model requires it.
