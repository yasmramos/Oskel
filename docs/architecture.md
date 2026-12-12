# Architecture — how Oskel works

This is the map of the system: the value model, the runtime contract, the
module ABI and the portability strategy. It is written for someone who has to
*change* the engine, not for someone learning the language.

| If you want… | read |
| --- | --- |
| to write Oskel code | [`language.md`](language.md) |
| the rules, the phases and the conventions | [`../DEVELOPMENT.md`](../DEVELOPMENT.md) |
| the traps that cost a debugging session each | [`../AGENTS.md`](../AGENTS.md) |
| the open work | [`BACKLOG.md`](BACKLOG.md) |
| where to start | §11 (reading paths by role) |
| how source becomes bytecode | §2 (the front end) |
| how a change travels | §8 (where the code lives) and §10 (how to change the engine) |
| one subsystem in depth | [`linker.md`](linker.md), [`bindgen.md`](bindgen.md), [`oskelp.md`](oskelp.md), [`ui.md`](ui.md), [`aot-diagnostics.md`](aot-diagnostics.md), … |

`docs/PROJECT_ANALYSIS.md` is a point-in-time snapshot of the tree, kept for
its historical diagnosis; it is **not** a description of the current design and
its counts go stale. This file is the description that is meant to stay true.

---

## 1. The shape of the system

```text
 .oskl ──lexer──► tokens ──parser──► AST ──compiler──► Bytecode ──write──► .oskc
                                                          │
          ┌───────────────────────────────────────────────┼──────────────────────────────┐
          ▼                                               ▼                              ▼
 ┌──────────────────────┐                    ┌─────────────────────────┐      ┌────────────────────┐
 │ VM  (`oskel`)        │                    │ AOT  (`oskelc`)         │      │ WASM               │
 │ the reference engine │                    │ x86-64, freestanding or │      │ wasm32 module      │
 │ + JIT for hot protos │                    │ hosted, per target      │      │ + a JS/WASI host   │
 └──────────────────────┘                    └─────────────────────────┘      └────────────────────┘
   the runtime in C++                          the runtime as emitted        the runtime as emitted
                                               machine code                   instructions
```

What the three consumers **share**: the lexer, the parser, the compiler, the
`Bytecode` and its `.oskc` form, the value vocabulary (§3), the target model
(`include/native/target.h`), the FFI class model (`include/ffi_types.h`) and
every test fixture. What each one **re-implements**: the execution loop, the
allocator and the collector, the builtin bodies, the error formatting and the
entry prelude. That split is deliberate — the front end is the contract, the
runtime is the implementation — and it is why a parity fixture compares
*outputs* rather than internals.

Three engines, one language. The VM is the **reference**: when two engines
disagree, the VM's answer is the one that is right, and the divergence is a bug
in the other engine (`DEVELOPMENT.md` §3, `AGENTS.md` "VM/AOT parity").

### Sources of truth

Every design decision has exactly one owner. When two files disagree, the one
listed here wins.

| Decision | Owner |
| --- | --- |
| what an opcode means | `include/bytecode.h` |
| what a value is (hosted) | `src/core/value.h` (`VType`, `Value`) |
| what a value is (native) | `include/native/value.h` (`AotTag`, `AotValue`) |
| what the destination can do | `include/native/target.h` (`Target`, `LinkMode`) |
| what an image may contain | `include/bytecode_io.h` (`kOskcVersion`) |
| what a C signature may be | `include/ffi_types.h` (`AbiCapabilities`) |
| what a proto carries about types | `include/bytecode.h` (`TypeDesc`) |
| exit codes | `README.md` "Exit codes", implemented in `src/frontend/cli.cpp` |
| the builtin vocabulary | `src/runtime/builtins.cpp` (`addNative`) |

### The engine and the compiler

The diagram names two executables, and the split is a hard rule, not a build
convenience:

- **`oskel` is the development engine.** It links the VM, the JIT, the builtins
  and the FFI marshalling. It does **not** link the AOT backend or the
  containers; `oskel_has_no_aot_backend` checks the symbol table.
- **`oskelc` is the compiler.** It links the front end, the AOT backend, the
  object writers and the linkers. It does **not** link the VM, the JIT or the
  builtins; `oskelc_has_no_vm` fails when `nm` finds `VM::`, `Jit::` or
  `registerBuiltins` in it or in `liboskel_frontend.a`.

`oskel build` never compiles in process: `runCompiler` in
`src/frontend/cli.cpp` starts `oskelc` as a child (`posix_spawn` on POSIX,
`CreateProcessA` on Windows) and returns its exit status unchanged, so a usage
error stays 64, a lowering error 65 and a write failure 74. `$OSKELC` names the
compiler; otherwise it is the `oskelc` beside the executable and then `PATH`. A
missing compiler is exit 69, never an in-process fallback.

The shared piece is `CodeGen`: the JIT and the FFI trampoline emit machine code
at run time and reuse the assembler, so `include/native/codegen.h` stays in the
front-end library. Only the lowering and the containers are exclusive to
`oskelc`.

---

## 2. The compilation pipeline

The front end is a pipeline of small stages, each a separate file and a
separate test surface. `oskel` and `oskelc` share all of them; only what
happens *after* the image differs (§1).

### 2.1 Lexing

`lex()` (`src/frontend/lexer.cpp`) turns source bytes into `Token`s. A token
carries its `line`/`col` in **UTF-8 bytes** (the editor converts to UTF-16 at
its boundary), its byte `offset`/`length` for the formatter, and the
documentation comment that immediately precedes it (`Token::doc`). The lexer,
not the parser, decides what documents what: only a comment that starts its
line attaches, and an ordinary comment in between clears it. `lexWithTrivia`
is the formatter's entry point; `lex()` leaves trivia out so the parser is
unaffected.

### 2.2 Parsing and desugaring

