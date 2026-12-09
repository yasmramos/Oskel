#pragma once

#include <cstdint>
#include <unordered_set>
#include <vector>

#include "bytecode.h"
#include "native/codegen.h"
#include "native/pe.h"
#include "native/target.h"

// Lowers a Bytecode proto to x86-64 machine code.
//
// PHASE 7c.1 lowers the runtime-free opcodes over the boxed `AotValue` (see
// `native/value.h`): LOADK (nil/bool/int/float/double/string), MOVE, ADD, SUB,
// MUL, DIV, MOD, POW, BAND, BOR, BXOR, SHL, SHR, UNOP (negate/not/bit-not),
// EQ, NEQ, LT, LTE, GT, GTE, JMP, JMP_IF_FALSE, JMP_IF_TRUE, HALT; from 7c.2a,
// GETGLOBAL/SETGLOBAL over a flat global table in the arena; from 7c.2b,
// DECLLOCAL/GETLOCAL/SETLOCAL over a second stack region; from 7c.2c.2, CALL,
// RETURN, CLOSURE, GETUPVAL/SETUPVAL and cell capture; from 7c.2d, the
// `print`/`write`/`eprint` builtins, seeded as globals; and from 7c.3,
// NEWTABLE, GETTABLE, SETTABLE, IN and ITER, so arrays, maps, indexing,
// members, `in` and `for-in` compile to native code.
//
// A bytecode register is a 16-byte slot in a register file on the stack, not a
// physical CPU register: a boxed value does not fit in one, and the file is
// what makes `print`, collections and calls possible without a second value
// representation. The result of `lowerToX64` is a self-contained image: the
// program, the `_start` entry point and the embedded runtime, all in one code
// buffer with every `call` resolved through the emitter's labels (no linker,
// no relocations).
//
// A GETGLOBAL of a name the chunk never assigns and that is not a builtin is a
// `LoweringError`. From 7c.2d the `print`, `write` and `eprint` builtins are
// seeded as globals, so a program can print without a runtime to install them.
// A name an `extern "C"` block declared gets its own message: the read is a C
// symbol the host would provide, and the AOT backend has no host to resolve it
// against (the FFI lowering is PHASE 7f), so reporting it as an unassigned
// variable would hide the real problem.
//
// From 7c.2c.1 every proto is lowered to its own machine function with the
// lowering's own convention `AotValue entry(AotValue* args, long argc,
// AotClosure* self)`. `CALL` builds the argument window in the caller's
// register file and dispatches through `oskel_call`; `RETURN` publishes R[a];
// `CLOSURE` allocates an `AotClosure` for a capture-free child proto.
// The offsets a jump can land on, so an analysis that reads the surrounding
// instructions knows whether control can enter there some other way.
std::unordered_set<std::size_t> jumpTargetIndices(const Bytecode& proto);

// Whether `ins` writes register `reg`. Defined with the other shared bytecode
// analyses in `method_table.cpp`, which `oskel` links without the AOT backend.
bool writesRegister(const Instruction& ins, int reg);

// Bound-method call fusion (BACKLOG §6 items 35 and 39). A method call compiles
// to `R[a] = R[b].<const name>` followed by the argument evaluations and
// `CALL R[a], n`, so the two instructions are *not* adjacent. The result holds
// the name's constant index (`-c - 1`) for both instructions of such a pair and
// 0 for everything else (a member name always has `c <= -1`).
//
// The pairing is the last write of R[a] before the `CALL`: the callee slot is
// live from the `GETTABLE` to the call, so nothing else writes it, and a window
// bounded by the first overwrite, a jump target or a control-flow instruction
// keeps the peephole honest. Both backends share this analysis so the two
// cannot fuse different shapes: `lower.cpp` parks the receiver and calls
// `oskel_bound_call`, `wasm.cpp` calls the method helper with the receiver as a
// parameter. Either way the call binds no closure -- `xs.push(i)` in a loop
// allocated a cell and a closure per iteration.
//
// `jumpTargets` is `jumpTargetIndices(proto)`, passed in because both backends
// compute it anyway.
std::vector<int> fusedMemberCalls(const Bytecode& proto,
                                  const std::unordered_set<std::size_t>& jumpTargets);

