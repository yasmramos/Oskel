#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/value.h"
#include "ffi_types.h"

// <windows.h> defines `IN` as a macro (the input-control parameter annotation),
// which would rewrite the `OpCode::IN` enumerator below. The bytecode header is
// included after <windows.h> in the CLI, so drop the macro here rather than
// depending on include order in every translation unit.
#ifdef IN
#undef IN
#endif

// Low-level bytecode for Oskel's register-based VM.
//
// Every instruction works on registers and has exactly one direct native
// lowering in PHASE 7: either a short inline instruction sequence or one call
// to a named runtime primitive (DEVELOPMENT.md §3.2). The set is deliberately small:
// literals share one tagged constant pool, unary operators share one opcode
// whose `c` field selects the operation, and collections share the GET/SET
// table pair.
//
// PHASE 6 adds functions, collections and iteration. PHASE 6f retires the
// temporary `PRINT` opcode (every `print` arity compiles to `CALL` to the
// builtin), leaving 41 opcodes. 50 is the hard ceiling; the retirement ladder
// for a new opcode is in DEVELOPMENT.md §3.3.

enum class OpCode : std::uint8_t {
  LOADK,  // R[a] = constants[b]  (nil, bool, int, float or string)
  MOVE,   // R[a] = R[b]

  ADD,   // R[a] = R[b] + R[c]
  SUB,   // R[a] = R[b] - R[c]
  MUL,   // R[a] = R[b] * R[c]
  DIV,   // R[a] = R[b] / R[c]
  MOD,   // R[a] = R[b] % R[c]
  POW,   // R[a] = R[b] ** R[c]
  UNOP,  // R[a] = unary(UnaryOp(c), R[b])

  BAND,  // R[a] = R[b] & R[c]
  BOR,   // R[a] = R[b] | R[c]
  BXOR,  // R[a] = R[b] ^ R[c]
  SHL,   // R[a] = R[b] << R[c]
  SHR,   // R[a] = R[b] >> R[c]

  EQ,   // R[a] = R[b] == R[c]
  NEQ,  // R[a] = R[b] != R[c]
  LT,   // R[a] = R[b] <  R[c]
  LTE,  // R[a] = R[b] <= R[c]
  GT,   // R[a] = R[b] >  R[c]
  GTE,  // R[a] = R[b] >= R[c]

  // Control flow. `jump` is an absolute index into `code`.
  JMP,           // pc = jump
  JMP_IF_FALSE,  // if !R[a] then pc = jump
  JMP_IF_TRUE,   // if R[a] then pc = jump

  // Variables. Globals are resolved by name (a string constant in the pool);
  // locals by cell index in the current frame. `SETGLOBAL` stores the write
  // mode in `c` (a `GlobalWrite`), so the VM can tell a declaration from a
  // later assignment and enforce a `let` binding's immutability at run time,
  // not only at compile time.
  SETGLOBAL,  // globals[constants[b]] = R[a]  (write mode GlobalWrite(c))
  GETGLOBAL,  // R[a] = globals[constants[b]]
  DECLLOCAL,  // locals[b] = new cell holding R[a]
  SETLOCAL,   // locals[b]->value = R[a]
  GETLOCAL,   // R[a] = locals[b]->value

  // Functions (PHASE 6). `CALL` uses a contiguous argument window starting at
  // `b + 1`, so a call needs no separate argument-array allocation.
  CALL,      // R[a] = call(R[a], R[a+1 .. a+b]); `b` is the argument count
  RETURN,    // return R[a] from the current frame
  CLOSURE,   // R[a] = closure of child proto `b` (captures in proto->upvalues)
  GETUPVAL,  // R[a] = upvalues[b]->value
  SETUPVAL,  // upvalues[b]->value = R[a]

  // Collections and iteration (PHASE 6).
  //
  // NEWTABLE creates an array when `c == 0` (with `b` pre-sized nil slots) and
  // an insertion-ordered map when `c == 1`.
  //
  // GETTABLE/SETTABLE cover both dynamic indices and constant member names.
  // `c >= 0` means the key lives in register `c` (array index, map key, or the
  // string key produced for a computed map-literal entry). `c < 0` means the
  // key is the string constant at index `-(c + 1)`: a member access/assignment
  // for GETTABLE/SETTABLE, or a literal map key when building a map.
  //
  // ITER reads the iterable from R[b] and keeps its cursor in R[c]. The
  // compiler initializes R[c] to nil; ITER starts the iteration on the first
  // call. R[a] receives the next item, or nil when the sequence is exhausted.
  // `e` is the register that receives the done flag (0 while items remain, 1
  // when exhausted), so a nil item is not mistaken for the end. `d` is the
  // register that receives the paired value of a map entry, or -1 when the
  // loop has no value variable (every other iterable ignores it). Yielding the
  // value here keeps `for k, v in map` to one instruction per turn instead of a
  // per-iteration `$mapValue` call.
  NEWTABLE,  // R[a] = new table (array if c == 0, map if c == 1)
  GETTABLE,  // R[a] = R[b][R[c]] or R[b].<constants[-c-1]>
  SETTABLE,  // R[b][R[c]] = R[a] or R[b].<constants[-c-1]> = R[a]
  ITER,      // R[a] = next item of R[b]; R[d] = paired value (map, or -1); R[e] = done flag
  IN,        // R[a] = R[b] in R[c]