`Parser::parseProgram()` (`src/frontend/parser.cpp`) is hand-written recursive
descent with explicit precedence, and produces the AST in
`src/frontend/ast.h`. It moves `Token::doc` onto the declaration that follows
(`Parser::takeDoc`); the text is compile-time metadata and never reaches the
bytecode.

Two rewrites keep the rest of the pipeline small:

- a `class` becomes an ordinary constructor function: a map of fields, one
  closure per method capturing `self`, an `init` call and a return. It adds one
  token and no AST node, opcode or engine code.
- a `match` stays a `MatchStmt`/`MatchExpr` and is lowered by the compiler to
  existing comparisons, type tests and branches; it adds no opcode.

The same rule covers `defer`, which is kept as a statement and compiled into
the scope's exit paths, and `async fn`, which is kept as a function and split by
the compiler into a factory and a resumable step (`DEVELOPMENT.md` PHASE
11.2.3).

The parser also **probes imported modules** for the declarations a type
annotation or an annotation name needs before the `import` statement is
compiled: five scanners (enums, interfaces, classes, annotations, structs) over
the same `ModuleResolver`, cross-wired so a module that mixes them still sees
every declaration (`ModuleScanners` in `src/frontend/cli_internal.h`).

### 2.3 Scopes, slots and bytecode

`Compiler::compile()` (`src/frontend/compiler.cpp`) walks the AST and emits
`Bytecode`. It is a register machine with a stack discipline:

- `allocReg()` bumps `nextReg_`, `freeReg()` lowers it, and `maxReg_` becomes
  the frame's `numRegisters`. Registers are temporaries, not variables.
- A local is compiled to a slot (`nextLocal_`/`maxLocal_`, reserved by
  `DECLLOCAL`); at run time the VM gives it a cell, because a closure captures
  the binding, not the value. A block pushes a `Scope` with a `baseSlot`, and a
  shadowing `let` gets a distinct slot, which is what makes flow-sensitive
  narrowing safe.
- A name the current function does not declare is an **upvalue**: the compiler
  records it on the proto's capture list and `CLOSURE` closes over the
  enclosing frame's cell. `FuncState` keeps the enclosing chain, so a nested
  lambda can capture through several levels.
- Top-level functions and `extern "C"` blocks are **hoisted** before the rest
  of the block, so a call may precede its declaration. Everything else is
  compiled in source order.

A **proto** is one function body: code, constants, children (nested protos),
upvalue descriptors, `extern` declarations, `native fn` names and the
`TypeDesc` of every parameter and of the return. Globals are resolved by name
(`GETGLOBAL`/`SETGLOBAL` with a string constant), which is what lets a module be
loaded after a function that uses it.

**Bytecode** (`include/bytecode.h`) is 41 opcodes, deliberately low-level: each
one lowers to one or two x86-64 instructions or to one call to a named runtime
primitive. `kOpcodeCount <= 50` is a compile-time ceiling, and adding an opcode
means retiring one first (`DEVELOPMENT.md` §3.3). The instruction is a register
triple plus a jump target, with `d`/`e` used only by `ITER` and the position
used only for diagnostics:

```cpp
struct Instruction {
  OpCode op;
  int a, b, c;         // registers or constant index
  int jump;            // absolute jump target
  int d, e;            // ITER: paired-value and done registers
  int line, col;       // diagnostics only
};
```

A call is the shape that explains the encoding. `print("hi");` compiles to

```text
GETGLOBAL R0, K0   ; R0 = globals["print"]   (K0 is the string constant "print")
LOADK     R1, K1   ; R1 = "hi"
CALL      R0, 1    ; call R0 with b = 1 argument, read from R[a+1 .. a+b]
```

The callee slot and its arguments are one contiguous window: a call allocates
nothing, the VM copies the window into the callee's frame (a plain register
copy), and the native backend reads it straight out of the caller's register
file (§4.1).

The compiler also owns the compile-time checks the VM does not repeat: arity
and argument types for direct user calls and native calls, `@MustUse`,
`@Deprecated`, class field and method shapes, and the strict signature rule
(§7). The declared types travel on the proto as `TypeDesc`; the VM ignores them
and the JIT/AOT read them only as hints.

`clearSession()` resets the cross-entry state; `compileLoaded()` is the same
walk with a session already populated (REPL and module bodies).
`SessionSnapshot` is the explicit list of what a nested module or REPL entry
saves and restores.

### 2.4 Imports and the module graph

An `import` is resolved at **compile time**. `ModuleResolver` (§5.1) maps the
dotted path to a file, and `loadModule()` compiles that file once per path: the
cache is `loadedModules_`, and a path already on `loadingStack_` is a cycle
reported with the chain (`a -> b -> a`), never a stack overflow.

A module body is compiled like a function, not like the root chunk: its
top-level `let`s are locals of its own frame and it returns a table of its
public names, so a module's internals cannot leak into the importer.
`materializeModule()` emits the body once per compilation and stores the table
in the hidden global `$module$<path>`; `$` cannot appear in an identifier, so
user code cannot collide with it. The import then binds that table (or the
single class of a class module) under the requested name.

Two ordering rules matter. Top-level functions and `extern "C"` blocks are
hoisted, so an import may be compiled after a function that reads its names;
`predeclareModuleImports()` records the names a module's imports will bind
before the body is compiled for exactly that reason. And a parent module
imported after one of its children **merges** into the existing namespace table
instead of replacing it (§5.2), so `std.io` and `std.io.text` work in either
order.

### 2.5 The image

`bytecode_io.cpp` serialises the root chunk and its children. The image is the
**contract** between the front end and the three engines: the VM loads it, the
JIT reads the same `Bytecode`, and the AOT/WASM backends lower it. The layout,
the version (`kOskcVersion` 10) and the validation rules are in §5.4; the rule
for a front-end change is that anything serialised — a field, an opcode, an
`AsmFunction` — updates `writeChunk`/`readChunk` and the layout comment in
`include/bytecode_io.h` in the same commit.