struct LoweringError : std::exception {
  explicit LoweringError(std::string message) : message(std::move(message)) {}
  std::string message;
  const char* what() const noexcept override { return message.c_str(); }
};

// The refusal of the dynamic-FFI builtins (BACKLOG §20 item 10). `dlopen`,
// `dlsym` and `cfn` bind a C symbol at run time, which needs a host loader; a
// native image resolves its C symbols at link time instead, through an
// `extern "C"` declaration. Both backends share the text and name the builtin
// the program actually read, so the failure points at the missing feature
// rather than at a typo.
inline std::string dynamicFfiRefusal(const std::string& name) {
  return "lowering: " + name +
         "() needs a host dynamic loader; a native build resolves its C symbols at link time, "
         "so declare the function in an 'extern \"C\"' block instead (BACKLOG §20 item 10)";
}

// The lowered image and its entry points. `programEntry` is the chunk's own
// entry: it builds the register file, runs the chunk and returns R0's payload
// in rax (a provisional convention used by the tests; `CALL`/`RETURN` replace
// it in 7c.2). `processEntry` is the `_start` offset to hand to
// `buildStaticElf`: it runs the chunk and exits 0, so a program's exit code
// does not depend on whatever value R0 happens to hold.
//
// `externals` and `exports` are only populated in the hosted mode (PHASE 7f.4):
// they are the undefined symbols the code calls through libc and the defined
// symbols it exports (`main`), which the object emitter turns into `.rela.text`
// and `.symtab`. A freestanding image carries neither -- every reference there
// resolves through a label -- so both vectors stay empty and the image needs no
// linker.
struct LoweredChunk {
  std::vector<std::uint8_t> code;
  std::uint64_t programEntry = 0;
  std::uint64_t processEntry = 0;
  std::vector<ExternalRef> externals;
  std::vector<ExportedSymbol> exports;
  // The prologue of every lowered function, for the Windows `.pdata`/`.xdata`.
  std::vector<FunctionUnwind> functions;
  // Writable state the code reaches with `CodeGen::leaRipData`. Empty unless
  // the program has to keep something between calls from outside.
  std::vector<std::uint8_t> data;
};

// Where the source of a lowered program came from, so a runtime error can name
// it and quote the failing line. `path` is the spelling the command line used;
// `text` is the whole source, embedded only for the snippet. An empty `path`
// keeps the image exactly as it was before this existed: the sink prints its
// message with no position prefix or snippet, which is what a direct caller
// (the tests) gets.
struct DebugSource {
  std::string path;
  std::string text;
  // Emit a PC -> line/column side table and stop publishing the position before
  // every instruction. The runtime looks up the failing frame's return address
  // only when an error escapes, so the generated code carries no position
  // stores while the report keeps the same `FILE:LINE:COL:`, snippet and trace.
  bool table = false;
};

// Lowers `proto` to x86-64 machine code. The lowering assumes the System V
// AMD64 ABI (Linux x86-64). Windows x86-64 support is deferred to PHASE 7e.
//
// `mode` selects the entry prelude (PHASE 7f.4): `Freestanding` appends the
// target's own `_start`/runtime (Linux syscalls, kernel32 or the serial port),
// while `Hosted` exports the program's entry as the C `main` and reaches the
// system through libc, leaving the undefined symbols for the object emitter and
// the linker to resolve. The default keeps every existing caller freestanding.
//
// `debug` is PHASE 7g.3: with a non-empty path the code tracks the source line
// of the instruction it is about to execute, and the one runtime-error sink
// prints `path:LINE: `. It is off by default so a caller that asks for no
// diagnostics gets the byte-identical image the freestanding contract promises.
LoweredChunk lowerToX64(const Target& target, const Bytecode& proto, const CodeGen& codegen,
                        LinkMode mode = LinkMode::Freestanding,
                        const DebugSource& debug = DebugSource{}, bool waitSockets = false);