  // The arena scope (PHASE 14.1, the implicit loop mark). The compiler wraps a
  // loop whose iteration provably keeps its allocations to itself in this pair,
  // so the iteration's temporaries are handed back at the end of every turn
  // instead of waiting for the frame or a collection (BACKLOG §6 item 49).
  //
  // `ARENA_MARK` publishes the bump allocator's cursor as an int; where there is
  // no arena -- the interpreter, which reclaims through the cycle collector --
  // the value is `0`. `ARENA_RELEASE` rewinds to a mark it published, and does
  // nothing otherwise. The pair is a *memory hint*, never an observable value:
  // a program can neither compute with a mark nor observe a release, which is
  // what keeps the three engines byte-for-byte comparable. It is an opcode and
  // not a call to `arenaMark()`/`arenaRelease()` for two reasons: the
  // interpreter pays one instruction instead of two global lookups and two
  // calls per iteration, and the JIT keeps compiling the loop (it refuses a
  // proto that calls anything).
  ARENA_MARK,     // R[a] = the arena cursor (0 where there is no arena)
  ARENA_RELEASE,  // rewind the arena to R[a]; a no-op without an arena

  HALT,  // stop execution
};

// Hard budget gate (DEVELOPMENT.md §3.3). HALT must stay the last enumerator: adding
// an opcode without first executing a retirement rung trips this assertion at
// compile time, so the ceiling cannot drift silently.
inline constexpr int kOpcodeCount = static_cast<int>(OpCode::HALT) + 1;
static_assert(kOpcodeCount <= 50,
              "opcode budget exceeded: execute a retirement rung first (DEVELOPMENT.md §3.3)");

// Selector stored in `Instruction::c` for `UNOP`. Keeping the operator in the
// instruction lets PHASE 7 emit one native instruction per case without a
// second dispatch table.
enum class UnaryOp : std::uint8_t {
  Negate = 0,  // -x
  Not = 1,     // !x
  BitNot = 2,  // ~x
};

// Selector stored in `Instruction::c` for `SETGLOBAL`. `Declare` binds a fresh
// global (a `var`/`let`/`const` declaration, a `fn`, or an import) and records
// whether the binding is immutable; `Assign` writes an existing one and fails
// at run time when the binding is immutable. The compiler always emits a
// `Declare` before any `Assign` of the same name, so a hand-built bytecode that
// assigns first is the only way to reach the runtime check with no metadata.
enum class GlobalWrite : std::uint8_t {
  DeclareMutable = 0,   // bind a `var`/`fn`/import (writable)
  DeclareImmutable = 1, // bind a `let`/`const` (writable once, at the declaration)
  Assign = 2,           // assign an existing binding (fails if immutable)
};

struct Instruction {
  OpCode op = OpCode::HALT;
  int a = 0;
  int b = 0;
  int c = 0;
  int jump = 0;
  // Two extra register operands, used only by `ITER`: `d` is the register that
  // receives the paired value of a map entry (-1 when the loop has no value
  // variable) and `e` is the register that receives the done flag. Every other
  // opcode leaves them at 0. `jump` stays a real jump target, so `ITER` no
  // longer overloads it as an output register.
  int d = 0;
  int e = 0;
  // Source position, used only for runtime diagnostics. The VM draws its carets
  // from it; the native backend publishes the line into a hidden global so a
  // runtime error in the generated binary can name it (PHASE 7g.3), and ignores
  // `col`.
  int line = 0;
  int col = 0;
};

// One entry of a proto's capture list. `index` is a local slot in the parent
// when `inParentLocal` is true, or one of the parent's upvalues otherwise.
// PHASE 6a only builds protos with an empty list; 6b fills it in.
struct UpvalDesc {
  bool inParentLocal = true;
  int index = 0;
  // True when the captured local is boxed (PHASE 11.2.3). An async body that
  // can suspend boxes every local in a one-element array so a closure created
  // before an `await` and the resumed body keep sharing the binding. A read or
  // write of a boxed upvalue goes through `GETTABLE`/`SETTABLE` on that array.
  bool boxed = false;
};