The pipeline is deterministic: the same source and the same modules produce
the same image, byte for byte.

---

## 3. The value model

### 3.1 One type system, two representations

A program's value has the same *meaning* in every engine, but a different
*representation*:

| kind | VM (`VType`) | native (`AotTag`) | WASM |
| --- | --- | --- | --- |
| `nil` | `Nil` | `Nil` | tag/payload pair |
| `bool` | `Bool` | `Bool` | " |
| `int` | `Int` (int64) | `Int` | " |
| `float` | `Float` (binary32 widened) | `Float` | " |
| `double` | `Double` | `Double` | " |
| `string` | `Str` → refcounted `String` | `Str` → `AotString*` | " |
| array | `Array` → refcounted | `Array` → `AotArray*` | " |
| map | `Map` → refcounted | `Map` → `AotMap*` | " |
| function | `Func` → refcounted closure | `Func` → `AotClosure*` | " |
| range | `Range` → refcounted | `Range` → `AotRange*` | " |
| error | `Error` → refcounted | `Error` → `AotError*` | " |
| pointer | `Ptr` → refcounted | `Ptr` → `AotPtr*` | " |

Two native tags exist that a program never sees:

- **`Unset`** — a global slot nobody assigned. It cannot be `Nil`, because
  `var g = nil` is a value a program may store; `GETGLOBAL` on `Unset` raises
  the VM's `undefined variable '<name>'`.
- **`Unbound`** — a method body stored in a shared class method table, whose
  receiver is passed by the caller instead of captured. See §3.7.

### 3.2 The hosted `Value`

`Value` is 16 bytes: a `VType tag` plus a union. Numeric kinds live inline; a
string, container, closure, range, error or pointer holds a `Ref<T>` handle to
a refcounted object.

```cpp
// src/core/value.h — the hosted value (16 bytes on a 64-bit host).
enum class VType : std::uint8_t {
  Nil, Bool, Int, Float, Double, Str, Error, Array, Map, Func, Range, Ptr,
};

struct Value {
  VType tag;
  union Storage {
    bool      boolean;
    int64_t   integer;
    double    number;            // `float` too: stored widened, rounded on read
    StringPtr string;            // Ref<String>, a refcounted handle
    ErrorPtr  error;
    ArrayPtr  array;
    MapPtr    map;
    FuncPtr   function;
    RangePtr  range;
    PtrPtr    pointer;
  } data;
};
static_assert(sizeof(Value) == 16, "Value must stay a 16-byte tagged union");
```

`RefCounted` has an **atomic** reference count — a value can cross a thread
boundary — and a per-type `destroy` function pointer instead of a virtual
destructor, so the object has no vtable and a `Ref<T>` released through the
base type still runs the derived cleanup. Destruction drains an explicit
pending list, so tearing down a deep structure costs constant C++ stack.

### 3.3 The native `AotValue`

`AotValue` is two 64-bit words, asserted to be 16 bytes and trivially copyable:
it is passed and returned in two registers, and a runtime helper takes and
returns one without touching memory. The layout is frozen next to the tags
because machine code depends on it.

```cpp
// include/native/value.h
struct AotValue {
  std::uint64_t tag;      // AotTag
  std::uint64_t payload;  // int64, IEEE-754 bits, or a pointer to the object
};
static_assert(sizeof(AotValue) == 16,
              "AotValue must be 16 bytes to be passed and returned in two registers");
static_assert(std::is_trivially_copyable<AotValue>::value,
              "AotValue crosses the ABI boundary and must stay trivially copyable");

enum class AotTag : std::uint64_t {
  Nil = 0, Bool = 1, Int = 2, Float = 3, Double = 4, Str = 5,
  Func = 6, Array = 7, Map = 8, Range = 9, Error = 10, Ptr = 11,
  Unset = 12,    // a global slot nobody assigned — not the same as nil
  Unbound = 13,  // a method body in a shared table — never reaches the program
};
```

`Float` and `Double` carry the **IEEE-754 bit pattern**, never a reinterpreted
integer: a helper moves the payload into an xmm register with `movq`. A `Float`
holds the binary64 value of a binary32 number, so narrowing back is lossless.

### 3.4 Numbers

- `int` is a wrapping 64-bit integer; `INT64_MIN / -1` and division by zero are
  runtime errors, not traps.
- `double` is the default for a fractional literal; `float` is opt-in and is
  stored widened everywhere, so `float` and `double` arithmetic agree.
- Comparisons are signed for integers and IEEE for floats; `NaN` is not equal
  to anything, including itself.

### 3.5 Strings

Strings are **UTF-8 and immutable**. `len`, indexing, slicing and iteration
count **code points**; the runtime helpers work in **bytes** and convert at the
boundary (`utf8Len`, `utf8CharAt`, `std.bytes.byteLength` when a program needs
the byte count). A `for` loop over a string keeps a *byte offset* cursor and
skips continuation bytes, which keeps it linear.

Because a string is immutable, copying a value bumps a reference count instead
of duplicating text.

### 3.6 Collections

- **Array** — a dense, growable vector of `Value`. Methods (`push`, `slice`,
  `map`, `sort`, …) are bound at call time, not stored.
- **Map** — insertion-ordered key/value entries. Keys must be strings. A map
  with at most `Map::kIndexThreshold` (8) entries scans its entries; the ninth
  key builds a hash index, and `erase` rebuilds or drops it. A record, a config
  table and a class instance are small maps, and scanning beat hashing for them.
- **Range** — `start`, `end` and `inclusive`. `.length` saturates instead of
  wrapping, and `.toArray()` refuses an absurd count with the VM's message.

Equality is structural for arrays, maps and ranges (cycle-safe in the VM and
WASM), identity-based for functions and pointers.

### 3.7 Functions, cells and closures

A closure is a proto plus an array of upvalue **cells**. A cell is a one-slot
box, which is why capturing a local and mutating it is visible to both sides.

A **class** is parser sugar over maps: the constructor builds a map of fields
plus a map of methods. When a class provably never reads a method as a value
and never uses `super`, the VM and the AOT backend replace the per-instance
method table with one **shared** table (`src/frontend/native/method_table.cpp`,
the single analysis both read). A shared table stores bodies tagged `Unbound`;
a fused call (`obj.name(...)`) hands the receiver to the body directly, with no
closure allocation. A method *read* as a value still binds a closure, because
`obj.m == obj.m` must stay `false`. The WASM backend keeps the per-instance
table: its `memberGet` is emitted once for the whole program and has no
per-proto flag to branch on yet.

### 3.8 Errors and pointers

An `error` value carries a message and a numeric code; it is a value, so it can
be stored, returned and inspected. A **runtime error** is different: it is not a
value and `try`/`catch` never sees it — see §4.4.

A `ptr` is an opaque handle. `cstring` and `buffer` own bytes; a `void *` token
is opaque to the VM and real to a native image.

### 3.9 Lifetime in the VM: reference counting plus a cycle collector

Reference counting frees acyclic garbage immediately. Cycles are reclaimed by a
trial-deletion collector in `src/core/gc.cpp`, triggered by
`gcThresholdFor(live) = clamp(live, 10 000, 1 048 576)`: the threshold grows with
the live set so the collector's cost per allocation stays flat, and the **cap**
bounds peak memory. The collector is **quiescent while a worker thread runs**
(`runtimeThreadCount() > 0`), because it has no stop-the-world protocol.

### 3.10 Lifetime in a native image: the arena and its collector

A compiled program allocates from a **bump arena**: a chunk is mapped,
`oskel_alloc` advances the cursor (`r13`) up to the limit (`r14`), and when a
request does not fit, `oskel_arena_grow` maps a fresh chunk and repoints the
pair. A chunk is `max(request + reserve, 1 MiB, 2 × the previous chunk)`, so a
growing workload converges on a chunk size instead of mapping the same size
forever. Each chunk carries a footer at `[kAotArenaEnd]`: its base and length,
the block region's high-water, the page table, the previous chunk and the
collector state.

Reclamation has two layers:

1. **The cheap rewind scopes.** A proto whose body cannot let an allocation
   escape rewinds the cursor to its entry mark on return (the returned value is
   checked by tag before the rewind); `ARENA_MARK`/`ARENA_RELEASE` do the same
   per loop iteration for a body that provably keeps its allocations to itself;
   and `arenaMark()`/`arenaRelease(mark)` plus `std.mem.scoped` give the
   program an explicit scope. A mark is an integer, so passing a forged one is
   safe: a mark outside the current chunk restarts that chunk from its base. A
   mark is **not** comparable across engines and must never be printed — the
   VM's is always `0`.
2. **An emitted mark/sweep collector** for everything a scope cannot bound.
   When an allocation does not fit, `oskel_gc_collect` marks from the saved
   registers, the machine stack from the collector's own frame up to the bound
   recorded at entry, and the global table, then sweeps the unmarked blocks
   into per-size-class free lists (plus one list for the large blocks). A block
   header carries its size and mark bit; a per-chunk page table maps every page
   a block spans, so an interior pointer resolves without a backward search. A
   mark-stack overflow (64 K slots) abandons the collection and grows a chunk
   instead: an incomplete mark never reaches the sweep. A collection that frees
   nothing also grows. The collector is quiescent while a worker thread is
   alive, exactly like the VM's.

The collector is what bounds a value that reaches a global, a caller's array or
another thread. A few large-block shapes still disagree with the VM and are
tracked in `BACKLOG.md` §6 item 49; `std.mem.scoped` remains the explicit
escape hatch for a streaming program whose values do not escape.

### 3.11 What a program can observe

Only these, and every engine must agree on them: the printed text, `type()`,
`len()`, equality, truthiness (`nil` and `false` are false, everything else is
true), the ordering of map iteration (insertion order), error messages, and the
exit code. Nothing else — not addresses, not arena marks, not handle ids — is
part of the contract.

---

## 4. The runtime contract

This is what a builtin, a runtime helper or an emitted thunk may assume. It is
the part that is easiest to break silently, so each rule names what breaks when
it is ignored.

### 4.1 Frames, registers, locals

A frame owns a register window `R[0..n)`, a locals array of cells, and the
proto it is running. `CALL` reads its arguments out of the **caller's** register
window (a contiguous window starting at the callee slot), so a call allocates
nothing; the copy into the callee's window is deliberate, because a string or
an array argument must still be usable in the caller after the call.

In emitted code the window is read **downward**: `args[i]` sits at
`args - 16 * i`, because the register file grows down. A `+16` read passes a
smoke test whenever two arguments happen to be equal and fails otherwise.

### 4.2 The emitted-helper conventions (x86-64)

| Register | Holds | Rule |
| --- | --- | --- |
| `r13` | arena cursor | an allocation advances it; never restore it across a callback |
| `r14` | arena end | paired with `r13` |
| `r15` | globals table base | read-only after entry |
| `rbx`, `r12` | scratch across `oskel_call` | a helper that calls back into the program saves them |

- `oskel_alloc` clobbers **only** `rax` and the `r10`/`r11` scratch pair. That
  is not the C ABI, and the emitted helpers are written against it; a helper
  that needs System V across an allocation saves its own state first.
- A lowered child proto preserves only `rbp`. `r13`/`r14`/`r15` are the
  *program's* state, not the call's, so a function must never restore them on
  return — an allocation inside it has to stay advanced. `oskel_call` itself
  preserves nothing, so a helper that calls back into the program saves
  `rbx`/`r12` around the call and leaves the cursor/end advanced by whatever
  the callee allocated.
- `rsp` is 16-byte aligned at every `call`. On Microsoft x64 the caller also
  owns 32 bytes of shadow space, and caller state must never be parked there.