// One C function declared in an `extern "C"` block (PHASE 6.6). The
// declaration carries the C symbol name and the signature, in the FFI
// vocabulary. It is pure link metadata: the block emits no bytecode, and the
// development engine resolves `name` through `Platform::lookupSymbol` when the
// proto starts. The AOT backend (PHASE 7) reads the same entries to emit the
// relocations of the generated binary.
struct ExternSymbol {
  std::string name;  // the C symbol, e.g. "strlen"
  // One resolved spec per parameter, in order. A spec is a scalar or a struct
  // (its fields), so the runtime knows the exact register shape to marshal.
  std::vector<ffi::TypeSpec> paramTypes;
  // The resolved return spec. A scalar spec with an empty `scalarType` means
  // the declaration had no annotation, which the FFI marshalling reads as C's
  // implicit `int`; `void` is stored literally.
  ffi::TypeSpec returnType;
  // True for a C variadic (`fn printf(fmt: cstring, ...): int`). The fixed
  // `paramTypes` are the named parameters; the trailing arguments of a call are
  // marshalled at run time with the default promotions through the descriptor stub.
  bool variadic = false;
};

// One `asm fn` declaration (PHASE 13): a function whose body is x86-64
// assembly instead of bytecode. The compiler records it on the proto that
// declares it; the VM seeds a trap for the name, the AOT backend emits the
// body, and the WebAssembly backend rejects a used one. The signature uses the
// same `ffi::TypeSpec` vocabulary as `extern "C"`, so the C-ABI thunk can be
// shared.
struct AsmFunction {
  std::string name;
  std::vector<ffi::TypeSpec> paramTypes;
  ffi::TypeSpec returnType;
  // A C variadic (`asm fn f(a: int64, ...): int64`). The fixed prefix uses the
  // ordinary register contract; the body reads the trailing arguments from the
  // frame the AOT thunk builds (see `native/asm.h`).
  bool variadic = false;
  std::vector<AsmInstruction> body;
};

// A declared type, as the proto carries it to the backends (PHASE 7h). The
// frontend's `TypeRef` cannot be used here: `include/` must not depend on
// `src/frontend/`, and the VM, the JIT and the AOT backend all read this struct.
// An empty `name` means "no annotation", which every consumer must treat as the
// generic path rather than as `any`.
struct TypeDesc {
  std::string name;
  bool nullable = false;
  std::vector<std::string> alternatives;
};

// A function prototype. The root chunk is the `<main>` proto and nested
// functions are its `children`, instantiated by `CLOSURE` at runtime. Protos
// are shared pointers so a closure keeps its code alive after the chunk that
// produced it is gone (REPL entries, `:load`, dynamically returned functions).
// One `export fn` declaration (PHASE 10.5): a function a C caller can reach in a
// library build. The name is the symbol the object exports; the types are what
// the ABI wrapper converts, recorded because the wrapper is emitted after the
// body and must not re-derive them from the code.
struct ExportedFunction {
  std::string name;
  std::vector<std::string> paramTypes;
  std::string returnType;  // "void" when the declaration names none
};