- An argument window built for a callback is assembled **upward** in memory
  (`window + 16 * j`) while the callee reads it downward.

### 4.3 Builtins

A builtin is a native function registered in `src/runtime/builtins.cpp`. Its
contract:

- **Check arity before reading `args[0]`.** The window grows down, so
  `argc == 0` means that slot was never written; reading it is an out-of-bounds
  read of the caller's frame, not a default.
- **Never keep the argument vector.** The VM reuses one vector per native call
  depth; a builtin that stores an argument must copy it.
- **Never own its arguments.** Ownership stays with the caller's registers.
- **Re-entry is allowed** (`map`, `filter`, a comparator): the nested call runs
  one depth deeper and takes the next argument slot.
- A builtin that the arena's rewind analysis treats as **pure** must not retain
  its arguments; `builtinKeepsNoArguments` in `include/builtin_purity.h` is the
  one list, shared by the frame rewind and the implicit loop mark.

### 4.4 Errors and `pcall`

A runtime error is **not a value**: `try`/`catch` never sees one. The only
boundary that turns an error into a value is `pcall`, and `exit()` leaves the
process whatever is catching.

- VM: the handler lives in the VM, one per call depth.
- Hosted native image: the handler cannot live in the shared global table (two
  workers would overwrite each other), so it lives in a thread-local key behind
  a hidden `$pcallKey` slot.
- WASM: `oskel.pcall` is a host trampoline; the host calls `__oskel_invoke`
  inside a `try`.

The **message text is part of the contract**: an AOT or WASM message must start
with the VM's wording, because a program can observe it through `pcall`. The
shared tails are `, got '<type>'`, ` '<type>'`, and the two-operand
`cannot compare 'int' with 'string'` form. A new message starts from the VM's
text, never from a new wording.

### 4.5 Threads

`std.thread` is a Java-style layer: real OS threads, a shared heap and a shared
global table, no GIL. What the runtime guarantees is *ownership transfer* and a
safe collector — not synchronization of arbitrary writes; that is `Mutex` and
`Channel`. Per-execution state (registers, frames, locals) is per VM; anything
program-wide lives in `VMShared` under a recursive mutex.

### 4.6 The JIT

The JIT is not a fourth engine: it is an optimization inside the VM. It
compiles a proto to x86-64 on the first call when the body has a backward
branch (a loop repays the compilation immediately), or after `kHotThreshold`
(4) calls for a leaf, and the VM keeps interpreting anything outside the
contract.

The path a call takes:

```text
VM::jitFor(proto, args)
  ├─ not hot yet ──────────────► interpreter (call counter)
  └─ hot
       ├─ Jit::getHot
       │    ├─ cached miss ────► interpreter
       │    └─ jitCompile
       │         ├─ collectGlobalKinds(chunk)
       │         ├─ analyze(proto, kinds)
       │         │    ├─ type transfer over the bytecode
       │         │    └─ constant propagation
       │         ├─ outside the subset ► nullptr (cache miss, interpret)
       │         └─ CodeGen ──► JitCode (RW, then RX)
       └─ JitFunction::call(args, argc, out, globals)
            ├─ every argument has the compiled tag
            ├─ every global still has the compiled tag
            └─ native body ──► *out
```

A miss is cached, so a proto outside the subset is analysed once and never
recompiled. The compiled mapping is never writable and executable at the same
time: it is filled read/write and re-protected read/execute before the first
call.

The body may touch only values that carry no reference count:

| Allowed | Why it is safe |
| --- | --- |
| `nil`, `bool`, `int`, `float`, `double` | a tag and a payload; no heap, no refcount, no collector |
| registers, locals and the frame | private to the call |
| a read of a scalar module-level global | staged on entry; the VM re-checks the live tag on every call |
| constant folding, strength reduction, compare-branch fusion | rewrites *how* an opcode is emitted; the bytecode still runs the same opcodes |

| Refused | Why |
| --- | --- |
| `CALL`, `CLOSURE` | a call clobbers the caller-saved registers the allocator uses; a closure captures a cell |
| `SETGLOBAL` | the body receives a `const Value*` window, not the VM's writable global table |
| strings, arrays, maps | refcounted; the body would have to touch the heap and the collector |
| a variable divisor in `DIV`/`MOD` | the interpreter raises on zero (and `INT64_MIN % -1` traps); the leaf body has no error path |

The contract is deliberately narrow:

- a **leaf** proto (no `CALL`) over `nil`, `bool`, `int`, `float` and `double`.
  Strings, containers and functions stay interpreted, so the generated code
  never touches the heap, the reference count or the collector. A module-level
  global is readable when the chunk's own writes prove it only ever holds one
  scalar kind: the value is staged into the frame on entry and the VM re-checks
  its tag on every call, because a later REPL chunk can redefine the name. A
  global write keeps the proto interpreted.
- x86-64 System V only (Linux and x86-64 macOS). On Windows and arm64
  `jitHostSupported()` is false, the CLI says why, and `--no-jit` changes
  nothing.

A worked example:

```oskel
fn squareSum(n: int): int {
  var i = 0;
  var acc = 0;
  while (i < n) {
    acc = acc + i * i;
    i = i + 1;
  }
  return acc;
}
```

`analyze` proves every slot is `int` and the body is a leaf. The allocator
keeps `n`, `i` and `acc` in physical registers and uses `r10`/`r11` as scratch;
the emitter turns `i * i` into one `imul`, `acc + ...` into one `add`, folds
the `1` of `i + 1` into an immediate, and fuses the comparison with the branch
into `cmp; jcc`. The loop makes no call, allocates nothing and never consults
the collector. The VM still checks the argument tags on entry, so a call with a
`float` where the proto expects an `int` falls back to the interpreter instead
of reinterpreting the bits.

A supported proto keeps its slots in a `Value` frame, but the allocator places
the hot ones in the seven caller-saved registers `rax`, `rcx`, `rdx`, `rsi`,
`rdi`, `r8`, `r9` (the liveness pass marks them in `regResident`); `r10`/`r11`
are scratch and `rbp` is the frame pointer. Because the proto is a leaf, no
call can clobber them.

Each PHASE 8 slice adds one shape to the subset; `DEVELOPMENT.md` PHASE 8 is
the authoritative list, and the contract above is what every slice must keep.
The JIT is a set of **parallel opcode tables**, and every table must name the
same opcodes: `analyze`'s transfer function, the verifier, the constant
propagation (reads and transfer), `defConst`, `instrReads`/`instrWrites`, the
liveness pass behind `regResident` and the emitter. A missing entry in
`instrWrites` or liveness falls through to `default:`, so the allocator
believes a destination still holds its old register and the body computes with
a stale value; `jit_test` exists because that is a silent mis-compile, not a
build error. A helper whose result the emitter needs must be called **outside**
an `assert`: the build is Release, `NDEBUG` strips the call with the assert,
and the emitted `idiv` then divides by a zero initialiser (SIGFPE).

---

## 5. The module ABI

### 5.1 Resolution

A module is named by a dotted path. `ModuleResolver`
(`src/frontend/module_resolver.cpp`) maps it to a file:

1. `std.*` → the standard library (`<stdlibDir>/<rest>.oskl`); the prefix is
   reserved.
2. otherwise → the directory of the importing file, then the packages
   directory (`<packagesDir>/<rest>.oskl`).
3. before `<stem>.oskl`, it probes `<stem>.<platform>.oskl`, with the host name
   for the VM and the destination OS for `oskel build`. `std.internal.net` is
   the first user: one import path, a POSIX file and a Winsock file.

`OSKEL_MODULE_ROOT` makes a package's `src/` the module root and
`OSKEL_PACKAGES` points at a materialised dependency tree; both engines honour
them, and `oskelp` sets them.

### 5.2 What a module exports

Every top-level declaration becomes a public name of the module; a binding
whose name starts with `_` is private. There is no reflection and no
registration hook, which is why importing a driver module *is* its discovery
step (`import std.database.sqlite;`).

An import binds a namespace table (`std.io.text.splitLines`) or, with `.*` or a
selective list, individual names. A **class module** (last path segment in
PascalCase) exports exactly one public name, the file name, and binds the class
itself: `import std.io.StringReader;` makes `StringReader(...)` work. A
parent module imported after one of its children **merges** into the existing
namespace table instead of replacing it, so import order does not matter.

### 5.3 Host requirements

Some modules cannot exist on every destination. The compiler records the
requirement on the module and the image header carries a bitset, so the refusal
happens **by module name**, before the lowerer reaches a symbol:

| Bit | Module | Refusal |
| --- | --- | --- |
| `kOskcNeedsSdl` | `std.internal.sdl` | freestanding: "requires a hosted binary" |
| `kOskcNeedsSkia` | `std.internal.skia*` | same |
| `kOskcNeedsSockets` | `std.internal.net` | freestanding / WASM |
| `kOskcNeedsClib` | `std.clib` | freestanding / WASM |
| `kOskcNeedsProcess` | `std.os.process` | freestanding / WASM |

The refusal is exit 65 with a dedicated message and a fixture that pins it. It
is never a silently different behaviour and never a mis-compiled image.

### 5.4 The `.oskc` image

```text
magic "OSKC" | version u32 | flags u32 | abi u32 | needs u32 | root chunk
```

Version 10 today. Three invariants make it portable:

1. Every field is written with an explicit little-endian encoding — no
   `memcpy` of a C++ struct, no `sizeof`.
2. No host ABI leaks in. What the chunk needs from the C boundary is recorded
   as an `AbiCapabilities` bitset and checked against the **destination**, not
   against the host that compiled the file.
3. The loader validates every index (opcode, constant, child, upvalue, jump
   target) before the VM or a backend sees it, so a truncated or hand-edited
   file is a clean error.

The format is versioned because the compiler and the image are shipped
separately (`oskelc -c` writes one, `oskelc <image>` assembles it). A change to
anything serialised — `AsmFunction`/`AsmOperand` included — bumps the version
and the layout comment in `include/bytecode_io.h`.

### 5.5 The C boundary

Four declarations reach C, and they are not interchangeable:

| Form | What it is | Where it works |
| --- | --- | --- |
| `extern "C" fn` | a C function the program calls | hosted only; validated against the **destination** ABI |
| `native fn` | a host function the backend has a stub for | per target, with a dedicated message otherwise |
| `asm fn` | an inline-assembly body, assembled by `src/frontend/native/asm.cpp` | x86-64 native only; VM raises, WASM refuses |
| `export fn` | an Oskel function a C caller can call | hosted, `--emit-object` / `--emit-shared` library build |

The extern marshalling surface is a set of classes — scalar, `cstring`, `ptr`,
struct by value (register class and MEMORY class), C variadic, callback — each
implemented per ABI in the thunk, and each refused with a message where the
destination cannot carry it. `bindgen` generates the Oskel declarations from a
C header and `bindgen --cxx` generates the C++ shim plus its descriptor; the
front end is also exposed as a C ABI (`include/oskel_frontend_c.h`, version 2)
for the language server and the editor tooling.

---

## 6. Portability

### 6.1 The target matrix

A target is `(arch, os, abi)`; a **link mode** decides how the image is closed.

| Target | Freestanding | Hosted | Container |
| --- | --- | --- | --- |
| `x86_64-linux-sysv` | ✅ default | ✅ `$CC` | ELF64 `ET_EXEC` / object + link |
| `x86_64-windows-win64` | ✅ default | ✅ `cl` or mingw | PE32+ / COFF |
| `x86_64-macos-sysv` | ❌ | ✅ default | Mach-O + ad-hoc signature |
| `x86_64-bare-metal` | ✅ multiboot kernel | ❌ | flat image + `.bss` |
| `wasm32-freestanding-wasm` | ✅ | ❌ | `.wasm` module |
| `aarch64-macos-aapcs64` | ❌ | ❌ (no collections yet, §6.7) | Mach-O (object + linker) |