struct Bytecode {
  std::string name = "<main>";
  // The slot of this proto's shared class method table, or -1 (PHASE 6.8).
  // The VM assigns it when it loads the chunk and caches the builder's result
  // there, so a class builds its method table once instead of once per
  // instance. Derived from the proto's own shape and never serialized: a
  // `.oskc` image is analyzed again when it is loaded, and `mutable` because
  // the chunk is shared as `const` while the value is a cache of a pure
  // function of the bytecode.
  mutable int sharedMethodSlot = -1;
  // Revision of the proto's executable content. A cache keyed on the proto
  // object (the JIT) compares it and compiles again when it moves, so an
  // embedder that edits `code` or `constants` and runs the chunk again is not
  // served the body compiled from the old content. The compiler and the loader
  // fill a proto before it runs and leave this at zero; a mutator calls
  // `touch()`.
  std::uint64_t revision = 0;
  void touch() { ++revision; }
  int numParams = 0;
  // True when the last parameter is variadic (`fn min(a, rest...)`). The frame
  // then accepts `numParams - 1` or more arguments and binds the last slot to
  // an array of the extras; the VM packs them, so no opcode is needed.
  bool variadic = false;
  std::vector<Instruction> code;
  // Tagged constant pool. Uses `Value` so the difference between integers and
  // floats survives, and so strings and global names live in the same pool.
  std::vector<Value> constants;
  std::vector<std::shared_ptr<Bytecode>> children;
  std::vector<UpvalDesc> upvalues;
  // C symbols declared in `extern "C"` blocks in this proto (PHASE 6.6). The
  // development engine resolves each one before the proto runs; the AOT backend
  // reads them to emit the binary's relocations.
  std::vector<ExternSymbol> externs;
  // `asm fn` declarations in this proto (PHASE 13). The VM seeds a trap for
  // each name; the AOT backend emits the bodies and their C-ABI thunks; the
  // WebAssembly backend rejects a used one.
  std::vector<AsmFunction> asmFns;
  // Names declared `native fn` in this proto (PHASE 6.5), in declaration order.
  // A `native fn` and an `extern "C"` entry both compile to a host binding: a
  // read of the name (the read resolves the function the host registered),
  // stored to the global or the module-local slot. The development engine
  // resolves the read through its host registry; the AOT backend has no host, so
  // it reads this list to tell a host binding apart from a genuine
  // self-assignment (`var x = x;`), which reads and stores the same name but is
  // always a run-time error. `externs` already carries the C symbols, so this
  // list names the non-`extern` natives (and any `extern` entry as well, which
  // is harmless because the lowerer unions the two sets).
  std::vector<std::string> nativeFns;
  // `export fn` declarations in this proto (PHASE 10.5), in declaration order.
  // Compile-time metadata: the function is ordinary code, and only a library
  // build turns each entry into an external symbol with a C-ABI wrapper.
  std::vector<ExportedFunction> exportedFns;
  // Host bindings this proto *uses*: a read of a `native fn`/`extern "C"` name
  // (a direct call, a first-class reference, or a capture by an enclosing
  // function), or a qualified member access to a module's native export
  // (`std.math.pow(...)`). The compiler records every use site here (PHASE
  // 7f.2), because a use does not always leave a `GETGLOBAL` behind — a member
  // access reads the module table with `GETTABLE`, and a capture reads the cell
  // with `GETUPVAL`, so the lowerer cannot recover the use from the code alone.
  // A name in this list with no stub is a real limitation of the AOT backend
  // (it has no host), so the build fails cleanly instead of emitting a binary
  // that calls nil. A declaration that is never used is absent here and stays
  // harmless.
  std::vector<std::string> nativeUses;
  // Static member names this proto reads (`a.b`, `a?.b`). Indexing (`a[k]`)
  // is not a member read: it never yields a bound method.
  // The WebAssembly backend uses them to emit only the bound methods the
  // program can reach (PHASE 9.4); the VM and the x86-64 backend ignore them.
  std::vector<std::string> usedMethods;
  // No per-proto capture storage: upvalue cells live in the `Function` value
  // produced by `CLOSURE` (`Function::upvalues`), so closures created from the
  // same proto in different frames never overwrite each other's captures.
  int numRegisters = 0;
  // Number of local cells the frame needs.
  int numLocals = 0;
  // The frame windows every consumer derives from: the VM sizes the register
  // and local stacks with them, and the JIT's analysis sizes its frame with
  // them. `numRegisters` is the compiler's high-water mark, but a hand-built
  // proto (a test, an old image) may leave it below `numParams`, and the caller
  // copies the arguments into R0..R(n-1) regardless, so the parameters are the
  // floor.
  int frameRegisters() const { return std::max(numRegisters, numParams); }
  int frameLocals() const { return numLocals > 0 ? numLocals : 0; }
  // The source file this chunk was compiled from, as the command line spelled
  // it (PHASE 7g.3). A runtime error in an AOT binary names it, and an `.oskc`
  // image carries it so a binary built from the image reports the same
  // position -- and is byte for byte the binary built from the source. Empty
  // for a chunk built by hand (the compiler tests), which keeps those images
  // unchanged.
  std::string sourcePath;

  // The types the source declared for the parameters and the return value
  // (PHASE 7h). The annotations are still erased from the code -- the bytecode
  // is identical with or without them, and the VM ignores this table -- but the
  // backends only ever see a proto, never the AST, so inference cannot recover a
  // contract declared at a boundary: `fn add(a: int, b: int): int` is a promise
  // the callee's prologue and a caller's direct call can both rely on.
  //
  // It is a *hint*, never an assumption: a backend must still prove the value
  // really holds that type (the JIT's dataflow pass is the reference) before it
  // specializes, because `any`, a union and a reassignment can all break the
  // annotation at a point the checker does not see.
  //
  // A variadic's last parameter is left empty: the slot holds the packed
  // `array`, not the declared element type, so claiming the element type would
  // be a lie the prologue could act on.
  std::vector<TypeDesc> paramTypes;
  TypeDesc returnType;
};

// Resets the bytecode while keeping the capacity of its containers.
void bytecodeInit(Bytecode& bc);

// Appends an instruction and returns its index.
int bytecodeEmit(Bytecode& bc, const Instruction& instruction);

// Releases the bytecode contents. In C++ the containers manage their own
// memory, but the function is kept for symmetry with the original design.
void bytecodeFree(Bytecode& bc);