An unsupported pair is **reported**, never emitted. macOS has no freestanding
image, so `oskel build` defaults to hosted there and an explicit
`--mode freestanding` is an error.

### 6.2 What changes between freestanding and hosted

The *program* code is identical; only the prelude and the closing step differ.

- **Freestanding** — no libc, no linker, no dynamic loader. Linux talks to the
  kernel through `syscall`; Windows through kernel32/ucrt imports the own PE
  linker writes; bare metal writes to the serial port. `ldd` says "not a
  dynamic executable".
- **Hosted** — the image is an object plus a link against the host C library,
  which is what makes `extern "C"`, `dlopen`/`dlsym`, `cfn` and the UI bundle
  work. A C toolchain is a *build-time* dependency of this mode only.

### 6.3 The platform layer

The development engine reaches the operating system through `Platform`
(`src/core/platform_posix.cpp`, `src/core/host_platform.cpp`), so the VM has no
`#ifdef` in its hot paths. The native backend has no such layer: each target
gets its own prelude (`src/frontend/native/entry.cpp`), because the way an
image reaches the outside world *is* the prelude.

### 6.4 The refusal contract

A construct a destination cannot carry fails **cleanly**: exit 65, a message
that names the construct and the reason, and a fixture under `tests/errors/`
or `tests/aot/` that pins the text. Never a mis-compiled image, and never the
generic "global 'X' is read but never assigned" — that message is what a typo
produces, so a real builtin must not reach it.

### 6.5 How parity is tested

- **The VM is the reference.** `tests/build_binary.cmake` builds a fixture with
  `oskel build`, runs both engines and compares stdout and the exit code byte
  for byte.
- `oskel_aot_parity_fixtures` in `CMakeLists.txt` lists every `tests/*.oskl`
  the backend can compile; a script that is not on the list is invisible to the
  backend, and the ones deliberately absent are named with their reason in
  `BACKLOG_CLOSED.md` (the item that widened the list).
- `tests/native_build_*.oskl` are the cross-engine fixtures; the WASM ones are
  registered through the same lists.
- `check_builtin_parity` compares the VM's `addNative` registry with the
  backend's builtin map, so a builtin that exists in only one engine fails the
  suite instead of a user's build.
- Editor vocabulary is derived from the same sources (`vscode_grammar`), so a
  new keyword, type or builtin cannot reach the compiler while the grammar
  stays silent.

### 6.6 Determinism

Two builds of the same source are byte-identical: no timestamp, no build id,
stable symbol order. `--no-source-positions` reproduces the historical
freestanding image byte for byte, which is the escape hatch that keeps the
determinism contract testable.

### 6.7 arm64 today

The object, the container and part of the runtime are in the tree; the target is
not enabled yet, and the CLI rejects `aarch64-macos-aapcs64` with a dedicated
message and exit 65 rather than emit an incomplete image.

- `include/native/arm64.h` is a standalone encoder with two-pass labels, and
  `arm64_codegen_test` pins every word against an independent assembler.
- `buildRelocatableObject(Target::macArm64(), …)` and `linkMachOExecutable`
  accept the target (`CPU_TYPE_ARM64`, a 12-byte `adrp`/`ldr`/`br` stub per
  import, `BRANCH26`/`UNSIGNED` relocations).
- `arm64::lowerArm64Program` lowers the runtime helpers, `oskel_call`, `print`
  (including the shortest round-trip float/double text and `<fn name>`), the
  globals table, `main`, functions and closures (arity check, parameter
  binding, recursion, captures through a shared cell), `==`/`!=` over `int`,
  `bool`, `nil`, `string` and function identity, the arithmetic and comparisons
  over `int`, `float` and `double`, and the `, got N` suffix on a wrong-arity
  message; `arm64_runtime_test` runs those fixtures on an Apple Silicon host.
- **Still missing:** the variadic tail and collections. The design also keeps
  the AAPCS64 extern thunk (callbacks and struct-by-value) and the arm64
  unwind/function-start tables in the slice before the target can be enabled. A
  shape the lowering cannot handle throws instead of emitting a wrong image.

The plan is [`phase10-arm64-design.md`](phase10-arm64-design.md); the live gap
list is the end of [`BACKLOG.md`](BACKLOG.md) §6 item 31.

---

## 7. Types as hints

Oskel is migrating to strong typing with `any` as the only dynamic type, and
the compiled artifact already carries the annotations:

- `TypeDesc` (`paramTypes`, `returnType`) rides on the proto and `.oskc` writes
  it. The **VM ignores it** — that is what keeps the three engines comparable
  by construction, and it must stay that way.
- An **empty** type name means *unknown*, never `any`. A backend must take the
  generic path for it; `any` is the explicit spelling and must never be
  specialized.
- The table is a **hint**, not a proof: a reassignment or an `any` can break an
  annotation where the checker does not look, so a backend that specializes on
  it must first prove the value holds the type. A mis-compiled binary is worse
  than a slow one.
- The signature rule rejects an unannotated `fn`/lambda; `// oskel: loose-types`
  in a file's leading comment (and `--loose-types` for one run) is the escape
  hatch during the migration, and `--strict-types` ignores the marker.

---

## 8. Where the code lives

| Path | Owns |
| --- | --- |
| `src/core/` | `Value`, reference counting, cycle collector, the platform layer, Unicode case tables |
| `src/frontend/` | lexer, parser, AST, compiler, `.oskc`, resolver, diagnostics, formatter, docs, CLI |
| `src/frontend/native/` | the AOT backend: lowering, codegen, runtime prelude, containers, linkers, WASM |
| `src/runtime/` | VM, JIT, operators, builtins, FFI marshalling, threads |
| `include/` | the vocabulary the three engines share: bytecode, values, targets, FFI classes |
| `std/` | the standard library, written in Oskel over the portable surface |
| `tools/` | `oskelp`, `oskeldoc`, `bindgen`, `oskel-fmt` and the language server — none links the engine; `oskelint` is the exception, because it reads the builtin table from a `VM` |
| `tests/` | fixtures: `*.oskl` programs, `native_build_*` parity, `errors/` refusals, C++ unit tests |

A file dropped straight into `src/` is a configure error: the directory decides
which library it belongs to (`core`, `frontend`, `runtime`), so nothing can
silently default to the wrong one.

---

## 9. Invariants worth memorising

Each one cost a real bug; `AGENTS.md` has the story behind it.

1. **The VM never reads `TypeDesc`.** Parity depends on it.
2. **A shape the backend cannot lower is exit 65**, never an image.
3. **`oskel_alloc` clobbers only `rax`/`r10`/`r11`**; `r13`/`r14`/`r15` are not
   scratch.
4. **`args[i]` is *below* `args[0]`** in emitted code.
5. **Check arity before `args[0]`.**
6. **A builtin that retains its arguments is not a pure builtin** (arena rewind).
7. **A mark is not comparable across engines** — never print one.
8. **A runtime error message starts from the VM's text.**
9. **A test that patches the artifact it checks hides the defect** (macOS
   signature, Windows DLLs).
10. **Every new builtin, keyword or type lands in every engine, the grammar and
    a parity fixture in the same change.**

---

## 10. Changing the engine

A change is not finished when it compiles: each kind below has a second and
third home, and the suite is what proves they agree. `AGENTS.md` has the
detailed rules; this is the map.

| Change | Also touches | Proof |
| --- | --- | --- |
| an opcode | the compiler's emit, the VM dispatch, **every** JIT table (§4.6), the AOT lowerer and the WASM emitter; `.oskc` if it is serialised | `compiler_test`, `jit_test`, a VM/AOT/WASM parity fixture |
| a builtin | `addNative` in `src/runtime/builtins.cpp`, the AOT `builtins` map, the WASM binding and the VS Code grammar; add it to `builtinKeepsNoArguments` only if it keeps no reference | `check_builtin_parity`, `tests/native_build_*`, the error-message fixture |
| a keyword or a type name | the lexer, the parser/AST, the VS Code grammar and snippets, the NetBeans templates | `vscode_grammar`, `vscode_snippets`, `netbeans_module` |
| a standard-library module | the portable primitive surface, the class-module shape if PascalCase, a `kOskcNeeds*` bit if it is hosted-only | a VM fixture and its AOT/WASM parity fixture |
| a target | `Target`/`LinkMode`, `isSupportedTarget`, the prelude, the object writer, the linker and the target matrix (§6.1) | a structural unit test and an execution or refusal fixture |

Two commands cover the tree:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
(cd build && env -u OSKEL_MODULE_ROOT ctest --parallel 4)
```

The suite globs `tests/*.oskl` and `examples/*.oskl` at **configure** time, so
re-run the configure step after adding a fixture; the build alone will not pick
it up. `OSKEL_MODULE_ROOT` must not leak into the environment: every module test
then fails in 0.01 s with a missing-module error.

---

## 11. Reading paths

The document is long on purpose; this is the shortest route for the job you
have. Each row names the sections to read first, the file to open, and the test
that tells you whether you changed the right thing.

| If you are... | Read first | Open | The test that pins it |
| --- | --- | --- | --- |
| fixing a VM bug | §3.2, §4.1, §4.4 | `src/runtime/vm.cpp` | `vm_test` |
| working on the JIT | §4.6, §3.1, §9 | `src/runtime/jit/jit.cpp` | `jit_test` |
| adding a builtin | §4.3, §5.2 | `src/runtime/builtins.cpp` | `check_builtin_parity`, `tests/native_build_*` |
| adding an opcode | §2.3, §4.6 | `include/bytecode.h` | `compiler_test`, `jit_test`, a parity fixture |
| adding a language feature | §2, §3, §4, §5 | `src/frontend/compiler.cpp` | a VM/AOT/WASM fixture |
| working on the AOT backend | §3.3, §3.10, §4.2, §6 | `src/frontend/native/lower.cpp` | `tests/build_binary.cmake`, `native_build_*` |
| porting to a target | §6.1–§6.7 | `include/native/target.h` | `arm64_runtime_test`, `link_*_test` |
| changing the standard library | §5.2, §6.5 | `std/` | the `std_module` fixtures |
| working on tooling | §8, §10 | `tools/` | `oskelp.end_to_end`, `cxxbind.*` |

Two rules apply to every row. The VM is the reference: a change is not done
until the same program produces the same output on the VM and on every backend
it reaches (§6.5). And a change that touches the front end, the grammar or a
packaged artifact has a second home in `AGENTS.md`; §10 is the map of those
homes.

---

## 12. Glossary

| Term | Meaning |
| --- | --- |
| **proto** | one function body: code, constants, children, upvalues, types |
| **leaf proto** | a proto with no `CALL` or `CLOSURE`; the shape the JIT can compile |
| **JIT** | the development engine's x86-64 compiler for hot leaf protos; never linked into `oskelc` |
| **chunk** | a proto as stored in an image; the root chunk is `<main>` |
| **prelude** | the emitted runtime a native image starts with (entry, allocator, I/O) |
| **thunk** | generated code that adapts an Oskel call to a C signature |
| **arena** | the bump allocator a native image allocates from |
| **mark / release** | an arena cursor value and a rewind to it |
| **bound method** | a closure over a receiver, as opposed to a fused direct call |
| **class module** | a module whose single public name is the file name |
| **host requirement** | a module that needs a hosted binary, refused by name |
| **link mode** | `freestanding` (self-contained) or `hosted` (links libc) |
| **parity fixture** | a program run on two or three engines and compared byte for byte |
