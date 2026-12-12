#include "native/lower.h"

#include "builtin_purity.h"
#include "native/asm.h"
#include "native/bare_metal.h"
#include "native/codegen.h"
#include "native/entry.h"
#include "native/method_table.h"
#include "native/register_plan.h"
#include "native/runtime.h"
#include "native/value.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Whether `ins` overwrites R[reg]. A conservative answer only costs a fusion, so
// an opcode that reads `a` without storing it is still reported as a write.

// PHASE 14.1: whether a proto can hand the arena back to its entry mark when
// it returns. Nothing it allocates may outlive the frame, so the answer is yes
// only when the proto never publishes a value and never passes one to code
// that could keep it:
//   * `SETGLOBAL`, `SETUPVAL`, `CLOSURE` and `SETTABLE` all store into a place
//     that can outlive the frame (a global, a captured cell, a closure's
//     upvalue table, or a container that may belong to the caller);
//   * every `CALL` must target a builtin that does not retain its arguments --
//     a call to user code could store them anywhere.
// The returned value is not part of this decision: the epilogue inspects its
// tag at run time and skips the rewind when it is a string, array, map,
// closure, range, error or pointer. A proto that only builds and discards
// temporaries (a request handler, a formatter that returns a code) therefore
// keeps its arena flat without a static type.
static bool protoReleasesArena(const Bytecode& fn) {
  // One list, shared with the compiler's implicit loop mark: both ask whether a
  // call can keep a pointer into the arena (`include/builtin_purity.h`).
  const auto isPureBuiltin = [](const std::string& name) { return builtinKeepsNoArguments(name); };
  for (std::size_t i = 0; i < fn.code.size(); ++i) {
    const Instruction& ins = fn.code[i];
    if (ins.op == OpCode::SETGLOBAL || ins.op == OpCode::SETUPVAL || ins.op == OpCode::CLOSURE ||
        ins.op == OpCode::SETTABLE) {
      return false;
    }
    if (ins.op != OpCode::CALL) continue;
    // The callee is R[a]; walk back to the instruction that last wrote it.
    bool pure = false;
    for (std::size_t j = i; j-- > 0 && i - j <= 8;) {
      const Instruction& writer = fn.code[j];
      if (!writesRegister(writer, ins.a)) continue;
      if (writer.op == OpCode::GETGLOBAL && writer.b >= 0 &&
          static_cast<std::size_t>(writer.b) < fn.constants.size()) {
        const Value& name = fn.constants[static_cast<std::size_t>(writer.b)];
        pure = name.isStr() && isPureBuiltin(name.asStr());
      }
      break;
    }
    if (!pure) return false;
  }
  return true;
}

// A `CALL` whose callee is a top-level function of this chunk can skip
// `oskel_call`: the global holds a closure the chunk itself built, exactly
// once, so the target proto is known at compile time. The test is the same
// backward walk `protoReleasesArena` uses, plus a count of the `SETGLOBAL`
// writes across every proto -- a name assigned twice may hold something else
// when the call runs, and then the generic path must dispatch.
std::unordered_map<std::string, const Bytecode*> singleAssignmentFunctions(
    const Bytecode& chunk, const std::vector<const Bytecode*>& protos,
    std::unordered_map<std::string, int>& writeCount) {
  std::unordered_map<std::string, const Bytecode*> functions;
  for (const Bytecode* p : protos) {
    for (std::size_t i = 0; i < p->code.size(); ++i) {
      const Instruction& ins = p->code[i];
      if (ins.op != OpCode::SETGLOBAL || ins.b < 0 ||
          static_cast<std::size_t>(ins.b) >= p->constants.size()) {
        continue;
      }
      const Value& name = p->constants[static_cast<std::size_t>(ins.b)];
      if (!name.isStr()) continue;
      ++writeCount[name.asStr()];
      if (p != &chunk) continue;
      for (std::size_t j = i; j-- > 0 && i - j <= 8;) {
        const Instruction& writer = p->code[j];
        if (!writesRegister(writer, ins.a)) continue;
        if (writer.op == OpCode::CLOSURE && writer.b >= 0 &&
            static_cast<std::size_t>(writer.b) < p->children.size()) {
          functions[name.asStr()] = p->children[static_cast<std::size_t>(writer.b)].get();
        }
        break;
      }
    }
  }
  return functions;
}

// A proto whose whole signature is a plain `int`: every parameter and the
// return value. Such a function can take its arguments in machine registers and
// return the payload in one, so the caller builds no window and the callee
// copies no tagged pair.
bool isPlainIntType(const TypeDesc& type) {
  return !type.nullable && type.alternatives.empty() && type.name == "int";
}

bool scalarSignature(const Bytecode& fn) {
  if (fn.variadic) return false;
  if (fn.numParams > 6 || fn.numParams != static_cast<int>(fn.paramTypes.size())) return false;
  if (!fn.upvalues.empty()) return false;
  if (!isPlainIntType(fn.returnType)) return false;
  for (const TypeDesc& param : fn.paramTypes) {
    if (!isPlainIntType(param)) return false;
  }
  return true;
}

// The six integer argument registers, in order.
const X64Reg kScalarArgRegs[6] = {X64Reg::Rdi, X64Reg::Rsi, X64Reg::Rdx,
                                  X64Reg::Rcx, X64Reg::R8,  X64Reg::R9};

// The `CALL` sites of one proto that can go straight to a known entry.
std::vector<const Bytecode*> directCalls(
    const Bytecode& fn, const std::unordered_map<std::string, const Bytecode*>& functions,
    const std::unordered_map<std::string, int>& writeCount) {
  std::vector<const Bytecode*> direct(fn.code.size() + 1, nullptr);
  for (std::size_t i = 0; i < fn.code.size(); ++i) {
    const Instruction& ins = fn.code[i];
    if (ins.op != OpCode::CALL) continue;
    for (std::size_t j = i; j-- > 0 && i - j <= 8;) {
      const Instruction& writer = fn.code[j];
      if (!writesRegister(writer, ins.a)) continue;
      if (writer.op == OpCode::GETGLOBAL && writer.b >= 0 &&
          static_cast<std::size_t>(writer.b) < fn.constants.size()) {
        const Value& name = fn.constants[static_cast<std::size_t>(writer.b)];
        if (name.isStr()) {
          const auto it = functions.find(name.asStr());
          const auto writes = writeCount.find(name.asStr());
          if (it != functions.end() && writes != writeCount.end() && writes->second == 1) {
            direct[i] = it->second;
          }
        }
      }
      break;
    }
  }
  return direct;
}

namespace {

// PHASE 7c.1 lowers the runtime-free opcodes over the boxed `AotValue`. A
// bytecode register is now a 16-byte slot in a register file on the stack, not
// a physical CPU register: a boxed value does not fit in one, and the file is
// what makes `print`, collections and calls (7c.2/7c.3) possible without a
// second value representation. The file grows down from rbp:
//
//   [rbp - 16 * (i + 1)] = tag(Ri), [rbp - 16 * (i + 1) + 8] = payload(Ri)
//
// so R0 sits highest, right below rbp. rbp is both the frame pointer and the
// file base, so the epilogue (`mov rsp, rbp; pop rbp; ret`) needs no extra
// bookkeeping.

// The physical registers the lowering uses for scratch. The register file
// lives on the stack, so the CPU registers are free to be temporaries.
constexpr X64Reg kFileBase = X64Reg::Rbp;  // &R0 is [rbp - 16]
constexpr X64Reg kTmpTag = X64Reg::Rax;
constexpr X64Reg kTmpPayload = X64Reg::Rdx;

// The boxed value layout (see `native/value.h`): a slot is a 64-bit tag word
// followed by a 64-bit payload word. Every stride and payload offset below is
// one of these two names, so the layout is changed in that header, not here.
constexpr std::int64_t kSlotSize = static_cast<std::int64_t>(kAotValueSize);
constexpr std::int64_t kSlotPayload = static_cast<std::int64_t>(kAotValuePayloadOffset);

// Byte offset of a register slot from the file base (`rbp`). Slot i sits
// *below* R0, hence the negative offset.
constexpr std::int64_t slotOffset(int index) { return -kSlotSize * (index + 1); }

// Local slots (PHASE 7c.2b) live in a second region of the same frame, right
// below the register file. Slot `b` sits at `[rbp - 16 * (numRegisters + b + 1)]`.
// The `numRegisters` argument is the *allocated* file size (at least 1), which
// is what the frame actually reserved, not the proto's declared count.
//
// From 7c.2c.2 a slot the proto captures (some child's upvalue points at it)
// holds a *cell*: the first 8 bytes are a pointer to a 16-byte `AotValue` in
// the arena, shared with every closure that captured the slot. A slot no child
// captures stays a plain inline `AotValue` (16 bytes), so the common local
// costs no allocation.
constexpr std::int64_t localSlotOffset(int numRegisters, int index) {
  return -kSlotSize * (numRegisters + index + 1);
}

// The `AotClosure*` the frame was entered with, saved just below the locals so
// `GETUPVAL`/`SETUPVAL` and a nested `CLOSURE` can reach the captured cells.
// Only a bytecode function has one; the root chunk reserves the slot too (the
// frame is a fixed shape) but never reads it.
constexpr std::int64_t selfSlotOffset(int numRegisters, int numLocals) {
  return -kSlotSize * (numRegisters + numLocals + 1);
}

// The frame of the root chunk: six callee-saved registers are pushed (rbp is
// the file base; rbx and r12-r15 hold the arena/allocator state and the global
// table, and the System V ABI requires them preserved at the process
// boundary), then a block of `16 * (fileRegisters + fileLocals)` bytes below
// rbp holds the register file and the local slots.
//
// The chunk is entered through a `call` (from `main`), so rsp is 8 mod 16; the
// six pushes leave it 8 mod 16 and the multiple-of-16 frame keeps it there, so
// one extra 8-byte slot below the file brings it back to 0 mod 16, which every
// `call` the body makes requires. The epilogue drops it with `mov rsp, rbp`.
constexpr std::int64_t frameBytes(int fileRegisters, int fileLocals) {
  return kSlotSize * (fileRegisters + fileLocals);
}

void emitRootPrologue(CodeGen& cg, int fileRegisters, int fileLocals) {
  cg.push(X64Reg::Rbp);
  cg.push(X64Reg::Rbx);
  cg.push(X64Reg::R12);
  cg.push(X64Reg::R13);
  cg.push(X64Reg::R14);
  cg.push(X64Reg::R15);
  cg.movReg(X64Reg::Rbp, X64Reg::Rsp);
  cg.subRegImm32(X64Reg::Rsp, static_cast<std::int32_t>(frameBytes(fileRegisters, fileLocals) + 8));
}

// The state block a library build keeps in `.data` (PHASE 10.5). It has the
// same layout as a callback's context -- the closure words, the global base and
// a pointer to the arena state -- so `emitCallbackBody` can serve both once the
// context address is loaded from `.data` instead of r10. The arena state is the
// 16 bytes at +32, which the block points at with its +24 word.
constexpr std::int64_t kLibraryStateSize = 48;

void emitRootEpilogue(CodeGen& cg, int callbackStateSlot = -1, bool libraryState = false) {
  // A stored callback may run after the chunk returns (`atexit`), so publish
  // the final arena cursor/end before the frame restores the process-boundary
  // registers. A program that never registered a callback leaves the slot nil.
  if (callbackStateSlot >= 0) {
    CodeGen::Label noState = cg.newLabel();
    cg.movFromMem(X64Reg::R10, X64Reg::R15, kSlotSize * callbackStateSlot + kSlotPayload);
    cg.testReg(X64Reg::R10);
    cg.jcc(Jcc::Eq, noState);
    cg.movToMem(X64Reg::R10, 0, X64Reg::R13);
    cg.movToMem(X64Reg::R10, 8, X64Reg::R14);
    cg.bind(noState);
  }
  // A library's static block is the same shape, and it is the only way the
  // state survives: the pops below put back the C caller's r13/r14/r15, so a
  // wrapper entering later has nowhere else to read the program's from.
  if (libraryState) {
    cg.leaRipData(X64Reg::R10, 0);
    cg.movToMem(X64Reg::R10, 16, X64Reg::R15);
    cg.leaMem(X64Reg::R11, X64Reg::R10, 32);
    cg.movToMem(X64Reg::R10, 24, X64Reg::R11);
    cg.movToMem(X64Reg::R11, 0, X64Reg::R13);
    cg.movToMem(X64Reg::R11, 8, X64Reg::R14);
  }
  cg.movReg(X64Reg::Rsp, X64Reg::Rbp);
  cg.pop(X64Reg::R15);
  cg.pop(X64Reg::R14);
  cg.pop(X64Reg::R13);
  cg.pop(X64Reg::R12);
  cg.pop(X64Reg::Rbx);
  cg.pop(X64Reg::Rbp);
  cg.retInsn();
}

// The frame of a bytecode function (a child proto). It pushes only rbp: the
// arena cursor (r13), the arena end (r14) and the global table base (r15) are
// the *program's* state, not this call's, so a function must NOT save and
// restore them -- an allocation inside a function has to advance the shared
// cursor, and restoring it on return would lose the allocation. rbp is the
// caller's register-file base, so it must be preserved. One push keeps rsp
// 16-byte aligned at the body's first `call` (entry rsp % 16 == 8). The frame
// reserves one extra slot past the locals for the saved `AotClosure*` (the
// `self` the call passed in rdx), which a captured local is reached through.
// The frame slot that holds the arena cursor on entry (PHASE 14.1): one
// 16-byte slot below the closure slot, so the frame grows by 16 bytes only for
// a proto that can hand the arena back.
constexpr std::int64_t arenaMarkOffset(int numRegisters, int numLocals) {
  return -kSlotSize * (numRegisters + numLocals + 2);
}

// The two frame slots that hold rbx/r12 for a proto whose body promotes a loop
// (PHASE 14.2). They sit past the closure and arena-mark slots, so adding them
// never moves an existing one; the root chunk does not use them because its
// prologue already pushes both registers.
constexpr std::int64_t promotedSaveOffset(int numRegisters, int numLocals, bool hasMark,
                                          int which) {
  return -kSlotSize * (numRegisters + numLocals + (hasMark ? 3 : 2) + which);
}

// `markOffset` is the arena-mark slot of the frame, or 0 when the proto cannot
// hand the arena back. `savesLoopRegs` reserves and fills the two slots above.
void emitFunctionPrologue(CodeGen& cg, int fileRegisters, int fileLocals,
                          std::int64_t markOffset = 0, bool savesLoopRegs = false) {
  cg.push(X64Reg::Rbp);
  cg.movReg(X64Reg::Rbp, X64Reg::Rsp);
  // `+1` is the `self` slot every function reserves; a frame that saves an arena
  // mark reserves a slot for it as well.
  const int slots = fileLocals + (markOffset != 0 ? 2 : 1) + (savesLoopRegs ? 2 : 0);
  cg.subRegImm32(X64Reg::Rsp, static_cast<std::int32_t>(frameBytes(fileRegisters, slots)));
  if (markOffset != 0) cg.movToMem(kFileBase, markOffset, X64Reg::R13);
  if (savesLoopRegs) {
    const bool hasMark = markOffset != 0;
    cg.movToMem(kFileBase, promotedSaveOffset(fileRegisters, fileLocals, hasMark, 0), X64Reg::Rbx);
    cg.movToMem(kFileBase, promotedSaveOffset(fileRegisters, fileLocals, hasMark, 1), X64Reg::R12);
  }
}

// Restores the arena cursor to the mark when the frame's result is not an
// arena value. The primitive tags are the low ones (nil, bool, int, float,
// double), so one unsigned compare covers them; a string, array, map, closure,
// range, error or pointer result leaves the arena alone, because rewinding
// would free the value being returned.
//
// A frame can outgrow its chunk, and then the mark points into a chunk the end
// register no longer describes. Rewinding the cursor there would pair it with a
// foreign end -- an allocator bound that belongs to a different mapping -- so
// the epilogue asks whether the mark still lies inside the current chunk, whose
// `[base, end)` bounds the footer `oskel_init_arena`/`oskel_arena_grow` write at
// `[kAotArenaEnd]` carries. The test is a range check, never an ordering
// between two chunks: `mmap` hands out addresses downward, so a later chunk is
// usually *below* the one it replaced. Inside the chunk, the cursor returns to
// the mark. Outside it, the frame's allocations are dead by the static rule
// anyway, so the chunk it grew into is kept and restarted from its base: the
// next call reuses that region instead of mapping a fresh chunk per call.
void emitFunctionEpilogue(CodeGen& cg, std::int64_t markOffset = 0, int fileRegisters = 0,
                          int fileLocals = 0, bool restoresLoopRegs = false,
                          int traceTopSlot = -1) {
  if (restoresLoopRegs) {
    const bool hasMark = markOffset != 0;
    cg.movFromMem(X64Reg::Rbx, kFileBase,
                  promotedSaveOffset(fileRegisters, fileLocals, hasMark, 0));
    cg.movFromMem(X64Reg::R12, kFileBase,
                  promotedSaveOffset(fileRegisters, fileLocals, hasMark, 1));
  }
  if (markOffset != 0) {
    CodeGen::Label keep = cg.newLabel();
    CodeGen::Label grew = cg.newLabel();
    cg.cmpImm32(X64Reg::Rax, static_cast<std::int32_t>(AotTag::Double));
    cg.jcc(Jcc::A, keep);
    cg.movFromMem(X64Reg::R13, kFileBase, markOffset);  // the entry cursor
    cg.movFromMem(X64Reg::R10, kAotArenaEnd, 0);        // the current chunk's base
    cg.cmpReg(X64Reg::R13, X64Reg::R10);
    cg.jcc(Jcc::B, grew);
    cg.cmpReg(X64Reg::R13, kAotArenaEnd);
    cg.jcc(Jcc::Ae, grew);
    // The collector puts the blocks it freed on its free lists, and they all
    // sit below this high-water: rewinding past it would hand the bump path
    // the same bytes, leaving a list pointing into a live string.
    cg.movFromMem(X64Reg::R11, kAotArenaEnd, kAotArenaFooterFreeTop);
    cg.cmpReg(X64Reg::R13, X64Reg::R11);
    cg.jcc(Jcc::Ae, keep);
    cg.movReg(X64Reg::R13, X64Reg::R11);
    cg.jmp(keep);
    cg.bind(grew);
    cg.movReg(X64Reg::R13, X64Reg::R10);
    cg.bind(keep);
  }
  if (traceTopSlot >= 0) {
    // rcx, not rax/rdx: those two carry the function's result to the caller.
    cg.movFromMem(X64Reg::Rcx, kAotGlobalBase, kSlotSize * traceTopSlot + kSlotPayload);
    cg.subRegImm32(X64Reg::Rcx, 1);
    cg.movToMem(kAotGlobalBase, kSlotSize * traceTopSlot + kSlotPayload, X64Reg::Rcx);
  }
  cg.leaveInsn();
  cg.retInsn();
}

// A PC -> (line, column) side table. `offset` is relative to the chunk base;
// `line == 0` is a sentinel that marks a function prologue, so the sink walks
// past a frame whose failure happened before its first source instruction.
struct SourcePositionEntry {
  std::uint32_t offset = 0;
  std::uint16_t line = 0;
  std::uint16_t col = 0;
};

// One lowered function's range and name, for the table-mode stack trace. The
// trace builder walks the frame chain at fatal time, so the normal path no
// longer pushes a shadow record per call.
struct TraceRange {
  std::size_t start = 0;
  std::size_t end = 0;
  std::string name;
};

struct SourcePositionTable {
  std::vector<SourcePositionEntry> entries;
  std::size_t base = 0;
  // A 16-bit delta is enough for every instruction gap in practice, and a
  // column fits in one byte for every source line that is not minified. The
  // table picks the smallest encoding it can represent and falls back instead
  // of wrapping a value that would point a report at the wrong position.
  // 5: delta u16, line u16, column u8.
  // 6: delta u16, line u16, column u16.
  // 8: absolute offset u32, packed line/column u32.
  std::uint8_t encoding = 5;

  void record(std::size_t offset, int line, int col) {
    if (offset < base) return;
    const auto relative = static_cast<std::uint32_t>(offset - base);
    if (!entries.empty() && entries.back().offset == relative) {
      entries.back().line = static_cast<std::uint16_t>(line);
      entries.back().col = static_cast<std::uint16_t>(col);
      if (col > 0xFF && encoding < 6) encoding = 6;
      return;
    }
    const std::uint32_t previous = entries.empty() ? 0 : entries.back().offset;
    if (relative - previous > 0xFFFF) {
      encoding = 8;
    } else if (col > 0xFF && encoding < 6) {
      encoding = 6;
    }
    entries.push_back(
        {relative, static_cast<std::uint16_t>(line), static_cast<std::uint16_t>(col)});
  }

  std::vector<std::uint8_t> bytes() const {
    std::vector<std::uint8_t> out;
    out.reserve(entries.size() * encoding);
    if (encoding == 8) {
      for (const SourcePositionEntry& entry : entries) {
        const std::uint32_t packed =
            static_cast<std::uint32_t>(entry.line) | (static_cast<std::uint32_t>(entry.col) << 16);
        for (std::uint32_t word : {entry.offset, packed}) {
          for (int i = 0; i < 4; ++i) {
            out.push_back(static_cast<std::uint8_t>((word >> (8 * i)) & 0xFF));
          }
        }
      }
      return out;
    }
    std::uint32_t previous = 0;
    for (const SourcePositionEntry& entry : entries) {
      const std::uint16_t delta = static_cast<std::uint16_t>(entry.offset - previous);
      previous = entry.offset;
      for (std::uint16_t word : {delta, entry.line}) {
        out.push_back(static_cast<std::uint8_t>(word & 0xFF));
        out.push_back(static_cast<std::uint8_t>((word >> 8) & 0xFF));
      }
      out.push_back(static_cast<std::uint8_t>(entry.col & 0xFF));
      if (encoding == 6) out.push_back(static_cast<std::uint8_t>((entry.col >> 8) & 0xFF));
    }
    return out;
  }
};

// PHASE 7g.3: publishes `line` and `col` in the hidden globals at `lineSlot`
// and `colSlot` so the one runtime-error sink can print `FILE:LINE:COL: `. The
// stores happen only when the position changed since the previous instruction,
// so a straight-line block costs nothing extra. `lastLine`/`lastCol` are the
// values already published for this function; a negative `lineSlot` disables
// the tracking entirely and leaves the image byte-for-byte what it was before
// this existed. With `table` the same change is recorded as a PC range and no
// store is emitted; the runtime resolves it only when an error escapes.
// An opcode whose execution can raise a runtime error. The table keeps a row at
// these positions even when the line repeats: the column the VM reports for
// `print(first)` is the identifier's, not the statement's, so dropping every
// same-line row would move the caret. Data movement and control flow cannot
// fail and stay deduplicated.
bool opCanRaise(OpCode op) {
  switch (op) {
    case OpCode::LOADK:
    case OpCode::MOVE:
    case OpCode::JMP:
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE:
    case OpCode::DECLLOCAL:
    case OpCode::SETLOCAL:
    case OpCode::GETLOCAL:
    case OpCode::CLOSURE:
    case OpCode::GETUPVAL:
    case OpCode::SETUPVAL:
    case OpCode::NEWTABLE:
    case OpCode::RETURN:
    case OpCode::ARENA_MARK:
    case OpCode::ARENA_RELEASE:
    case OpCode::HALT:
      return false;
    default:
      return true;
  }
}

void emitSourcePosition(CodeGen& cg, int lineSlot, int colSlot, int line, int col, int& lastLine,
                        int& lastCol, bool force, SourcePositionTable* table) {
  if (lineSlot < 0 || line <= 0) return;
  if (table != nullptr) {
    // The side table needs one row per line plus a jump target and every
    // position whose instruction can raise. Pure subexpressions on the same
    // line would only repeat that line and inflate the table.
    if (!force && line == lastLine) {
      lastLine = line;
      lastCol = col;
      return;
    }
  } else if (!force && line == lastLine && col == lastCol) {
    return;
  }
  lastLine = line;
  lastCol = col;
  if (table != nullptr) {
    table->record(cg.offset(), line, col);
    return;
  }
  cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(line));
  cg.movToMem(kAotGlobalBase, kSlotSize * lineSlot + kSlotPayload, X64Reg::Rax);
  if (colSlot >= 0) {
    cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(col));
    cg.movToMem(kAotGlobalBase, kSlotSize * colSlot + kSlotPayload, X64Reg::Rax);
  }
}

// The provisional register assignment of one proto, one row per instruction.
// `in`/`out` hold, for every virtual register, the callee-saved slot (0 is
// `rbx`, 1 is `r12`) that carries its payload on entry to and exit from that
// instruction, or -1 when the value lives in its frame slot. The tag always
// stays in the slot: an `AotValue` is 16 bytes and one register is 8, so the
// allocation moves the payload and leaves the tag where it already is.
//
// Every value here is one a helper never reads from the register file by
// address: `buildProtoSlots` leaves a value in its slot when a call's argument
// window or a concat part would need it there, because the copy back costs the
// store the register was meant to save.
struct ProtoSlots {
  int registers = 0;
  std::vector<int> in;
  std::vector<int> out;
  bool any = false;
};

struct SlotState {
  const ProtoSlots* slots = nullptr;
  std::size_t index = 0;
};

// The assignment in force while one instruction is emitted. `lowerInstruction`
// pushes one and the emitters read it through `loadValue`/`storeValue`; a
// nested emission (a concat replay) restores the outer one on the way out.
const SlotState* gSlotState = nullptr;

struct ScopedSlots {
  SlotState state;
  const SlotState* previous = nullptr;
  ScopedSlots(const ProtoSlots* slots, std::size_t index) {
    state.slots = slots;
    state.index = index;
    previous = gSlotState;
    gSlotState = &state;
  }
  ~ScopedSlots() { gSlotState = previous; }
  ScopedSlots(const ScopedSlots&) = delete;
  ScopedSlots& operator=(const ScopedSlots&) = delete;
};

constexpr X64Reg physRegOf(int slot) { return slot == 0 ? X64Reg::Rbx : X64Reg::R12; }

int assignedIn(int reg) {
  if (gSlotState == nullptr || gSlotState->slots == nullptr) return -1;
  const ProtoSlots& slots = *gSlotState->slots;
  if (reg < 0 || reg >= slots.registers) return -1;
  return slots.in[gSlotState->index * static_cast<std::size_t>(slots.registers) +
                  static_cast<std::size_t>(reg)];
}

int assignedOut(int reg) {
  if (gSlotState == nullptr || gSlotState->slots == nullptr) return -1;
  const ProtoSlots& slots = *gSlotState->slots;
  if (reg < 0 || reg >= slots.registers) return -1;
  return slots.out[gSlotState->index * static_cast<std::size_t>(slots.registers) +
                   static_cast<std::size_t>(reg)];
}

// Loads register `index` into `tag`:`payload`. The tag comes from the slot; the
// payload comes from the callee-saved register when the allocation put it
// there, and from the slot otherwise.
void loadValue(CodeGen& cg, int index, X64Reg tag, X64Reg payload) {
  const int phys = assignedIn(index);
  if (phys >= 0) {
    const X64Reg from = physRegOf(phys);
    if (payload != from) cg.movReg(payload, from);
    cg.movFromMem(tag, kFileBase, slotOffset(index));
    return;
  }
  cg.movFromMem(tag, kFileBase, slotOffset(index));
  cg.movFromMem(payload, kFileBase, slotOffset(index) + kSlotPayload);
}

// Stores `tag`:`payload` into register `index`. The tag always goes to the
// slot; the payload goes to the callee-saved register when the allocation gave
// the value one, and to the slot otherwise.
void storeValue(CodeGen& cg, int index, X64Reg tag, X64Reg payload) {
  cg.movToMem(kFileBase, slotOffset(index), tag);
  const int phys = assignedOut(index);
  if (phys >= 0) {
    const X64Reg to = physRegOf(phys);
    if (to != payload) cg.movReg(to, payload);
    return;
  }
  cg.movToMem(kFileBase, slotOffset(index) + kSlotPayload, payload);
}

// Copies an assigned payload back into its slot, so a contiguous argument
// window or a helper that takes the slot's address sees the current value. The
// tag is already there: every definition stores it. The plan keeps a value in
// its slot when this would be needed, so the call is a no-op on a planned
// value and a safety net on one the analysis missed.
void materializeValue(CodeGen& cg, int index) {
  const int phys = assignedIn(index);
  if (phys < 0) return;
  cg.movToMem(kFileBase, slotOffset(index) + kSlotPayload, physRegOf(phys));
}

// Reads both halves from the slot, ignoring the assignment. Used after a helper
// wrote a slot directly (`ITER`'s cursor and value) so the register copy can be
// brought up to date.
void loadSlotRaw(CodeGen& cg, int index, X64Reg tag, X64Reg payload) {
  cg.movFromMem(tag, kFileBase, slotOffset(index));
  cg.movFromMem(payload, kFileBase, slotOffset(index) + kSlotPayload);
}

// Stores a payload held in `payload` (the tag is already written) into the
// register or slot the definition at the current instruction calls for.
void storePayloadFrom(CodeGen& cg, int index, X64Reg payload) {
  const int phys = assignedOut(index);
  if (phys >= 0) {
    const X64Reg to = physRegOf(phys);
    if (to != payload) cg.movReg(to, payload);
    return;
  }
  cg.movToMem(kFileBase, slotOffset(index) + kSlotPayload, payload);
}

// Loads a 64-bit immediate into a register slot as an integer value.
void loadIntImmediate(CodeGen& cg, int index, std::int64_t value) {
  cg.movImmToMem(kFileBase, slotOffset(index), static_cast<std::int64_t>(AotTag::Int));
  cg.movImm(kTmpTag, value);
  storePayloadFrom(cg, index, kTmpTag);
}

// Loads a boolean immediate into a register slot.
void loadBoolImmediate(CodeGen& cg, int index, bool value) {
  cg.movImmToMem(kFileBase, slotOffset(index), static_cast<std::int64_t>(AotTag::Bool));
  if (assignedOut(index) >= 0) {
    cg.movImm(physRegOf(assignedOut(index)), value ? 1 : 0);
  } else {
    cg.movImmToMem(kFileBase, slotOffset(index) + kSlotPayload, value ? 1 : 0);
  }
}

// Loads nil into a register slot.
void loadNilImmediate(CodeGen& cg, int index) {
  cg.movImmToMem(kFileBase, slotOffset(index), static_cast<std::int64_t>(AotTag::Nil));
  if (assignedOut(index) >= 0) {
    cg.movImm(physRegOf(assignedOut(index)), 0);
  } else {
    cg.movImmToMem(kFileBase, slotOffset(index) + kSlotPayload, 0);
  }
}

// Loads a float/double immediate into a register slot. The payload is the
// IEEE-754 bit pattern of the (already widened) binary64 value, exactly the
// representation the runtime helpers expect.
void loadFloatingImmediate(CodeGen& cg, int index, double value, AotTag tag) {
  cg.movImmToMem(kFileBase, slotOffset(index), static_cast<std::int64_t>(tag));
  cg.movImm(kTmpTag, static_cast<std::int64_t>(doubleBits(value)));
  storePayloadFrom(cg, index, kTmpTag);
}

// Loads a string constant into a register slot. The payload is the address of
// an `AotString` laid out in the image (see `StringConstant`): a `lea` of the
// header, since the bytes live in the code buffer, not in the register file.
void loadStringImmediate(CodeGen& cg, int index, CodeGen::Label dataLabel) {
  cg.movImmToMem(kFileBase, slotOffset(index), static_cast<std::int64_t>(AotTag::Str));
  cg.leaRipLabel(kTmpTag, dataLabel);
  storePayloadFrom(cg, index, kTmpTag);
}

// The two registers that carry an `AotValue`: its tag and its payload. The
// emitters take the pair as a parameter instead of assuming rdi:rsi/rdx:rcx, so
// a value the register allocation keeps in a callee-saved register can be read
// where it lives. The defaults are the canonical pair, so a call site that does
// not pass one emits exactly what it did before.
struct ValuePair {
  X64Reg tag;
  X64Reg payload;
};

constexpr ValuePair kLeftPair{X64Reg::Rdi, X64Reg::Rsi};
constexpr ValuePair kRightPair{X64Reg::Rdx, X64Reg::Rcx};

// An `int` constant a `LOADK` immediately before its only use defined, folded
// into the consumer's fast path. The `LOADK` is not emitted at all: the value
// is dead after the consumer, so nothing reads the slot and the two stores that
// would have put it there go with it. The consumer then takes the constant as
// an immediate instead of loading it and type-checking it, which is four
// memory accesses and a `cmp` fewer for `x + 1`.
struct FoldedOperand {
  bool folded = false;
  int reg = -1;  // the register the constant was defined in
  AotTag tag = AotTag::Int;
  std::int64_t value = 0;  // the payload: an int, 0/1, or a binary64 bit pattern
};

// Stores a folded constant into a register slot the way `LOADK` would, minus
// the instruction that defined it: the tag and the payload go straight to the
// callee-saved register when the value has one, and to the slot otherwise.
void storeFoldedImmediate(CodeGen& cg, int index, AotTag tag, std::int64_t payload) {
  cg.movImmToMem(kFileBase, slotOffset(index), static_cast<std::int64_t>(tag));
  if (assignedOut(index) >= 0) {
    cg.movImm(physRegOf(assignedOut(index)), payload);
  } else {
    cg.movImmToMem(kFileBase, slotOffset(index) + kSlotPayload, payload);
  }
}

// Moves a value from the pair it lives in to the pair a runtime helper expects.
// The pairs used here never overlap the destination in a conflicting order, so
// the two moves are independent; the defaults make it a no-op.
void movePairTo(CodeGen& cg, ValuePair from, ValuePair to) {
  if (from.tag != to.tag) cg.movReg(to.tag, from.tag);
  if (from.payload != to.payload) cg.movReg(to.payload, from.payload);
}

// Emits a call to a runtime helper that takes two `AotValue`s (rdi:rsi,
// rdx:rcx) plus a 64-bit selector in r8, and stores the returned `AotValue`
// (rax:rdx) in register `dst`.
void callBinaryWithSelector(CodeGen& cg, CodeGen::Label helper, int lhs, int rhs, int dst,
                            std::int64_t selector, bool lhsInRegs, ValuePair lhsPair = kLeftPair,
                            ValuePair rhsPair = kRightPair) {
  if (!lhsInRegs) loadValue(cg, lhs, lhsPair.tag, lhsPair.payload);
  loadValue(cg, rhs, rhsPair.tag, rhsPair.payload);
  movePairTo(cg, lhsPair, kLeftPair);
  movePairTo(cg, rhsPair, kRightPair);
  cg.movImm(X64Reg::R8, selector);
  cg.callLabel(helper);
  storeValue(cg, dst, X64Reg::Rax, X64Reg::Rdx);
}

// The integer arithmetic a helper implements with a wrapping `add`/`sub`/`imul`
// (see `emitArith`), inlined for the common `int op int` case. Both tag checks
// run before anything is written, so a pair that is not int/int reaches the
// helper with its operands untouched -- floats, strings and arrays concatenate
// there, and so does the unsupported-operand message.
//
// The result is left in **rdi:rsi**, the pair the next instruction loads its
// left operand from, and its tag is already `Int` in rdi: the check above only
// falls through when it is. The fast path therefore stores the pair it holds
// instead of moving it to rax:rdx first, and `lhsInRegs` is the other half of
// the same trade -- the value of `lhs` is still in rdi:rsi from the instruction
// just emitted, so it is not reloaded. The caller decides that: the value has
// to really be there, so `lowerInstruction` keeps the carry only across the
// instructions whose own emission leaves the pair alone, and drops it at a jump
// target.
enum class IntArith { Add, Sub, Mul };

void emitIntArith(CodeGen& cg, CodeGen::Label helper, int lhs, int rhs, int dst, IntArith op,
                  std::int64_t selector, bool lhsInRegs, ValuePair lhsPair = kLeftPair,
                  ValuePair rhsPair = kRightPair, FoldedOperand lhsImm = {},
                  FoldedOperand rhsImm = {}, bool provenInt = false) {
  // The inline body: both operands are ints in the caller's pair, so the
  // arithmetic wraps exactly as the helper's int path does. `provenInt` says
  // the type analysis proved both operand slots hold an int, so the tag checks
  // and the helper behind them cannot be reached.
  auto loadOperands = [&]() {
    if (!lhsInRegs && !lhsImm.folded) loadValue(cg, lhs, lhsPair.tag, lhsPair.payload);
    if (!rhsImm.folded) loadValue(cg, rhs, rhsPair.tag, rhsPair.payload);
    if (lhsImm.folded) {
      // The tag is `Int` by construction and the result pair carries it out.
      cg.movImm(lhsPair.tag, static_cast<std::int64_t>(AotTag::Int));
      cg.movImm(lhsPair.payload, lhsImm.value);
    }
  };
  auto emitOp = [&]() {
    const bool rhsFits = rhsImm.value >= -2147483648LL && rhsImm.value <= 2147483647LL;
    if (rhsImm.folded && !rhsFits) cg.movImm(rhsPair.payload, rhsImm.value);
    switch (op) {
      case IntArith::Add:
        if (rhsImm.folded && rhsFits)
          cg.addImm32(lhsPair.payload, static_cast<std::int32_t>(rhsImm.value));
        else
          cg.addReg(lhsPair.payload, rhsPair.payload);
        break;
      case IntArith::Sub:
        if (rhsImm.folded && rhsFits)
          cg.subRegImm32(lhsPair.payload, static_cast<std::int32_t>(rhsImm.value));
        else
          cg.subReg(lhsPair.payload, rhsPair.payload);
        break;
      case IntArith::Mul:
        if (rhsImm.folded && rhsFits)
          cg.imulImm32(lhsPair.payload, lhsPair.payload, static_cast<std::int32_t>(rhsImm.value));
        else
          cg.imulReg(lhsPair.payload, rhsPair.payload);
        break;
    }
  };
  if (provenInt) {
    loadOperands();
    emitOp();
    storeValue(cg, dst, lhsPair.tag, lhsPair.payload);
    return;
  }
  CodeGen::Label slow = cg.newLabel();
  CodeGen::Label done = cg.newLabel();
  loadOperands();
  if (!lhsImm.folded) {
    cg.cmpImm32(lhsPair.tag, static_cast<std::int32_t>(AotTag::Int));
    cg.jcc(Jcc::Ne, slow);
  }
  if (!rhsImm.folded) {
    cg.cmpImm32(rhsPair.tag, static_cast<std::int32_t>(AotTag::Int));
    cg.jcc(Jcc::Ne, slow);
  }
  emitOp();
  cg.jmp(done);
  cg.bind(slow);
  // The helper reads the canonical pair; the result comes back in rax:rdx and
  // returns to the pair this function answers in. A folded operand is
  // materialized here as the tagged value the helper expects.
  if (lhsImm.folded) {
    cg.movImm(kLeftPair.tag, static_cast<std::int64_t>(AotTag::Int));
    cg.movImm(kLeftPair.payload, lhsImm.value);
  } else {
    movePairTo(cg, lhsPair, kLeftPair);
  }
  if (rhsImm.folded) {
    cg.movImm(kRightPair.tag, static_cast<std::int64_t>(AotTag::Int));
    cg.movImm(kRightPair.payload, rhsImm.value);
  } else {
    movePairTo(cg, rhsPair, kRightPair);
  }
  cg.movImm(X64Reg::R8, selector);
  cg.callLabel(helper);
  if (lhsPair.tag != X64Reg::Rax) cg.movReg(lhsPair.tag, X64Reg::Rax);
  if (lhsPair.payload != X64Reg::Rdx) cg.movReg(lhsPair.payload, X64Reg::Rdx);
  cg.bind(done);
  storeValue(cg, dst, lhsPair.tag, lhsPair.payload);
}

// `R[dst] = R[lhs] <cond> R[rhs]` for two ints, which the helper's ordering
// path answers with a signed compare and a `{Bool, 0|1}` result. Every other
// pair (numbers of mixed type, strings, bools, the error) stays in the helper.
void emitIntCompare(CodeGen& cg, CodeGen::Label helper, int lhs, int rhs, int dst,
                    std::int64_t selector, Jcc cond, bool lhsInRegs, ValuePair lhsPair = kLeftPair,
                    ValuePair rhsPair = kRightPair, FoldedOperand lhsImm = {},
                    FoldedOperand rhsImm = {}, bool provenInt = false) {
  // The inline body: two ints compare signed and the result is `{Bool, 0|1}`
  // in rax:rdx. `provenInt` says the type analysis proved both operand slots
  // hold an int, so the tag checks and the helper behind them cannot be
  // reached.
  auto loadOperands = [&]() {
    if (!lhsInRegs && !lhsImm.folded) loadValue(cg, lhs, lhsPair.tag, lhsPair.payload);
    if (!rhsImm.folded) loadValue(cg, rhs, rhsPair.tag, rhsPair.payload);
    if (lhsImm.folded) cg.movImm(lhsPair.payload, lhsImm.value);
  };
  auto emitOp = [&]() {
    const bool rhsFits = rhsImm.value >= -2147483648LL && rhsImm.value <= 2147483647LL;
    if (rhsImm.folded && !rhsFits) cg.movImm(rhsPair.payload, rhsImm.value);
    cg.xorReg(X64Reg::Rax, X64Reg::Rax);  // xor first: it writes the flags
    if (rhsImm.folded && rhsFits)
      cg.cmpImm32(lhsPair.payload, static_cast<std::int32_t>(rhsImm.value));
    else
      cg.cmpReg(lhsPair.payload, rhsPair.payload);
    cg.setcc(cond, X64Reg::Rax);
    cg.movzx(X64Reg::Rax, X64Reg::Rax);
    cg.movReg(X64Reg::Rdx, X64Reg::Rax);
    cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(AotTag::Bool));
  };
  if (provenInt) {
    loadOperands();
    emitOp();
    storeValue(cg, dst, X64Reg::Rax, X64Reg::Rdx);
    return;
  }
  CodeGen::Label slow = cg.newLabel();
  CodeGen::Label done = cg.newLabel();
  loadOperands();
  if (!lhsImm.folded) {
    cg.cmpImm32(lhsPair.tag, static_cast<std::int32_t>(AotTag::Int));
    cg.jcc(Jcc::Ne, slow);
  }
  if (!rhsImm.folded) {
    cg.cmpImm32(rhsPair.tag, static_cast<std::int32_t>(AotTag::Int));
    cg.jcc(Jcc::Ne, slow);
  }
  emitOp();
  cg.jmp(done);
  cg.bind(slow);
  if (lhsImm.folded) {
    cg.movImm(kLeftPair.tag, static_cast<std::int64_t>(AotTag::Int));
    cg.movImm(kLeftPair.payload, lhsImm.value);
  } else {
    movePairTo(cg, lhsPair, kLeftPair);
  }
  if (rhsImm.folded) {
    cg.movImm(kRightPair.tag, static_cast<std::int64_t>(AotTag::Int));
    cg.movImm(kRightPair.payload, rhsImm.value);
  } else {
    movePairTo(cg, rhsPair, kRightPair);
  }
  cg.movImm(X64Reg::R8, selector);
  cg.callLabel(helper);
  cg.bind(done);
  storeValue(cg, dst, X64Reg::Rax, X64Reg::Rdx);
}

// PHASE 7c.1 still lowers a subset. Floats and strings need the arena and
// their own tags (7c.1b); calls and collections need frames and the allocator
// (7c.2c/7c.3). Every other opcode raises a `LoweringError`
// instead of emitting wrong code.
[[noreturn]] void unsupported(const char* opName, const char* phase) {
  throw LoweringError(std::string("lowering: opcode '") + opName + "' needs runtime support (" +
                      phase + ")");
}

// Emits a call to a runtime helper that takes one `AotValue` (in rdi:rsi) and
// returns one (in rax:rdx), then stores the result in register `dst`.
// `inRegs` says the operand is already in rdi:rsi, left there by the
// instruction emitted immediately before this one (see `emitIntArith`).
void callUnary(CodeGen& cg, CodeGen::Label helper, int src, int dst, bool inRegs,
               ValuePair srcPair = kLeftPair) {
  if (!inRegs) loadValue(cg, src, srcPair.tag, srcPair.payload);
  movePairTo(cg, srcPair, kLeftPair);
  cg.callLabel(helper);
  storeValue(cg, dst, X64Reg::Rax, X64Reg::Rdx);
}

// Same, for a helper taking two `AotValue`s (rdi:rsi, rdx:rcx).
void callBinary(CodeGen& cg, CodeGen::Label helper, int lhs, int rhs, int dst, bool lhsInRegs,
                ValuePair lhsPair = kLeftPair, ValuePair rhsPair = kRightPair) {
  if (!lhsInRegs) loadValue(cg, lhs, lhsPair.tag, lhsPair.payload);
  loadValue(cg, rhs, rhsPair.tag, rhsPair.payload);
  movePairTo(cg, lhsPair, kLeftPair);
  movePairTo(cg, rhsPair, kRightPair);
  cg.callLabel(helper);
  storeValue(cg, dst, X64Reg::Rax, X64Reg::Rdx);
}

// Every instruction a jump can land on, per proto. A store emitted for the
// fall-through path may be skipped on the jumping path, so these indices
// publish their line unconditionally (PHASE 7g.3).
// `labels` carries one entry per instruction plus a trailing one for
// `code.size()`. The VM accepts a target of exactly `size` -- a jump past the
// last instruction falls off the end, which is an implicit `return nil` -- so
// the lowerer binds that address to an end label that publishes nil and runs
// the frame's epilogue. Rejecting it here would diverge from the VM.
CodeGen::Label jumpTarget(const Instruction& instr, const Bytecode& proto,
                          const std::vector<CodeGen::Label>& labels) {
  if (instr.jump < 0 || static_cast<std::size_t>(instr.jump) > proto.code.size()) {
    throw LoweringError("lowering: jump target " + std::to_string(instr.jump) +
                        " is outside the code (size " + std::to_string(proto.code.size()) + ")");
  }
  return labels[static_cast<std::size_t>(instr.jump)];
}

// A string constant laid out in the image: an 8-byte length, then the bytes.
// `label` is bound at the header once the code is complete.
struct StringConstant {
  CodeGen::Label label;
  std::string bytes;
};

void loadMemberName(CodeGen& cg, const Bytecode& proto, int c, X64Reg tag, X64Reg payload,
                    std::vector<StringConstant>& stringConstants) {
  const Value& value = proto.constants.at(static_cast<std::size_t>(-c - 1));
  if (!value.isStr()) {
    throw LoweringError("lowering: member name is not a string constant");
  }
  StringConstant constant{cg.newLabel(), value.asStr()};
  cg.movImm(tag, static_cast<std::int64_t>(AotTag::Str));
  cg.leaRipLabel(payload, constant.label);
  stringConstants.push_back(std::move(constant));
}

// Global variables (PHASE 7c.2a). The compiler names a global by a string
// constant index (`instruction.b`), but the binary has no strings: each
// distinct name gets an index into a flat `AotValue` array. The lowerer
// derives the map from the code itself, in first-assignment order, so the
// `Bytecode` structure and the `.oskc` format stay unchanged.
//
// A `GETGLOBAL` of a name the program never assigns is a lowering error naming
// the variable, the compile-time counterpart of the hosted engine's run-time
// `undefined variable`. Builtins (`print`, ...) are globals the hosted engine
// installs up front; the AOT backend has no builtins until calls land
// (7c.2c), at which point they will be seeded as pre-assigned here.
//
// The key is the *name*, not the constant index: each proto has its own
// constant pool, so index 3 in the root and index 3 in a function are usually
// different names, and a recursion (`fact` reading `fact`) must resolve to one
// slot across protos.
struct GlobalSlots {
  std::unordered_map<std::string, int> slotOfName;
  int count = 0;
  // Names whose slot the chunk fills before the program runs: a builtin with a
  // stub, a resolved `extern "C"` thunk, and the hidden runtime slots. A read
  // of one of these can never observe `Unset`, so it needs no check.
  std::unordered_set<std::string> seeded;
  // The names the chunk declares as host bindings (`native fn`, `extern "C"`).
  // A declaration compiles to `GETGLOBAL N; SETGLOBAL N`; the read is the
  // compiler's shape for "resolve the host binding", not a use of the value, so
  // it must not trip the unset check when the binding has no stub (PHASE 7f.1).
  std::unordered_set<std::string> hostBindings;
};

// The name of the hidden global that holds the `mt19937_64` state for
// `random()`/`seed()` (PHASE 7c.5b.6). The state is 312 words plus a cursor, so
// it lives in the global table (which the arena backs) rather than in a
// register: the image has no writable data segment, and a callee-saved register
// would have to be reserved across every helper. The name cannot collide with a
// program's, because the lexer rejects `$` in an identifier.
constexpr const char* kAotRandomStateGlobal = "$randomState";
constexpr const char* kAotMutexTableGlobal = "$mutexTable";
constexpr const char* kAotChannelTableGlobal = "$channelTable";
// The Float/Double formatters (print, `str`, `$str` and the repr builder) share
// one arena block -- the dtoa `Scratch` plus its text buffer -- instead of
// reserving it on the stack at every call site (BACKLOG §6 item 15).
constexpr const char* kAotDtoaBlockGlobal = "$dtoaBlock";
// The hidden global that points at the shared block holding the arena cursor and
// end across a C callback. A C caller expects r13/r14/r15 preserved, but those
// are the Oskel arena/global state, so the callback body parks them here while
// C runs and reloads them for the next callback.
constexpr const char* kAotCallbackStateGlobal = "$callbackState";

// The name of the hidden global that holds the address of the innermost active
// `pcall` handler record (BACKLOG §6 item 4). The error sink is reached by an
// ordinary `call`, so it cannot see the `pcall` frame; the record's address
// therefore travels through the global table, which the arena backs. Reserved
// only when the program calls `pcall`, so a program that does not keeps its
// image byte for byte.
constexpr const char* kAotPcallHandlerGlobal = "$pcallHandler";
// The arena collector's state block (PHASE 14.2): the free lists, the chunk
// list and the counters every allocation consults. Reserved unconditionally --
// unlike the tables above, there is no program shape that skips the allocator.
constexpr const char* kAotGcStateGlobal = "$gcState";
constexpr const char* kAotPcallKeyGlobal = "$pcallKey";

// The names of the two hidden globals the `clock()` and `args()` builtins read
// (BACKLOG §6 item 25). Both hold a value the chunk can only obtain at entry and
// both are needed from inside an ordinary builtin call, so they travel through
// the global table like the `random` state and the `pcall` handler. Each slot is
// reserved only when the program uses its builtin, so a program that does not
// keeps its image byte for byte.
constexpr const char* kAotClockOriginGlobal = "$clockOrigin";
constexpr const char* kAotArgsGlobal = "$args";

// The literal C prototypes a `cfn()` call can name, one per distinct text. How
// an argument travels is an ABI decision, so it is made when the image is
// built: the prototype has to be a literal in the constant pool, and every
// string that parses as one is offered, because which call site passes it is a
// run-time decision (a program may keep the text in a variable).
std::vector<std::string> collectCfnSignatureTexts(const std::vector<const Bytecode*>& protos) {
  std::vector<std::string> texts;
  std::unordered_set<std::string> seen;
  for (const Bytecode* proto : protos) {
    for (const Value& constant : proto->constants) {
      if (!constant.isStr()) continue;
      const std::string& text = constant.asStr();
      if (text.empty()) continue;
      ffi::DynamicSignature parsed;
      std::string problem;
      if (!ffi::parseSignature(text, parsed, problem)) continue;
      if (seen.insert(text).second) texts.push_back(text);
    }
  }
  return texts;
}

// Narrows the compiler's `extern "C"` declarations to the thunks the hosted
// backend resolves through the system linker (PHASE 7f.5, structs in 7f.7).
//
// The compiler records the full ABI signature on each `ExternSymbol`; a thunk
// needs the flattened register classes, so this walks every proto's externs and
// produces one `AotExternThunk` per symbol whose every parameter and return is
// expressible: a scalar, or a struct that fits in two eightbytes (a class-MEMORY
// struct is stack-passed, and supported too). The first six integer/pointer
// eightbytes use the System V GPRs and any further one spills to the outgoing
// stack area; a register-class struct that does not fit the remaining registers
// is passed wholly on the stack. A callback is left out:
// `collectGlobals` then rejects it exactly as before, so the unsupported shapes
// keep their clean build error instead of compiling to a thunk that would
// marshal the wrong registers. A C variadic is expressible (PHASE 7f.5): its
// declared parameters are the fixed prefix and the thunk walks the tail at run
// time, so the prefix is placed by the ordinary path -- a struct there included
// (PHASE 7f.14) -- and only the tail is special. The prefix must stay in the
// registers, because the tail's outgoing area is reserved below the fixed frame;
// a prefix that spills is refused, and `rejected` records why so `collectGlobals`
// can name the reason instead of the generic "no stub" message when the program
// uses the symbol.
//
// Deduplicated by symbol name: several protos may declare the same C function
// (`std.math` and a user block both naming `abs`), and one thunk serves all of
// them, seeded into the single global slot the name resolves to.
std::vector<AotExternThunk> collectExternThunks(
    CodeGen& cg, const std::vector<const Bytecode*>& protos,
    std::unordered_set<std::string>& resolved, std::vector<AotCallbackSignature>& callbacks,
    Abi abi, std::unordered_map<std::string, std::string>* rejected = nullptr,
    const std::vector<std::string>& cfnTexts = {},
    std::vector<std::size_t>* cfnThunkIndex = nullptr) {
  std::vector<AotExternThunk> thunks;
  std::unordered_set<std::string> seen;
  // The Microsoft x64 ABI uses four integer and four SSE argument registers,
  // reserves 32 bytes of shadow space and passes a struct by reference; the
  // thunk supports the scalar/pointer surface there and rejects the aggregate
  // and callback shapes with a dedicated message instead of marshalling the
  // wrong registers.
  const bool win64 = abi == Abi::Win64;
  const int gprLimit = win64 ? 4 : 6;
  const int sseLimit = win64 ? 4 : 8;

  // One data-island label per field name, recursively, so a nested struct's
  // marshalling reads its own keys exactly like a top-level one.
  auto makeAotStruct = [&](auto&& self, const ffi::StructLayout& layout) -> AotStructLayout {
    AotStructLayout entry;
    entry.layout = layout;
    entry.fieldNameLabels.reserve(layout.fields.size());
    entry.nested.reserve(layout.nested.size());
    for (std::size_t f = 0; f < layout.fields.size(); ++f) {
      entry.fieldNameLabels.push_back(cg.newLabel());
      entry.nested.push_back(self(self, layout.nested[f]));
    }
    return entry;
  };
  // The C side of a callback: its scalar parameters classified by the System V
  // ABI, and its return class. The body is a shared machine-code function, so
  // two declarations of the same shape share one entry. A struct return is
  // supported too: the body rebuilds the map's fields into the C bytes and
  // loads them into the return registers (or the hidden `sret` buffer).
  auto callbackIndex = [&](const ffi::TypeSpec& spec) -> int {
    AotCallbackSignature signature;
    signature.win64 = win64;
    if (spec.callbackReturnsStruct) {
      std::string reason;
      if (!ffi::buildStructLayout(spec.callbackReturnFields, signature.returnStruct.layout,
                                  reason)) {
        throw LoweringError("lowering: " + reason);
      }
      signature.returnsStruct = true;
      signature.returnMemory = win64 ? !ffi::win64StructInRegister(signature.returnStruct.layout)
                                     : signature.returnStruct.layout.isMemory;
      signature.returns = ffi::ReturnClass::Struct;
      signature.returnStruct = makeAotStruct(makeAotStruct, signature.returnStruct.layout);
    } else {
      signature.returnType = spec.callbackReturn;
      if (spec.callbackReturn.empty() || spec.callbackReturn == "void") {
        signature.returns = ffi::ReturnClass::Void;
      } else if (!ffi::classifyReturn(spec.callbackReturn, signature.returns) ||
                 signature.returns == ffi::ReturnClass::Struct) {
        throw LoweringError("lowering: callback return type '" + spec.callbackReturn +
                            "' cannot cross the C boundary");
      }
    }
    // System V keeps independent GPR/SSE counters and uses rdi for a class-
    // MEMORY return; Win64 assigns registers by argument position and uses rcx
    // for every struct return it cannot fit in one register. In both ABIs a
    // hidden `sret` pointer consumes the first position.
    int gpr = signature.returnMemory ? 1 : 0;
    int sse = 0;
    int position = signature.returnMemory ? 1 : 0;
    std::int64_t stack = 0;
    std::int64_t nextStructBuf = 0;
    signature.arity = spec.callbackParamSpecs.empty() ? spec.callbackParams.size()
                                                      : spec.callbackParamSpecs.size();
    signature.params.reserve(signature.arity);
    for (std::size_t i = 0; i < signature.arity; ++i) {
      ffi::TypeSpec declared;
      if (i < spec.callbackParamSpecs.size()) {
        declared = spec.callbackParamSpecs[i];
      } else {
        declared.scalarType = spec.callbackParams[i];
      }
      if (declared.isStruct) {
        ffi::StructLayout layout;
        std::string reason;
        if (!ffi::buildStructLayout(declared.fields, layout, reason)) {
          throw LoweringError("lowering: " + reason);
        }
        const int index = static_cast<int>(signature.structs.size());
        AotStructLayout entry = makeAotStruct(makeAotStruct, layout);
        entry.bufOffset = nextStructBuf;
        nextStructBuf += std::max<std::int64_t>(
            kSlotSize,
            (static_cast<std::int64_t>(layout.size) + kSlotSize - 1) / kSlotSize * kSlotSize);
        if (win64) {
          AotCallbackParam param;
          param.cls = ffi::ParamClass::Int;
          param.type = "int64";
          param.argIndex = static_cast<int>(i);
          param.structIndex = index;
          param.eightbyte = 0;
          if (ffi::win64StructInRegister(layout)) {
            if (position < 4) {
              param.gpr = position;
            } else {
              param.stackOffset = stack;
              stack += 8;
            }
          } else {
            // Every other size is passed by reference.
            param.memory = true;
            param.win64ByRef = true;
            if (position < 4) {
              param.gpr = position;
            } else {
              param.stackOffset = stack;
              stack += 8;
            }
          }
          ++position;
          signature.params.push_back(std::move(param));
          signature.structs.push_back(std::move(entry));
          continue;
        }
        int needGpr = 0;
        int needSse = 0;
        for (int e = 0; e < layout.eightbyteCount; ++e) {
          if (layout.eightbyte[e] == 'S')
            ++needSse;
          else
            ++needGpr;
        }
        if (layout.isMemory || gpr + needGpr > 6 || sse + needSse > 8) {
          AotCallbackParam param;
          param.cls = ffi::ParamClass::Int;
          param.argIndex = static_cast<int>(i);
          param.structIndex = index;
          param.memory = true;
          param.stackOffset = stack;
          stack += static_cast<std::int64_t>((layout.size + 7) / 8 * 8);
          signature.params.push_back(std::move(param));
        } else {
          for (int e = 0; e < layout.eightbyteCount; ++e) {
            AotCallbackParam param;
            param.argIndex = static_cast<int>(i);
            param.eightbyte = e;
            param.structIndex = index;
            if (layout.eightbyte[e] == 'S') {
              param.cls = ffi::ParamClass::Double;
              param.type = "double";
              param.sse = sse++;
            } else {
              param.cls = ffi::ParamClass::Int;
              param.type = "int64";
              param.gpr = gpr++;
            }
            signature.params.push_back(std::move(param));
          }
        }
        signature.structs.push_back(std::move(entry));
        continue;
      }
      const std::string type = declared.scalarType.empty() ? "int32" : declared.scalarType;
      ffi::ParamClass cls = ffi::ParamClass::Int;
      if (!ffi::classifyParam(type, cls)) {
        throw LoweringError("lowering: callback parameter type '" + type +
                            "' cannot cross the C boundary");
      }
      AotCallbackParam param;
      param.cls = cls;
      param.type = type;
      param.argIndex = static_cast<int>(i);
      const bool floating = cls == ffi::ParamClass::Float || cls == ffi::ParamClass::Double;
      if (win64) {
        if (position < 4) {
          if (floating) {
            param.sse = position;
          } else {
            param.gpr = position;
          }
        } else {
          param.stackOffset = stack;
          stack += 8;
        }
        ++position;
      } else if (floating) {
        if (sse < 8) {
          param.sse = sse++;
        } else {
          param.stackOffset = stack;
          stack += 8;
        }
      } else if (gpr < 6) {
        param.gpr = gpr++;
      } else {
        param.stackOffset = stack;
        stack += 8;
      }
      signature.params.push_back(std::move(param));
    }
    auto sameStructLayout = [](auto&& self, const ffi::StructLayout& a,
                               const ffi::StructLayout& b) -> bool {
      if (a.size != b.size || a.fields.size() != b.fields.size() ||
          a.nested.size() != b.nested.size()) {
        return false;
      }
      for (std::size_t k = 0; k < a.fields.size(); ++k) {
        if (a.fields[k].name != b.fields[k].name || a.fields[k].type != b.fields[k].type) {
          return false;
        }
        if (!self(self, a.nested[k], b.nested[k])) return false;
      }
      return true;
    };
    for (std::size_t i = 0; i < callbacks.size(); ++i) {
      if (callbacks[i].win64 != signature.win64) continue;
      if (callbacks[i].returnsStruct != signature.returnsStruct) continue;
      if (callbacks[i].returns != signature.returns) continue;
      if (callbacks[i].returnType != signature.returnType) continue;
      if (signature.returnsStruct &&
          !sameStructLayout(sameStructLayout, callbacks[i].returnStruct.layout,
                            signature.returnStruct.layout)) {
        continue;
      }
      if (callbacks[i].arity != signature.arity) continue;
      if (callbacks[i].structs.size() != signature.structs.size()) continue;
      bool same = true;
      for (std::size_t k = 0; k < signature.structs.size(); ++k) {
        if (!sameStructLayout(sameStructLayout, callbacks[i].structs[k].layout,
                              signature.structs[k].layout)) {
          same = false;
          break;
        }
      }
      if (!same) continue;
      if (callbacks[i].params.size() != signature.params.size()) continue;
      for (std::size_t k = 0; k < signature.params.size(); ++k) {
        const AotCallbackParam& a = callbacks[i].params[k];
        const AotCallbackParam& b = signature.params[k];
        if (a.cls != b.cls || a.type != b.type || a.argIndex != b.argIndex ||
            a.eightbyte != b.eightbyte || a.structIndex != b.structIndex || a.memory != b.memory ||
            a.win64ByRef != b.win64ByRef || a.gpr != b.gpr || a.sse != b.sse ||
            a.stackOffset != b.stackOffset) {
          same = false;
          break;
        }
      }
      if (same) return static_cast<int>(i);
    }
    signature.body = cg.newLabel();
    callbacks.push_back(std::move(signature));
    return static_cast<int>(callbacks.size() - 1);
  };
  // Builds one thunk from a signature the compiler already knows: an
  // `extern "C"` declaration, or the literal prototype a `cfn()` call names
  // (BACKLOG §6 item 46). `indirect` marks the `cfn` shape -- the callee's
  // address arrives at run time in the closure's first upvalue cell instead of
  // a link-time symbol -- so one body serves both.
  auto buildThunk = [&](const std::vector<ffi::TypeSpec>& paramTypes,
                        const ffi::TypeSpec& returnType, bool variadic, const std::string& name,
                        bool indirect) -> std::optional<AotExternThunk> {
    AotExternThunk thunk;
    thunk.symbol = name;
    thunk.arity = paramTypes.size();
    thunk.variadic = variadic;
    thunk.indirect = indirect;
    // A class-MEMORY return reserves `rdi` for the hidden `sret` pointer, so
    // the integer argument registers start one later. Compute it before the
    // parameters because their register/stack assignment depends on it. On
    // Win64 a 1/2/4/8-byte struct returns in `rax`; every other size uses a
    // hidden pointer in `rcx`, which shifts every argument one position.
    bool returnMemory = false;
    bool win64ReturnByRef = false;
    if (returnType.isStruct) {
      ffi::StructLayout layout;
      std::string reason;
      if (ffi::buildStructLayout(returnType.fields, layout, reason)) {
        returnMemory = layout.isMemory;
        win64ReturnByRef = win64 && !ffi::win64StructInRegister(layout);
      }
    }
    const int win64Shift = win64ReturnByRef ? 1 : 0;
    // A hidden `sret` pointer consumes the first integer register in both
    // ABIs: rdi on System V, rcx on Win64.
    int gpr = (returnMemory || win64ReturnByRef) ? 1 : 0;
    int sse = 0;                     // the SSE argument registers
    int nextBufSlot = 0;             // register-class struct staging buffers
    std::int64_t nextBufOffset = 0;  // Win64 struct staging buffers
    // The Microsoft ABI reserves 32 bytes of shadow space below the outgoing
    // stack arguments, so a Win64 stack argument starts at offset 32. A
    // variadic Win64 thunk reserves the whole outgoing area at run time
    // (shadow space plus the fixed and variable stack arguments), so its
    // fixed frame carries none of it.
    thunk.stackArgBytes = win64 && !variadic ? 32 : 0;
    auto addStackStruct = [&](int index, int arg, int size) {
      thunk.stackArgBytes = (thunk.stackArgBytes + 7) / 8 * 8;
      AotStackArg stacked;
      stacked.structIndex = index;
      stacked.argIndex = arg;
      stacked.offset = thunk.stackArgBytes;
      thunk.stackArgBytes += static_cast<std::int64_t>(size);
      thunk.stackArgs.push_back(stacked);
    };
    bool supported = true;
    const int argCount = static_cast<int>(paramTypes.size());
    for (int arg = 0; arg < argCount; ++arg) {
      const ffi::TypeSpec& param = paramTypes[static_cast<std::size_t>(arg)];
      if (param.isCallback) {
        AotThunkParam flat;
        flat.cls = ffi::ParamClass::Pointer;
        flat.argIndex = arg;
        flat.callbackSignature = callbackIndex(param);
        flat.win64Position = win64 ? arg + win64Shift : -1;
        if (gpr < gprLimit) {
          ++gpr;
        } else {
          flat.stackOffset = (thunk.stackArgBytes + 7) / 8 * 8;
          thunk.stackArgBytes = flat.stackOffset + 8;
        }
        thunk.params.push_back(flat);
        continue;
      }
      if (param.isStruct) {
        ffi::StructLayout layout;
        std::string reason;
        if (!ffi::buildStructLayout(param.fields, layout, reason)) {
          supported = false;
          break;
        }
        const int index = static_cast<int>(thunk.structs.size());
        AotStructLayout entry = makeAotStruct(makeAotStruct, layout);
        if (win64) {
          // Microsoft x64: a 1/2/4/8-byte struct is one integer argument; a
          // larger one (16 bytes included) is a pointer to a caller-owned
          // copy. Either way it occupies one argument position.
          entry.bufOffset = nextBufOffset;
          nextBufOffset += std::max<std::int64_t>(
              kSlotSize,
              (static_cast<std::int64_t>(layout.size) + kSlotSize - 1) / kSlotSize * kSlotSize);
          AotThunkParam flat;
          flat.cls = ffi::ParamClass::Int;
          flat.argIndex = arg;
          flat.structIndex = index;
          flat.win64Position = arg + win64Shift;
          if (ffi::win64StructInRegister(layout)) {
            flat.win64StructBytes = static_cast<int>(layout.size);
          } else {
            flat.structByRef = true;
          }
          if (flat.win64Position >= 4) {
            flat.stackOffset = 32 + 8LL * (flat.win64Position - 4);
            if (!variadic) thunk.stackArgBytes = flat.stackOffset + 8;
          }
          thunk.params.push_back(flat);
          thunk.structs.push_back(std::move(entry));
          continue;
        }
        if (layout.isMemory) {
          // Class MEMORY: the whole struct travels in the outgoing stack
          // argument area, 8-byte aligned, after every earlier stack argument.
          addStackStruct(index, arg, static_cast<int>(layout.size));
        } else {
          // A register-class struct is passed wholly in registers when its
          // eightbytes fit the remaining GPR/SSE registers, and wholly on the
          // stack otherwise (the System V rule for a partly-registered
          // aggregate). A variadic tail cannot carry a stack-passed fixed
          // prefix, so that shape stays unsupported there.
          int needGpr = 0;
          int needSse = 0;
          for (int e = 0; e < layout.eightbyteCount; ++e) {
            if (layout.eightbyte[e] == 'S')
              ++needSse;
            else
              ++needGpr;
          }
          if (gpr + needGpr <= gprLimit && sse + needSse <= sseLimit) {
            entry.bufSlot = nextBufSlot++;
            entry.bufOffset = kSlotSize * entry.bufSlot;
            for (int e = 0; e < layout.eightbyteCount; ++e) {
              AotThunkParam flat;
              flat.cls =
                  layout.eightbyte[e] == 'S' ? ffi::ParamClass::Double : ffi::ParamClass::Int;
              flat.argIndex = arg;
              flat.eightbyte = e;
              flat.structIndex = index;
              thunk.params.push_back(flat);
            }
            gpr += needGpr;
            sse += needSse;
          } else if (variadic) {
            if (rejected != nullptr) {
              (*rejected)[name] =
                  "a variadic 'extern \"C\"' function must keep its fixed prefix in the "
                  "integer and SSE registers, and this struct does not fit the ones left";
            }
            supported = false;
            break;
          } else {
            addStackStruct(index, arg, static_cast<int>(layout.size));
          }
        }
        thunk.structs.push_back(std::move(entry));
        continue;
      }
      ffi::ParamClass cls = ffi::ParamClass::Int;
      if (!ffi::classifyParam(param.scalarType, cls)) {
        supported = false;
        break;
      }
      AotThunkParam flat;
      flat.cls = cls;
      flat.argIndex = arg;
      if (win64) {
        // The Microsoft x64 ABI assigns the register by argument position,
        // not by class: argument i uses the i-th integer or SSE register,
        // and every argument from the fifth onward travels on the stack. A
        // hidden `sret` pointer occupies position zero, so every declared
        // argument shifts one position.
        flat.win64Position = arg + win64Shift;
        if (flat.win64Position >= 4) {
          flat.stackOffset = 32 + 8LL * (flat.win64Position - 4);
          if (!variadic) thunk.stackArgBytes = flat.stackOffset + 8;
        }
      } else if (cls == ffi::ParamClass::Float || cls == ffi::ParamClass::Double) {
        if (sse < sseLimit) {
          ++sse;
        } else {
          // The eightbyte bound keeps every System V SSE value in xmm0-xmm7,
          // so an SSE spill is unreachable; reject rather than emit an
          // unhandled shape.
          supported = false;
          break;
        }
      } else if (gpr < gprLimit) {
        ++gpr;
      } else if (variadic) {
        // The variadic tail's stack area is allocated below the fixed frame,
        // so the fixed prefix must stay in registers.
        if (rejected != nullptr) {
          (*rejected)[name] =
              "a variadic 'extern \"C\"' function must keep its fixed prefix in the integer "
              "and SSE registers, and this prefix needs more than the six integer ones";
        }
        supported = false;
        break;
      } else {
        // A later GPR eightbyte travels in the outgoing stack argument area,
        // at `[rsp + stackOffset]` before the call.
        flat.stackOffset = (thunk.stackArgBytes + 7) / 8 * 8;
        thunk.stackArgBytes = flat.stackOffset + 8;
      }
      thunk.params.push_back(flat);
    }
    if (!supported) return std::nullopt;
    if (returnType.isStruct) {
      ffi::StructLayout layout;
      std::string reason;
      if (!ffi::buildStructLayout(returnType.fields, layout, reason)) {
        return std::nullopt;
      }
      const int index = static_cast<int>(thunk.structs.size());
      AotStructLayout entry = makeAotStruct(makeAotStruct, layout);
      thunk.structs.push_back(std::move(entry));
      thunk.returnStructIndex = index;
      thunk.returns = ffi::ReturnClass::Struct;
      thunk.returnType = "";
      // A class-MEMORY return goes through a hidden `sret` buffer instead of
      // the return registers. On Win64 that is every struct except the
      // 1/2/4/8-byte integer-shaped ones.
      if (win64) {
        if (win64ReturnByRef) {
          thunk.returnMemoryBytes = static_cast<std::int64_t>(layout.size);
        }
      } else if (layout.isMemory) {
        thunk.returnMemoryBytes = static_cast<std::int64_t>(layout.size);
      }
    } else {
      ffi::ReturnClass ret = ffi::ReturnClass::Int;
      // `Ptr` is supported: the thunk boxes the returned address as a `Void`
      // handle (or nil for NULL). Only a by-value `struct` needs the layout
      // path above, so a bare `Struct` here means the layout was missing.
      if (!ffi::classifyReturn(returnType.scalarType, ret) || ret == ffi::ReturnClass::Struct) {
        return std::nullopt;
      }
      thunk.returns = ret;
      thunk.returnType = returnType.scalarType;
    }
    return thunk;
  };
  for (const Bytecode* proto : protos) {
    for (const ExternSymbol& symbol : proto->externs) {
      if (!seen.insert(symbol.name).second) continue;
      std::optional<AotExternThunk> thunk =
          buildThunk(symbol.paramTypes, symbol.returnType, symbol.variadic, symbol.name, false);
      if (!thunk) continue;
      resolved.insert(symbol.name);
      thunks.push_back(std::move(*thunk));
    }
  }
  // The literal prototypes a `cfn()` call names: the same builder, marked
  // indirect, so the thunk reads the address from the closure instead of a
  // link-time symbol (BACKLOG §6 item 46). A prototype the ABI cannot marshal
  // is left without a thunk and keeps the run-time message, because the text
  // may be an ordinary string constant the program never passes to `cfn`.
  if (cfnThunkIndex != nullptr) {
    for (const std::string& text : cfnTexts) {
      std::size_t index = static_cast<std::size_t>(-1);
      ffi::DynamicSignature parsed;
      std::string problem;
      if (ffi::parseSignature(text, parsed, problem) &&
          ffi::validateSignature(parsed.params, parsed.returnType, parsed.variadic).empty()) {
        std::optional<AotExternThunk> thunk =
            buildThunk(parsed.params, parsed.returnType, parsed.variadic, "$cfn", true);
        if (thunk) {
          index = thunks.size();
          thunks.push_back(std::move(*thunk));
        }
      }
      cfnThunkIndex->push_back(index);
    }
  }
  return thunks;
}

GlobalSlots collectGlobals(const std::vector<const Bytecode*>& protos,
                           const std::unordered_map<std::string, CodeGen::Label>& builtins,
                           const std::unordered_set<std::string>& resolvedExterns,
                           const std::unordered_map<std::string, std::string>& rejectedExterns) {
  GlobalSlots globals;
  // The host bindings the chunk declares: `extern "C"` symbols and `native fn`
  // names. Each declaration compiles to `GETGLOBAL N; SETGLOBAL N` (the read
  // resolves the name the host registered). The AOT backend has no host, so it
  // resolves a binding from a curated stub when one exists, and otherwise
  // reports it only when the program actually uses it (see the last loop).
  std::unordered_set<std::string> hostBindings;
  std::unordered_set<std::string> externNames;
  for (const Bytecode* proto : protos) {
    for (const ExternSymbol& symbol : proto->externs) {
      hostBindings.insert(symbol.name);
      externNames.insert(symbol.name);
    }
    for (const std::string& name : proto->nativeFns) hostBindings.insert(name);
  }
  globals.hostBindings = hostBindings;
  auto nameOf = [](const Bytecode& proto, int index) -> const std::string& {
    const Value& name = proto.constants.at(static_cast<std::size_t>(index));
    if (!name.isStr()) {
      throw LoweringError("lowering: global name is not a string constant");
    }
    return name.asStr();
  };
  // A builtin (`print`, ...) is a global the hosted engine installs up front, so
  // it needs a slot only when the program reads it. It is pre-assigned first so
  // a user binding (`var print = ...`) reuses the same slot and shadows the
  // builtin, exactly like the hosted engine's "install, then run" order.
  for (const Bytecode* proto : protos) {
    for (const Instruction& instr : proto->code) {
      if (instr.op != OpCode::GETGLOBAL) continue;
      const std::string& name = nameOf(*proto, instr.b);
      if (builtins.find(name) == builtins.end()) continue;
      if (globals.slotOfName.find(name) != globals.slotOfName.end()) continue;
      globals.slotOfName[name] = globals.count++;
    }
  }
  // Every host binding gets a slot, so the `SETGLOBAL` its declaration emits has
  // somewhere to land. A binding with a stub (a builtin the AOT runtime
  // provides) is seeded by the caller, exactly like `print`; one without a stub
  // stays nil, which only matters if the program uses it (reported below).
  for (const std::string& name : hostBindings) {
    if (globals.slotOfName.find(name) != globals.slotOfName.end()) continue;
    globals.slotOfName[name] = globals.count++;
  }
  // A `SETGLOBAL N` whose value is the read of the same `N` is not an
  // assignment: it is the compiler's shape for a host binding (`native fn` and
  // `extern "C"`, which read the name the host registered) and for a
  // self-referential declaration (`var x = x;`). The hosted engine resolves a
  // host binding in its registry; the AOT backend seeds a stub instead. A
  // genuine self-assignment (`var x = x;`) is a run-time error on the hosted
  // engine too, so it stays unassigned and the read is reported below.
  auto isHostBindingShape = [&](const Bytecode& proto, std::size_t index) {
    if (index == 0) return false;
    const Instruction& set = proto.code[index];
    const Instruction& prev = proto.code[index - 1];
    if (set.op != OpCode::SETGLOBAL || prev.op != OpCode::GETGLOBAL) return false;
    return nameOf(proto, set.b) == nameOf(proto, prev.b);
  };
  // First-assignment order across every proto, so a function and its caller
  // (recursion) agree on the slot of a shared name.
  for (const Bytecode* proto : protos) {
    for (std::size_t i = 0; i < proto->code.size(); ++i) {
      const Instruction& instr = proto->code[i];
      if (instr.op != OpCode::SETGLOBAL) continue;
      if (isHostBindingShape(*proto, i)) continue;
      const std::string& name = nameOf(*proto, instr.b);
      if (globals.slotOfName.find(name) != globals.slotOfName.end()) continue;
      globals.slotOfName[name] = globals.count++;
    }
  }
  for (const Bytecode* proto : protos) {
    for (const Instruction& instr : proto->code) {
      if (instr.op != OpCode::GETGLOBAL) continue;
      const std::string& name = nameOf(*proto, instr.b);
      if (globals.slotOfName.find(name) != globals.slotOfName.end()) continue;
      throw LoweringError("lowering: global '" + name + "' is read but never assigned");
    }
  }
  // A host binding the program uses but the AOT backend has no stub for is a
  // real limitation, not a typo: name the symbol and the backend instead of
  // leaving a nil that would fault at run time. A binding counts as used when
  // the compiler recorded a use for it (`nativeUses`), or — for a proto built
  // before the metadata existed — when it is read as a global (`GETGLOBAL`) more
  // often than it is declared, because a declaration emits exactly one read of
  // its own name. A binding that is only declared is harmless (the hosted engine
  // installs it, the AOT backend nils it) and must not fail the build, so
  // `import std.math` (which declares `pow`, `sin`, ... that only a libm-backed
  // host can provide) still compiles when the program calls none of them.
  //
  // `nativeUses` is what makes a call through a module namespace
  // (`std.math.pow(...)`, which reads the name with `GETTABLE` off the module
  // table) and a capture (`GETUPVAL`) fail the build too: neither leaves a
  // `GETGLOBAL` behind, so the read count alone cannot see them. The compiler
  // records every such use on the proto that performs it (PHASE 7f.2), so the
  // lowerer reads the use instead of reconstructing it from the code.
  std::unordered_set<std::string> usedNatives;
  for (const Bytecode* proto : protos) {
    for (const std::string& name : proto->nativeUses) usedNatives.insert(name);
  }
  std::unordered_map<std::string, int> declarations;
  std::unordered_map<std::string, int> reads;
  for (const Bytecode* proto : protos) {
    std::unordered_set<std::string> declared;
    for (const std::string& name : proto->nativeFns) declared.insert(name);
    for (const ExternSymbol& symbol : proto->externs) declared.insert(symbol.name);
    for (const std::string& name : declared) declarations[name]++;
    for (const Instruction& instr : proto->code) {
      if (instr.op == OpCode::GETGLOBAL) reads[nameOf(*proto, instr.b)]++;
    }
  }
  for (const std::string& name : hostBindings) {
    if (builtins.find(name) != builtins.end()) continue;  // has a stub
    if (resolvedExterns.find(name) != resolvedExterns.end())
      continue;  // a linker-resolved scalar thunk
    const bool used = usedNatives.find(name) != usedNatives.end();
    if (!used && reads[name] <= declarations[name]) continue;  // declared but unused
    if (externNames.find(name) != externNames.end()) {
      const auto reason = rejectedExterns.find(name);
      if (reason != rejectedExterns.end()) {
        throw LoweringError("lowering: extern \"C\" symbol '" + name + "': " + reason->second);
      }
      throw LoweringError("lowering: extern \"C\" symbol '" + name +
                          "' cannot be resolved by the AOT backend (PHASE 7f)");
    }
    throw LoweringError("lowering: native fn '" + name +
                        "' cannot be resolved by the AOT backend (PHASE 7f)");
  }
  return globals;
}

// Every proto in the tree, root first, then its descendants (pre-order). Each
// one is emitted as its own machine-code function; a `CLOSURE` needs its child
// entry label, so the labels are created for the whole tree before any body is
// emitted.
void collectProtos(const Bytecode& proto, std::vector<const Bytecode*>& out) {
  out.push_back(&proto);
  for (const std::shared_ptr<Bytecode>& child : proto.children) {
    if (child) collectProtos(*child, out);
  }
}

// The protos the program can actually run. A module body is an import root (its
// name carries the module path); a function body is reachable only when a
// reachable proto reads its global, reaches it through a module table name, or
// creates it as a local closure. A `CLOSURE` that is only the declaration of a
// never-read global is not a use, which is what removes an unused standard
// library function from the image.
std::unordered_set<const Bytecode*> reachableProtos(const Bytecode& root,
                                                    const std::vector<const Bytecode*>& protos) {
  auto constantName = [](const Bytecode& p, int index) -> const std::string* {
    if (index < 0 || static_cast<std::size_t>(index) >= p.constants.size()) return nullptr;
    const Value& value = p.constants[static_cast<std::size_t>(index)];
    return value.isStr() ? &value.asStr() : nullptr;
  };
  auto localKey = [](const Bytecode* p, int slot) { return std::make_pair(p, slot); };

  std::unordered_map<std::string, const Bytecode*> functionOfGlobal;
  std::map<std::pair<const Bytecode*, int>, const Bytecode*> functionOfLocal;
  std::map<std::pair<const Bytecode*, int>, std::string> localName;
  std::unordered_map<const Bytecode*, const Bytecode*> parentOf;
  std::unordered_set<const Bytecode*> declaredChildren;
  for (const Bytecode* p : protos) {
    for (const std::shared_ptr<Bytecode>& child : p->children) {
      if (child) parentOf[child.get()] = p;
    }
  }
  for (const Bytecode* p : protos) {
    for (std::size_t i = 0; i < p->code.size(); ++i) {
      const Instruction& ins = p->code[i];
      if (ins.op == OpCode::SETGLOBAL) {
        const std::string* name = constantName(*p, ins.b);
        if (name == nullptr) continue;
        for (std::size_t j = i; j-- > 0 && i - j <= 8;) {
          const Instruction& writer = p->code[j];
          if (!writesRegister(writer, ins.a)) continue;
          if (writer.op == OpCode::CLOSURE && writer.b >= 0 &&
              static_cast<std::size_t>(writer.b) < p->children.size()) {
            const Bytecode* child = p->children[static_cast<std::size_t>(writer.b)].get();
            functionOfGlobal[*name] = child;
            declaredChildren.insert(child);
          }
          break;
        }
      } else if (ins.op == OpCode::SETLOCAL) {
        for (std::size_t j = i; j-- > 0 && i - j <= 8;) {
          const Instruction& writer = p->code[j];
          if (!writesRegister(writer, ins.a)) continue;
          if (writer.op == OpCode::CLOSURE && writer.b >= 0 &&
              static_cast<std::size_t>(writer.b) < p->children.size()) {
            const Bytecode* child = p->children[static_cast<std::size_t>(writer.b)].get();
            functionOfLocal[localKey(p, ins.b)] = child;
            declaredChildren.insert(child);
          }
          break;
        }
      } else if (ins.op == OpCode::GETLOCAL && i + 1 < p->code.size()) {
        // A module body ends by copying each public local into the module
        // table: `GETLOCAL value, slot; SETTABLE value, table, "name"`. That is
        // a declaration, not a use, so the name is recorded without marking the
        // function reachable.
        const Instruction& next = p->code[i + 1];
        if (next.op == OpCode::SETTABLE && next.a == ins.a && next.c < 0) {
          if (const std::string* name = constantName(*p, -next.c - 1)) {
            localName[localKey(p, ins.b)] = *name;
          }
        }
      }
    }
  }

  // A selective import binds an export to a global in the importer
  // (`import std.cli;` gives `std.cli`, `import osklog.query.*` gives
  // `parseWheres`). That read names the export, not a function global, so map
  // the export name to the module's local function.
  std::unordered_map<std::string, const Bytecode*> functionOfExport;
  for (const auto& entry : functionOfLocal) {
    // A module function is reachable through a hidden alias even when it is
    // private and therefore absent from the export table.
    functionOfExport["$imp$" + entry.first.first->name + "$" + entry.second->name] = entry.second;
  }
  for (const auto& entry : localName) {
    auto fn = functionOfLocal.find(entry.first);
    if (fn == functionOfLocal.end()) continue;
    functionOfExport[entry.second] = fn->second;
    // A selective import reads a hidden alias (`$imp$osklog.input$expandPaths`)
    // in the importer, not the export's own name.
    functionOfExport["$imp$" + entry.first.first->name + "$" + entry.second] = fn->second;
  }
  // A facade re-exports a class (`std.fs` has `let File = FileClass;`). That
  // slot has no local closure of its own, but the class module exports the same
  // name and does, so the facade's hidden import alias resolves to it.
  std::map<std::pair<std::string, std::string>, const Bytecode*> moduleExport;
  for (const auto& entry : localName) {
    auto fn = functionOfLocal.find(entry.first);
    const Bytecode* target = fn == functionOfLocal.end() ? nullptr : fn->second;
    if (target == nullptr) {
      auto exported = functionOfExport.find(entry.second);
      if (exported != functionOfExport.end()) target = exported->second;
    }
    if (target == nullptr) continue;
    moduleExport[{entry.first.first->name, entry.second}] = target;
    functionOfExport["$imp$" + entry.first.first->name + "$" + entry.second] = target;
  }
  // An importer binds a module member to a hidden alias:
  // `GETGLOBAL $module$M; GETTABLE ... "name"; SETGLOBAL $imp$I$name`.
  // Follow that shape so a call through the alias reaches the member's body.
  for (const Bytecode* p : protos) {
    for (std::size_t i = 0; i < p->code.size(); ++i) {
      const Instruction& get = p->code[i];
      if (get.op != OpCode::GETTABLE || get.c >= 0) continue;
      const std::string* member = constantName(*p, -get.c - 1);
      if (member == nullptr) continue;
      std::string module;
      for (std::size_t j = i; j-- > 0 && i - j <= 4;) {
        if (!writesRegister(p->code[j], get.b)) continue;
        if (p->code[j].op == OpCode::GETGLOBAL) {
          const std::string* table = constantName(*p, p->code[j].b);
          if (table != nullptr && table->rfind("$module$", 0) == 0) {
            module = table->substr(8);
          }
        }
        break;
      }
      if (module.empty()) continue;
      auto target = moduleExport.find({module, *member});
      if (target == moduleExport.end()) continue;
      for (std::size_t j = i + 1; j < p->code.size() && j <= i + 3; ++j) {
        const Instruction& set = p->code[j];
        if (!writesRegister(set, get.a)) continue;
        if (set.op == OpCode::SETGLOBAL) {
          if (const std::string* alias = constantName(*p, set.b)) {
            functionOfExport[*alias] = target->second;
          }
        }
        break;
      }
    }
  }

  // The path a global holds (`$imp$std.log$_datetime` is `std.datetime`), so
  // a call through an import alias is attributed to the module it names.
  std::unordered_map<std::string, std::string> globalPath;
  {
    const auto strip = [](const std::string& name) {
      if (name.rfind("$module$", 0) == 0) return name.substr(8);
      if (name.rfind("$imp$", 0) == 0) {
        const std::size_t cut = name.rfind('$');
        if (cut != std::string::npos) return name.substr(cut + 1);
      }
      return name;
    };
    for (const Bytecode* p : protos) {
      std::unordered_map<int, std::string> pathOf;
      std::unordered_map<int, std::string> localPath;
      for (const Instruction& ins : p->code) {
        if (ins.op == OpCode::GETGLOBAL) {
          const std::string* name = constantName(*p, ins.b);
          if (name != nullptr) {
            auto known = globalPath.find(*name);
            pathOf[ins.a] = known != globalPath.end() ? known->second : strip(*name);
          } else {
            pathOf.erase(ins.a);
          }
        } else if (ins.op == OpCode::GETLOCAL) {
          auto local = localPath.find(ins.b);
          if (local != localPath.end())
            pathOf[ins.a] = local->second;
          else
            pathOf.erase(ins.a);
        } else if (ins.op == OpCode::SETLOCAL) {
          auto value = pathOf.find(ins.a);
          if (value != pathOf.end())
            localPath[ins.b] = value->second;
          else
            localPath.erase(ins.b);
        } else if (ins.op == OpCode::DECLLOCAL) {
          localPath.erase(ins.b);
        } else if (ins.op == OpCode::GETTABLE) {
          auto base = pathOf.find(ins.b);
          const std::string* member = ins.c < 0 ? constantName(*p, -ins.c - 1) : nullptr;
          if (base != pathOf.end() && member != nullptr) {
            pathOf[ins.a] = base->second + "." + *member;
          } else {
            pathOf.erase(ins.a);
          }
        } else if (ins.op == OpCode::SETGLOBAL) {
          const std::string* alias = constantName(*p, ins.b);
          auto value = pathOf.find(ins.a);
          if (alias != nullptr && value != pathOf.end()) {
            globalPath[*alias] = value->second;
          } else if (alias != nullptr) {
            globalPath.erase(*alias);
          }
        }
        if (ins.op != OpCode::GETGLOBAL && ins.op != OpCode::GETTABLE &&
            ins.op != OpCode::SETGLOBAL && writesRegister(ins, ins.a)) {
          pathOf.erase(ins.a);
        }
      }
    }
  }
  std::unordered_set<const Bytecode*> reachable;
  reachable.insert(&root);

  for (const Bytecode* p : protos) {
    if (p != &root && p->name.find('.') != std::string::npos && p->name.rfind('<', 0) != 0) {
      reachable.insert(p);
    }
  }
  for (const ExportedFunction& fn : root.exportedFns) {
    auto it = functionOfGlobal.find(fn.name);
    if (it != functionOfGlobal.end()) reachable.insert(it->second);
  }

  const auto functionOfUpvalue = [&](const Bytecode* p, int index) -> const Bytecode* {
    while (p != nullptr && index >= 0 && static_cast<std::size_t>(index) < p->upvalues.size()) {
      const UpvalDesc& up = p->upvalues[static_cast<std::size_t>(index)];
      const auto parent = parentOf.find(p);
      if (parent == parentOf.end()) return nullptr;
      p = parent->second;
      if (up.inParentLocal) {
        const auto key = std::make_pair(p, up.index);
        const auto found = functionOfLocal.find(key);
        if (found != functionOfLocal.end()) return found->second;
        const auto name = localName.find(key);
        if (name != localName.end()) {
          const auto exported = functionOfExport.find(name->second);
          if (exported != functionOfExport.end()) return exported->second;
        }
        return nullptr;
      }
      index = up.index;
    }
    return nullptr;
  };

  bool changed = true;
  while (changed) {
    changed = false;
    for (const Bytecode* p : protos) {
      if (reachable.count(p) == 0) continue;
      for (std::size_t i = 0; i < p->upvalues.size(); ++i) {
        const Bytecode* child = functionOfUpvalue(p, static_cast<int>(i));
        if (child != nullptr && reachable.insert(child).second) changed = true;
      }
      std::unordered_map<int, std::string> pathOf;
      std::unordered_map<int, std::string> localPath;
      const auto aliasPath = [&](const std::string& name) {
        auto known = globalPath.find(name);
        if (known != globalPath.end()) return known->second;
        if (name.rfind("$module$", 0) == 0) return name.substr(8);
        if (name.rfind("$imp$", 0) == 0) {
          const std::size_t cut = name.rfind('$');
          if (cut != std::string::npos) return name.substr(cut + 1);
        }
        return name;
      };
      for (std::size_t i = 0; i < p->code.size(); ++i) {
        const Instruction& ins = p->code[i];
        if (ins.op == OpCode::GETGLOBAL) {
          const std::string* name = constantName(*p, ins.b);
          if (name != nullptr) {
            pathOf[ins.a] = aliasPath(*name);
          } else {
            pathOf.erase(ins.a);
          }
          if (name == nullptr) continue;
          const Bytecode* target = nullptr;
          auto global = functionOfGlobal.find(*name);
          if (global != functionOfGlobal.end()) {
            target = global->second;
          } else {
            auto exported = functionOfExport.find(*name);
            if (exported != functionOfExport.end()) target = exported->second;
          }
          if (target != nullptr && reachable.insert(target).second) changed = true;
        } else if (ins.op == OpCode::GETLOCAL) {
          auto local = localPath.find(ins.b);
          if (local != localPath.end()) {
            pathOf[ins.a] = local->second;
          } else {
            pathOf.erase(ins.a);
          }
          const bool exportTable = p->name.find('.') != std::string::npos &&
                                   i + 1 < p->code.size() &&
                                   p->code[i + 1].op == OpCode::SETTABLE &&
                                   p->code[i + 1].a == ins.a && p->code[i + 1].c < 0;
          if (!exportTable) {
            auto it = functionOfLocal.find(localKey(p, ins.b));
            if (it != functionOfLocal.end() && reachable.insert(it->second).second) {
              changed = true;
            }
          }
        } else if (ins.op == OpCode::SETLOCAL) {
          auto value = pathOf.find(ins.a);
          if (value != pathOf.end()) {
            localPath[ins.b] = value->second;
          } else {
            localPath.erase(ins.b);
          }
        } else if (ins.op == OpCode::DECLLOCAL) {
          localPath.erase(ins.b);
        } else if (ins.op == OpCode::GETTABLE) {
          auto baseIt = pathOf.find(ins.b);
          const std::string* member = ins.c < 0 ? constantName(*p, -ins.c - 1) : nullptr;
          if (baseIt != pathOf.end() && member != nullptr) {
            const std::string base = baseIt->second;
            const std::string full = base + "." + *member;
            auto direct = moduleExport.find({base, *member});
            if (direct != moduleExport.end() && reachable.insert(direct->second).second) {
              changed = true;
            }
            const std::size_t dot = full.rfind('.');
            if (dot != std::string::npos) {
              auto chained = moduleExport.find({full.substr(0, dot), full.substr(dot + 1)});
              if (chained != moduleExport.end() && reachable.insert(chained->second).second) {
                changed = true;
              }
            }
            pathOf[ins.a] = full;
          } else {
            pathOf.erase(ins.a);
          }
        } else if (ins.op == OpCode::CLOSURE && ins.b >= 0 &&
                   static_cast<std::size_t>(ins.b) < p->children.size()) {
          const Bytecode* child = p->children[static_cast<std::size_t>(ins.b)].get();
          if (declaredChildren.count(child) == 0 && reachable.insert(child).second) {
            changed = true;
          }
        }
        if (ins.op != OpCode::GETGLOBAL && ins.op != OpCode::GETTABLE &&
            writesRegister(ins, ins.a)) {
          pathOf.erase(ins.a);
        }
      }
    }
  }

  return reachable;
}

// Emits the string-constant data islands at the end of the code buffer. Called
// after every code path has ended in `ret`/`ud2`, so control never falls into
// them; the `lea` fixups emitted by `loadStringImmediate` resolve against these
// labels.
void emitStringConstants(CodeGen& cg, const std::vector<StringConstant>& constants) {
  // `AotString` begins with a `uint64_t`, so each header must land on an
  // 8-byte boundary: the layout is the contract every AOT target shares and
  // the runtime's arena allocator already honors it. x86-64 happens to
  // tolerate the misaligned load, but the pool must not rely on that.
  constexpr std::uint8_t kPad = 0x00;
  for (const StringConstant& constant : constants) {
    while (cg.offset() % alignof(std::uint64_t) != 0) cg.emitBytes(&kPad, 1);
    cg.bind(constant.label);
    const std::uint64_t length = constant.bytes.size();
    cg.emitBytes(reinterpret_cast<const std::uint8_t*>(&length), sizeof length);
    cg.emitBytes(reinterpret_cast<const std::uint8_t*>(constant.bytes.data()),
                 constant.bytes.size());
  }
}

// The shape of the frame a proto's body runs in, and the set of its local
// slots some child captures. `fileRegisters` is the allocated register-file
// size and `fileLocals` the allocated local region; both are at least the
// proto's declared counts. A slot in `capturedSlots` holds a cell pointer
// instead of an inline `AotValue`, and `hasSelf` says whether the frame has an
// `AotClosure*` in its `self` slot (a bytecode function does, the root chunk
// does not).
struct FrameInfo {
  int fileRegisters = 1;
  int fileLocals = 0;
  bool hasSelf = false;
  // Whether this frame stores the closure it was entered with in the `self`
  // slot. Only a proto with an upvalue table reads it: `GETUPVAL`/`SETUPVAL`
  // walk the captured cells through it and a `CLOSURE` can only re-export an
  // upvalue this frame has. An unbound method body reaches its receiver through
  // the hidden local instead. The slot stays reserved either way (the frame has
  // a fixed shape); a proto that cannot read it just does not write it.
  bool writesSelf = false;
  // The root chunk's shared callback arena-state slot, or -1. A child proto
  // never runs the root epilogue, so it stays -1 there.
  int callbackStateSlot = -1;
  // True in a library build: the root exit also publishes the program state
  // into the object's static block (PHASE 10.5).
  bool libraryState = false;
  // The frame slot holding the arena cursor on entry, or 0 when this proto
  // cannot hand the arena back (PHASE 14.1). The epilogue rewinds to it.
  std::int64_t arenaMark = 0;
  // PHASE 7g.3: the hidden globals the current source position is published
  // in, or -1 when the caller asked for no diagnostics.
  int sourceLineSlot = -1;
  int sourceColSlot = -1;
  // When non-null, the position is recorded in a PC side table instead of
  // being stored before every instruction.
  SourcePositionTable* sourceTable = nullptr;
  // The hidden globals for the shadow call stack: the live frame count, the
  // ring cursor and the first record. Each record is 32 bytes (name pointer,
  // line, column). All are -1 when diagnostics are off.
  int traceTopSlot = -1;
  int traceRingSlot = -1;
  int traceFramesSlot = -1;
  // The static `AotString` holding this function's name for a stack trace.
  CodeGen::Label traceName;
  // True when the body promotes a loop, so rbx/r12 hold a local's payload and
  // the prologue/epilogue save and restore them in the frame (PHASE 14.2).
  bool savesLoopRegs = false;
  std::unordered_set<int> capturedSlots;
  // The shared class method table this proto builds, or -1. The builder returns
  // the table cached in this hidden global and builds it only on the first
  // call; its `CLOSURE`s create the unbound method bodies and tag them.
  int sharedCacheSlot = -1;
  // For an unbound method body: the local slot that holds `self` (the receiver
  // the call prepends), or -1. `GETUPVAL 0`/`SETUPVAL 0` read and write that
  // slot, and a nested closure that captured the parent's `self` upvalue
  // captures this local instead.
  int unboundSelfSlot = -1;
};

// The shadow call stack the runtime-error sink walks. Each active function
// pushes one 32-byte record when it starts and pops it on return; the record
// keeps the name and the call site, which is what the VM's `stack trace:`
// prints. The first ten records are the outermost frames; the next ten form a
// ring that always holds the innermost ten, so a deep recursion overwrites the
// middle instead of growing the block. The sink reproduces the VM's bounded
// trace: ten innermost, `... N more ...`, ten outermost.
constexpr int kTraceOuterFrames = 10;
constexpr int kTraceInnerFrames = 10;
constexpr int kTraceFrameCount = kTraceOuterFrames + kTraceInnerFrames;
constexpr std::int64_t kTraceFrameBytes = 32;

void emitTracePush(CodeGen& cg, const FrameInfo& frame) {
  if (frame.traceTopSlot < 0 || frame.traceRingSlot < 0 || frame.traceFramesSlot < 0) return;
  // The table mode reconstructs the trace from the machine stack at fatal
  // time, so a normal call writes no trace record.
  if (frame.sourceTable != nullptr) return;
  CodeGen::Label ring = cg.newLabel();
  CodeGen::Label haveIndex = cg.newLabel();
  CodeGen::Label cursorStored = cg.newLabel();
  // r8/r10/r11 are scratch here: rax/rdx carry the function's result on the way
  // out, and an `asm fn` wrapper's body observes the caller's rax, so the push
  // must not disturb either.
  cg.movFromMem(X64Reg::R10, kAotGlobalBase, kSlotSize * frame.traceTopSlot + kSlotPayload);
  cg.cmpImm32(X64Reg::R10, kTraceOuterFrames);
  cg.jcc(Jcc::Ae, ring);
  // The first ten frames keep their fixed record, which is the outermost part
  // of a bounded trace.
  cg.movReg(X64Reg::R11, X64Reg::R10);
  cg.jmp(haveIndex);
  cg.bind(ring);
  // Past ten, the record index is 10 + ringCursor, and the cursor advances
  // modulo ten so the ring always holds the most recent ten frames.
  cg.movFromMem(X64Reg::R8, kAotGlobalBase, kSlotSize * frame.traceRingSlot + kSlotPayload);
  cg.movReg(X64Reg::R11, X64Reg::R8);
  cg.addImm32(X64Reg::R11, kTraceOuterFrames);
  cg.addImm32(X64Reg::R8, 1);
  cg.cmpImm32(X64Reg::R8, kTraceInnerFrames);
  cg.jcc(Jcc::Ne, cursorStored);
  cg.movImm(X64Reg::R8, 0);
  cg.bind(cursorStored);
  cg.movToMem(kAotGlobalBase, kSlotSize * frame.traceRingSlot + kSlotPayload, X64Reg::R8);
  cg.bind(haveIndex);
  cg.imulImm32(X64Reg::R11, X64Reg::R11, static_cast<std::int32_t>(kTraceFrameBytes));
  cg.addImm32(X64Reg::R11, static_cast<std::int32_t>(kSlotSize * frame.traceFramesSlot));
  cg.addReg(X64Reg::R11, kAotGlobalBase);
  cg.leaRipLabel(X64Reg::R8, frame.traceName);
  cg.movToMem(X64Reg::R11, 0, X64Reg::R8);
  if (frame.sourceTable != nullptr) {
    // The table resolves the call site from its return address at error time.
    cg.movFromMem(X64Reg::R8, X64Reg::Rbp, 8);
    cg.movToMem(X64Reg::R11, 8, X64Reg::R8);
    cg.movImmToMem(X64Reg::R11, 16, 0);
  } else {
    cg.movFromMem(X64Reg::R8, kAotGlobalBase, kSlotSize * frame.sourceLineSlot + kSlotPayload);
    cg.movToMem(X64Reg::R11, 8, X64Reg::R8);
    cg.movFromMem(X64Reg::R8, kAotGlobalBase, kSlotSize * frame.sourceColSlot + kSlotPayload);
    cg.movToMem(X64Reg::R11, 16, X64Reg::R8);
  }
  cg.movFromMem(X64Reg::R10, kAotGlobalBase, kSlotSize * frame.traceTopSlot + kSlotPayload);
  cg.addImm32(X64Reg::R10, 1);
  cg.movToMem(kAotGlobalBase, kSlotSize * frame.traceTopSlot + kSlotPayload, X64Reg::R10);
}

// The local slots of `proto` that at least one of its children captures: each
// is a `UpvalDesc` with `inParentLocal` pointing at the slot. Such a slot must
// live in a shared cell so a closure and the frame observe the same variable
// (PHASE 7c.2c.2).
std::unordered_set<int> capturedLocalSlots(const Bytecode& proto) {
  std::unordered_set<int> captured;
  for (const std::shared_ptr<Bytecode>& child : proto.children) {
    if (!child) continue;
    for (const UpvalDesc& desc : child->upvalues) {
      if (desc.inParentLocal) captured.insert(desc.index);
    }
  }
  return captured;
}

// PHASE 14.2: loop register promotion.
//
// A slot is 16 bytes -- a tag and a payload -- and a physical register is 8, so
// a slot can only live in a register when its tag is known: the promotion is
// typed. Only an integer slot qualifies, and the promoted `loadValue` supplies
// the Int tag itself.
//
// A loop qualifies only when its body can reach a slot through nothing but the
// arithmetic: no call (which can raise, and let a handler in the same frame read
// the slot), no allocation, no collection operation and no jump out of the
// range. That is what makes the promotion correct by construction rather than
// correct by remembering to publish at every exit. It is the Goose rule -- a
// value stays put for the life of its scope -- with the loop as the scope: there
// is no collector to scan the frame and no second thread to observe it, so the
// only observer of a local is code in the same frame, and the body admits none.
struct PromotedLoop {
  std::size_t head = 0;                    // the condition, which is also the back-edge target
  std::size_t end = 0;                     // the back-edge `JMP`
  std::unordered_map<int, X64Reg> locals;  // local slot -> register
  std::unordered_map<int, X64Reg> values;  // virtual register -> register
  std::vector<X64Reg> used;                // every register it holds, in order
};

const PromotedLoop* promotedLoopEntering(const std::vector<PromotedLoop>& loops, std::size_t i) {
  for (const PromotedLoop& loop : loops) {
    if (loop.head == i) return &loop;
  }
  return nullptr;
}

const PromotedLoop* promotedLoopLeaving(const std::vector<PromotedLoop>& loops, std::size_t i) {
  for (const PromotedLoop& loop : loops) {
    if (loop.end + 1 == i) return &loop;
  }
  return nullptr;
}

// The registers a promoted body may hold a value in. The body makes no call, so
// the caller-saved ones are free for its whole life; rbx and r12 come last
// because using either costs the prologue a save (the root already pushes
// them). rbp is the file base, rsp the stack and r13-r15 the arena cursor/end
// and the global table, so none of those is in the pool.
constexpr X64Reg kPromotedPool[] = {X64Reg::Rax, X64Reg::Rcx, X64Reg::Rdx, X64Reg::Rsi,
                                    X64Reg::Rdi, X64Reg::R8,  X64Reg::R9,  X64Reg::R10,
                                    X64Reg::R11, X64Reg::Rbx, X64Reg::R12};
constexpr std::size_t kPromotedPoolSize = sizeof(kPromotedPool) / sizeof(kPromotedPool[0]);

void emitPromotedLoad(CodeGen& cg, const PromotedLoop& loop, const FrameInfo& frame) {
  for (const auto& entry : loop.locals) {
    cg.movFromMem(entry.second, kFileBase,
                  localSlotOffset(frame.fileRegisters, entry.first) + kSlotPayload);
  }
  for (const auto& entry : loop.values) {
    cg.movFromMem(entry.second, kFileBase, slotOffset(entry.first) + kSlotPayload);
  }
}

void emitPromotedPublish(CodeGen& cg, const PromotedLoop& loop, const FrameInfo& frame) {
  for (const auto& entry : loop.locals) {
    const std::int64_t off = localSlotOffset(frame.fileRegisters, entry.first);
    cg.movImmToMem(kFileBase, off, static_cast<std::int64_t>(AotTag::Int));
    cg.movToMem(kFileBase, off + kSlotPayload, entry.second);
  }
  for (const auto& entry : loop.values) {
    const std::int64_t off = slotOffset(entry.first);
    cg.movImmToMem(kFileBase, off, static_cast<std::int64_t>(AotTag::Int));
    cg.movToMem(kFileBase, off + kSlotPayload, entry.second);
  }
}

bool promotedOpcode(OpCode op) {
  switch (op) {
    case OpCode::LOADK:
    case OpCode::MOVE:
    case OpCode::ADD:
    case OpCode::SUB:
    case OpCode::MUL:
    case OpCode::LT:
    case OpCode::LTE:
    case OpCode::GT:
    case OpCode::GTE:
    case OpCode::EQ:
    case OpCode::NEQ:
    case OpCode::GETLOCAL:
    case OpCode::SETLOCAL:
    case OpCode::DECLLOCAL:
    case OpCode::JMP:
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE:
      return true;
    default:
      return false;
  }
}

bool isCompareOp(OpCode op) {
  return op == OpCode::LT || op == OpCode::LTE || op == OpCode::GT || op == OpCode::GTE ||
         op == OpCode::EQ || op == OpCode::NEQ;
}

// Whether `in` reads R[reg]. A field that could be a register answers yes, so
// the only "no" is an instruction that cannot mention `reg` at all.
bool instrReadsReg(const Instruction& in, int reg) {
  switch (in.op) {
    case OpCode::LOADK:
      return false;
    case OpCode::MOVE:
      return in.b == reg;
    case OpCode::GETLOCAL:
      return false;  // `b` is a local index, not a register
    case OpCode::SETLOCAL:
    case OpCode::DECLLOCAL:
      return in.a == reg;
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE:
      return in.a == reg;
    case OpCode::CALL:
      return reg >= in.a && reg <= in.a + in.b;
    case OpCode::JMP:
    case OpCode::HALT:
      return false;
    default:
      return in.a == reg || in.b == reg || in.c == reg;
  }
}

bool instrWritesReg(const Instruction& in, int reg) {
  switch (in.op) {
    case OpCode::LOADK:
    case OpCode::MOVE:
    case OpCode::ADD:
    case OpCode::SUB:
    case OpCode::MUL:
    case OpCode::LT:
    case OpCode::LTE:
    case OpCode::GT:
    case OpCode::GTE:
    case OpCode::EQ:
    case OpCode::NEQ:
    case OpCode::GETLOCAL:
    case OpCode::GETGLOBAL:
    case OpCode::CALL:
    case OpCode::ARENA_MARK:
      return in.a == reg;
    case OpCode::JMP:
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE:
    case OpCode::SETLOCAL:
    case OpCode::DECLLOCAL:
    case OpCode::HALT:
      return false;
    default:
      return false;
  }
}

Jcc negateJcc(Jcc cond) {
  switch (cond) {
    case Jcc::Eq:
      return Jcc::Ne;
    case Jcc::Ne:
      return Jcc::Eq;
    case Jcc::Lt:
      return Jcc::Ge;
    case Jcc::Le:
      return Jcc::Gt;
    case Jcc::Gt:
      return Jcc::Le;
    case Jcc::Ge:
      return Jcc::Lt;
    default:
      return cond;
  }
}

// The condition with its two operands swapped: `a < b` is `b > a`.
Jcc swapJcc(Jcc cond) {
  switch (cond) {
    case Jcc::Lt:
      return Jcc::Gt;
    case Jcc::Le:
      return Jcc::Ge;
    case Jcc::Gt:
      return Jcc::Lt;
    case Jcc::Ge:
      return Jcc::Le;
    default:
      return cond;
  }
}

Jcc compareCond(OpCode op) {
  switch (op) {
    case OpCode::EQ:
      return Jcc::Eq;
    case OpCode::NEQ:
      return Jcc::Ne;
    case OpCode::LT:
      return Jcc::Lt;
    case OpCode::LTE:
      return Jcc::Le;
    case OpCode::GT:
      return Jcc::Gt;
    default:
      return Jcc::Ge;
  }
}

// Emits `dst = lhs op rhs` from the registers the body already holds, folding a
// constant operand into the instruction. The compiler's own shape (`dst == lhs`)
// needs one instruction; anything else costs one move first.
void emitPromotedArith(CodeGen& cg, const Instruction& in, const PromotedLoop& loop,
                       std::unordered_map<int, std::int64_t>& consts) {
  const auto bi = consts.find(in.b);
  const auto ci = consts.find(in.c);
  const bool bConst = bi != consts.end();
  const bool cConst = ci != consts.end();
  if (bConst && cConst) {
    const std::int64_t folded = in.op == OpCode::ADD   ? bi->second + ci->second
                                : in.op == OpCode::SUB ? bi->second - ci->second
                                                       : bi->second * ci->second;
    consts[in.a] = folded;
    return;
  }
  consts.erase(in.a);
  // `lhs` is the operand that can stay in the destination register.
  const bool cIsLhs = in.a == in.c && in.a != in.b;
  const int lhs = cIsLhs ? in.c : in.b;
  const int rhs = cIsLhs ? in.b : in.c;
  const bool lhsConst = cIsLhs ? cConst : bConst;
  const std::int64_t lhsVal = cIsLhs ? (cConst ? ci->second : 0) : (bConst ? bi->second : 0);
  const bool rhsConst = cIsLhs ? bConst : cConst;
  const std::int64_t rhsVal = cIsLhs ? (bConst ? bi->second : 0) : (cConst ? ci->second : 0);
  const X64Reg dst = loop.values.at(in.a);
  if (in.a != lhs) {
    if (lhsConst) {
      cg.movImm(dst, lhsVal);
    } else {
      cg.movReg(dst, loop.values.at(lhs));
    }
  }
  if (in.op == OpCode::MUL) {
    if (rhsConst) {
      cg.imulImm32(dst, dst, static_cast<std::int32_t>(rhsVal));
    } else {
      cg.imulReg(dst, loop.values.at(rhs));
    }
  } else if (in.op == OpCode::ADD) {
    if (rhsConst) {
      cg.addImm32(dst, static_cast<std::int32_t>(rhsVal));
    } else {
      cg.addReg(dst, loop.values.at(rhs));
    }
  } else {
    if (rhsConst) {
      cg.subRegImm32(dst, static_cast<std::int32_t>(rhsVal));
    } else {
      cg.subReg(dst, loop.values.at(rhs));
    }
  }
}

// Emits the comparison and the branch it feeds as one `cmp` plus one `jcc`.
void emitPromotedCompare(CodeGen& cg, const Instruction& cmp, const Instruction& branch,
                         const PromotedLoop& loop,
                         const std::unordered_map<int, std::int64_t>& consts,
                         const std::vector<CodeGen::Label>& labels) {
  const Jcc cond = compareCond(cmp.op);
  const bool jumpIfTrue = branch.op == OpCode::JMP_IF_TRUE;
  const CodeGen::Label target = labels[static_cast<std::size_t>(branch.jump)];
  const auto bi = consts.find(cmp.b);
  const auto ci = consts.find(cmp.c);
  const bool bConst = bi != consts.end();
  const bool cConst = ci != consts.end();
  if (bConst && cConst) {
    const std::int64_t l = bi->second;
    const std::int64_t r = ci->second;
    const bool truth = cmp.op == OpCode::EQ    ? l == r
                       : cmp.op == OpCode::NEQ ? l != r
                       : cmp.op == OpCode::LT  ? l < r
                       : cmp.op == OpCode::LTE ? l <= r
                       : cmp.op == OpCode::GT  ? l > r
                                               : l >= r;
    if (truth == jumpIfTrue) cg.jmp(target);
    return;
  }
  Jcc take = jumpIfTrue ? cond : negateJcc(cond);
  if (cConst) {
    cg.cmpImm32(loop.values.at(cmp.b), static_cast<std::int32_t>(ci->second));
  } else if (bConst) {
    // `cmp rC, immB` leaves the flags of `c - b`, so the condition swaps.
    cg.cmpImm32(loop.values.at(cmp.c), static_cast<std::int32_t>(bi->second));
    take = swapJcc(take);
  } else {
    cg.cmpReg(loop.values.at(cmp.b), loop.values.at(cmp.c));
  }
  cg.jcc(take, target);
}

// Walks the body emitting it against registers: no operand ever touches its
// 16-byte slot. Constants are folded where they are used, so `s + i * 2` is
// `imul` + `add` rather than six slot moves.
// A value in a promoted body: one definition of a register or a local. The
// compiler reuses a register for several values (`R0` holds `i`, then `s`, then
// `i` again), so a value -- not a register -- is what gets a physical register.
// Renaming per definition is what lets a local's value stay in the register the
// write produced, instead of being copied out of the temporary.
struct PromotedValue {
  X64Reg phys = X64Reg::Rax;
  std::size_t lastUse = 0;
  std::size_t definedAt = 0;
  int reuseOf = -1;  // the value this one overwrites, whose register it may take
  bool free = true;
};

// A range with no branch inside it: every jump leaves the range or is the back
// edge. The renaming below walks the range once, so a merge point would need
// phis; a loop with one keeps the per-register emitter.
bool promotedStraightLine(const Bytecode& proto, const PromotedLoop& loop) {
  for (std::size_t i = loop.head; i <= loop.end; ++i) {
    const Instruction& in = proto.code[i];
    if (in.op != OpCode::JMP && in.op != OpCode::JMP_IF_FALSE && in.op != OpCode::JMP_IF_TRUE) {
      continue;
    }
    if (in.op == OpCode::JMP && i == loop.end && in.jump == static_cast<int>(loop.head)) continue;
    if (in.jump == static_cast<int>(loop.end) + 1) continue;
    return false;
  }
  return true;
}

// Emits a straight-line promoted body with one register per value. Returns false
// when the pool cannot hold every value alive at some point, in which case the
// caller falls back to the per-register emitter.
bool emitPromotedRenamed(CodeGen& cg, const Bytecode& proto, const PromotedLoop& loop,
                         const std::vector<CodeGen::Label>& labels) {
  std::unordered_set<int> reserved;
  for (const auto& entry : loop.locals) reserved.insert(static_cast<int>(entry.second));
  for (const auto& entry : loop.values) reserved.insert(static_cast<int>(entry.second));
  std::vector<X64Reg> temporaries;
  for (std::size_t n = 0; n < kPromotedPoolSize; ++n) {
    if (reserved.count(static_cast<int>(kPromotedPool[n])) == 0) {
      temporaries.push_back(kPromotedPool[n]);
    }
  }

  std::vector<PromotedValue> values;
  std::unordered_map<int, int> valueOfReg;
  std::unordered_map<int, int> valueOfLocal;
  std::unordered_map<int, int> initialReg;
  std::unordered_map<int, int> initialLocal;
  std::unordered_map<std::size_t, int> definedValue;
  std::unordered_map<int, std::int64_t> consts;

  auto newValue = [&](std::size_t lastUse, std::size_t at, int reuseOf) {
    PromotedValue value;
    value.lastUse = lastUse;
    value.definedAt = at;
    value.reuseOf = reuseOf;
    values.push_back(value);
    return static_cast<int>(values.size()) - 1;
  };
  auto currentValue = [&](int reg) {
    const auto it = valueOfReg.find(reg);
    return it == valueOfReg.end() ? -1 : it->second;
  };
  auto noteUse = [&](int reg, std::size_t at) {
    const auto it = valueOfReg.find(reg);
    if (it != valueOfReg.end() && it->second >= 0) {
      values[static_cast<std::size_t>(it->second)].lastUse =
          std::max(values[static_cast<std::size_t>(it->second)].lastUse, at);
    }
  };
  // The values the range starts with: each local and each register that comes
  // from before the loop. `emitPromotedLoad` already filled their registers.
  for (const auto& entry : loop.locals) {
    const int value = newValue(loop.head, loop.head, -1);
    values[static_cast<std::size_t>(value)].phys = entry.second;
    values[static_cast<std::size_t>(value)].free = false;
    valueOfLocal[entry.first] = value;
    initialLocal[entry.first] = value;
  }
  for (const auto& entry : loop.values) {
    const int value = newValue(loop.head, loop.head, -1);
    values[static_cast<std::size_t>(value)].phys = entry.second;
    values[static_cast<std::size_t>(value)].free = false;
    valueOfReg[entry.first] = value;
    initialReg[entry.first] = value;
  }

  // Pass 1: rename. A write to a register creates a value unless the write is a
  // `GETLOCAL`, in which case the register simply *is* the local's value.
  for (std::size_t i = loop.head; i <= loop.end; ++i) {
    const Instruction& in = proto.code[i];
    switch (in.op) {
      case OpCode::LOADK:
        consts[in.a] = proto.constants.at(static_cast<std::size_t>(in.b)).asInt();
        valueOfReg.erase(in.a);
        break;
      case OpCode::MOVE: {
        const auto it = consts.find(in.b);
        if (it != consts.end()) {
          consts[in.a] = it->second;
          valueOfReg.erase(in.a);
          break;
        }
        noteUse(in.b, i);
        consts.erase(in.a);
        valueOfReg[in.a] = newValue(i, i, currentValue(in.a));
        definedValue[i] = valueOfReg[in.a];
        break;
      }
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL: {
        const bool bConst = consts.count(in.b) != 0;
        const bool cConst = consts.count(in.c) != 0;
        if (bConst && cConst) {
          const std::int64_t folded = in.op == OpCode::ADD   ? consts[in.b] + consts[in.c]
                                      : in.op == OpCode::SUB ? consts[in.b] - consts[in.c]
                                                             : consts[in.b] * consts[in.c];
          consts[in.a] = folded;
          valueOfReg.erase(in.a);
          break;
        }
        if (!bConst) noteUse(in.b, i);
        if (!cConst) noteUse(in.c, i);
        consts.erase(in.a);
        const int reuse = in.a == in.b && !bConst   ? currentValue(in.b)
                          : in.a == in.c && !cConst ? currentValue(in.c)
                                                    : -1;
        valueOfReg[in.a] = newValue(i, i, reuse);
        definedValue[i] = valueOfReg[in.a];
        break;
      }
      case OpCode::LT:
      case OpCode::LTE:
      case OpCode::GT:
      case OpCode::GTE:
      case OpCode::EQ:
      case OpCode::NEQ:
        // The pair is one `cmp; jcc`; the boolean never becomes a value.
        if (consts.count(in.b) == 0) noteUse(in.b, i);
        if (consts.count(in.c) == 0) noteUse(in.c, i);
        valueOfReg.erase(in.a);
        consts.erase(in.a);
        break;
      case OpCode::GETLOCAL: {
        const auto it = valueOfLocal.find(in.b);
        if (it != valueOfLocal.end() && it->second >= 0) {
          valueOfReg[in.a] = it->second;
        } else {
          valueOfReg.erase(in.a);
        }
        consts.erase(in.a);
        break;
      }
      case OpCode::SETLOCAL:
      case OpCode::DECLLOCAL: {
        const auto it = valueOfReg.find(in.a);
        if (it != valueOfReg.end() && it->second >= 0) {
          valueOfLocal[in.b] = it->second;
        }
        break;
      }
      default:
        break;
    }
  }
  // A local's value survives the range: it is published on exit.
  for (const auto& entry : loop.locals) {
    const auto it = valueOfLocal.find(entry.first);
    if (it != valueOfLocal.end() && it->second >= 0) {
      values[static_cast<std::size_t>(it->second)].lastUse = loop.end;
    }
  }
  for (const auto& entry : loop.values) {
    const auto it = valueOfReg.find(entry.first);
    if (it != valueOfReg.end() && it->second >= 0) {
      values[static_cast<std::size_t>(it->second)].lastUse = loop.end;
    }
  }

  // Pass 2: assign. A local's value and a register that outlives the range keep
  // their own register; everything else takes a temporary, reused as soon as
  // the value that held it is dead.
  // A value that overwrites a value already dead here takes its register: the
  // instruction writes in place, which is what removes the copy a `SETLOCAL`
  // would otherwise need.
  for (PromotedValue& value : values) {
    if (value.reuseOf < 0 || value.free == false) continue;
    PromotedValue& dead = values[static_cast<std::size_t>(value.reuseOf)];
    if (dead.lastUse != value.definedAt) continue;
    value.phys = dead.phys;
    value.free = false;
    dead.lastUse = 0;
  }
  for (std::size_t i = loop.head; i <= loop.end; ++i) {
    auto take = [&](std::size_t at) -> bool {
      const auto it = definedValue.find(at);
      if (it == definedValue.end() || it->second < 0) return true;
      PromotedValue& value = values[static_cast<std::size_t>(it->second)];
      if (!value.free) return true;  // pinned to its own register
      for (X64Reg candidate : temporaries) {
        bool busy = false;
        for (const PromotedValue& other : values) {
          if (&other != &value && !other.free && other.phys == candidate && other.lastUse >= i) {
            busy = true;
            break;
          }
        }
        if (!busy) {
          value.phys = candidate;
          value.free = false;
          return true;
        }
      }
      return false;
    };
    if (!take(i)) return false;
  }

  // Pass 3: emit, tracking which value each register holds at this point. The
  // rename above is the final state; an instruction must read the value that is
  // live *there*, not the one the register ends up holding.
  std::unordered_map<int, int> curReg = initialReg;
  std::unordered_map<int, int> curLocal = initialLocal;
  auto defined = [&](std::size_t at) {
    const auto it = definedValue.find(at);
    return it == definedValue.end() ? -1 : it->second;
  };
  auto physValue = [&](int value) -> X64Reg {
    if (value < 0) return X64Reg::Rax;
    return values[static_cast<std::size_t>(value)].phys;
  };
  auto physReg = [&](int reg) -> X64Reg {
    const auto it = curReg.find(reg);
    return physValue(it == curReg.end() ? -1 : it->second);
  };
  std::unordered_map<int, std::int64_t> live;
  for (std::size_t i = loop.head; i <= loop.end; ++i) {
    cg.bind(labels[i]);
    const Instruction& in = proto.code[i];
    switch (in.op) {
      case OpCode::LOADK:
        live[in.a] = proto.constants.at(static_cast<std::size_t>(in.b)).asInt();
        curReg.erase(in.a);
        break;
      case OpCode::MOVE: {
        const auto it = live.find(in.b);
        if (it != live.end()) {
          live[in.a] = it->second;
          curReg.erase(in.a);
          break;
        }
        live.erase(in.a);
        cg.movReg(physValue(defined(i)), physReg(in.b));
        curReg[in.a] = defined(i);
        break;
      }
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL: {
        const auto bi = live.find(in.b);
        const auto ci = live.find(in.c);
        const bool bConst = bi != live.end();
        const bool cConst = ci != live.end();
        if (bConst && cConst) {
          live[in.a] = in.op == OpCode::ADD   ? bi->second + ci->second
                       : in.op == OpCode::SUB ? bi->second - ci->second
                                              : bi->second * ci->second;
          curReg.erase(in.a);
          break;
        }
        live.erase(in.a);
        const bool cIsLhs = in.a == in.c && in.a != in.b;
        const int lhs = cIsLhs ? in.c : in.b;
        const int rhs = cIsLhs ? in.b : in.c;
        const bool lhsConst = cIsLhs ? cConst : bConst;
        const std::int64_t lhsVal = lhsConst ? (cIsLhs ? ci->second : bi->second) : 0;
        const bool rhsConst = cIsLhs ? bConst : cConst;
        const std::int64_t rhsVal = rhsConst ? (cIsLhs ? bi->second : ci->second) : 0;
        const X64Reg dst = physValue(defined(i));
        if (dst != physReg(lhs)) {
          if (lhsConst) {
            cg.movImm(dst, lhsVal);
          } else {
            cg.movReg(dst, physReg(lhs));
          }
        }
        if (in.op == OpCode::MUL) {
          if (rhsConst) {
            cg.imulImm32(dst, dst, static_cast<std::int32_t>(rhsVal));
          } else {
            cg.imulReg(dst, physReg(rhs));
          }
        } else if (in.op == OpCode::ADD) {
          if (rhsConst) {
            cg.addImm32(dst, static_cast<std::int32_t>(rhsVal));
          } else {
            cg.addReg(dst, physReg(rhs));
          }
        } else {
          if (rhsConst) {
            cg.subRegImm32(dst, static_cast<std::int32_t>(rhsVal));
          } else {
            cg.subReg(dst, physReg(rhs));
          }
        }
        curReg[in.a] = defined(i);
        break;
      }
      case OpCode::LT:
      case OpCode::LTE:
      case OpCode::GT:
      case OpCode::GTE:
      case OpCode::EQ:
      case OpCode::NEQ: {
        const Instruction& branch = proto.code[i + 1];
        const Jcc cond = compareCond(in.op);
        const bool jumpIfTrue = branch.op == OpCode::JMP_IF_TRUE;
        const CodeGen::Label target = labels[static_cast<std::size_t>(branch.jump)];
        const auto bi = live.find(in.b);
        const auto ci = live.find(in.c);
        const bool bConst = bi != live.end();
        const bool cConst = ci != live.end();
        if (bConst && cConst) {
          const std::int64_t l = bi->second;
          const std::int64_t r = ci->second;
          const bool truth = in.op == OpCode::EQ    ? l == r
                             : in.op == OpCode::NEQ ? l != r
                             : in.op == OpCode::LT  ? l < r
                             : in.op == OpCode::LTE ? l <= r
                             : in.op == OpCode::GT  ? l > r
                                                    : l >= r;
          if (truth == jumpIfTrue) cg.jmp(target);
        } else {
          Jcc take = jumpIfTrue ? cond : negateJcc(cond);
          if (cConst) {
            cg.cmpImm32(physReg(in.b), static_cast<std::int32_t>(ci->second));
          } else if (bConst) {
            cg.cmpImm32(physReg(in.c), static_cast<std::int32_t>(bi->second));
            take = swapJcc(take);
          } else {
            cg.cmpReg(physReg(in.b), physReg(in.c));
          }
          cg.jcc(take, target);
        }
        curReg.erase(in.a);
        cg.bind(labels[i + 1]);
        ++i;
        live.clear();
        break;
      }
      case OpCode::JMP:
        cg.jmp(labels[static_cast<std::size_t>(in.jump)]);
        live.clear();
        break;
      case OpCode::GETLOCAL: {
        const auto it = curLocal.find(in.b);
        if (it != curLocal.end() && it->second >= 0) {
          curReg[in.a] = it->second;
        } else {
          curReg.erase(in.a);
        }
        break;
      }
      case OpCode::SETLOCAL:
      case OpCode::DECLLOCAL: {
        const auto it = curReg.find(in.a);
        const X64Reg from = physValue(it == curReg.end() ? -1 : it->second);
        const X64Reg to = loop.locals.at(in.b);
        if (from != to) cg.movReg(to, from);
        if (it != curReg.end()) curLocal[in.b] = it->second;
        break;
      }
      default:
        break;
    }
  }
  // Publish: a value that did not end in the register the rest of the function
  // reads has to be copied back before the range ends.
  for (const auto& entry : loop.locals) {
    const auto it = valueOfLocal.find(entry.first);
    if (it == valueOfLocal.end() || it->second < 0) continue;
    const X64Reg from = values[static_cast<std::size_t>(it->second)].phys;
    if (from != entry.second) cg.movReg(entry.second, from);
  }
  for (const auto& entry : loop.values) {
    const auto it = valueOfReg.find(entry.first);
    if (it == valueOfReg.end() || it->second < 0) continue;
    const X64Reg from = values[static_cast<std::size_t>(it->second)].phys;
    if (from != entry.second) cg.movReg(entry.second, from);
  }
  return true;
}

void emitPromotedLoop(CodeGen& cg, const Bytecode& proto, const PromotedLoop& loop,
                      const std::vector<CodeGen::Label>& labels,
                      const std::unordered_set<std::size_t>& jumpTargets) {
  std::unordered_map<int, std::int64_t> consts;
  for (std::size_t i = loop.head; i <= loop.end; ++i) {
    // A merge point can be reached with different constants on each path, so the
    // table starts over there; a LOADK inside the body repopulates it.
    if (jumpTargets.count(i) != 0) consts.clear();
    cg.bind(labels[i]);
    const Instruction& in = proto.code[i];
    switch (in.op) {
      case OpCode::LOADK:
        consts[in.a] = proto.constants.at(static_cast<std::size_t>(in.b)).asInt();
        break;
      case OpCode::MOVE: {
        const auto it = consts.find(in.b);
        if (it != consts.end()) {
          consts[in.a] = it->second;
        } else {
          consts.erase(in.a);
          cg.movReg(loop.values.at(in.a), loop.values.at(in.b));
        }
        break;
      }
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL:
        emitPromotedArith(cg, in, loop, consts);
        break;
      case OpCode::LT:
      case OpCode::LTE:
      case OpCode::GT:
      case OpCode::GTE:
      case OpCode::EQ:
      case OpCode::NEQ: {
        const Instruction& branch = proto.code[i + 1];
        emitPromotedCompare(cg, in, branch, loop, consts, labels);
        cg.bind(labels[i + 1]);
        ++i;
        consts.clear();
        break;
      }
      case OpCode::JMP:
        cg.jmp(labels[static_cast<std::size_t>(in.jump)]);
        consts.clear();
        break;
      case OpCode::GETLOCAL:
        consts.erase(in.a);
        cg.movReg(loop.values.at(in.a), loop.locals.at(in.b));
        break;
      case OpCode::SETLOCAL:
      case OpCode::DECLLOCAL:
        cg.movReg(loop.locals.at(in.b), loop.values.at(in.a));
        break;
      default:
        break;
    }
  }
}

// The type a slot provably holds at a program point, for the loop promotion.
// `Unknown` means no path has produced a value yet and `Other` means at least
// one path produced something that is not an int, so only `Int` is promotable.
// The analysis is the AOT counterpart of the JIT's dataflow pass, which is the
// reference for this rule: the source is typed, but the backend still proves
// the value rather than trusting an annotation (`any`, a union and a `nil`
// initialiser all reach the same slot).
enum class SlotTy : std::uint8_t { Unknown, Int, Other };

SlotTy joinTy(SlotTy a, SlotTy b) {
  if (a == b) return a;
  if (a == SlotTy::Unknown) return b;
  if (b == SlotTy::Unknown) return a;
  return SlotTy::Other;
}

// Type of every register and local on entry to each instruction. Index
// `numRegisters + l` is local `l`.
std::vector<std::vector<SlotTy>> slotTypes(const Bytecode& proto) {
  const std::size_t size = proto.code.size();
  // The backend reserves at least one register slot per frame, so the analysis
  // indexes the file the same way the emitter does.
  const int regs = proto.numRegisters > 0 ? proto.numRegisters : 1;
  const int total = regs + proto.numLocals;
  std::vector<std::vector<SlotTy>> state(
      size, std::vector<SlotTy>(static_cast<std::size_t>(total), SlotTy::Unknown));
  if (size == 0) return state;
  // A parameter's annotation is not a proof. A call through a value
  // (`let g = f; g("s")`) is checked by neither engine against the declared
  // type -- the body fails on its first use of the value -- so the slot starts
  // `Other` and only an operation this analysis models can make it `Int`.
  for (int i = 0; i < proto.numParams && i < regs; ++i) {
    state[0][static_cast<std::size_t>(i)] = SlotTy::Other;
  }

  auto at = [&](std::vector<SlotTy>& s, int slot) -> SlotTy& {
    return s[static_cast<std::size_t>(slot)];
  };
  auto read = [&](const std::vector<SlotTy>& s, int slot) {
    if (slot < 0 || slot >= total) return SlotTy::Other;
    return s[static_cast<std::size_t>(slot)];
  };

  std::vector<bool> queued(size, false);
  std::vector<std::size_t> work;
  work.push_back(0);
  queued[0] = true;
  while (!work.empty()) {
    const std::size_t i = work.back();
    work.pop_back();
    queued[i] = false;
    std::vector<SlotTy> out = state[i];
    const Instruction& in = proto.code[i];
    switch (in.op) {
      case OpCode::LOADK:
        if (in.a >= 0 && in.a < regs) {
          const bool isInt = in.b >= 0 && in.b < static_cast<int>(proto.constants.size()) &&
                             proto.constants[static_cast<std::size_t>(in.b)].isInt();
          at(out, in.a) = isInt ? SlotTy::Int : SlotTy::Other;
        }
        break;
      case OpCode::MOVE:
        if (in.a >= 0 && in.a < regs) at(out, in.a) = read(state[i], in.b);
        break;
      case OpCode::ADD:
      case OpCode::SUB:
      case OpCode::MUL:
        if (in.a >= 0 && in.a < regs) {
          at(out, in.a) = read(state[i], in.b) == SlotTy::Int && read(state[i], in.c) == SlotTy::Int
                              ? SlotTy::Int
                              : SlotTy::Other;
        }
        break;
      case OpCode::GETLOCAL:
        if (in.a >= 0 && in.a < regs) {
          at(out, in.a) = read(state[i], regs + in.b);
        }
        break;
      case OpCode::SETLOCAL:
        if (in.b >= 0 && in.b < proto.numLocals) {
          at(out, regs + in.b) = read(state[i], in.a);
        }
        break;
      case OpCode::DECLLOCAL:
        // `DECLLOCAL a, b` declares local `b` holding the value in R[a]; it is
        // an initialisation, not a reset to nil.
        if (in.b >= 0 && in.b < proto.numLocals) {
          at(out, regs + in.b) = read(state[i], in.a);
        }
        break;
      default: {
        // Every opcode the promotion does not model defines `R[a]` with a
        // value it cannot name -- a call, a table read, a closure, a float
        // division -- so the slot stops being provably an int. The opcodes
        // that only *read* `R[a]` are listed here and keep it; one of them
        // added to this list by mistake would let a non-int through the
        // scalar entry, so the list stays closed.
        const bool readsOnly =
            in.op == OpCode::JMP || in.op == OpCode::JMP_IF_FALSE ||
            in.op == OpCode::JMP_IF_TRUE || in.op == OpCode::SETGLOBAL ||
            in.op == OpCode::SETLOCAL || in.op == OpCode::DECLLOCAL ||
            in.op == OpCode::RETURN || in.op == OpCode::SETTABLE ||
            in.op == OpCode::ARENA_RELEASE || in.op == OpCode::HALT;
        if (!readsOnly && in.a >= 0 && in.a < regs) at(out, in.a) = SlotTy::Other;
        break;
      }
    }
    auto push = [&](std::size_t target) {
      if (target >= size) return;
      std::vector<SlotTy>& into = state[target];
      bool changed = false;
      for (std::size_t s = 0; s < into.size(); ++s) {
        const SlotTy merged = joinTy(into[s], out[s]);
        if (merged != into[s]) {
          into[s] = merged;
          changed = true;
        }
      }
      if (changed && !queued[target]) {
        queued[target] = true;
        work.push_back(target);
      }
    };
    switch (in.op) {
      case OpCode::JMP:
        if (in.jump >= 0) push(static_cast<std::size_t>(in.jump));
        break;
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE:
        if (in.jump >= 0) push(static_cast<std::size_t>(in.jump));
        if (i + 1 < size) push(i + 1);
        break;
      case OpCode::RETURN:
      case OpCode::HALT:
        break;
      default:
        if (i + 1 < size) push(i + 1);
        break;
    }
  }
  return state;
}

// True when the body defines `v` only through `LOADK` and nothing outside the
// range reads it, so the value can be folded into its uses instead of living in
// a register.
bool isPureConstant(const Bytecode& proto, int v, std::size_t head, std::size_t end) {
  bool definedInside = false;
  for (std::size_t k = 0; k < proto.code.size(); ++k) {
    const Instruction& in = proto.code[k];
    const bool inside = k >= head && k <= end;
    if (inside) {
      if (instrWritesReg(in, v)) {
        if (in.op != OpCode::LOADK) return false;
        definedInside = true;
      }
    } else if (instrReadsReg(in, v)) {
      return false;
    }
  }
  return definedInside;
}

std::vector<PromotedLoop> promotedLoops(const Bytecode& proto, const FrameInfo& frame,
                                        const std::unordered_set<std::size_t>& jumpTargets) {
  std::vector<PromotedLoop> loops;
  const std::vector<Instruction>& code = proto.code;
  const std::vector<std::vector<SlotTy>> types = slotTypes(proto);
  const int regs = proto.numRegisters > 0 ? proto.numRegisters : 1;
  const std::size_t localBase = static_cast<std::size_t>(regs);
  for (std::size_t i = 0; i < code.size(); ++i) {
    if (code[i].op != OpCode::JMP || code[i].jump < 0) continue;
    const std::size_t head = static_cast<std::size_t>(code[i].jump);
    if (head >= i) continue;             // not a back edge
    if (i + 1 >= code.size()) continue;  // no instruction to publish before
    const std::size_t end = i;
    bool ok = true;

    // Only the arithmetic subset, every jump stays inside the range and every
    // local it touches is a plain slot (a captured one lives in a shared cell).
    for (std::size_t k = head; k <= end && ok; ++k) {
      const Instruction& in = code[k];
      if (!promotedOpcode(in.op)) {
        ok = false;
        break;
      }
      if (in.op == OpCode::JMP || in.op == OpCode::JMP_IF_FALSE || in.op == OpCode::JMP_IF_TRUE) {
        const std::size_t target = static_cast<std::size_t>(in.jump);
        if (target < head || target > end + 1) ok = false;  // leaves the range
      }
      if (in.op == OpCode::LOADK) {
        const bool isInt = in.b >= 0 && in.b < static_cast<int>(proto.constants.size()) &&
                           proto.constants[static_cast<std::size_t>(in.b)].isInt();
        if (!isInt) ok = false;
      }
      if (in.op == OpCode::GETLOCAL || in.op == OpCode::SETLOCAL || in.op == OpCode::DECLLOCAL) {
        if (frame.capturedSlots.count(in.b) != 0) ok = false;
      }
    }
    if (!ok) continue;

    // Every comparison must feed the branch right after it: the body emits the
    // pair as `cmp; jcc`, and a boolean that survived as a value would have to
    // be a tagged Bool, which the register form does not produce.
    for (std::size_t k = head; k <= end && ok; ++k) {
      if (!isCompareOp(code[k].op)) continue;
      if (k + 1 > end) {
        ok = false;
        break;
      }
      const Instruction& branch = code[k + 1];
      if ((branch.op != OpCode::JMP_IF_FALSE && branch.op != OpCode::JMP_IF_TRUE) ||
          branch.a != code[k].a) {
        ok = false;
        break;
      }
      if (jumpTargets.count(k + 1) != 0) {  // a fused branch emits nothing
        ok = false;
        break;
      }
      ++k;
    }
    if (!ok) continue;

    // Every value the body reads is an int on entry, and every local it touches
    // is an int throughout -- the AOT counterpart of the JIT's dataflow rule.
    auto isFusedBranchAt = [&](std::size_t k) {
      return k > head && isCompareOp(code[k - 1].op) && code[k - 1].a == code[k].a &&
             (code[k].op == OpCode::JMP_IF_FALSE || code[k].op == OpCode::JMP_IF_TRUE);
    };
    for (std::size_t k = head; k <= end + 1 && ok && k < code.size(); ++k) {
      // A fused branch only reads the boolean, and the boolean is never
      // materialized: the pair is one `cmp; jcc`.
      if (isFusedBranchAt(k)) continue;
      for (int v = 0; v < regs; ++v) {
        if (instrReadsReg(code[k], v) && types[k][static_cast<std::size_t>(v)] != SlotTy::Int) {
          ok = false;
          break;
        }
      }
      if (!ok) break;
      for (int l = 0; l < proto.numLocals; ++l) {
        if (types[k][localBase + static_cast<std::size_t>(l)] != SlotTy::Int) {
          ok = false;
          break;
        }
      }
    }
    if (!ok) continue;

    PromotedLoop loop;
    loop.head = head;
    loop.end = end;
    std::size_t next = 0;
    auto alloc = [&](X64Reg& out) {
      if (next >= kPromotedPoolSize) return false;
      out = kPromotedPool[next++];
      loop.used.push_back(out);
      return true;
    };
    for (std::size_t k = head; k <= end && ok; ++k) {
      const Instruction& in = code[k];
      if ((in.op == OpCode::GETLOCAL || in.op == OpCode::SETLOCAL || in.op == OpCode::DECLLOCAL) &&
          loop.locals.count(in.b) == 0) {
        X64Reg reg;
        if (!alloc(reg)) {
          ok = false;
          break;
        }
        loop.locals[in.b] = reg;
      }
    }
    if (!ok) continue;
    for (std::size_t k = head; k <= end && ok; ++k) {
      const Instruction& in = code[k];
      if (isFusedBranchAt(k)) continue;
      for (int v = 0; v < regs; ++v) {
        if (!instrReadsReg(in, v) && !instrWritesReg(in, v)) continue;
        if (loop.values.count(v) != 0) continue;
        if (isCompareOp(in.op) && v == in.a) continue;  // the boolean never lands
        if (instrWritesReg(in, v) && in.op == OpCode::LOADK &&
            isPureConstant(proto, v, head, end)) {
          continue;
        }
        X64Reg reg;
        if (!alloc(reg)) {
          ok = false;
          break;
        }
        loop.values[v] = reg;
      }
    }
    if (!ok) continue;
    loops.push_back(loop);
  }
  // Two overlapping ranges would each claim the same registers. Keep the first
  // of a pair and drop the other; nested loops are a later step.
  std::vector<PromotedLoop> disjoint;
  for (const PromotedLoop& loop : loops) {
    bool overlaps = false;
    for (const PromotedLoop& kept : disjoint) {
      if (!(loop.end < kept.head || loop.head > kept.end)) {
        overlaps = true;
        break;
      }
    }
    if (!overlaps) disjoint.push_back(loop);
  }
  return disjoint;
}

// The `CALL` instructions whose callee is a global that can leave the frame
// without a normal return: `pcall` catches a runtime error by unwinding to the
// saved frame, and the async suspension helpers park the live registers in the
// task frame. Neither path restores `rbx`/`r12`, so a value the allocation keeps
// there must not be live across one. The callee is the last write of R[a] before
// the call, exactly as the concat analysis resolves a pure call.
std::vector<std::size_t> barrierCallIndices(const Bytecode& proto,
                                            const std::unordered_set<std::size_t>& jumpTargets) {
  std::vector<std::size_t> barriers;
  const std::vector<Instruction>& code = proto.code;
  for (std::size_t i = 0; i < code.size(); ++i) {
    if (code[i].op != OpCode::CALL) continue;
    const int callee = code[i].a;
    for (std::size_t j = i; j-- > 0;) {
      if (jumpTargets.count(j) != 0) break;
      if (!instrWritesReg(code[j], callee)) continue;
      if (code[j].op == OpCode::GETGLOBAL && code[j].b >= 0 &&
          static_cast<std::size_t>(code[j].b) < proto.constants.size()) {
        const std::string& name = proto.constants[static_cast<std::size_t>(code[j].b)].asStr();
        if (name == "pcall" || name.rfind("__oskel_async_", 0) == 0) barriers.push_back(i);
      }
      break;
    }
  }
  return barriers;
}

// The per-instruction assignment the emitters consume. A value the plan gave a
// callee-saved register is cleared when its range overlaps a promoted loop
// (which claims the same registers for its own body) or is live across a barrier
// call. Every other candidate keeps its assignment, and the walk below follows
// the register each virtual register holds at each instruction -- the same
// "which value is there now" rule the emitters need, not the final map.
ProtoSlots buildProtoSlots(const Bytecode& proto, const oskel::native::RegisterPlan& plan,
                           const std::vector<PromotedLoop>& promoted,
                           const std::unordered_set<std::size_t>& jumpTargets,
                           const std::vector<const Bytecode*>& directCall, bool savesRegsAlready) {
  ProtoSlots slots;
  slots.registers = plan.registers > 0 ? static_cast<int>(plan.registers) : 1;
  const std::size_t count = proto.code.size();
  slots.in.assign(count * static_cast<std::size_t>(slots.registers), -1);
  slots.out.assign(count * static_cast<std::size_t>(slots.registers), -1);
  if (count == 0) return slots;

  std::vector<char> cleared(plan.values.size(), 0);
  for (std::size_t vi = 0; vi < plan.values.size(); ++vi) {
    const oskel::native::ValueInterval& value = plan.values[vi];
    if (value.calleeSaved < 0) continue;
    for (const PromotedLoop& loop : promoted) {
      if (value.def <= loop.end && value.last >= loop.head) {
        cleared[vi] = 1;
        break;
      }
    }
  }
  const std::vector<std::size_t> barriers = barrierCallIndices(proto, jumpTargets);
  for (std::size_t vi = 0; vi < plan.values.size(); ++vi) {
    const oskel::native::ValueInterval& value = plan.values[vi];
    if (cleared[vi] != 0 || value.calleeSaved < 0) continue;
    for (std::size_t barrier : barriers) {
      if (value.def < barrier && value.last > barrier) {
        cleared[vi] = 1;
        break;
      }
    }
  }

  // A helper reads the register file by address for a call's argument window,
  // a concat part and `ITER`'s cursor. A value one of those needs in its slot
  // has to be copied back there, which costs the store the register was meant
  // to save, so it keeps its slot. The callee of a direct call is read from the
  // slot by the direct entry; a generic or bound call reads it through
  // `loadValue`, so only a direct one counts.
  auto materializedIn = [&](const oskel::native::ValueInterval& value) {
    for (std::size_t j = value.def; j <= value.last && j < count; ++j) {
      const Instruction& step = proto.code[j];
      if (step.op == OpCode::CALL) {
        if (value.reg >= step.a + 1 && value.reg <= step.a + step.b) return true;
        const bool direct = j < directCall.size() && directCall[j] != nullptr;
        if (direct && j != value.def && value.reg == step.a) return true;
      } else if (step.op == OpCode::ADD && (value.reg == step.b || value.reg == step.c)) {
        return true;
      } else if (step.op == OpCode::ITER && value.reg == step.c) {
        return true;
      }
    }
    return false;
  };
  for (std::size_t vi = 0; vi < plan.values.size(); ++vi) {
    const oskel::native::ValueInterval& value = plan.values[vi];
    if (cleared[vi] != 0 || value.calleeSaved < 0) continue;
    if (materializedIn(value)) cleared[vi] = 1;
  }

  // A body takes an assignment only when it already saves rbx/r12: the root
  // chunk pushes the pair at the process boundary, and a function that promotes
  // a loop spends it on the loop cursor. Saving them for a single value is a
  // loss -- the function pays two pushes, two pops and two frame slots, and a
  // frame that crosses a displacement boundary turns every [rbp-N] into a
  // disp32. Measured over the 144 AOT fixtures, the per-value break-even gate
  // this replaces (`uses + 1 > 4`) cost 20 KB of code on one UI image alone.
  if (!savesRegsAlready) {
    for (std::size_t vi = 0; vi < plan.values.size(); ++vi) {
      if (plan.values[vi].calleeSaved >= 0) cleared[vi] = 1;
    }
  }

  std::vector<std::vector<std::pair<int, int>>> defsAt(count);
  for (std::size_t vi = 0; vi < plan.values.size(); ++vi) {
    const oskel::native::ValueInterval& value = plan.values[vi];
    if (cleared[vi] != 0 || value.calleeSaved < 0 || value.def >= count) continue;
    if (value.reg < 0 || value.reg >= slots.registers) continue;
    defsAt[value.def].emplace_back(value.reg, value.calleeSaved);
    slots.any = true;
  }

  std::vector<int> current(static_cast<std::size_t>(slots.registers), -1);
  std::vector<int> reads;
  std::vector<int> writes;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t row = i * static_cast<std::size_t>(slots.registers);
    for (int reg = 0; reg < slots.registers; ++reg) {
      slots.in[row + static_cast<std::size_t>(reg)] = current[static_cast<std::size_t>(reg)];
    }
    oskel::native::instrUsesWrites(proto.code[i], reads, writes);
    for (int written : writes) {
      if (written >= 0 && written < slots.registers)
        current[static_cast<std::size_t>(written)] = -1;
    }
    for (const auto& def : defsAt[i]) current[static_cast<std::size_t>(def.first)] = def.second;
    for (int reg = 0; reg < slots.registers; ++reg) {
      slots.out[row + static_cast<std::size_t>(reg)] = current[static_cast<std::size_t>(reg)];
    }
  }
  return slots;
}

struct FoldedConstants {
  std::vector<char> skip;           // the `LOADK`: emitted by nobody
  std::vector<FoldedOperand> operand;  // the consumer's immediate, when folded
};

// `blocked` names the instructions the fold must not touch: a concat chain
// stages its parts by reading their slots, so a `LOADK` inside a chain -- or one
// feeding a chain's `ADD` -- still has to store.
FoldedConstants foldedConstants(const Bytecode& proto, const oskel::native::RegisterPlan& plan,
                                const std::unordered_set<std::size_t>& jumpTargets,
                                const std::vector<char>& blocked) {
  FoldedConstants out;
  const std::size_t count = proto.code.size();
  out.skip.assign(count, 0);
  out.operand.assign(count, FoldedOperand{});
  if (count < 2) return out;
  std::unordered_map<std::uint64_t, std::size_t> lastOf;
  for (const oskel::native::ValueInterval& value : plan.values) {
    lastOf[(static_cast<std::uint64_t>(value.def) << 32) | static_cast<std::uint32_t>(value.reg)] =
        value.last;
  }
  for (std::size_t k = 0; k + 1 < count; ++k) {
    const Instruction& load = proto.code[k];
    if (load.op != OpCode::LOADK) continue;
    if (load.b < 0 || static_cast<std::size_t>(load.b) >= proto.constants.size()) continue;
    const Value& constant = proto.constants[static_cast<std::size_t>(load.b)];
    // A scalar constant can always be materialized as an immediate; a string
    // keeps its `LOADK`, because its bytes are a label the definition emits.
    if (!constant.isInt() && !constant.isBool() && !constant.isNil() && !constant.isFloat() &&
        !constant.isDouble()) {
      continue;
    }
    // Another path may enter at either instruction, and the consumer has to be
    // the value's only reader for its slot to be dead.
    if (jumpTargets.count(k) != 0 || jumpTargets.count(k + 1) != 0) continue;
    if (blocked[k] != 0 || blocked[k + 1] != 0) continue;
    const Instruction& use = proto.code[k + 1];
    const bool arith = use.op == OpCode::ADD || use.op == OpCode::SUB || use.op == OpCode::MUL;
    bool consumer = false;
    if (arith || isCompareOp(use.op)) {
      // The inline fast path only knows `int`: a `double` operand goes through
      // the helper either way, so folding it would save only the store.
      if (!constant.isInt()) continue;
      consumer = use.b == load.a || use.c == load.a;
    } else if (use.op == OpCode::RETURN || use.op == OpCode::SETGLOBAL) {
      consumer = use.a == load.a;
    } else if (use.op == OpCode::SETTABLE) {
      consumer = use.a == load.a;
    } else if (use.op == OpCode::MOVE) {
      consumer = use.b == load.a;
    }
    if (!consumer) continue;
    const auto last =
        lastOf.find((static_cast<std::uint64_t>(k) << 32) | static_cast<std::uint32_t>(load.a));
    if (last == lastOf.end() || last->second != k + 1) continue;
    FoldedOperand operand;
    operand.folded = true;
    operand.reg = load.a;
    if (constant.isInt()) {
      operand.tag = AotTag::Int;
      operand.value = constant.asInt();
    } else if (constant.isBool()) {
      operand.tag = AotTag::Bool;
      operand.value = constant.asBool() ? 1 : 0;
    } else if (constant.isNil()) {
      operand.tag = AotTag::Nil;
      operand.value = 0;
    } else if (constant.isFloat()) {
      operand.tag = AotTag::Float;
      operand.value = static_cast<std::int64_t>(doubleBits(constant.asFloat()));
    } else {
      operand.tag = AotTag::Double;
      operand.value = static_cast<std::int64_t>(doubleBits(constant.asDouble()));
    }
    out.skip[k] = 1;
    out.operand[k + 1] = operand;
  }
  return out;
}

// The `GETGLOBAL` indices of `proto` whose read can observe a slot nothing has
// assigned, so the lowering must route them through `oskel_global_get_checked`.
//
// A read is safe when every path from the proto's entry to it has already
// executed a `SETGLOBAL` of the same name, or when the chunk seeds the slot
// before the program runs (`globals.seeded`). Anything else -- a read before the
// first assignment, a read reachable through a branch that skips the assignment,
// or a read of a name assigned only in another proto -- can see `Unset` at run
// time and must be checked, because the hosted engine fails it with "undefined
// variable '<name>'" and exit 70.
//
// The analysis is a forward "may" dataflow over the instruction graph: a name is
// in `mayUnset[i]` when *some* path from the entry to `i` leaves it unassigned.
// Joins therefore union (the conservative direction for a "may" property), and
// the entry starts with every candidate. A `SETGLOBAL` removes its name from the
// state only when it really assigns; the compiler spells a host binding as
// `GETGLOBAL N; SETGLOBAL N`, which stores a value it just read, so that shape
// leaves the name alone and a later read of an unresolvable binding still gets
// the check (a used one fails the build earlier, in `collectGlobals`).
//
// `candidates` is computed across the whole program, not per proto: a name
// assigned only inside a never-called function is still unset at the top-level
// read, and a per-proto candidate set would miss it.
std::unordered_set<std::size_t> checkedGlobalReads(
    const Bytecode& proto, const GlobalSlots& globals,
    const std::unordered_set<std::string>& candidates) {
  std::unordered_set<std::size_t> checked;
  const std::size_t size = proto.code.size();
  if (size == 0) return checked;
  auto nameOf = [&](int index) -> const std::string& {
    const Value& name = proto.constants.at(static_cast<std::size_t>(index));
    if (!name.isStr()) {
      throw LoweringError("lowering: global name is not a string constant");
    }
    return name.asStr();
  };
  // `GETGLOBAL N; SETGLOBAL N` -- the compiler's shape for "resolve the host
  // binding" (`native fn`, `extern "C"`) and for a self-referential declaration
  // (`var x = x;`). Only a host binding resolves to something; for `var x = x;`
  // the read is a genuine read of an unset global, so it keeps the check.
  auto isHostBindingDeclaration = [&](std::size_t i) {
    if (i + 1 >= size) return false;
    if (proto.code[i].op != OpCode::GETGLOBAL) return false;
    if (proto.code[i + 1].op != OpCode::SETGLOBAL) return false;
    const std::string& name = nameOf(proto.code[i].b);
    return nameOf(proto.code[i + 1].b) == name && globals.hostBindings.count(name) != 0;
  };

  std::vector<std::unordered_set<std::string>> mayUnset(size);
  std::vector<bool> reachable(size, false);
  std::vector<bool> queued(size, false);
  std::vector<std::size_t> work;

  reachable[0] = true;
  mayUnset[0] = candidates;
  work.push_back(0);
  queued[0] = true;
  auto pushSuccessor = [&](std::size_t target, const std::unordered_set<std::string>& out) {
    if (target >= size) return;
    if (!reachable[target]) {
      reachable[target] = true;
      mayUnset[target] = out;
      if (!queued[target]) {
        queued[target] = true;
        work.push_back(target);
      }
      return;
    }
    // Union: a name stays "may be unset" when any incoming path leaves it so.
    bool grew = false;
    for (const std::string& name : out) {
      if (mayUnset[target].insert(name).second) grew = true;
    }
    if (grew && !queued[target]) {
      queued[target] = true;
      work.push_back(target);
    }
  };

  while (!work.empty()) {
    const std::size_t i = work.back();
    work.pop_back();
    queued[i] = false;
    const Instruction& instr = proto.code[i];
    std::unordered_set<std::string> out = mayUnset[i];
    // A `SETGLOBAL` assigns, except when it stores the value its own preceding
    // `GETGLOBAL` just read: that is the compiler's host-binding resolution,
    // which assigns nothing the program can rely on.
    const bool resolvesHostBinding = i > 0 && isHostBindingDeclaration(i - 1);
    if (instr.op == OpCode::SETGLOBAL && !resolvesHostBinding) {
      out.erase(nameOf(instr.b));
    }
    switch (instr.op) {
      case OpCode::JMP:
        pushSuccessor(static_cast<std::size_t>(instr.jump), out);
        break;
      case OpCode::JMP_IF_FALSE:
      case OpCode::JMP_IF_TRUE:
        pushSuccessor(static_cast<std::size_t>(instr.jump), out);
        if (i + 1 < size) pushSuccessor(i + 1, out);
        break;
      case OpCode::HALT:
      case OpCode::RETURN:
        break;
      default:
        if (i + 1 < size) pushSuccessor(i + 1, out);
        break;
    }
  }

  for (std::size_t i = 0; i < size; ++i) {
    if (!reachable[i]) continue;
    if (proto.code[i].op != OpCode::GETGLOBAL) continue;
    if (isHostBindingDeclaration(i)) continue;
    if (mayUnset[i].count(nameOf(proto.code[i].b)) != 0) checked.insert(i);
  }
  return checked;
}

// PHASE 14.10: `a + b + c` as one allocation.
//
// The compiler lowers a concatenation left to right and in place, so
// `a + b + c` is `t = a; t = t + b; t = t + c`: two `ADD`s whose first result
// is an intermediate string that is copied once more and then dropped. Every
// part is read exactly once, so the whole chain can be one allocation. Each
// `ADD` of the chain stages its own part into a stack window, checks it against
// `Str`, and the last one calls `oskel_concat_parts`; a chain whose parts are
// not all strings runs the individual `ADD`s instead, which is sound because
// the fused path never writes the accumulator's slot until the very end.
// A part the chain renders from an integer instead of from a string: `str(v)`
// on an `int` operand would allocate a temporary the concatenation copies and
// drops, so the fused path formats the digits into the result instead. The
// call is emitted only on the path where the operand is not an `int`.
struct ConcatIntPart {
  std::size_t call = 0;  // the `CALL` instruction the fused path leaves out
  int argSlot = -1;      // the register holding the operand
};

struct ConcatChain {
  std::vector<std::size_t> adds;  // every ADD, in order
  std::vector<int> parts;         // register slots, in concatenation order
  std::unordered_map<std::size_t, ConcatIntPart> intParts;  // by part index
  // The first instruction the fallback has to replay: a skipped `str` call sits
  // before the first `ADD`, so the replay starts there instead.
  std::size_t replayFrom = 0;
};

// One instruction of a fused chain: which part it stages and the two labels
// the chain shares.
struct ConcatStep {
  ConcatChain chain;
  std::size_t index = 0;  // position inside `chain.adds`
  CodeGen::Label fallback;
  CodeGen::Label done;
};

std::unordered_map<std::size_t, ConcatStep> concatChains(
    const Bytecode& proto, const std::unordered_set<std::size_t>& jumpTargets,
    const std::vector<std::vector<SlotTy>>& types, CodeGen& cg,
    std::unordered_set<std::size_t>& skipped) {
  std::unordered_map<std::size_t, ConcatStep> steps;
  const std::vector<Instruction>& code = proto.code;
  const std::size_t size = code.size();
  // The next instruction that writes `slot`. A jump target ends the search:
  // control can enter there from a path this one knows nothing about.
  auto nextWrite = [&](std::size_t from, int slot) {
    for (std::size_t j = from + 1; j < size; ++j) {
      if (jumpTargets.count(j) != 0) return size;
      if (instrWritesReg(code[j], slot)) return j;
    }
    return size;
  };
  for (std::size_t i = 0; i < size; ++i) {
    if (code[i].op != OpCode::ADD) continue;
    if (steps.count(i) != 0) continue;
    // An `int + int` chain is arithmetic, not concatenation.
    if (types[i][static_cast<std::size_t>(code[i].b)] == SlotTy::Int &&
        types[i][static_cast<std::size_t>(code[i].c)] == SlotTy::Int) {
      continue;
    }
    std::vector<std::size_t> adds{i};
    std::size_t cur = i;
    while (true) {
      const std::size_t next = nextWrite(cur, code[cur].a);
      if (next >= size || code[next].op != OpCode::ADD) break;
      const Instruction& in = code[next];
      // Only a left-deep chain: the previous result has to be the left operand,
      // because the parts are staged in the order they are concatenated.
      if (in.b != code[cur].a) break;
      // Nothing may jump into the chain and nothing inside it may branch: the
      // accumulator is only written at the end, so the run is straight line.
      bool straight = true;
      for (std::size_t k = cur + 1; k <= next && straight; ++k) {
        if (jumpTargets.count(k) != 0) straight = false;
        if (k < next) {
          const Instruction& mid = code[k];
          if (mid.op == OpCode::JMP || mid.op == OpCode::JMP_IF_FALSE ||
              mid.op == OpCode::JMP_IF_TRUE) {
            straight = false;
          }
        }
      }
      if (!straight) break;
      adds.push_back(next);
      cur = next;
    }
    if (adds.size() < 2) continue;
    // A `CALL` inside the range is replayed by the fallback, so it has to be a
    // call to a builtin with no observable effect: `str`/`len` recompute the
    // same value and allocate at most one more temporary. A user function, a
    // bound method or `print` would run its side effect twice.
    auto pureCall = [&](std::size_t at) {
      static const std::unordered_set<std::string> kPure = {"str",  "len",  "ord", "chr",
                                                            "repr", "bool", "type"};
      const Instruction& call = code[at];
      for (std::size_t j = at; j-- > 0;) {
        if (jumpTargets.count(j) != 0) return false;
        if (!instrWritesReg(code[j], call.a)) continue;
        if (code[j].op != OpCode::GETGLOBAL) return false;
        const std::string& name = proto.constants.at(static_cast<std::size_t>(code[j].b)).asStr();
        if (kPure.count(name) == 0) return false;
        // A program that assigns the name shadows the builtin, so the callee is
        // then unknown code and its body must not run twice.
        for (const Instruction& in : code) {
          if (in.op == OpCode::SETGLOBAL &&
              proto.constants.at(static_cast<std::size_t>(in.b)).asStr() == name) {
            return false;
          }
        }
        return true;
      }
      return false;
    };
    // Nothing between the chain's own `ADD`s may touch the accumulator: the
    // fused path does not compute the intermediate values, so an instruction
    // that reads one (a `SETGLOBAL` of the partial result) or writes one (a
    // `GETGLOBAL` between the parts) has to keep the chain unfused.
    bool isolated = true;
    for (std::size_t k = adds.front() + 1; k < adds.back() && isolated; ++k) {
      if (std::find(adds.begin(), adds.end(), k) != adds.end()) continue;
      const Instruction& mid = code[k];
      // The fallback re-runs this range, so an instruction in it has to be
      // free of side effects and cheap to repeat: a constant, a move or a
      // global read. Anything else keeps the chain unfused.
      const bool pure = mid.op == OpCode::LOADK || mid.op == OpCode::MOVE ||
                        mid.op == OpCode::GETGLOBAL || (mid.op == OpCode::CALL && pureCall(k));
      if (!pure) isolated = false;
      if (instrReadsReg(mid, code[adds.front()].a) || instrWritesReg(mid, code[adds.front()].a)) {
        isolated = false;
      }
    }
    if (!isolated) continue;
    ConcatChain chain;
    chain.replayFrom = adds.front();
    chain.parts.push_back(code[adds[0]].b);
    for (std::size_t idx : adds) chain.parts.push_back(code[idx].c);

    chain.adds = std::move(adds);
    // A part whose only producer is `str(<int>)` is formatted straight into the
    // result, so its temporary is never allocated. The call is then left out of
    // the normal path, which is only sound while the slot it would have written
    // is read by this chain and nothing else.
    for (std::size_t k = 0; k < chain.adds.size(); ++k) {
      const int partSlot = code[chain.adds[k]].c;
      std::size_t callIndex = size;
      for (std::size_t j = chain.adds[k]; j-- > 0;) {
        if (jumpTargets.count(j) != 0) break;
        if (instrWritesReg(code[j], partSlot)) {
          callIndex = j;
          break;
        }
      }
      if (callIndex >= size) continue;
      const Instruction& call = code[callIndex];
      if (call.op != OpCode::CALL || call.b != 1) continue;
      // No static type is required: the emitted step checks the operand's tag
      // and falls back to the call, so an `int` renders without a temporary and
      // anything else takes the string path unchanged.
      const int argSlot = call.a + 1;
      std::size_t calleeDef = size;
      for (std::size_t j = callIndex; j-- > 0;) {
        if (jumpTargets.count(j) != 0) break;
        if (instrWritesReg(code[j], call.a)) {
          calleeDef = j;
          break;
        }
      }
      if (calleeDef >= size || code[calleeDef].op != OpCode::GETGLOBAL) {
        continue;
      }
      if (proto.constants.at(static_cast<std::size_t>(code[calleeDef].b)).asStr() != "str") {
        continue;
      }
      bool shadowed = false;
      bool readElsewhere = false;
      for (std::size_t j = 0; j < size && !shadowed; ++j) {
        if (code[j].op == OpCode::SETGLOBAL &&
            proto.constants.at(static_cast<std::size_t>(code[j].b)).asStr() == "str") {
          shadowed = true;
        }
      }
      // The result is live until the next write of its slot: a read after that
      // one sees a different value, so only the reads in between matter.
      for (std::size_t j = callIndex + 1; j < size && !readElsewhere; ++j) {
        if (jumpTargets.count(j) != 0) break;
        if (instrWritesReg(code[j], call.a)) break;
        if (instrReadsReg(code[j], call.a) && j != chain.adds[k]) readElsewhere = true;
      }
      // A call before the first `ADD` is outside the range the fallback
      // replays, so the replay has to start at the call. That is only sound
      // while everything from there to the first `ADD` is pure and leaves the
      // accumulator alone, which the check below establishes.
      if (callIndex < chain.adds.front()) {
        bool replayable = true;
        for (std::size_t j = callIndex; j < chain.adds.front() && replayable; ++j) {
          if (jumpTargets.count(j) != 0) replayable = false;
          const Instruction& in = code[j];
          const bool pure = in.op == OpCode::LOADK || in.op == OpCode::MOVE ||
                            in.op == OpCode::GETGLOBAL || (in.op == OpCode::CALL && pureCall(j));
          if (!pure) replayable = false;
          if (instrReadsReg(in, code[chain.adds.front()].a) ||
              instrWritesReg(in, code[chain.adds.front()].a)) {
            replayable = false;
          }
        }
        if (!replayable) continue;
        chain.replayFrom = std::min(chain.replayFrom, callIndex);
      }
      if (shadowed || readElsewhere) continue;
      chain.intParts.emplace(k + 1, ConcatIntPart{callIndex, argSlot});
      skipped.insert(callIndex);
    }
    const CodeGen::Label fallback = cg.newLabel();
    const CodeGen::Label done = cg.newLabel();
    for (std::size_t k = 0; k < chain.adds.size(); ++k) {
      steps.emplace(chain.adds[k], ConcatStep{chain, k, fallback, done});
    }
  }
  return steps;
}

// The instructions a concat chain owns: it stages its parts by reading their
// slots, so a `LOADK` inside the range -- or one feeding an `ADD` in it -- must
// still store. The fold skips the `LOADK`, so the chain would stage a stale
// slot.
std::vector<char> chainedIndices(const Bytecode& proto,
                                 const std::unordered_map<std::size_t, ConcatStep>& chains) {
  std::vector<char> blocked(proto.code.size(), 0);
  for (const auto& entry : chains) {
    const ConcatChain& chain = entry.second.chain;
    const std::size_t last = chain.adds.back();
    for (std::size_t k = chain.replayFrom; k <= last && k < blocked.size(); ++k) blocked[k] = 1;
    for (int part : chain.parts) {
      if (part >= 0 && static_cast<std::size_t>(part) < blocked.size()) {
        blocked[static_cast<std::size_t>(part)] = 1;
      }
    }
  }
  return blocked;
}

// Emits one instruction of a fused chain. The first one opens the staging
// window and checks the accumulator's own part, every one stages its right
// operand, and the last calls the helper and publishes the result.
void emitConcatStep(CodeGen& cg, const Bytecode& proto, const ConcatStep& step,
                    const AotRuntimeHandles& rt, const std::function<void(std::size_t)>& lowerOne) {
  const ConcatChain& chain = step.chain;
  const std::size_t count = chain.parts.size();
  // Each staged part is a `{kind, value}` pair: kind 0 is a string pointer,
  // kind 1 an integer the helper renders itself.
  const auto bytes = static_cast<std::int32_t>(kSlotSize * count);
  const std::size_t firstPart = step.index == 0 ? 0 : step.index + 1;
  if (step.index == 0) cg.subRegImm32(X64Reg::Rsp, bytes);
  for (std::size_t j = firstPart; j <= step.index + 1; ++j) {
    const auto intIt = chain.intParts.find(j);
    CodeGen::Label staged;
    if (intIt != chain.intParts.end() && j != 0) {
      // An `int` operand is staged as a number and its `str` call is left out;
      // anything else falls through to the call and the string check.
      CodeGen::Label stringPath = cg.newLabel();
      staged = cg.newLabel();
      materializeValue(cg, intIt->second.argSlot);
      cg.movFromMem(X64Reg::Rax, kFileBase, slotOffset(intIt->second.argSlot));
      cg.cmpImm32(X64Reg::Rax, static_cast<std::int32_t>(AotTag::Int));
      cg.jcc(Jcc::Ne, stringPath);
      cg.movFromMem(X64Reg::Rdx, kFileBase, slotOffset(intIt->second.argSlot) + kSlotPayload);
      cg.movImmToMem(X64Reg::Rsp, static_cast<std::int64_t>(kSlotSize * j), 1);
      cg.movToMem(X64Reg::Rsp, static_cast<std::int64_t>(kSlotSize * j) + kSlotPayload,
                  X64Reg::Rdx);
      cg.jmp(staged);
      cg.bind(stringPath);
      lowerOne(intIt->second.call);
    }
    materializeValue(cg, chain.parts[j]);
    cg.movFromMem(X64Reg::Rax, kFileBase, slotOffset(chain.parts[j]));
    cg.cmpImm32(X64Reg::Rax, static_cast<std::int32_t>(AotTag::Str));
    cg.jcc(Jcc::Ne, step.fallback);
    cg.movFromMem(X64Reg::Rdx, kFileBase, slotOffset(chain.parts[j]) + kSlotPayload);
    cg.movImmToMem(X64Reg::Rsp, static_cast<std::int64_t>(kSlotSize * j), 0);
    cg.movToMem(X64Reg::Rsp, static_cast<std::int64_t>(kSlotSize * j) + kSlotPayload, X64Reg::Rdx);
    if (intIt != chain.intParts.end() && j != 0) cg.bind(staged);
  }
  if (step.index + 1 != chain.adds.size()) return;
  cg.movReg(X64Reg::Rdi, X64Reg::Rsp);
  cg.movImm(X64Reg::Rsi, static_cast<std::int64_t>(count));
  cg.callLabel(rt.concatParts);
  cg.addImm32(X64Reg::Rsp, bytes);
  storeValue(cg, proto.code[chain.adds.back()].a, X64Reg::Rax, X64Reg::Rdx);
  cg.jmp(step.done);
}

// The staged window's size in bytes, rounded so `rsp` stays 16-byte aligned.
std::int32_t concatWindowBytes(const ConcatChain& chain) {
  return static_cast<std::int32_t>(kSlotSize * chain.parts.size());
}

// Whether the code `lowerInstruction` emits for `index` leaves rdi:rsi alone,
// so a value a previous instruction parked there survives it. Only the emitters
// that do all their work in the two temporary registers (rax:rdx) qualify, and
// each one is named here rather than assumed: a new one belongs in this list
// only after its body has been checked, and `instrWritesReg` has to know the
// opcode too, because the caller uses it to drop a carry the instruction
// overwrites. `SETGLOBAL` is the trap next door -- it stages its value in rsi.
bool keepsCarryPair(const Bytecode& proto, std::size_t index,
                    const std::unordered_set<std::size_t>& checkedReads) {
  const Instruction& instr = proto.code[index];
  switch (instr.op) {
    case OpCode::LOADK:
    case OpCode::MOVE:
    case OpCode::GETLOCAL:
      return true;
    case OpCode::GETGLOBAL:
      // The checked form stages the slot number in rdi and the message in rsi
      // and calls the helper.
      return checkedReads.count(index) == 0;
    default:
      return false;
  }
}

// The immediate a consumer takes for `reg`, when the `LOADK` that defined it was
// folded away for this instruction.
FoldedOperand foldedOperand(const FoldedOperand& folded, int reg) {
  if (!folded.folded || folded.reg != reg) return FoldedOperand{};
  return folded;
}

// Lowers one instruction. `carrySlot` is the register slot whose value sits in
// rdi:rsi, or -1: `emitIntArith` answers in that pair, so a later instruction
// that reads the same slot as its left operand takes it from there instead of
// from the register file. The state survives only the instructions whose own
// emission leaves the pair alone (`keepsCarryPair`) and does not rewrite the
// slot, and a jump target ignores it, because control can reach that address
// with anything in the registers.
void lowerInstruction(std::size_t index, const Instruction& instr, const Bytecode& proto,
                      CodeGen& cg, const std::vector<CodeGen::Label>& labels,
                      const AotRuntimeHandles& rt, const GlobalSlots& globals,
                      const FrameInfo& frame,
                      const std::unordered_map<const Bytecode*, CodeGen::Label>& protoEntry,
                      const std::unordered_map<const Bytecode*, CodeGen::Label>& displayOf,
                      std::vector<StringConstant>& stringConstants,
                      const std::unordered_set<std::size_t>& checkedReads, int& lastPublishedLine,
                      int& lastPublishedCol, bool isJumpTarget,
                      const std::vector<int>& fusedMembers,
                      const std::vector<const Bytecode*>& directCall,
                      const std::unordered_map<const Bytecode*, CodeGen::Label>& scalarEntry,
                      const std::vector<std::vector<SlotTy>>& types, int& carrySlot,
                      const ProtoSlots& slots, const FoldedOperand& folded = FoldedOperand{}) {
  const int fileRegisters = frame.fileRegisters;
  // Both operand slots hold an int, so the arithmetic and comparison emitters
  // can skip the tag checks that guard their inline bodies.
  const auto provenInt = [&](int lhsReg, int rhsReg) {
    if (index >= types.size() || lhsReg < 0 || rhsReg < 0) return false;
    const std::vector<SlotTy>& row = types[index];
    return static_cast<std::size_t>(lhsReg) < row.size() &&
           static_cast<std::size_t>(rhsReg) < row.size() &&
           row[static_cast<std::size_t>(lhsReg)] == SlotTy::Int &&
           row[static_cast<std::size_t>(rhsReg)] == SlotTy::Int;
  };
  const int carried = isJumpTarget ? -1 : carrySlot;
  carrySlot = -1;
  // The assignment in force for this instruction: every load/store below reads
  // it, and a nested emission restores this one on the way out.
  ScopedSlots scope(&slots, index);
  const bool lhsInRegs = carried >= 0 && carried == instr.b;
  // At a jump target the previous instruction emitted may belong to a
  // different path, so a deduplicated store could leave a stale line behind
  // (`if` inside a loop is enough to reach this). Publishing unconditionally
  // there costs one store per loop header and per merge point.
  emitSourcePosition(cg, frame.sourceLineSlot, frame.sourceColSlot, instr.line, instr.col,
                     lastPublishedLine, lastPublishedCol,
                     isJumpTarget || (frame.sourceTable != nullptr && opCanRaise(instr.op)),
                     frame.sourceTable);
  switch (instr.op) {
    case OpCode::LOADK: {
      const Value& value = proto.constants.at(static_cast<std::size_t>(instr.b));
      if (value.isInt()) {
        loadIntImmediate(cg, instr.a, value.asInt());
      } else if (value.isBool()) {
        loadBoolImmediate(cg, instr.a, value.asBool());
      } else if (value.isNil()) {
        loadNilImmediate(cg, instr.a);
      } else if (value.isFloat()) {
        loadFloatingImmediate(cg, instr.a, value.asFloat(), AotTag::Float);
      } else if (value.isDouble()) {
        loadFloatingImmediate(cg, instr.a, value.asDouble(), AotTag::Double);
      } else if (value.isStr()) {
        StringConstant constant{cg.newLabel(), value.asStr()};
        loadStringImmediate(cg, instr.a, constant.label);
        stringConstants.push_back(std::move(constant));
      } else {
        unsupported("LOADK (unsupported constant)", "PHASE 7c.2");
      }
      break;
    }

    case OpCode::MOVE:
      if (const FoldedOperand value = foldedOperand(folded, instr.b); value.folded) {
        storeFoldedImmediate(cg, instr.a, value.tag, value.value);
      } else {
        loadValue(cg, instr.b, kTmpTag, kTmpPayload);
        storeValue(cg, instr.a, kTmpTag, kTmpPayload);
      }
      break;

    case OpCode::ARENA_MARK:
      // The mark is the bump allocator's cursor: the int tag and the cursor,
      // through the same store a definition uses so an assigned value lands in
      // its callee-saved register. Only the release needs a helper (the clamp
      // is longer than the inline tier allows).
      cg.movImm(kTmpTag, static_cast<std::int64_t>(AotTag::Int));
      storeValue(cg, instr.a, kTmpTag, kAotArenaCursor);
      break;

    case OpCode::ARENA_RELEASE:
      // `oskel_arena_rewind(mark)`, one call, exactly as the tier rule asks.
      loadValue(cg, instr.a, kTmpTag, X64Reg::Rdi);
      cg.callLabel(rt.arenaRewind);
      break;

    case OpCode::ADD:
      emitIntArith(cg, rt.arithValues, instr.b, instr.c, instr.a, IntArith::Add,
                   static_cast<std::int64_t>(AotArithOp::Add), lhsInRegs, kLeftPair, kRightPair,
                   foldedOperand(folded, instr.b), foldedOperand(folded, instr.c),
                   provenInt(instr.b, instr.c));
      break;
    case OpCode::SUB:
      emitIntArith(cg, rt.arithValues, instr.b, instr.c, instr.a, IntArith::Sub,
                   static_cast<std::int64_t>(AotArithOp::Sub), lhsInRegs, kLeftPair, kRightPair,
                   foldedOperand(folded, instr.b), foldedOperand(folded, instr.c),
                   provenInt(instr.b, instr.c));
      break;
    case OpCode::MUL:
      emitIntArith(cg, rt.arithValues, instr.b, instr.c, instr.a, IntArith::Mul,
                   static_cast<std::int64_t>(AotArithOp::Mul), lhsInRegs, kLeftPair, kRightPair,
                   foldedOperand(folded, instr.b), foldedOperand(folded, instr.c),
                   provenInt(instr.b, instr.c));
      break;
    case OpCode::DIV:
      callBinaryWithSelector(cg, rt.arithValues, instr.b, instr.c, instr.a,
                             static_cast<std::int64_t>(AotArithOp::Div), lhsInRegs);
      break;
    case OpCode::MOD:
      callBinaryWithSelector(cg, rt.arithValues, instr.b, instr.c, instr.a,
                             static_cast<std::int64_t>(AotArithOp::Mod), lhsInRegs);
      break;
    case OpCode::POW:
      callBinary(cg, rt.powValues, instr.b, instr.c, instr.a, lhsInRegs);
      break;

    case OpCode::SHL:
      callBinaryWithSelector(cg, rt.shiftValues, instr.b, instr.c, instr.a,
                             static_cast<std::int64_t>(AotShiftOp::Shl), lhsInRegs);
      break;
    case OpCode::SHR:
      callBinaryWithSelector(cg, rt.shiftValues, instr.b, instr.c, instr.a,
                             static_cast<std::int64_t>(AotShiftOp::Shr), lhsInRegs);
      break;

    case OpCode::BAND:
    case OpCode::BOR:
    case OpCode::BXOR: {
      // The selector is the third argument, so it goes in r8 (after the two
      // `AotValue`s occupy rdi:rsi and rdx:rcx). AotBitwiseOp matches the
      // hosted operator one-to-one.
      const AotBitwiseOp op =
          instr.op == OpCode::BAND
              ? AotBitwiseOp::And
              : (instr.op == OpCode::BOR ? AotBitwiseOp::Or : AotBitwiseOp::Xor);
      callBinaryWithSelector(cg, rt.bitwiseValues, instr.b, instr.c, instr.a,
                             static_cast<std::int64_t>(op), lhsInRegs);
      break;
    }

    case OpCode::UNOP: {
      switch (static_cast<UnaryOp>(instr.c)) {
        case UnaryOp::Negate:
          callUnary(cg, rt.negateValue, instr.b, instr.a, lhsInRegs);
          break;
        case UnaryOp::Not:
          callUnary(cg, rt.notValue, instr.b, instr.a, lhsInRegs);
          break;
        case UnaryOp::BitNot:
          callUnary(cg, rt.bitNotValue, instr.b, instr.a, lhsInRegs);
          break;
        default:
          throw LoweringError("lowering: invalid UNOP selector " + std::to_string(instr.c));
      }
      break;
    }

    case OpCode::EQ:
    case OpCode::NEQ:
    case OpCode::LT:
    case OpCode::LTE:
    case OpCode::GT:
    case OpCode::GTE: {
      // The op selector is the low nibble of the x86-64 condition code, so the
      // runtime dispatches with a `cmp` + `je` chain. Map each bytecode
      // comparison to its `AotCompareOp`.
      AotCompareOp op;
      switch (instr.op) {
        case OpCode::EQ:
          op = AotCompareOp::Eq;
          break;
        case OpCode::NEQ:
          op = AotCompareOp::Ne;
          break;
        case OpCode::LT:
          op = AotCompareOp::Lt;
          break;
        case OpCode::LTE:
          op = AotCompareOp::Le;
          break;
        case OpCode::GT:
          op = AotCompareOp::Gt;
          break;
        default:
          op = AotCompareOp::Ge;
          break;
      }
      const Jcc cond = instr.op == OpCode::EQ    ? Jcc::Eq
                       : instr.op == OpCode::NEQ ? Jcc::Ne
                       : instr.op == OpCode::LT  ? Jcc::Lt
                       : instr.op == OpCode::LTE ? Jcc::Le
                       : instr.op == OpCode::GT  ? Jcc::Gt
                                                 : Jcc::Ge;
      emitIntCompare(cg, rt.compareValues, instr.b, instr.c, instr.a, static_cast<std::int64_t>(op),
                     cond, lhsInRegs, kLeftPair, kRightPair, foldedOperand(folded, instr.b),
                     foldedOperand(folded, instr.c), provenInt(instr.b, instr.c));
      break;
    }

    case OpCode::JMP:
      cg.jmp(jumpTarget(instr, proto, labels));
      break;
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE: {
      // The condition is the value's truthiness, not its raw payload: `0` is
      // truthy in Oskel. `oskel_truthy` is only three cases (a bool answers
      // with its payload, nil with 0, anything else with 1), so it is inlined
      // here instead of costing a call per branch.
      {
        CodeGen::Label isBool = cg.newLabel();
        CodeGen::Label isNil = cg.newLabel();
        CodeGen::Label done = cg.newLabel();
        loadValue(cg, instr.a, X64Reg::Rdi, X64Reg::Rsi);
        cg.movImm(X64Reg::Rax, 1);
        cg.cmpImm32(X64Reg::Rdi, static_cast<std::int32_t>(AotTag::Bool));
        cg.jcc(Jcc::Eq, isBool);
        cg.cmpImm32(X64Reg::Rdi, static_cast<std::int32_t>(AotTag::Nil));
        cg.jcc(Jcc::Eq, isNil);
        cg.jmp(done);
        cg.bind(isBool);
        cg.movReg(X64Reg::Rax, X64Reg::Rsi);
        cg.jmp(done);
        cg.bind(isNil);
        cg.xorReg(X64Reg::Rax, X64Reg::Rax);
        cg.bind(done);
        cg.testReg(X64Reg::Rax);
        cg.jcc(instr.op == OpCode::JMP_IF_FALSE ? Jcc::Eq : Jcc::Ne,
               jumpTarget(instr, proto, labels));
      }
      break;
    }

    case OpCode::HALT:
      // `HALT` ends the program by publishing R0 and running the root
      // epilogue. A child proto has its own frame and ends in `RETURN`, so a
      // `HALT` there would unwind the wrong frame (and read the root's R0);
      // reject it instead of emitting undefined behavior.
      if (frame.hasSelf) {
        throw LoweringError("lowering: HALT inside a function proto");
      }
      // The chunk's result is R0, returned as an `AotValue` in rax:rdx (the
      // System V ABI's two-register return), so the test harness can read both
      // the tag and the payload. The process entry discards it and exits 0.
      loadValue(cg, 0, X64Reg::Rax, X64Reg::Rdx);
      emitRootEpilogue(cg, frame.callbackStateSlot, frame.libraryState);
      break;

    // Globals (7c.2a), locals (7c.2b) and calls/closures (7c.2c.1) are lowered.
    // Upvalues need capturable cells (7c.2c.2); collections and iteration need
    // the arena (7c.3).
    case OpCode::GETGLOBAL: {
      const std::string& name = proto.constants.at(static_cast<std::size_t>(instr.b)).asStr();
      const int slot = globals.slotOfName.at(name);
      if (checkedReads.count(index) == 0) {
        // `oskel_global_get` is two loads off the global base; a call per
        // variable read is the single largest cost in a hot loop, so inline it.
        const std::int64_t off = static_cast<std::int64_t>(slot) * 16;
        cg.movFromMem(X64Reg::Rax, kAotGlobalBase, off);
        cg.movFromMem(X64Reg::Rdx, kAotGlobalBase, off + kSlotPayload);
      } else {
        cg.movImm(X64Reg::Rdi, slot);
        // The hosted engine fails this read with `undefined variable '<name>'`
        // (exit 70); the check reproduces it. The message is built here, where
        // the name is known, so the image carries the exact wording.
        StringConstant message{cg.newLabel(), "undefined variable '" + name + "'"};
        cg.leaRipLabel(X64Reg::Rsi, message.label);
        stringConstants.push_back(std::move(message));
        cg.callLabel(rt.globalGetChecked);
      }
      storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      break;
    }
    case OpCode::SETGLOBAL: {
      const std::string& name = proto.constants.at(static_cast<std::size_t>(instr.b)).asStr();
      const int slot = globals.slotOfName.at(name);
      const std::int64_t off = static_cast<std::int64_t>(slot) * 16;
      if (const FoldedOperand value = foldedOperand(folded, instr.a); value.folded) {
        cg.movImm(X64Reg::Rsi, static_cast<std::int64_t>(value.tag));
        cg.movImm(X64Reg::Rdx, value.value);
      } else {
        loadValue(cg, instr.a, X64Reg::Rsi, X64Reg::Rdx);
      }
      cg.movToMem(kAotGlobalBase, off, X64Reg::Rsi);
      cg.movToMem(kAotGlobalBase, off + kSlotPayload, X64Reg::Rdx);
      break;
    }
    // Locals (PHASE 7c.2b, cells in 7c.2c.2). `b` is the cell index in the
    // current frame. A slot no child captures is a plain 16-byte slot in the
    // second region of the frame; a slot some child captures holds a pointer to
    // a shared `AotValue` cell, so a closure and the frame mutate the same
    // variable. `DECLLOCAL` allocates the cell (once) and stores the value,
    // `SETLOCAL` stores through it, `GETLOCAL` loads through it. The hosted
    // engine's "undefined local" check needs a null cell, which a stack slot
    // cannot express, so a well-formed chunk (the compiler always emits
    // `DECLLOCAL` first) is assumed.
    case OpCode::DECLLOCAL:
    case OpCode::SETLOCAL: {
      loadValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      const std::int64_t off = localSlotOffset(fileRegisters, instr.b);
      if (frame.capturedSlots.count(instr.b) != 0) {
        if (instr.op == OpCode::DECLLOCAL) {
          // oskel_cell_new(value) -> cell pointer; keep it in the slot. A fresh
          // cell per declaration, so a closure created earlier keeps the cell
          // it captured (a loop body re-declaring a variable shadows it).
          cg.movReg(X64Reg::Rdi, X64Reg::Rax);
          cg.movReg(X64Reg::Rsi, X64Reg::Rdx);
          cg.callLabel(rt.cellNew);
          cg.movToMem(kFileBase, off, X64Reg::Rax);
        } else {
          cg.movFromMem(X64Reg::Rcx, kFileBase, off);  // rcx = cell
          cg.movToMem(X64Reg::Rcx, 0, X64Reg::Rax);
          cg.movToMem(X64Reg::Rcx, 8, X64Reg::Rdx);
        }
      } else {
        cg.movToMem(kFileBase, off, X64Reg::Rax);
        cg.movToMem(kFileBase, off + kSlotPayload, X64Reg::Rdx);
      }
      break;
    }
    case OpCode::GETLOCAL: {
      // `DECLLOCAL L, R` leaves the value in R as well as in the new cell, so a
      // `GETLOCAL R, L` right after it reloads what R already holds. The
      // compiler emits the pair for every parameter (`let n = n`), so this is
      // the prologue of every function, not a rare shape.
      if (index > 0 && !isJumpTarget) {
        const Instruction& prev = proto.code[index - 1];
        // The skip is only sound when the value the previous instruction left
        // in R is already where this definition wants it: the two definitions
        // are separate values, and the allocation may have given them different
        // registers.
        if (prev.op == OpCode::DECLLOCAL && prev.a == instr.a && prev.b == instr.b &&
            assignedIn(instr.a) == assignedOut(instr.a)) {
          break;
        }
      }
      const std::int64_t off = localSlotOffset(fileRegisters, instr.b);
      if (frame.capturedSlots.count(instr.b) != 0) {
        cg.movFromMem(X64Reg::Rcx, kFileBase, off);  // rcx = cell
        cg.movFromMem(X64Reg::Rax, X64Reg::Rcx, 0);
        cg.movFromMem(X64Reg::Rdx, X64Reg::Rcx, 8);
      } else {
        cg.movFromMem(X64Reg::Rax, kFileBase, off);
        cg.movFromMem(X64Reg::Rdx, kFileBase, off + kSlotPayload);
      }
      storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      break;
    }
    case OpCode::CALL: {
      // R[a] = callee, R[a+1 .. a+b] = arguments, contiguous in this frame.
      // Pass the callee (rdi:rsi), the count (rdx) and the argument window's
      // address (rcx) to `oskel_call`, which checks the callee is a function and
      // dispatches it. The result comes back in rax:rdx, straight into R[a].
      // A helper reads the window out of the register file, so an argument the
      // allocation keeps in a callee-saved register is copied back into its
      // slot first. The plan leaves such a value in its slot, so this is a
      // no-op on a planned value and a safety net on one the analysis missed.
      auto materializeWindow = [&](int from, int to) {
        for (int reg = from; reg <= to; ++reg) {
          if (reg >= 0 && reg < fileRegisters) materializeValue(cg, reg);
        }
      };
      if (fusedMembers.at(index) != 0) {
        // The partner `GETTABLE` parked the receiver here. Pass it with the
        // member name, the count and the window (r8:r9) to `oskel_bound_call`,
        // which calls a method body directly and hands any other member to
        // `oskel_call`, so no closure is built on the way.
        const Value& memberName =
            proto.constants.at(static_cast<std::size_t>(-fusedMembers.at(index) - 1));
        if (memberName.isStr() && memberName.asStr() == "push" && instr.b == 1) {
          // PHASE 14.8: `xs.push(v)` on an array with spare capacity is the
          // same store as `xs[len] = v`, so it is written inline instead of
          // going through the name dispatch and the growth helper. A full array
          // and every other receiver take `oskel_bound_call`, which keeps the
          // method's own return value and errors.
          CodeGen::Label generic = cg.newLabel();
          CodeGen::Label finish = cg.newLabel();
          loadValue(cg, instr.a, X64Reg::Rdi, X64Reg::Rsi);  // receiver
          cg.cmpImm32(X64Reg::Rdi, static_cast<std::int32_t>(AotTag::Array));
          cg.jcc(Jcc::Ne, generic);
          cg.movFromMem(X64Reg::R10, X64Reg::Rsi, 0);  // length
          cg.movFromMem(X64Reg::R11, X64Reg::Rsi, 8);  // capacity
          cg.cmpReg(X64Reg::R10, X64Reg::R11);
          cg.jcc(Jcc::Ge, generic);  // full: the helper grows
          loadValue(cg, instr.a + 1, X64Reg::R8, X64Reg::R9);
          cg.movFromMem(X64Reg::Rax, X64Reg::Rsi, 16);  // items block
          cg.movReg(X64Reg::Rcx, X64Reg::R10);
          cg.shlImm8(X64Reg::Rcx, 4);
          cg.addReg(X64Reg::Rax, X64Reg::Rcx);
          cg.movToMem(X64Reg::Rax, 0, X64Reg::R8);
          cg.movToMem(X64Reg::Rax, 8, X64Reg::R9);
          cg.movFromMem(X64Reg::R10, X64Reg::Rsi, 0);  // reload: the load above
          cg.addImm32(X64Reg::R10, 1);                 // may have used a scratch
          cg.movToMem(X64Reg::Rsi, 0, X64Reg::R10);
          cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(AotTag::Array));
          cg.movReg(X64Reg::Rdx, X64Reg::Rsi);  // push returns the array
          cg.jmp(finish);
          cg.bind(generic);
          loadValue(cg, instr.a, X64Reg::Rdi, X64Reg::Rsi);
          loadMemberName(cg, proto, fusedMembers.at(index), X64Reg::Rdx, X64Reg::Rcx,
                         stringConstants);
          materializeWindow(instr.a + 1, instr.a + instr.b);
          cg.movImm(X64Reg::R8, instr.b);
          cg.leaMem(X64Reg::R9, kFileBase, slotOffset(instr.a + 1));
          cg.callLabel(rt.boundCall);
          cg.bind(finish);
          storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
          break;
        }
        loadValue(cg, instr.a, X64Reg::Rdi, X64Reg::Rsi);
        loadMemberName(cg, proto, fusedMembers.at(index), X64Reg::Rdx, X64Reg::Rcx,
                       stringConstants);
        materializeWindow(instr.a + 1, instr.a + instr.b);
        cg.movImm(X64Reg::R8, instr.b);
        cg.leaMem(X64Reg::R9, kFileBase, slotOffset(instr.a + 1));
        cg.callLabel(rt.boundCall);
        storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
        break;
      }
      if (index < directCall.size() && directCall[index] != nullptr) {
        const Bytecode* target = directCall[index];
        // The direct entry reads the callee's payload and the argument window
        // out of the register file, so both have to be current there.
        materializeWindow(instr.a, instr.a + instr.b);
        const auto scalar = scalarEntry.find(target);
        // The scalar entry takes bare payloads, so every argument must be a
        // proven `int` at this point: passing a value of another type would drop
        // its tag. `slotTypes` is the proof, and it is the same analysis the
        // promoted loop relies on.
        bool scalarArgs =
            scalar != scalarEntry.end() && instr.b == target->numParams && index < types.size();
        for (int i = 0; scalarArgs && i < instr.b; ++i) {
          const int slot = instr.a + 1 + i;
          if (slot < 0 || static_cast<std::size_t>(slot) >= types[index].size() ||
              types[index][static_cast<std::size_t>(slot)] != SlotTy::Int) {
            scalarArgs = false;
          }
        }
        if (scalarArgs) {
          for (int i = 0; i < instr.b; ++i) {
            cg.movFromMem(kScalarArgRegs[i], kFileBase, slotOffset(instr.a + 1 + i) + kSlotPayload);
          }
          cg.callLabel(scalar->second);
          // The signature says the result is an `int`; the callee left its
          // payload in rdx.
          cg.movImm(kTmpTag, static_cast<std::int64_t>(AotTag::Int));
          storeValue(cg, instr.a, kTmpTag, X64Reg::Rdx);
          break;
        }
      }
      if (index < directCall.size() && directCall[index] != nullptr) {
        // The global was built from a proto of this chunk and assigned once, so
        // the callee's code is known here: call it with the lowering's function
        // convention instead of dispatching through `oskel_call`. The payload
        // in R[a] is the closure the callee reads its upvalues from.
        cg.movFromMem(X64Reg::Rdx, kFileBase, slotOffset(instr.a) + kSlotPayload);
        cg.movImm(X64Reg::Rsi, instr.b);
        cg.leaMem(X64Reg::Rdi, kFileBase, slotOffset(instr.a + 1));
        cg.callLabel(protoEntry.at(directCall[index]));
        storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
        break;
      }
      loadValue(cg, instr.a, X64Reg::Rdi, X64Reg::Rsi);
      cg.movImm(X64Reg::Rdx, instr.b);
      materializeWindow(instr.a + 1, instr.a + instr.b);
      cg.leaMem(X64Reg::Rcx, kFileBase, slotOffset(instr.a + 1));
      cg.callLabel(rt.call);
      storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      break;
    }
    case OpCode::RETURN:
      // Publish R[a] as the frame's result (rax:rdx) and leave the frame. A
      // `RETURN` in the root chunk has no caller: the VM treats it exactly like
      // `HALT` (the REPL's last expression and a top-level `return` compile to
      // it), so publish R[a] and run the root epilogue instead of the function
      // one. The process entry discards the chunk result and exits 0.
      if (const FoldedOperand value = foldedOperand(folded, instr.a); value.folded) {
        cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(value.tag));
        cg.movImm(X64Reg::Rdx, value.value);
      } else {
        loadValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      }
      if (frame.sharedCacheSlot >= 0) {
        // The freshly built table is tagged and cached before it is returned,
        // so every later construction gets the same table. The unreachable
        // fallback `return nil` the compiler appends is skipped by the tag
        // check, so it cannot overwrite the cache.
        CodeGen::Label notTable = cg.newLabel();
        cg.cmpImm32(X64Reg::Rax, static_cast<std::int32_t>(AotTag::Map));
        cg.jcc(Jcc::Ne, notTable);
        // The payload goes first and the tag last: a worker that reaches the
        // constructor concurrently sees `Unset` until both words are in place,
        // never a `Map` tag over a stale payload.
        cg.movToMem(kAotGlobalBase, kSlotSize * frame.sharedCacheSlot + kSlotPayload, X64Reg::Rdx);
        cg.movToMem(kAotGlobalBase, kSlotSize * frame.sharedCacheSlot, X64Reg::Rax);
        cg.bind(notTable);
      }
      if (frame.hasSelf) {
        emitFunctionEpilogue(cg, frame.arenaMark, frame.fileRegisters, frame.fileLocals,
                             frame.savesLoopRegs,
                             frame.sourceTable != nullptr ? -1 : frame.traceTopSlot);
      } else {
        emitRootEpilogue(cg, frame.callbackStateSlot, frame.libraryState);
      }
      break;
    case OpCode::CLOSURE: {
      if (instr.b < 0 || static_cast<std::size_t>(instr.b) >= proto.children.size()) {
        throw LoweringError("lowering: CLOSURE child index " + std::to_string(instr.b) +
                            " is out of range");
      }
      const Bytecode* child = proto.children[static_cast<std::size_t>(instr.b)].get();
      const bool sharedEntry = frame.sharedCacheSlot >= 0;
      // oskel_closure(code, arity, upvalueCount, display) -> Func in rax:rdx.
      // `display` is the text `repr`/`str` render for the closure, matching the
      // hosted engine's `<fn name>` for the same proto. A shared table's entry
      // is the unbound body: one extra parameter (the receiver) and no capture.
      cg.leaRipLabel(X64Reg::Rdi, protoEntry.at(child));
      cg.movImm(X64Reg::Rsi, child->numParams + (sharedEntry ? 1 : 0));
      cg.movImm(X64Reg::Rdx, sharedEntry ? 0 : static_cast<std::int64_t>(child->upvalues.size()));
      cg.leaRipLabel(X64Reg::Rcx, displayOf.at(child));
      cg.callLabel(rt.closure);
      if (sharedEntry) {
        // The value is tagged `Unbound` instead of `Func`: `boundCall` prepends
        // the receiver before the call, and a `Value` read never sees it (the
        // sharing analysis refuses a class whose method is read as a value).
        cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(AotTag::Unbound));
        storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
        break;
      }
      // The capture slots are the words after the header; the lowering fills
      // each with the cell pointer it resolved. The child's upvalue `i` points
      // either at a local slot of this frame or at one of this frame's own
      // upvalues (re-exported), exactly as `resolveFromFrame` decided.
      for (std::size_t i = 0; i < child->upvalues.size(); ++i) {
        const UpvalDesc& desc = child->upvalues[i];
        bool inParentLocal = desc.inParentLocal;
        int capturedIndex = desc.index;
        if (!inParentLocal && frame.unboundSelfSlot >= 0) {
          // In an unbound body `self` is the hidden local, not upvalue 0, so a
          // nested closure captures that local's cell instead.
          if (capturedIndex != 0) {
            throw LoweringError(
                "lowering: an unbound method re-exports an upvalue other than self");
          }
          inParentLocal = true;
          capturedIndex = frame.unboundSelfSlot;
        }
        const std::int64_t cellSlot =
            static_cast<std::int64_t>(kAotClosureHeaderSize) + static_cast<std::int64_t>(i) * 8;
        if (inParentLocal) {
          // This frame's local slot holds the cell pointer (it is captured, so
          // it is a cell slot by construction).
          cg.movFromMem(X64Reg::Rcx, kFileBase, localSlotOffset(fileRegisters, capturedIndex));
        } else {
          if (!frame.writesSelf) {
            throw LoweringError(
                "lowering: CLOSURE re-exports an upvalue but the frame has no self");
          }
          cg.movFromMem(X64Reg::Rcx, kFileBase, selfSlotOffset(fileRegisters, frame.fileLocals));
          cg.movFromMem(X64Reg::Rcx, X64Reg::Rcx,
                        static_cast<std::int64_t>(kAotClosureHeaderSize) +
                            static_cast<std::int64_t>(capturedIndex) * 8);
        }
        // The closure object is in rdx (the payload); store the cell pointer
        // into its slot `i`.
        cg.movToMem(X64Reg::Rdx, cellSlot, X64Reg::Rcx);
      }
      storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      break;
    }
    case OpCode::GETUPVAL: {
      if (frame.unboundSelfSlot >= 0) {
        // In an unbound body `self` is the hidden local the call bound, not a
        // captured cell.
        if (instr.b != 0) {
          throw LoweringError("lowering: an unbound method reads an upvalue other than self");
        }
        const std::int64_t off = localSlotOffset(fileRegisters, frame.unboundSelfSlot);
        if (frame.capturedSlots.count(frame.unboundSelfSlot) != 0) {
          cg.movFromMem(X64Reg::Rcx, kFileBase, off);
          cg.movFromMem(X64Reg::Rax, X64Reg::Rcx, 0);
          cg.movFromMem(X64Reg::Rdx, X64Reg::Rcx, 8);
        } else {
          cg.movFromMem(X64Reg::Rax, kFileBase, off);
          cg.movFromMem(X64Reg::Rdx, kFileBase, off + kSlotPayload);
        }
        storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
        break;
      }
      // Load the captured cell from self, then the value it holds.
      cg.movFromMem(X64Reg::Rcx, kFileBase, selfSlotOffset(fileRegisters, frame.fileLocals));
      cg.movFromMem(X64Reg::Rcx, X64Reg::Rcx,
                    static_cast<std::int64_t>(kAotClosureHeaderSize) +
                        static_cast<std::int64_t>(instr.b) * 8);
      cg.movFromMem(X64Reg::Rax, X64Reg::Rcx, 0);
      cg.movFromMem(X64Reg::Rdx, X64Reg::Rcx, 8);
      storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      break;
    }
    case OpCode::SETUPVAL: {
      if (frame.unboundSelfSlot >= 0) {
        if (instr.b != 0) {
          throw LoweringError("lowering: an unbound method writes an upvalue other than self");
        }
        loadValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
        const std::int64_t off = localSlotOffset(fileRegisters, frame.unboundSelfSlot);
        if (frame.capturedSlots.count(frame.unboundSelfSlot) != 0) {
          cg.movFromMem(X64Reg::Rcx, kFileBase, off);
          cg.movToMem(X64Reg::Rcx, 0, X64Reg::Rax);
          cg.movToMem(X64Reg::Rcx, 8, X64Reg::Rdx);
        } else {
          cg.movToMem(kFileBase, off, X64Reg::Rax);
          cg.movToMem(kFileBase, off + kSlotPayload, X64Reg::Rdx);
        }
        break;
      }
      loadValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      cg.movFromMem(X64Reg::Rcx, kFileBase, selfSlotOffset(fileRegisters, frame.fileLocals));
      cg.movFromMem(X64Reg::Rcx, X64Reg::Rcx,
                    static_cast<std::int64_t>(kAotClosureHeaderSize) +
                        static_cast<std::int64_t>(instr.b) * 8);
      cg.movToMem(X64Reg::Rcx, 0, X64Reg::Rax);
      cg.movToMem(X64Reg::Rcx, 8, X64Reg::Rdx);
      break;
    }
    case OpCode::NEWTABLE:
      // R[a] = a fresh array (`c == 0`) or map (`c == 1`). `b` is the element
      // or entry count of a literal; the runtime pre-sizes the block with it,
      // which is only a capacity (the VM ignores it too).
      cg.movImm(X64Reg::Rdi, instr.c);
      cg.movImm(X64Reg::Rsi, instr.b);
      cg.callLabel(rt.tableNew);
      storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      break;
    case OpCode::GETTABLE:
      // R[a] = R[b][R[c]] (dynamic index) or R[b].<name> (constant member name,
      // encoded as `-c - 1`). The name form loads the string constant into
      // rdx:rcx as a value, so both paths share one helper.
      if (fusedMembers.at(index) != 0) {
        // `obj.name(...)`: park the receiver in R[a] for the `CALL` below, which
        // resolves the name and calls a method body without binding a closure
        // (BACKLOG §6 item 35). The call's result overwrites R[a].
        loadValue(cg, instr.b, X64Reg::Rax, X64Reg::Rdx);
        storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
        break;
      }
      loadValue(cg, instr.b, X64Reg::Rdi, X64Reg::Rsi);
      if (instr.c >= 0) {
        loadValue(cg, instr.c, X64Reg::Rdx, X64Reg::Rcx);
        cg.callLabel(rt.tableGet);
      } else {
        loadMemberName(cg, proto, instr.c, X64Reg::Rdx, X64Reg::Rcx, stringConstants);
        cg.callLabel(rt.memberGet);
      }
      storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      break;
    case OpCode::SETTABLE:
      // R[b][R[c]] = R[a] or R[b].<name> = R[a]. The value goes in r8:r9 (the
      // third `AotValue`), after the object (rdi:rsi) and the index (rdx:rcx).
      loadValue(cg, instr.b, X64Reg::Rdi, X64Reg::Rsi);
      if (instr.c >= 0) {
        loadValue(cg, instr.c, X64Reg::Rdx, X64Reg::Rcx);
        if (const FoldedOperand value = foldedOperand(folded, instr.a); value.folded) {
          cg.movImm(X64Reg::R8, static_cast<std::int64_t>(value.tag));
          cg.movImm(X64Reg::R9, value.value);
        } else {
          loadValue(cg, instr.a, X64Reg::R8, X64Reg::R9);
        }
        // PHASE 14.8: an in-range store into an array that already has the
        // capacity is written inline. The helper's job on this path is the
        // capacity check and the length bump -- two loads and a compare -- but
        // reaching it costs a call per element, which dominated an append loop.
        // Growth, a negative index and every other receiver still take the
        // helper, so its bounds, its diagnostics and its growth policy are
        // unchanged.
        {
          CodeGen::Label generic = cg.newLabel();
          CodeGen::Label nonNegative = cg.newLabel();
          CodeGen::Label noBump = cg.newLabel();
          CodeGen::Label finish = cg.newLabel();
          cg.cmpImm32(X64Reg::Rdi, static_cast<std::int32_t>(AotTag::Array));
          cg.jcc(Jcc::Ne, generic);
          cg.cmpImm32(X64Reg::Rdx, static_cast<std::int32_t>(AotTag::Int));
          cg.jcc(Jcc::Ne, generic);
          cg.movReg(X64Reg::R10, X64Reg::Rcx);         // index
          cg.movFromMem(X64Reg::R11, X64Reg::Rsi, 0);  // length
          cg.testReg(X64Reg::R10);
          cg.jcc(Jcc::Ge, nonNegative);
          cg.addReg(X64Reg::R10, X64Reg::R11);  // a negative index counts back
          cg.bind(nonNegative);
          cg.testReg(X64Reg::R10);
          cg.jcc(Jcc::Lt, generic);  // still negative: the helper's error
          cg.cmpReg(X64Reg::R10, X64Reg::R11);
          cg.jcc(Jcc::Gt, generic);                    // past the end: the helper's error
          cg.movFromMem(X64Reg::Rax, X64Reg::Rsi, 8);  // capacity
          cg.cmpReg(X64Reg::R11, X64Reg::Rax);
          cg.jcc(Jcc::Ge, generic);  // full: the helper grows
          cg.movReg(X64Reg::Rax, X64Reg::R10);
          cg.shlImm8(X64Reg::Rax, 4);
          cg.movFromMem(X64Reg::Rdx, X64Reg::Rsi, 16);  // items block
          cg.addReg(X64Reg::Rdx, X64Reg::Rax);
          cg.movToMem(X64Reg::Rdx, 0, X64Reg::R8);
          cg.movToMem(X64Reg::Rdx, 8, X64Reg::R9);
          cg.cmpReg(X64Reg::R10, X64Reg::R11);
          cg.jcc(Jcc::Ne, noBump);  // i == len is the append
          cg.addImm32(X64Reg::R11, 1);
          cg.movToMem(X64Reg::Rsi, 0, X64Reg::R11);
          cg.bind(noBump);
          cg.jmp(finish);
          cg.bind(generic);
          cg.callLabel(rt.tableSet);
          cg.bind(finish);
        }
      } else {
        loadMemberName(cg, proto, instr.c, X64Reg::Rdx, X64Reg::Rcx, stringConstants);
        if (const FoldedOperand value = foldedOperand(folded, instr.a); value.folded) {
          cg.movImm(X64Reg::R8, static_cast<std::int64_t>(value.tag));
          cg.movImm(X64Reg::R9, value.value);
        } else {
          loadValue(cg, instr.a, X64Reg::R8, X64Reg::R9);
        }
        cg.callLabel(rt.memberSet);
      }
      break;
    case OpCode::IN: {
      // R[a] = R[b] in R[c]: the needle in rdi:rsi, the haystack in rdx:rcx.
      loadValue(cg, instr.b, X64Reg::Rdi, X64Reg::Rsi);
      loadValue(cg, instr.c, X64Reg::Rdx, X64Reg::Rcx);
      cg.callLabel(rt.contains);
      storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
      break;
    }
    case OpCode::ITER: {
      // R[a] = the next item; R[d] (when d >= 0) receives the paired value of a
      // map entry and R[e] the done flag. The iterable is R[b], the cursor R[c].
      // `oskel_iter_next` takes the cursor's address (rdi), the iterable by
      // value (rsi:rdx, the second `AotValue`) and the value slot's address
      // (rcx, or null when the loop has no value variable); it returns the item
      // in rax:rdx, the flag in r8 and writes the value straight into the slot.
      loadValue(cg, instr.b, X64Reg::Rsi, X64Reg::Rdx);
      // PHASE 14.7: a `for-in` over an array walks it by index inline. The tag
      // check is one compare per turn and removes the helper call; anything
      // else -- another tag, a `for k, v` over an array, or a cursor that is
      // neither nil nor an int -- takes the generic path and its diagnostics.
      {
        CodeGen::Label generic = cg.newLabel();
        CodeGen::Label zeroIndex = cg.newLabel();
        CodeGen::Label haveIndex = cg.newLabel();
        CodeGen::Label exhausted = cg.newLabel();
        CodeGen::Label finish = cg.newLabel();
        cg.cmpImm32(X64Reg::Rsi, static_cast<std::int32_t>(AotTag::Array));
        cg.jcc(Jcc::Ne, generic);
        if (instr.d >= 0) cg.jmp(generic);  // only a map fills the value slot
        loadValue(cg, instr.c, X64Reg::R8, X64Reg::R9);
        cg.cmpImm32(X64Reg::R8, static_cast<std::int32_t>(AotTag::Nil));
        cg.jcc(Jcc::Eq, zeroIndex);
        cg.cmpImm32(X64Reg::R8, static_cast<std::int32_t>(AotTag::Int));
        cg.jcc(Jcc::Ne, generic);
        cg.jmp(haveIndex);
        cg.bind(zeroIndex);
        cg.xorReg(X64Reg::R9, X64Reg::R9);
        cg.bind(haveIndex);
        // rdx is the `AotArray` and r9 the index: `[rdx]` is the length and
        // `[rdx + 16]` the items block of 16-byte `AotValue`s.
        cg.movFromMem(X64Reg::R10, X64Reg::Rdx, 0);
        cg.cmpReg(X64Reg::R9, X64Reg::R10);
        cg.jcc(Jcc::Ge, exhausted);
        cg.movFromMem(X64Reg::R11, X64Reg::Rdx, 16);
        cg.movReg(X64Reg::R8, X64Reg::R9);
        cg.shlImm8(X64Reg::R8, 4);
        cg.addReg(X64Reg::R11, X64Reg::R8);
        cg.movFromMem(X64Reg::R8, X64Reg::R11, 0);
        cg.movFromMem(X64Reg::R10, X64Reg::R11, 8);
        storeValue(cg, instr.a, X64Reg::R8, X64Reg::R10);
        cg.addImm32(X64Reg::R9, 1);
        cg.movImm(kTmpTag, static_cast<std::int64_t>(AotTag::Int));
        storeValue(cg, instr.c, kTmpTag, X64Reg::R9);
        cg.movImm(kTmpTag, static_cast<std::int64_t>(AotTag::Bool));
        cg.xorReg(X64Reg::Rdx, X64Reg::Rdx);
        storeValue(cg, instr.e, kTmpTag, X64Reg::Rdx);
        cg.jmp(finish);
        cg.bind(exhausted);
        cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(AotTag::Nil));
        cg.movImm(X64Reg::Rdx, 0);
        storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
        cg.movImm(kTmpTag, static_cast<std::int64_t>(AotTag::Bool));
        cg.movImm(X64Reg::Rdx, 1);
        storeValue(cg, instr.e, kTmpTag, X64Reg::Rdx);
        cg.jmp(finish);
        cg.bind(generic);
        materializeValue(cg, instr.c);
        cg.leaMem(X64Reg::Rdi, kFileBase, slotOffset(instr.c));
        if (instr.d >= 0) {
          cg.leaMem(X64Reg::Rcx, kFileBase, slotOffset(instr.d));
        } else {
          cg.xorReg(X64Reg::Rcx, X64Reg::Rcx);
        }
        cg.callLabel(rt.iterNext);
        // The helper wrote the cursor and the value slot directly; bring the
        // register copies back up to date before the next turn reads them.
        if (assignedOut(instr.c) >= 0) {
          loadSlotRaw(cg, instr.c, X64Reg::R10, X64Reg::R11);
          storeValue(cg, instr.c, X64Reg::R10, X64Reg::R11);
        }
        if (instr.d >= 0 && assignedOut(instr.d) >= 0) {
          loadSlotRaw(cg, instr.d, X64Reg::R10, X64Reg::R11);
          storeValue(cg, instr.d, X64Reg::R10, X64Reg::R11);
        }
        storeValue(cg, instr.a, X64Reg::Rax, X64Reg::Rdx);
        cg.movImm(kTmpTag, static_cast<std::int64_t>(AotTag::Bool));
        storeValue(cg, instr.e, kTmpTag, X64Reg::R8);
        cg.bind(finish);
      }
      break;
    }
  }
  // `ADD`/`SUB`/`MUL` answer in rdi:rsi (see `emitIntArith`), so they always
  // publish; any other instruction keeps a carry alive only when its own
  // emission leaves the pair alone and does not rewrite the slot.
  if (instr.op == OpCode::ADD || instr.op == OpCode::SUB || instr.op == OpCode::MUL) {
    carrySlot = instr.a;
  } else if (carried >= 0 && !instrWritesReg(instr, carried) &&
             keepsCarryPair(proto, index, checkedReads)) {
    carrySlot = carried;
  }
}

// A class whose method table the AOT backend shares across every instance
// (DEVELOPMENT.md PHASE 6.8). The builder `$class$methods$Name` still runs once
// per construction, but it builds the table on the first call and returns the
// cached one afterwards; the entries are the method bodies tagged `Unbound`
// with `self` as a hidden trailing parameter, so the table is class-wide and
// the receiver travels at each call. A `bound_call` that finds an `Unbound`
// entry prepends the receiver; a method reassignment copies the table first
// (copy-on-write). The VM, the WASM backend and the frontend are unchanged: a
// class that cannot be shared keeps the per-instance representation.
struct SharedMethodTable {
  const Bytecode* builder = nullptr;
  std::string className;
  int cacheSlot = -1;
  std::vector<const Bytecode*> methods;
};

bool isMethodBuilder(const Bytecode& proto) { return proto.name.rfind("$class$methods$", 0) == 0; }

// Recognizes the builders whose table can be shared and records the hidden
// `self` slot of each method body. The shape is the simple one the parser
// generates for a class with no parent and no child: `self` in, a fresh map,
// one `CLOSURE` + `SETTABLE` pair per method, and the map back. Anything else
// (a parent call, a `$super$Parent` entry, an async method's factory/step pair)
// stays on the per-instance path. A method name read as a value anywhere also
// keeps its class on that path: the read must answer a bound closure, and a
// shared table stores unbound bodies.
void detectSharedMethodTables(const std::vector<const Bytecode*>& protos,
                              std::vector<SharedMethodTable>& tables,
                              std::unordered_map<const Bytecode*, std::size_t>& tableOf,
                              std::unordered_map<const Bytecode*, int>& unboundSelfSlots) {
  const std::string prefix = "$class$methods$";

  std::unordered_set<std::string> readAsValue;
  for (const Bytecode* p : protos) {
    for (const std::string& name : memberNamesReadAsValue(*p)) readAsValue.insert(name);
  }

  // A builder that another builder calls is a parent: its table is cloned and
  // reached through `$super$Parent`, which needs a per-instance table.
  std::unordered_set<std::string> hasChild;
  for (const Bytecode* p : protos) {
    for (const std::string& name : parentMethodBuilders(*p)) hasChild.insert(name);
  }

  for (const Bytecode* p : protos) {
    if (!isMethodBuilder(*p)) continue;
    if (hasChild.count(p->name) != 0) continue;
    MethodTableShape shape;
    if (!analyzeMethodBuilder(*p, shape)) continue;
    if (!isShareableTable(shape, readAsValue)) continue;
    SharedMethodTable table;
    table.builder = p;
    table.className = shape.className;
    const std::size_t index = tables.size();
    tables.push_back(std::move(table));
    tableOf[p] = index;
    for (const auto& entry : shape.methods)
      unboundSelfSlots[entry.second] = entry.second->numLocals;
  }
}

}  // namespace

LoweredChunk lowerToX64(const Target& target, const Bytecode& proto, const CodeGen& /*codegen*/,
                        LinkMode mode, const DebugSource& debug, bool waitSockets) {
  requireSupportedTarget(target);
  requireSupportedLinkMode(target, mode);

  // `export fn` (PHASE 10.5) makes the image a library: each export gets a C
  // entry point and the object exports the module initializer instead of `main`.
  // A freestanding image is a closed binary with no host and no linker, so it has
  // nowhere to put a C caller -- the same reason an `extern "C"` use is refused
  // there.
  const bool library = !proto.exportedFns.empty();
  if (library && mode != LinkMode::Hosted) {
    throw LoweringError("lowering: export fn '" + proto.exportedFns.front().name +
                        "' needs a hosted library build; a freestanding image has no C entry");
  }

  CodeGen cg(target);

  // The entry prelude and the runtime share the program's code buffer, so
  // every `call` resolves through the emitter's labels: no linker, no
  // relocations.
  RuntimeHandles entry = newRuntimeHandles(cg);
  AotRuntimeHandles rt = newAotRuntimeHandles(cg);
  bool needsThreadRuntime = false;
  CodeGen::Label chunkEntry = cg.newLabel();
  CodeGen::Label mainEntry = cg.newLabel();
  // A library build binds the module initializer (which runs the chunk once) and
  // one wrapper per export; `main` is neither emitted nor exported.
  CodeGen::Label moduleInit = cg.newLabel();
  std::vector<std::pair<std::string, CodeGen::Label>> libraryExports;
  std::vector<StringConstant> stringConstants;

  // The bare-metal prelude is a multiboot kernel header followed by a 32-bit
  // long-mode trampoline, and multiboot requires the header in the first 8 KiB
  // of the file, so it must be the very first thing in the code buffer. Emit it
  // now, before the chunk; its `call`s to `mainEntry` and the exit thunk are
  // forward references the emitter patches at `finalize()`. The other targets
  // append their prelude at the end, after the program.
  std::uint64_t bareMetalEntry = 0;
  if (target.os == Os::Freestanding) {
    bareMetalEntry = emitBareMetalPreamble(cg, entry, mainEntry);
  }

  // Every proto in the tree, root first. Each becomes its own machine function;
  // `protoEntry` maps a proto to its entry label so a `CLOSURE` can address a
  // child's code before that child's body is emitted.
  std::vector<const Bytecode*> protos;
  collectProtos(proto, protos);
  const std::unordered_set<const Bytecode*> reachable = reachableProtos(proto, protos);

  // The class method tables the AOT backend can share, and the hidden `self`
  // slot of each unbound method body. Computed before the globals because each
  // table needs a cache slot.
  std::vector<SharedMethodTable> sharedTables;
  std::unordered_map<const Bytecode*, std::size_t> sharedTableOf;
  std::unordered_map<const Bytecode*, int> unboundSelfSlots;
  detectSharedMethodTables(protos, sharedTables, sharedTableOf, unboundSelfSlots);
  std::unordered_map<const Bytecode*, CodeGen::Label> protoEntry;
  // A proto whose signature is all `int` also gets an entry that takes its
  // arguments in registers (PHASE 14.5). The chunk root is never called.
  std::unordered_map<const Bytecode*, CodeGen::Label> protoScalarEntry;
  for (const Bytecode* p : protos) {
    protoEntry[p] = (p == &proto) ? chunkEntry : cg.newLabel();
    // A shared table builder and an unbound method body are never called
    // directly: the table path supplies their arguments, and the scalar entry
    // would skip the hidden receiver binding.
    if (p != &proto && sharedTableOf.count(p) == 0 && unboundSelfSlots.count(p) == 0 &&
        scalarSignature(*p)) {
      protoScalarEntry[p] = cg.newLabel();
    }
  }

  // Top-level functions the chunk assigns exactly once, so a `CALL` through
  // their global can go straight to the entry instead of `oskel_call`.
  std::unordered_map<std::string, int> functionWrites;
  const std::unordered_map<std::string, const Bytecode*> knownFunctions =
      singleAssignmentFunctions(proto, protos, functionWrites);

  // The text `repr`/`str` render for each function value, one data island per
  // proto: `<fn name>`, matching the hosted engine's `Value::writeValue`. A
  // closure built from the proto points its `display` field here, so the render
  // is a plain append and the closure keeps its fixed-size header.
  std::unordered_map<const Bytecode*, CodeGen::Label> displayOf;
  for (const Bytecode* p : protos) {
    // The root chunk is never a value: only a `CLOSURE` names a proto.
    if (p != &proto) displayOf[p] = cg.newLabel();
  }

  // A stack-trace record points at the function's plain name, not at the
  // `<fn name>` display text, so the sink prints `at inner`, matching the VM.
  std::unordered_map<const Bytecode*, CodeGen::Label> traceNameOf;
  if (!debug.path.empty()) {
    for (const Bytecode* p : protos) {
      if (p != &proto) traceNameOf[p] = cg.newLabel();
    }
  }

  // The builtins the AOT runtime provides, keyed by the global name the hosted
  // engine installs. The chunk seeds each one into its global slot as an
  // `AotClosure`, so a `CALL` reaches it through the ordinary `oskel_call` path.
  std::unordered_map<std::string, CodeGen::Label> builtins = {
      {"print", rt.printBuiltin},
      {"write", rt.writeBuiltin},
      {"eprint", rt.eprintBuiltin},
      // The hidden helpers the compiler emits for PHASE 6.5 features.
      // `$isError` (try/catch) and `$nonNull` (`a!!`) are seeded the same way,
      // so those constructs lower to ordinary calls. `$str`, `$range` and
      // `$slice` are seeded too.
      {"$isError", rt.isErrorBuiltin},
      {"$wait", rt.waitBuiltin},
      {"$nonNull", rt.nonNullBuiltin},
      {"$str", rt.strBuiltin},
      {"$range", rt.rangeBuiltin},
      {"$slice", rt.sliceBuiltin},
      {"$setClass", rt.setClassBuiltin},
      // The public standard-library builtins (PHASE 7c.5a). Seeded the same way,
      // so `len(x)` and `print(x)` are both ordinary calls. `str` and `isError`
      // reuse the `$str` and `$isError` code; a user binding of any of these
      // names shadows the builtin, exactly like the hosted engine's
      // "install builtins, then run the chunk" order.
      {"len", rt.lenBuiltin},
      {"type", rt.typeBuiltin},
      {"str", rt.strBuiltin},
      {"repr", rt.reprBuiltin},
      {"bool", rt.boolBuiltin},
      {"ord", rt.ordBuiltin},
      {"chr", rt.chrBuiltin},
      {"assert", rt.assertBuiltin},
      {"panic", rt.panicBuiltin},
      {"isError", rt.isErrorBuiltin},
      {"error", rt.errorBuiltin},
      // The numeric conversions (PHASE 7c.5b.1): `int`/`float`/`double` for a
      // numeric or boolean operand, matching the hosted conversion.
      {"int", rt.intBuiltin},
      {"float", rt.floatBuiltin},
      {"double", rt.doubleBuiltin},
      // The exact math builtins (PHASE 7c.5b.3): `floor`, `ceil`, `round` and
      // `sqrt`. Correctly rounded, so they match the hosted engine bit for bit
      // without an embedded libm. Seeding `sqrt` here also resolves the
      // `native fn sqrt` binding `std.math` declares (PHASE 7f.1), and makes a
      // bare `sqrt(x)` (the hosted builtin, no declaration) work like
      // `len`/`type`.
      {"floor", rt.floorBuiltin},
      {"ceil", rt.ceilBuiltin},
      {"round", rt.roundBuiltin},
      {"sqrt", rt.sqrtBuiltin},
      // The transcendental builtins (PHASE 7c.5b.4a): `exp`, `log` and `pow`.
      // They need libm in the hosted engine; the freestanding runtime embeds the
      // ported musl routines and reproduces the hosted results to 1 ulp.
      {"exp", rt.expBuiltin},
      {"log", rt.logBuiltin},
      {"pow", rt.powBuiltin},
      // The trigonometric builtins (PHASE 7c.5b.4b): `sin`, `cos` and `tan`.
      {"sin", rt.sinBuiltin},
      {"cos", rt.cosBuiltin},
      {"tan", rt.tanBuiltin},
      // The remaining public builtins (PHASE 7c.5b.5): `range`, `assertEq` and
      // `exit`. `range` matches the hosted `range`; `assertEq` reproduces the
      // hosted comparison message; `exit` leaves through the entry prelude.
      {"range", rt.rangeFnBuiltin},
      {"assertEq", rt.assertEqBuiltin},
      {"exit", rt.exitBuiltin},
      // `time()` (wall clock): the seconds since the Unix epoch, read from the
      // `entry.now` handle the target's prelude binds. It matches the hosted
      // builtin, so `time()` is one more builtin that lowers to an ordinary
      // call.
      {"time", rt.timeBuiltin},
      // The target names (PHASE 10): compile-time constants, so every target
      // seeds them just like `time()`.
      {"platform", rt.platformBuiltin},
      {"arch", rt.archBuiltin},
      // The pointer builtins (BACKLOG §6 item 25). A handle is an `AotPtr` in the
      // arena, so every target backs them and they are seeded unconditionally.
      {"cstring", rt.cstringBuiltin},
      {"cstr", rt.cstrBuiltin},
      {"cstrAt", rt.cstrAtBuiltin},
      {"buffer", rt.bufferBuiltin},
      {"bufferPtrAt", rt.bufferPtrAtBuiltin},
      {"byteLen", rt.byteLenBuiltin},
      {"loadByte", rt.loadByteBuiltin},
      {"storeByte", rt.storeByteBuiltin},
      {"intToPtr", rt.intToPtrBuiltin},
      {"ptrToInt", rt.ptrToIntBuiltin},
      {"doubleBits", rt.doubleBitsBuiltin},
      {"bitsDouble", rt.bitsDoubleBuiltin},
      {"floatBits", rt.floatBitsBuiltin},
      {"bitsFloat", rt.bitsFloatBuiltin},
      {"free", rt.freeBuiltin},
      // `clock()`: elapsed seconds since the program started, from the
      // `entry.monotonic` handle every prelude binds.
      {"clock", rt.clockBuiltin},
      // The explicit arena scope (BACKLOG §6 item 49): a mark/release pair over
      // the bump cursor. Every target has an arena, so they are seeded
      // unconditionally; the pair changes no value, only how much of the arena
      // a block keeps.
      {"arenaMark", rt.arenaMarkBuiltin},
      {"arenaRelease", rt.arenaReleaseBuiltin},
  };

  // The file builtins and `args()` (BACKLOG §6 item 25) need something from the
  // prelude, so they are seeded only where it exists:
  //
  //   * `readFile`/`writeFile`/`fileExists` are written against
  //     `entry.open`/`readFd`/`writeFd`/`close`, which every prelude with a file
  //     system binds. A bare-metal image has none, so there the three are
  //     rejected by name below rather than emitted against an unbound label.
  //   * `args()` reads the `(argc, argv)` the prelude hands `main`. The hosted
  //     runtime passes one (the Windows `main` wrapper moves the CRT's rcx/rdx
  //     to the chunk's rdi/rsi, and the own linker's `_start` obtains it with
  //     `__getmainargs`); freestanding Linux passes one. The freestanding
  //     Windows image and bare metal have no command line, so `args` stays
  //     unseeded there.
  const bool hasFiles = target.os != Os::Freestanding || mode == LinkMode::Hosted;
  const bool hasArgv =
      mode == LinkMode::Hosted || (target.os == Os::Linux && target.arch == Arch::X86_64);
  if (hasFiles) {
    builtins.emplace("readFile", rt.readFileBuiltin);
    builtins.emplace("writeFile", rt.writeFileBuiltin);
    builtins.emplace("fileExists", rt.fileExistsBuiltin);
    builtins.emplace("fsOpen", rt.fsOpenBuiltin);
    builtins.emplace("fsRead", rt.fsReadBuiltin);
    builtins.emplace("fsWrite", rt.fsWriteBuiltin);
    builtins.emplace("fsSeek", rt.fsSeekBuiltin);
    builtins.emplace("fsClose", rt.fsCloseBuiltin);
    builtins.emplace("fsRemove", rt.fsRemoveBuiltin);
    builtins.emplace("fsRename", rt.fsRenameBuiltin);
    builtins.emplace("fsMkdir", rt.fsMkdirBuiltin);
    builtins.emplace("fsRmdir", rt.fsRmdirBuiltin);
    builtins.emplace("fsList", rt.fsListBuiltin);
    builtins.emplace("fsStat", rt.fsStatBuiltin);
    builtins.emplace("fsCwd", rt.fsCwdBuiltin);
    builtins.emplace("fsChdir", rt.fsChdirBuiltin);
  }
  if (hasArgv) builtins.emplace("args", rt.argsBuiltin);
  // `random()`/`seed()` (PHASE 7c.5b.6) work on every target: the generator is
  // emitted in machine code and its state lives in the arena, so no host and no
  // syscall is involved. Both are seeded unconditionally; `emitAotRuntime` emits
  // the generator only when `randomStateSlot` is set below, so a program that
  // never draws carries none of it.
  builtins.emplace("random", rt.randomBuiltin);
  builtins.emplace("seed", rt.seedBuiltin);
  // `pcall(fn, args...)` (BACKLOG §6 item 4) works on every target: it is the
  // only way to recover from a `panic` raised inside a function chosen at run
  // time, and the AOT runtime reports a failure by exiting, so the builtin
  // installs a handler the error sink jumps back into (a non-local return in the
  // call ABI). Seeded unconditionally; `emitAotRuntime` emits the body and the
  // sink's handler check only when the program actually calls it, so a program
  // that does not keeps its image byte for byte.
  builtins.emplace("pcall", rt.pcallBuiltin);
  // A builtin whose backing exists on only some targets is seeded where it does
  // and *named* where it does not, so the failure points at the target instead
  // of the generic "global 'X' is read but never assigned" from `collectGlobals`
  // -- which is what a typo produces, and the two are not the same problem. A
  // user binding (`var memSize = 5`) shadows the builtin exactly as it shadows
  // `print`, so only a read with no assignment counts; a shadowed name is left
  // to the ordinary global path.
  auto unassignedRead = [&](const char* builtin) {
    bool assigned = false;
    bool read = false;
    for (const Bytecode* p : protos) {
      for (const Instruction& instr : p->code) {
        if (instr.op != OpCode::GETGLOBAL && instr.op != OpCode::SETGLOBAL) continue;
        const Value& name = p->constants.at(static_cast<std::size_t>(instr.b));
        if (!name.isStr() || name.asStr() != builtin) continue;
        if (instr.op == OpCode::GETGLOBAL) {
          read = true;
        } else {
          assigned = true;
        }
      }
    }
    return read && !assigned;
  };

  // `input()` is a prelude handle (`entry.read`): bare metal binds the
  // keyboard, every other target a line reader over standard input. It is
  // seeded and emitted only when the program mentions it, so an image that
  // does not call it stays byte for byte.
  const bool hasInput = unassignedRead("input");
  if (hasInput) builtins.emplace("input", rt.inputBuiltin);

  // `cErrno()`/`cSetErrno()` (std.clib) reach the C library's per-thread error
  // slot. The accessor that returns the slot's address is a C library detail --
  // `__errno_location` on glibc and musl, `__error` on macOS, `_errno` on the
  // UCRT -- so the compiler picks the name and a freestanding or WASM image has
  // no C library to ask. A user binding with either name shadows the builtin and
  // is left to the ordinary global path.
  bool readsCErrno = false;
  for (const char* name : {"cErrno", "cSetErrno"}) {
    if (unassignedRead(name)) readsCErrno = true;
  }
  if (readsCErrno) {
    if (mode != LinkMode::Hosted) {
      throw LoweringError(
          "lowering: cErrno()/cSetErrno() read the C library's errno slot; add "
          "'--mode hosted' (std.clib)");
    }
    builtins.emplace("cErrno", rt.cErrnoBuiltin);
    builtins.emplace("cSetErrno", rt.cSetErrnoBuiltin);
  }

  // `std.thread` (PHASE 15.2a) has a hosted OS-thread entry: a worker owns its
  // own arena, the global table is shared, and `threadStart`/`threadJoin` hand
  // a value across the thread boundary. `Mutex` (PHASE 15.2b) and `Channel`
  // (PHASE 15.2c) are real OS objects behind a fixed handle table, so the whole
  // module is the same surface on both engines. A freestanding or WASM image has
  // no host, so a read of any thread name there is the dedicated error, not the
  // generic "read but never assigned" a typo produces. A user binding with the
  // same name shadows the builtin and is left to the ordinary global path.
  bool readsThreadBuiltin = false;
  for (const char* name :
       {"threadStart", "threadJoin", "threadIsAlive", "threadYield", "threadSleep",
        "threadCurrentId", "mutexCreate", "mutexLock", "mutexUnlock", "channelCreate",
        "channelSend", "channelReceive", "channelClose"}) {
    if (unassignedRead(name)) readsThreadBuiltin = true;
  }
  if (readsThreadBuiltin) {
    if (mode != LinkMode::Hosted) {
      throw LoweringError(
          "lowering: std.thread requires a hosted binary; add '--mode hosted' (PHASE 15.2)");
    }
    needsThreadRuntime = true;
    builtins.emplace("threadStart", rt.threadStartBuiltin);
    builtins.emplace("threadJoin", rt.threadJoinBuiltin);
    builtins.emplace("threadIsAlive", rt.threadIsAliveBuiltin);
    builtins.emplace("threadYield", rt.threadYieldBuiltin);
    builtins.emplace("threadSleep", rt.threadSleepBuiltin);
    builtins.emplace("threadCurrentId", rt.threadCurrentIdBuiltin);
    builtins.emplace("mutexCreate", rt.mutexCreateBuiltin);
    builtins.emplace("mutexLock", rt.mutexLockBuiltin);
    builtins.emplace("mutexUnlock", rt.mutexUnlockBuiltin);
    builtins.emplace("channelCreate", rt.channelCreateBuiltin);
    builtins.emplace("channelSend", rt.channelSendBuiltin);
    builtins.emplace("channelReceive", rt.channelReceiveBuiltin);
    builtins.emplace("channelClose", rt.channelCloseBuiltin);
  }

  // `memSize()` is bare metal only: its value comes from the multiboot map, and
  // no hosted prelude binds the handle.
  if (target.os == Os::Freestanding) {
    builtins["memSize"] = rt.memSizeBuiltin;
  } else if (unassignedRead("memSize")) {
    throw LoweringError(
        "lowering: memSize() is only available on the bare-metal target "
        "(x86_64-freestanding-sysv); it reads the multiboot memory map");
  }
  // `args()` needs the `(argc, argv)` the process entry hands `main`, which a
  // freestanding Windows image and a bare-metal boot do not provide.
  if (!hasArgv && unassignedRead("args")) {
    throw LoweringError(
        "lowering: args() needs a process argument vector, which this target "
        "does not provide (the freestanding Windows image has no command line "
        "and bare metal has none)");
  }
  // The file and directory builtins need the prelude's file-system handles,
  // which a bare-metal image has no file system for.
  if (!hasFiles) {
    for (const char* name :
         {"readFile", "writeFile", "fileExists", "fsOpen", "fsRead", "fsWrite", "fsSeek", "fsClose",
          "fsRemove", "fsRename", "fsMkdir", "fsRmdir", "fsList", "fsStat", "fsCwd", "fsChdir"}) {
      if (!unassignedRead(name)) continue;
      throw LoweringError(std::string("lowering: ") + name +
                          "() needs a file system, which the bare-metal target "
                          "does not have");
    }
  }
  // Dynamic FFI (BACKLOG §6 item 46). A **hosted** image has a loader, so
  // `dlopen`/`dlsym` are seeded there and reach the host's C library. A
  // freestanding image has none -- its C symbols are link-time relocations,
  // which is what an `extern "C"` declaration produces -- so the two names are
  // rejected with a message that points at the missing feature instead of the
  // generic "read but never assigned" a typo produces. `cfn` is seeded with
  // them: the prototype it names has to be a literal the compiler saw, and the
  // thunk for that literal is built below, so only the address has to be
  // matched to it at run time.
  if (mode == LinkMode::Hosted) {
    builtins.emplace("dlopen", rt.dlopenBuiltin);
    builtins.emplace("dlsym", rt.dlsymBuiltin);
    builtins.emplace("cfn", rt.cfnBuiltin);
  } else {
    for (const char* name : {"dlopen", "dlsym", "cfn"}) {
      if (!unassignedRead(name)) continue;
      throw LoweringError(dynamicFfiRefusal(name));
    }
  }

  // The scalar `extern "C"` surface, hosted only (PHASE 7f.5): each symbol gets
  // a marshalling thunk the chunk seeds as a `Func` into its global slot, so a
  // `CALL` reaches the real C function through the ordinary `oskel_call` path.
  // The thunk's label is created here (before the body is emitted) and bound by
  // `emitAotRuntime` at the end, exactly like a builtin's code label. In the
  // freestanding mode the list stays empty: the image carries no external
  // reference and an `extern "C"` use keeps the build rejection.
  std::vector<AotExternThunk> externThunks;
  std::vector<AotCallbackSignature> callbackSignatures;
  std::unordered_set<std::string> resolvedExterns;
  std::unordered_map<std::string, std::string> rejectedExterns;
  std::vector<AotCfnSignature> cfnSignatures;
  const bool hasCfn = mode == LinkMode::Hosted && unassignedRead("cfn");
  if (mode == LinkMode::Hosted) {
    // `cfn()` binds an address to a C prototype. The ABI decides how the
    // arguments travel, so the prototype must be a literal the compiler saw;
    // each distinct one gets a thunk marked indirect (BACKLOG §6 item 46).
    std::vector<std::string> cfnTexts;
    std::vector<std::size_t> cfnThunkIndex;
    if (hasCfn) {
      cfnTexts = collectCfnSignatureTexts(protos);
      cfnThunkIndex.reserve(cfnTexts.size());
    }
    externThunks =
        collectExternThunks(cg, protos, resolvedExterns, callbackSignatures, target.abi,
                            &rejectedExterns, cfnTexts, hasCfn ? &cfnThunkIndex : nullptr);
    for (AotExternThunk& thunk : externThunks) thunk.label = cg.newLabel();
    for (std::size_t i = 0; i < cfnTexts.size(); ++i) {
      const std::size_t index = cfnThunkIndex[i];
      if (index == static_cast<std::size_t>(-1)) continue;
      AotCfnSignature entry;
      entry.text = cg.newLabel();
      entry.body = externThunks[index].label;
      ffi::DynamicSignature parsed;
      std::string problem;
      ffi::parseSignature(cfnTexts[i], parsed, problem);
      entry.arity = parsed.params.size();
      stringConstants.push_back(StringConstant{entry.text, cfnTexts[i]});
      cfnSignatures.push_back(entry);
    }
  }

  const std::size_t librarySigBase = callbackSignatures.size();
  // A library export is a callback body with a static state block: the C side of
  // the signature is classified by the same ABI rules, so `emitCallbackBody`
  // serves both and the two cannot drift. The compiler has already rejected the
  // types a C caller cannot describe, so a failure here is an internal one.
  if (library) {
    const bool win64 = target.abi == Abi::Win64;
    for (const ExportedFunction& fn : proto.exportedFns) {
      AotCallbackSignature signature;
      signature.win64 = win64;
      signature.libraryState = true;
      signature.moduleInit = moduleInit;
      signature.body = cg.newLabel();
      signature.arity = fn.paramTypes.size();
      signature.returnType = fn.returnType;
      if (fn.returnType.empty() || fn.returnType == "void") {
        signature.returns = ffi::ReturnClass::Void;
      } else if (!ffi::classifyReturn(fn.returnType, signature.returns) ||
                 signature.returns == ffi::ReturnClass::Struct) {
        throw LoweringError("lowering: export fn '" + fn.name + "': return type '" + fn.returnType +
                            "' cannot cross the C boundary");
      }
      int gpr = 0;
      int sse = 0;
      int position = 0;
      std::int64_t stack = 0;
      for (std::size_t i = 0; i < fn.paramTypes.size(); ++i) {
        const std::string& type = fn.paramTypes[i];
        ffi::ParamClass cls = ffi::ParamClass::Int;
        if (!ffi::classifyParam(type, cls)) {
          throw LoweringError("lowering: export fn '" + fn.name + "': parameter type '" + type +
                              "' cannot cross the C boundary");
        }
        AotCallbackParam param;
        param.cls = cls;
        param.type = type;
        param.argIndex = static_cast<int>(i);
        const bool floating = cls == ffi::ParamClass::Float || cls == ffi::ParamClass::Double;
        if (win64) {
          if (position < 4) {
            if (floating) {
              param.sse = position;
            } else {
              param.gpr = position;
            }
          } else {
            param.stackOffset = stack;
            stack += 8;
          }
          ++position;
        } else if (floating) {
          if (sse < 8) {
            param.sse = sse++;
          } else {
            param.stackOffset = stack;
            stack += 8;
          }
        } else if (gpr < 6) {
          param.gpr = gpr++;
        } else {
          param.stackOffset = stack;
          stack += 8;
        }
        signature.params.push_back(std::move(param));
      }
      libraryExports.emplace_back(fn.name, signature.body);
      callbackSignatures.push_back(std::move(signature));
    }
  }

  // `asm fn` bodies (PHASE 13) are local code, so they need a thunk in both link
  // modes. The thunk is the ordinary C-ABI marshaller with `target` bound to
  // the body's label instead of `symbol`; `collectExternThunks` builds it from
  // the same signature vocabulary as `extern "C"` (the compiler already
  // rejected every shape the scalar thunk cannot marshal). The body labels are
  // bound after the runtime is emitted, and the thunk's `callLabel` is patched
  // by `finalize`.
  std::vector<AsmFunction> asmFunctions;
  for (const Bytecode* proto : protos) {
    for (const AsmFunction& fn : proto->asmFns) asmFunctions.push_back(fn);
  }
  std::vector<std::pair<CodeGen::Label, const AsmFunction*>> asmBodies;
  if (!asmFunctions.empty()) {
    Bytecode asmProto;
    asmProto.externs.reserve(asmFunctions.size());
    for (const AsmFunction& fn : asmFunctions) {
      asmProto.externs.push_back(ExternSymbol{fn.name, fn.paramTypes, fn.returnType, fn.variadic});
      resolvedExterns.insert(fn.name);
    }
    std::vector<AotExternThunk> asmThunks =
        collectExternThunks(cg, {&asmProto}, resolvedExterns, callbackSignatures, target.abi);
    for (AotExternThunk& thunk : asmThunks) {
      thunk.label = cg.newLabel();
      thunk.asmBody = true;
      for (const AsmFunction& fn : asmFunctions) {
        if (fn.name != thunk.symbol) continue;
        thunk.target = cg.newLabel();
        asmBodies.push_back({thunk.target, &fn});
        break;
      }
      externThunks.push_back(std::move(thunk));
    }
  }

  GlobalSlots globals = collectGlobals(protos, builtins, resolvedExterns, rejectedExterns);
  // One hidden global per shared class table: the builder stores the table
  // there on its first call and returns the cached value afterwards. The slot
  // starts `Unset`, so no program can observe it.
  for (SharedMethodTable& table : sharedTables) {
    table.cacheSlot = globals.count++;
    globals.slotOfName[table.builder->name + "$cache"] = table.cacheSlot;
  }
  // An export's closure is read from the global the module body stored it in, so
  // the slot is resolved here, where the table exists. The signatures were
  // appended in declaration order after `librarySigBase`.
  for (std::size_t i = 0; i < proto.exportedFns.size(); ++i) {
    const auto slot = globals.slotOfName.find(proto.exportedFns[i].name);
    if (slot == globals.slotOfName.end()) {
      throw LoweringError("lowering: export fn '" + proto.exportedFns[i].name +
                          "' is not bound to a global");
    }
    callbackSignatures[librarySigBase + i].librarySlot = slot->second;
  }

  // The slots the chunk fills before the program runs: a builtin with a stub, a
  // resolved `extern "C"` thunk, and (below) the hidden runtime slots. A read of
  // one of these never observes `Unset`, so the unset check skips it.
  for (const auto& builtin : builtins) globals.seeded.insert(builtin.first);
  for (const std::string& name : resolvedExterns) globals.seeded.insert(name);
  // An indirect `cfn` thunk has no symbol to seed: its address comes from the
  // closure, and no global is named after it.
  for (const AotExternThunk& thunk : externThunks) {
    if (!thunk.indirect) globals.seeded.insert(thunk.symbol);
  }
  // A host binding with no stub is never seeded, so a read of one stays a
  // candidate: `collectGlobals` already rejected the used ones, and a later read
  // of a *declared but unused* one still fails cleanly at run time rather than
  // reading a zeroed slot. Names seeded here are the only ones the chunk writes
  // before `main` runs; everything else is the program's own assignment.

  // `random()`/`seed()` keep their generator state in a hidden global (PHASE
  // 7c.5b.6): the image has no writable data segment, and the state is 2504
  // bytes, too large to thread through registers. `collectGlobals` pre-assigns a
  // builtin's slot only when the program reads it, so a name here means the
  // program actually draws. Reserving the slot only in that case keeps a program
  // that never calls `random`/`seed` byte for byte what it was.
  int randomStateSlot = -1;
  if (globals.slotOfName.count("random") != 0 || globals.slotOfName.count("seed") != 0) {
    randomStateSlot = globals.count++;
    globals.slotOfName[kAotRandomStateGlobal] = randomStateSlot;
  }

  // `Mutex` (PHASE 15.2b) keeps its handle table behind a hidden global for the
  // same reason as the random state: no writable data segment. `collectGlobals`
  // pre-assigns `mutexCreate`'s slot only when the program reads it, so a
  // program with no mutex keeps its image byte for byte.
  int mutexTableSlot = -1;
  if (globals.slotOfName.count("mutexCreate") != 0) {
    mutexTableSlot = globals.count++;
    globals.slotOfName[kAotMutexTableGlobal] = mutexTableSlot;
  }

  // `Channel` (PHASE 15.2c) keeps its own handle table the same way, and its own
  // slot: a program may use one surface and not the other, and each keeps its
  // image byte for byte.
  int channelTableSlot = -1;
  if (globals.slotOfName.count("channelCreate") != 0 ||
      globals.slotOfName.count("channelSend") != 0 ||
      globals.slotOfName.count("channelReceive") != 0 ||
      globals.slotOfName.count("channelClose") != 0) {
    channelTableSlot = globals.count++;
    globals.slotOfName[kAotChannelTableGlobal] = channelTableSlot;
  }

  // The dtoa block is reserved unconditionally: `print`, `str` and the repr
  // builder are emitted whether or not the program calls them, and each
  // references the slot. The block itself is allocated from the arena the first
  // time a Float/Double is formatted, so a program that never formats one pays
  // only the 16-byte slot.
  const int dtoaSlot = globals.count++;
  globals.slotOfName[kAotDtoaBlockGlobal] = dtoaSlot;

  // `pcall` needs the same treatment for a different reason: the error sink has
  // to find the innermost handler from a plain call, so the handler's address
  // lives in a hidden global the sink reads. `collectGlobals` pre-assigns
  // `pcall`'s slot only when the program reads it, so a name here means the
  // program catches errors. Reserving the slot only then keeps a program that
  // never calls `pcall` byte for byte what it was -- the sink carries no
  // handler check and the builtin body is not emitted.
  int pcallHandlerSlot = -1;
  int pcallKeySlot = -1;
  if (globals.slotOfName.count("pcall") != 0) {
    if (mode == LinkMode::Hosted) {
      // `Mutex.with` calls `pcall`, so two workers would otherwise overwrite one
      // shared handler. A hosted image keeps the handler in a host TLS key; the
      // freestanding image has no threads and keeps the hidden global.
      pcallKeySlot = globals.count++;
      globals.slotOfName[kAotPcallKeyGlobal] = pcallKeySlot;
    } else {
      pcallHandlerSlot = globals.count++;
      globals.slotOfName[kAotPcallHandlerGlobal] = pcallHandlerSlot;
    }
  }

  const int gcStateSlot = globals.count++;
  globals.slotOfName[kAotGcStateGlobal] = gcStateSlot;

  // `clock()` subtracts the origin captured at entry (BACKLOG §6 item 25), so
  // the value is elapsed time. The slot exists only when the program reads
  // `clock`, so a program that does not keeps its image byte for byte.
  int clockOriginSlot = -1;
  if (globals.slotOfName.count("clock") != 0) {
    clockOriginSlot = globals.count++;
    globals.slotOfName[kAotClockOriginGlobal] = clockOriginSlot;
  }

  // `args()` reads the array the chunk builds at entry from the process
  // arguments. Same rule: the slot is reserved only when the builtin is read.
  int argsSlot = -1;
  if (globals.slotOfName.count("args") != 0) {
    argsSlot = globals.count++;
    globals.slotOfName[kAotArgsGlobal] = argsSlot;
  }

  // PHASE 7g.3: a runtime error names its source position and, when the error
  // escapes a function, the active call chain. The current line and column live
  // in hidden globals the sink reads, and the lowering stores them before each
  // instruction (only when they change). The shadow stack is a block of 20
  // 32-byte records -- ten outer frames and a ring of the innermost ten -- with
  // its counter and ring cursor in hidden globals too. A caller that passes no
  // source path gets none of this and no tracking, so its image stays byte for
  // byte what it was.
  int sourceLineSlot = -1;
  int sourceColSlot = -1;
  int sourceStackTopSlot = -1;
  int traceTopSlot = -1;
  int traceRingSlot = -1;
  int traceFramesSlot = -1;
  if (!debug.path.empty()) {
    sourceLineSlot = globals.count++;
    sourceColSlot = globals.count++;
    if (debug.table) sourceStackTopSlot = globals.count++;
    traceTopSlot = globals.count++;
    traceRingSlot = globals.count++;
    traceFramesSlot = globals.count;
    globals.count += kTraceFrameCount * 2;  // 32 bytes per record, 16 per slot
  }

  // A callback crosses a C boundary, where the C caller expects r13/r14/r15 to
  // be preserved. Those are the Oskel arena cursor/end and global base, so the
  // callback body parks them in a shared state block. The slot exists only when
  // the program passes a callback, keeping every other image byte for byte.
  int callbackStateSlot = -1;
  if (!callbackSignatures.empty()) {
    callbackStateSlot = globals.count++;
    globals.slotOfName[kAotCallbackStateGlobal] = callbackStateSlot;
  }

  // The hidden runtime slots are seeded by the chunk entry too.
  for (const char* name :
       {kAotRandomStateGlobal, kAotPcallHandlerGlobal, kAotPcallKeyGlobal, kAotClockOriginGlobal,
        kAotArgsGlobal, kAotMutexTableGlobal, kAotChannelTableGlobal, kAotCallbackStateGlobal}) {
    if (globals.slotOfName.count(name) != 0) globals.seeded.insert(name);
  }

  // Every global the program assigns somewhere, minus the seeded ones: the
  // names a read can find unset. Computed across the whole program because a
  // name assigned only inside a never-called function is still unset at a
  // top-level read.
  std::unordered_set<std::string> unsetCandidates;
  for (const Bytecode* p : protos) {
    for (const Instruction& instr : p->code) {
      if (instr.op != OpCode::SETGLOBAL) continue;
      const Value& name = p->constants.at(static_cast<std::size_t>(instr.b));
      if (!name.isStr()) continue;
      if (globals.seeded.count(name.asStr()) != 0) continue;
      unsetCandidates.insert(name.asStr());
    }
  }
  // Set while emitting: whether any proto needs `oskel_global_get_checked`. A
  // program with no such read keeps the smaller runtime and its image byte for
  // byte.
  bool needsGlobalGetChecked = false;

  const std::uint64_t chunkOffset = cg.offset();
  const bool useSourceTable = !debug.path.empty() && debug.table;
  SourcePositionTable sourceTable;
  std::vector<TraceRange> traceRanges;
  sourceTable.base = static_cast<std::size_t>(chunkOffset);

  // The root chunk: build the register file, map the arena and the global
  // table, then run the body. It is the only frame that saves rbx/r12-r15
  // (they carry the program's arena/global state down to every call) and the
  // only one that maps the arena.
  cg.bind(chunkEntry);
  const int rootRegisters = proto.numRegisters > 0 ? proto.numRegisters : 1;
  const int rootLocals = proto.numLocals > 0 ? proto.numLocals : 0;
  // `args()` needs the `(argc, argv)` the chunk was entered with, but the
  // allocation of the global table clobbers rdi/rsi before the builder can run.
  // Two scratch slots at the end of the local region hold them across that call;
  // a program that does not call `args` reserves neither.
  const int argSlots = argsSlot >= 0 ? 2 : 0;
  std::vector<FunctionUnwind> unwind;
  const std::size_t rootStart = cg.code().size();
  if (useSourceTable) sourceTable.record(rootStart, 0, 0);
  emitRootPrologue(cg, rootRegisters, rootLocals + argSlots);
  if (argsSlot >= 0) {
    cg.movToMem(kFileBase, localSlotOffset(rootRegisters, rootLocals), X64Reg::Rdi);
    cg.movToMem(kFileBase, localSlotOffset(rootRegisters, rootLocals + 1), X64Reg::Rsi);
  }
  cg.callLabel(entry.initArena);
  // The footer's block bound and page table have to exist before the first
  // allocation, and the global table is built *by* allocations.
  cg.callLabel(rt.gcPrepare);
  cg.movImm(X64Reg::Rdi, globals.count);
  cg.callLabel(rt.initGlobals);
  // The collector's state block is the first thing allocated after the global
  // table, so every mark a loop or a frame takes is above it and a rewind can
  // never hand its bytes back. The bound handed in is the address just above
  // this frame (six saved registers and the return address), which is where the
  // stack scan stops: everything the program can hold lives below it.
  if (gcStateSlot >= 0) {
    cg.leaMem(X64Reg::Rdi, X64Reg::Rbp, 48);
    cg.callLabel(rt.gcInit);
  }
  if (sourceStackTopSlot >= 0) {
    cg.movToMem(kAotGlobalBase, kSlotSize * sourceStackTopSlot + kSlotPayload, X64Reg::Rsp);
  }
  if (traceTopSlot >= 0) {
    cg.movImmToMem(kAotGlobalBase, kSlotSize * traceTopSlot,
                   static_cast<std::int64_t>(AotTag::Int));
    cg.movImmToMem(kAotGlobalBase, kSlotSize * traceTopSlot + kSlotPayload, 0);
    cg.movImmToMem(kAotGlobalBase, kSlotSize * traceRingSlot,
                   static_cast<std::int64_t>(AotTag::Int));
    cg.movImmToMem(kAotGlobalBase, kSlotSize * traceRingSlot + kSlotPayload, 0);
  }
  if (pcallKeySlot >= 0) {
    cg.leaMem(X64Reg::Rdi, kAotGlobalBase, kSlotSize * pcallKeySlot + kSlotPayload);
    cg.callLabel(entry.tlsInit);
  }

  // `clock()` reads the monotonic counter and subtracts this origin, so what it
  // reports is elapsed time rather than an absolute counter (BACKLOG §6 item
  // 25). Captured here, before the program's first statement.
  if (clockOriginSlot >= 0) {
    cg.callLabel(entry.monotonic);
    cg.movImm(X64Reg::Rdi, clockOriginSlot);
    cg.movImm(X64Reg::Rsi, static_cast<std::int64_t>(AotTag::Int));
    cg.movReg(X64Reg::Rdx, X64Reg::Rax);
    cg.callLabel(rt.globalSet);
  }
  // `args()` reads the array built from the process arguments the prelude
  // handed `main`: `rdi` = argc, `rsi` = argv. `main` receives them from
  // `_start` (freestanding) or the C runtime (hosted), so the chunk reads its
  // own incoming registers before the first statement clobbers them.
  if (argsSlot >= 0) {
    cg.movFromMem(X64Reg::Rdi, kFileBase, localSlotOffset(rootRegisters, rootLocals));
    cg.movFromMem(X64Reg::Rsi, kFileBase, localSlotOffset(rootRegisters, rootLocals + 1));
    cg.movImm(X64Reg::Rdx, argsSlot);
    cg.callLabel(rt.buildArgs);
  }

  // Seed each builtin the program reads: build an `AotClosure` for its code and
  // store it into the global slot. A builtin has no captured cells, so the
  // closure is a plain code pointer with arity 0 (the runtime entry checks no
  // arity itself; `print`/`write`/`eprint` accept any count).
  std::vector<std::string> builtinOrder;
  builtinOrder.reserve(builtins.size());
  for (const auto& entry : builtins) builtinOrder.push_back(entry.first);
  std::sort(builtinOrder.begin(), builtinOrder.end());
  for (const std::string& name : builtinOrder) {
    auto slot = globals.slotOfName.find(name);
    if (slot == globals.slotOfName.end()) continue;
    const CodeGen::Label code = builtins.at(name);
    // A builtin is a native function in the hosted engine, so `repr` reads
    // `<native fn name>`; the display island carries exactly that text.
    StringConstant display{cg.newLabel(), "<native fn " + name + ">"};
    cg.leaRipLabel(X64Reg::Rdi, code);
    cg.movImm(X64Reg::Rsi, 0);  // arity
    cg.movImm(X64Reg::Rdx, 0);  // upvalueCount
    cg.leaRipLabel(X64Reg::Rcx, display.label);
    stringConstants.push_back(std::move(display));
    cg.callLabel(rt.closure);
    cg.movImm(X64Reg::Rdi, slot->second);
    cg.movReg(X64Reg::Rsi, X64Reg::Rax);
    // `oskel_closure` returns the Func value in rax:rdx, so rdx already holds the
    // payload that `oskel_global_set` expects.
    cg.callLabel(rt.globalSet);
  }
  // The scalar `extern "C"` thunks (PHASE 7f.5), seeded exactly like a builtin:
  // the thunk's code becomes an `AotClosure` in the symbol's global slot, so the
  // `SETGLOBAL` the declaration emits stores a real function over it and a call
  // dispatches through `oskel_call` into the marshalling body.
  for (const AotExternThunk& thunk : externThunks) {
    auto slot = globals.slotOfName.find(thunk.symbol);
    if (slot == globals.slotOfName.end()) continue;
    // An `extern "C"` binding is a native function too: the hosted engine
    // installs it through `makeNative`, so `repr` reads `<native fn symbol>`.
    StringConstant display{cg.newLabel(), "<native fn " + thunk.symbol + ">"};
    cg.leaRipLabel(X64Reg::Rdi, thunk.label);
    cg.movImm(X64Reg::Rsi, 0);  // arity: the thunk checks its own argc
    cg.movImm(X64Reg::Rdx, 0);  // upvalueCount
    cg.leaRipLabel(X64Reg::Rcx, display.label);
    stringConstants.push_back(std::move(display));
    cg.callLabel(rt.closure);
    cg.movImm(X64Reg::Rdi, slot->second);
    cg.movReg(X64Reg::Rsi, X64Reg::Rax);
    cg.callLabel(rt.globalSet);
  }
  {
    FrameInfo frame;
    frame.fileRegisters = rootRegisters;
    frame.fileLocals = rootLocals;
    frame.hasSelf = false;
    frame.callbackStateSlot = callbackStateSlot;
    frame.libraryState = library;
    frame.sourceLineSlot = sourceLineSlot;
    frame.sourceColSlot = sourceColSlot;
    frame.sourceTable = useSourceTable ? &sourceTable : nullptr;
    frame.capturedSlots = capturedLocalSlots(proto);
    std::vector<CodeGen::Label> labels;
    labels.reserve(proto.code.size() + 1);
    for (std::size_t i = 0; i < proto.code.size(); ++i) labels.push_back(cg.newLabel());
    labels.push_back(cg.newLabel());
    const std::unordered_set<std::size_t> checked =
        checkedGlobalReads(proto, globals, unsetCandidates);
    if (!checked.empty()) needsGlobalGetChecked = true;
    // `lastPublishedLine` is per function: the previous function's last line is
    // not what this frame published, so the first instruction always stores.
    int lastPublishedLine = 0;
    int lastPublishedCol = 0;
    const std::unordered_set<std::size_t> jumpTargets = jumpTargetIndices(proto);
    const std::vector<std::vector<SlotTy>> rootTypes = slotTypes(proto);
    const std::vector<int> rootFusedMembers = fusedMemberCalls(proto, jumpTargets);
    const std::vector<const Bytecode*> rootDirect =
        directCalls(proto, knownFunctions, functionWrites);
    const std::vector<PromotedLoop> rootPromoted = promotedLoops(proto, frame, jumpTargets);
    const oskel::native::RegisterPlan rootPlan = oskel::native::computeRegisterPlan(proto);
    const ProtoSlots rootSlots =
        buildProtoSlots(proto, rootPlan, rootPromoted, jumpTargets, rootDirect, true);
    std::unordered_set<std::size_t> rootSkipped;
    const std::unordered_map<std::size_t, ConcatStep> rootChains =
        concatChains(proto, jumpTargets, rootTypes, cg, rootSkipped);
    const FoldedConstants rootFolded =
        foldedConstants(proto, rootPlan, jumpTargets, chainedIndices(proto, rootChains));
    int carrySlot = -1;
    for (std::size_t i = 0; i < proto.code.size(); ++i) {
      const PromotedLoop* entering = promotedLoopEntering(rootPromoted, i);
      const PromotedLoop* leaving = promotedLoopLeaving(rootPromoted, i);
      // The load sits *before* the head label so the back edge skips it; the
      // publish sits *after* the exit label so every jump into it publishes.
      if (entering != nullptr) {
        emitPromotedLoad(cg, *entering, frame);
        if (!promotedStraightLine(proto, *entering) ||
            !emitPromotedRenamed(cg, proto, *entering, labels)) {
          emitPromotedLoop(cg, proto, *entering, labels, jumpTargets);
        }
        i = entering->end;
        carrySlot = -1;
        continue;
      }
      cg.bind(labels[i]);
      if (leaving != nullptr) {
        emitPromotedPublish(cg, *leaving, frame);
        carrySlot = -1;
      }
      const auto rootChainIt = rootChains.find(i);
      if (rootChainIt != rootChains.end()) {
        const ConcatStep& step = rootChainIt->second;
        ScopedSlots chainScope(&rootSlots, i);
        emitConcatStep(cg, proto, step, rt, [&](std::size_t k) {
          lowerInstruction(k, proto.code[k], proto, cg, labels, rt, globals, frame, protoEntry,
                           displayOf, stringConstants, checked, lastPublishedLine, lastPublishedCol,
                           jumpTargets.count(k) != 0, rootFusedMembers, rootDirect,
                           protoScalarEntry, rootTypes, carrySlot, rootSlots);
        });
        if (step.index + 1 == step.chain.adds.size()) {
          cg.bind(step.fallback);
          cg.addImm32(X64Reg::Rsp, concatWindowBytes(step.chain));
          for (std::size_t k = step.chain.replayFrom; k <= step.chain.adds.back(); ++k) {
            const Instruction& in = proto.code[k];
            if (std::find(step.chain.adds.begin(), step.chain.adds.end(), k) !=
                step.chain.adds.end()) {
              ScopedSlots addScope(&rootSlots, k);
              emitIntArith(cg, rt.arithValues, in.b, in.c, in.a, IntArith::Add,
                           static_cast<std::int64_t>(AotArithOp::Add), false);
            } else {
              lowerInstruction(k, in, proto, cg, labels, rt, globals, frame, protoEntry, displayOf,
                               stringConstants, checked, lastPublishedLine, lastPublishedCol,
                               jumpTargets.count(k) != 0, rootFusedMembers, rootDirect,
                               protoScalarEntry, rootTypes, carrySlot, rootSlots);
            }
          }
          cg.bind(step.done);
        }
        carrySlot = -1;
        continue;
      }
      if (rootSkipped.count(i) != 0) {
        carrySlot = -1;
        continue;
      }
      if (rootFolded.skip[i] != 0) {
        // The consumer takes the constant as an immediate; nothing reads the
        // slot afterwards, so the stores that would have filled it go too. The
        // carry survives: the skipped `LOADK` writes no register, so the pair a
        // previous `ADD` left in `rdi:rsi` is still the one the consumer reads.
        continue;
      }
      lowerInstruction(i, proto.code[i], proto, cg, labels, rt, globals, frame, protoEntry,
                       displayOf, stringConstants, checked, lastPublishedLine, lastPublishedCol,
                       jumpTargets.count(i) != 0, rootFusedMembers, rootDirect, protoScalarEntry,
                       rootTypes, carrySlot, rootSlots, rootFolded.operand[i]);
    }
    // Falling off the end of the root chunk is an implicit nil result.
    cg.bind(labels.back());
    cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(AotTag::Nil));
    cg.movImm(X64Reg::Rdx, 0);
    emitRootEpilogue(cg, frame.callbackStateSlot, frame.libraryState);
    unwind.push_back(
        {rootStart,
         cg.code().size(),
         static_cast<std::uint32_t>(frameBytes(rootRegisters, rootLocals + argSlots) + 8),
         16,
         true,
         {3, 12, 13, 14, 15},
         {2, 3, 4, 5, 6}});
  }

  // Every child proto: a function with the lowering's own convention
  // `AotValue entry(AotValue* args, long argc, AotClosure* self)`. It binds its
  // arguments from the caller's window into R0..R(n-1) and, past the last
  // statement, returns R0 (the compiler appends a `return nil`-style fallback,
  // so a body always ends in RETURN).
  for (const Bytecode* p : protos) {
    if (p == &proto) continue;
    if (reachable.count(p) == 0) {
      // The module body still creates this closure, but nothing can call it.
      // Keep the label bound to a tiny nil-returning body so `CLOSURE` and the
      // display/trace tables stay valid.
      cg.bind(protoEntry[p]);
      cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(AotTag::Nil));
      cg.xorReg(X64Reg::Rdx, X64Reg::Rdx);
      cg.retInsn();
      continue;
    }
    const Bytecode& fn = *p;
    if (useSourceTable) sourceTable.record(cg.offset(), 0, 0);
    const CodeGen::Label scalarBody = cg.newLabel();
    const auto scalarIt = protoScalarEntry.find(p);

    const auto sharedIt = sharedTableOf.find(p);
    const int sharedCacheSlot =
        sharedIt != sharedTableOf.end() ? sharedTables[sharedIt->second].cacheSlot : -1;
    const auto hiddenIt = unboundSelfSlots.find(p);
    const int unboundSelfSlot = hiddenIt != unboundSelfSlots.end() ? hiddenIt->second : -1;
    const int fnRegisters = fn.numRegisters > 0 ? fn.numRegisters : 1;
    const int fnLocals = (fn.numLocals > 0 ? fn.numLocals : 0) + (unboundSelfSlot >= 0 ? 1 : 0);
    const std::int64_t arenaMark =
        protoReleasesArena(fn) ? arenaMarkOffset(fnRegisters, fnLocals) : 0;
    const std::unordered_set<std::size_t> jumpTargets = jumpTargetIndices(fn);
    FrameInfo frame;
    frame.fileRegisters = fnRegisters;
    frame.fileLocals = fnLocals;
    frame.hasSelf = true;
    frame.writesSelf = !fn.upvalues.empty() && unboundSelfSlot < 0;
    frame.arenaMark = arenaMark;
    frame.sourceLineSlot = sourceLineSlot;
    frame.sourceColSlot = sourceColSlot;
    frame.sourceTable = useSourceTable ? &sourceTable : nullptr;
    frame.traceTopSlot = traceTopSlot;
    frame.traceRingSlot = traceRingSlot;
    frame.traceFramesSlot = traceFramesSlot;
    if (!debug.path.empty()) frame.traceName = traceNameOf.at(p);
    frame.sharedCacheSlot = sharedCacheSlot;
    frame.unboundSelfSlot = unboundSelfSlot;
    frame.capturedSlots = capturedLocalSlots(fn);
    if (unboundSelfSlot >= 0) {
      // A nested closure that captured the parent's `self` upvalue captures the
      // hidden local instead, so the local must live in a cell.
      for (const std::shared_ptr<Bytecode>& child : fn.children) {
        if (!child) continue;
        for (const UpvalDesc& desc : child->upvalues) {
          if (!desc.inParentLocal && desc.index == 0) frame.capturedSlots.insert(unboundSelfSlot);
        }
      }
    }
    const std::vector<PromotedLoop> promoted = promotedLoops(fn, frame, jumpTargets);
    const std::vector<const Bytecode*> fnDirect = directCalls(fn, knownFunctions, functionWrites);
    const oskel::native::RegisterPlan fnPlan = oskel::native::computeRegisterPlan(fn);
    const ProtoSlots fnSlots =
        buildProtoSlots(fn, fnPlan, promoted, jumpTargets, fnDirect, !promoted.empty());
    // A proto that promotes a loop or keeps a value in a callee-saved register
    // must preserve rbx/r12 for its caller: the root chunk pushes them at the
    // process boundary, a child function saves them in its own frame. Both
    // entries of the function share the body and the epilogue, so both prologues
    // reserve and fill the same slots.
    frame.savesLoopRegs = !promoted.empty() || fnSlots.any;

    if (scalarIt != protoScalarEntry.end()) {
      // The scalar entry: the arguments arrive in rdi, rsi, rdx, rcx, r8, r9 as
      // bare payloads, so each one becomes an `int` in its register slot. It
      // joins the ordinary path right where that one has finished binding its
      // arguments, so both share one body.
      cg.bind(scalarIt->second);
      const int scalarLocals = fn.numLocals > 0 ? fn.numLocals : 0;
      const std::int64_t scalarMark =
          protoReleasesArena(fn)
              ? arenaMarkOffset(fn.numRegisters > 0 ? fn.numRegisters : 1, scalarLocals)
              : 0;
      emitFunctionPrologue(cg, fn.numRegisters > 0 ? fn.numRegisters : 1, scalarLocals, scalarMark,
                           frame.savesLoopRegs);
      for (int i = 0; i < fn.numParams; ++i) {
        cg.movImmToMem(kFileBase, slotOffset(i), static_cast<std::int64_t>(AotTag::Int));
        cg.movToMem(kFileBase, slotOffset(i) + kSlotPayload, kScalarArgRegs[i]);
      }
      cg.jmp(scalarBody);
    }

    const std::size_t fnStart = cg.code().size();
    cg.bind(protoEntry[p]);
    emitFunctionPrologue(cg, fnRegisters, fnLocals, arenaMark, frame.savesLoopRegs);

    // Save the closure this frame was entered with (`self`, in rdx) just below
    // the locals. `GETUPVAL`/`SETUPVAL` and a nested `CLOSURE` read the captured
    // cells through it. `self` is the callee's payload, so it is never null for
    // a well-formed call.
    if (frame.writesSelf) {
      cg.movToMem(kFileBase, selfSlotOffset(fnRegisters, fnLocals), X64Reg::Rdx);
    }

    // The compiler does not check a user function's arity -- the hosted engine
    // does at run time -- so the prologue checks `argc` (rsi) against the
    // declared parameter count and reports the mismatch. A non-variadic
    // function needs an exact match; a variadic one accepts `numParams - 1` or
    // more (the last slot takes the packed extras, PHASE 7c.6).
    const int fixedParams = fn.numParams - (fn.variadic ? 1 : 0);
    {
      CodeGen::Label arityOk = cg.newLabel();
      if (fn.variadic) {
        cg.cmpImm32(X64Reg::Rsi, fixedParams);
        cg.jcc(Jcc::Ge, arityOk);
      } else {
        // An unbound method takes the receiver as one extra trailing argument;
        // the message still names the count the program wrote.
        const int expectedCount = fn.numParams + (unboundSelfSlot >= 0 ? 1 : 0);
        cg.cmpImm32(X64Reg::Rsi, expectedCount);
        cg.jcc(Jcc::Eq, arityOk);
      }
      // The message names the function and its expected count, both known here;
      // only the actual count is dynamic, and the runtime helper appends it
      // (`, got N`) exactly as the hosted engine words it.
      const std::string expected = std::to_string(fixedParams) +
                                   (fixedParams == 1 ? " argument" : " arguments") +
                                   (fn.variadic ? " or more" : "");
      StringConstant message{cg.newLabel(), fn.name + "() expects " + expected};
      cg.movReg(X64Reg::Rdx, X64Reg::Rsi);  // argc, before rsi is reloaded
      cg.leaRipLabel(X64Reg::Rdi, message.label);
      // The constant's label points at its `AotString` header; the bytes start
      // after the 8-byte length.
      cg.addImm32(X64Reg::Rdi, static_cast<std::int32_t>(kAotStringHeaderSize));
      cg.movImm(X64Reg::Rsi, static_cast<std::int64_t>(message.bytes.size()));
      stringConstants.push_back(std::move(message));
      cg.callLabel(rt.arityFail);
      cg.bind(arityOk);
    }

    // A shared class method table is built once: the first construction fills
    // the hidden cache, every later one returns it without allocating.
    if (sharedCacheSlot >= 0) {
      CodeGen::Label build = cg.newLabel();
      cg.movFromMem(X64Reg::Rax, kAotGlobalBase, kSlotSize * sharedCacheSlot);
      cg.cmpImm32(X64Reg::Rax, static_cast<std::int32_t>(AotTag::Unset));
      cg.jcc(Jcc::Eq, build);
      cg.movFromMem(X64Reg::Rdx, kAotGlobalBase, kSlotSize * sharedCacheSlot + kSlotPayload);
      cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(AotTag::Map));
      emitFunctionEpilogue(cg, arenaMark, fnRegisters, fnLocals, frame.savesLoopRegs,
                           frame.sourceTable != nullptr ? -1 : frame.traceTopSlot);
      cg.bind(build);
    }

    // Copy the fixed arguments into the register file. `args` points at the
    // caller's R[a+1]; the file grows *down*, so consecutive registers sit 16
    // bytes *below* each other, and args[i] is at `args - 16*i`. Copying rather
    // than aliasing keeps the callee's writes out of the caller's registers.
    for (int i = 0; i < fixedParams; ++i) {
      const std::int64_t off = -kSlotSize * i;
      cg.movFromMem(X64Reg::Rax, X64Reg::Rdi, off);
      cg.movFromMem(X64Reg::Rdx, X64Reg::Rdi, off + kSlotPayload);
      storeValue(cg, i, X64Reg::Rax, X64Reg::Rdx);
    }

    // An unbound method body receives its receiver as the trailing argument the
    // call appended, and keeps it in the hidden local slot the body's `self`
    // reads resolve to. A nested closure that captures `self` needs a cell, so
    // the slot goes through `cellNew` exactly like a declared captured local.
    if (unboundSelfSlot >= 0) {
      const std::int64_t off = -kSlotSize * fn.numParams;
      const std::int64_t slot = localSlotOffset(fnRegisters, unboundSelfSlot);
      cg.movFromMem(X64Reg::Rax, X64Reg::Rdi, off);
      cg.movFromMem(X64Reg::Rdx, X64Reg::Rdi, off + kSlotPayload);
      if (frame.capturedSlots.count(unboundSelfSlot) != 0) {
        cg.movReg(X64Reg::Rdi, X64Reg::Rax);
        cg.movReg(X64Reg::Rsi, X64Reg::Rdx);
        cg.callLabel(rt.cellNew);
        cg.movToMem(kFileBase, slot, X64Reg::Rax);
      } else {
        cg.movToMem(kFileBase, slot, X64Reg::Rax);
        cg.movToMem(kFileBase, slot + kSlotPayload, X64Reg::Rdx);
      }
    }

    // A variadic function packs its extras into an array and binds it to the
    // last parameter slot. `rdi`/`rsi` still hold `args`/`argc` (the copy loop
    // only read them), so the first extra is `args - 16 * fixedParams` and there
    // are `argc - fixedParams` of them.
    if (fn.variadic) {
      cg.subRegImm32(X64Reg::Rdi, static_cast<std::int32_t>(kSlotSize * fixedParams));
      cg.subRegImm32(X64Reg::Rsi, fixedParams);
      cg.callLabel(rt.packRest);
      storeValue(cg, fixedParams, X64Reg::Rax, X64Reg::Rdx);
    }

    cg.bind(scalarBody);
    emitTracePush(cg, frame);

    std::vector<CodeGen::Label> labels;
    labels.reserve(fn.code.size() + 1);
    for (std::size_t i = 0; i < fn.code.size(); ++i) labels.push_back(cg.newLabel());
    labels.push_back(cg.newLabel());
    const std::unordered_set<std::size_t> checked =
        checkedGlobalReads(fn, globals, unsetCandidates);
    if (!checked.empty()) needsGlobalGetChecked = true;
    int lastPublishedLine = 0;
    int lastPublishedCol = 0;
    const std::vector<std::vector<SlotTy>> fnTypes = slotTypes(fn);
    std::unordered_set<std::size_t> fnSkipped;
    const std::unordered_map<std::size_t, ConcatStep> fnChains =
        concatChains(fn, jumpTargets, fnTypes, cg, fnSkipped);
    const FoldedConstants fnFolded =
        foldedConstants(fn, fnPlan, jumpTargets, chainedIndices(fn, fnChains));
    const std::vector<int> fnFusedMembers = fusedMemberCalls(fn, jumpTargets);
    int carrySlot = -1;
    for (std::size_t i = 0; i < fn.code.size(); ++i) {
      const PromotedLoop* entering = promotedLoopEntering(promoted, i);
      const PromotedLoop* leaving = promotedLoopLeaving(promoted, i);
      if (entering != nullptr) {
        emitPromotedLoad(cg, *entering, frame);
        if (!promotedStraightLine(fn, *entering) ||
            !emitPromotedRenamed(cg, fn, *entering, labels)) {
          emitPromotedLoop(cg, fn, *entering, labels, jumpTargets);
        }
        i = entering->end;
        carrySlot = -1;
        continue;
      }
      cg.bind(labels[i]);
      if (leaving != nullptr) {
        emitPromotedPublish(cg, *leaving, frame);
        carrySlot = -1;
      }
      const auto chainIt = fnChains.find(i);
      if (chainIt != fnChains.end()) {
        const ConcatStep& step = chainIt->second;
        ScopedSlots chainScope(&fnSlots, i);
        emitConcatStep(cg, fn, step, rt, [&](std::size_t k) {
          lowerInstruction(k, fn.code[k], fn, cg, labels, rt, globals, frame, protoEntry, displayOf,
                           stringConstants, checked, lastPublishedLine, lastPublishedCol,
                           jumpTargets.count(k) != 0, fnFusedMembers, fnDirect, protoScalarEntry,
                           fnTypes, carrySlot, fnSlots);
        });
        if (step.index + 1 == step.chain.adds.size()) {
          // The fused path never wrote the accumulator, so re-running the range
          // rebuilds exactly what the unfused code would have produced. The
          // instructions between the `ADD`s are pure, so repeating them is free.
          cg.bind(step.fallback);
          cg.addImm32(X64Reg::Rsp, concatWindowBytes(step.chain));
          for (std::size_t k = step.chain.replayFrom; k <= step.chain.adds.back(); ++k) {
            const Instruction& in = fn.code[k];
            if (std::find(step.chain.adds.begin(), step.chain.adds.end(), k) !=
                step.chain.adds.end()) {
              ScopedSlots addScope(&fnSlots, k);
              emitIntArith(cg, rt.arithValues, in.b, in.c, in.a, IntArith::Add,
                           static_cast<std::int64_t>(AotArithOp::Add), false);
            } else {
              lowerInstruction(k, in, fn, cg, labels, rt, globals, frame, protoEntry, displayOf,
                               stringConstants, checked, lastPublishedLine, lastPublishedCol,
                               jumpTargets.count(k) != 0, fnFusedMembers, fnDirect,
                               protoScalarEntry, fnTypes, carrySlot, fnSlots);
            }
          }
          cg.bind(step.done);
        }
        carrySlot = -1;
        continue;
      }
      if (fnSkipped.count(i) != 0) {
        carrySlot = -1;
        continue;
      }
      if (fnFolded.skip[i] != 0) {
        continue;  // the carry survives, see the root chunk
      }
      lowerInstruction(i, fn.code[i], fn, cg, labels, rt, globals, frame, protoEntry, displayOf,
                       stringConstants, checked, lastPublishedLine, lastPublishedCol,
                       jumpTargets.count(i) != 0, fnFusedMembers, fnDirect, protoScalarEntry,
                       fnTypes, carrySlot, fnSlots, fnFolded.operand[i]);
    }
    // Falling off the end of a function body is an implicit `return nil`.
    cg.bind(labels.back());
    cg.movImm(X64Reg::Rax, static_cast<std::int64_t>(AotTag::Nil));
    cg.movImm(X64Reg::Rdx, 0);
    emitFunctionEpilogue(cg, arenaMark, fnRegisters, fnLocals, frame.savesLoopRegs,
                         frame.sourceTable != nullptr ? -1 : frame.traceTopSlot);
    unwind.push_back(
        {fnStart,
         cg.code().size(),
         static_cast<std::uint32_t>(frameBytes(
             fnRegisters, fnLocals + (arenaMark != 0 ? 2 : 1) + (frame.savesLoopRegs ? 2 : 0))),
         11,
         false,
         {},
         {}});
    if (useSourceTable) traceRanges.push_back({fnStart, cg.code().size(), fn.name});
  }

  // `main`: run the chunk and return 0, so the process exit code is a clean
  // "success" and does not leak whatever value R0 happens to hold. `_start`
  // (emitted by `emitFreestandingRuntime`) calls this and exits with its
  // result. The frame keeps rsp 16-byte aligned at the `call` into the chunk,
  // which the System V ABI requires (a callee sees rsp % 16 == 8 at entry).
  if (library) {
    // `void oskel_module_init(void)`: run the module body once. The chunk
    // publishes the program state into the static block on its way out, so the
    // block's global-base word doubles as the "already ran" flag: every export
    // calls this first, and a C caller may call it itself to warm the library
    // up (or to surface an error before the first real call).
    const std::size_t initStart = cg.code().size();
    CodeGen::Label ready = cg.newLabel();
    cg.bind(moduleInit);
    cg.push(X64Reg::Rbp);
    cg.movReg(X64Reg::Rbp, X64Reg::Rsp);
    cg.leaRipData(X64Reg::R10, 0);
    cg.movFromMem(X64Reg::R11, X64Reg::R10, 16);
    cg.testReg(X64Reg::R11);
    cg.jcc(Jcc::Ne, ready);
    // A library has no command line: `args()` is empty rather than a stale
    // argc/argv pair inherited from whoever linked the object.
    cg.xorReg(X64Reg::Rdi, X64Reg::Rdi);
    cg.xorReg(X64Reg::Rsi, X64Reg::Rsi);
    cg.callLabel(chunkEntry);
    cg.bind(ready);
    cg.leaveInsn();
    cg.retInsn();
    unwind.push_back({initStart, cg.code().size(), 0, 4, false, {}, {}});
    cg.exportSymbol("oskel_module_init", initStart);
  } else {
    const std::size_t mainStart = cg.code().size();
    cg.bind(mainEntry);
    cg.push(X64Reg::Rbp);
    cg.movReg(X64Reg::Rbp, X64Reg::Rsp);
    // `rdi`/`rsi` are still the `(argc, argv)` the process entry handed this
    // function -- `_start` on Linux, the C runtime in the hosted mode -- and the
    // chunk reads them to build `args()`. `push rbp`/`mov rbp, rsp` touch
    // neither, so they reach the chunk intact. A Windows hosted `main` receives
    // them in the Microsoft x64 registers instead, so they are moved to the
    // lowering's own pair before the chunk sees them. On freestanding Windows
    // and bare metal the entry passes nothing and `args` is not seeded there.
    if (mode == LinkMode::Hosted && target.os == Os::Windows) {
      cg.movReg(X64Reg::Rdi, X64Reg::Rcx);
      cg.movReg(X64Reg::Rsi, X64Reg::Rdx);
    }
    cg.callLabel(chunkEntry);
    cg.xorReg(X64Reg::Rax, X64Reg::Rax);
    cg.leaveInsn();
    cg.retInsn();
    // The `main` wrapper has no `sub rsp`; its prologue is `push rbp; mov rbp, rsp`.
    unwind.push_back({mainStart, cg.code().size(), 0, 4, false, {}, {}});
  }

  // The entry prelude reaches the system, and that is the one place the
  // targets and the link mode differ. Freestanding Linux goes through syscalls,
  // Windows through kernel32 with the Microsoft x64 ABI, and bare metal through
  // the serial port and `hlt`; the hosted mode (PHASE 7f.4) instead exports the
  // program entry as the C `main` and reaches the system through libc, leaving
  // its undefined symbols for the object emitter and the linker. Everything
  // else -- the lowering and the embedded runtime -- is the same machine code
  // for every combination. The prelude binds the `entry` handles the runtime
  // already references (write/exit/init_arena).
  std::uint64_t startOffset = bareMetalEntry;
  if (mode == LinkMode::Hosted && target.os == Os::Windows) {
    startOffset = emitWindowsHostedRuntime(cg, entry, mainEntry, !library, waitSockets);
  } else if (mode == LinkMode::Hosted) {
    startOffset = emitHostedRuntime(cg, entry, mainEntry, target.os == Os::MacOs, !library);
  } else if (target.os == Os::Windows) {
    startOffset = emitWindowsRuntime(cg, entry, mainEntry);
  } else if (target.os == Os::Freestanding) {
    emitBareMetalRuntime(cg, entry);
  } else {
    startOffset = emitFreestandingRuntime(cg, entry, mainEntry);
  }
  // The line reader `input()` calls is the same code everywhere; only where it
  // takes its bytes differs. Bare metal already bound `read` to the keyboard.
  if (hasInput && target.os != Os::Freestanding) {
    emitLineReader(cg, entry.read, entry.readFd,
                   target.os == Os::Windows && mode == LinkMode::Freestanding
                       ? StdinSource::WindowsHandle
                       : StdinSource::FileDescriptor);
  }
  AotRuntimeExtras extras;
  // The loader bodies are emitted only when the program reads one of the two
  // names, so a program that does not keeps its byte-for-byte image.
  extras.dynamicLoader =
      mode == LinkMode::Hosted && (unassignedRead("dlopen") || unassignedRead("dlsym"));
  // `cfn` needs a body wherever the program reads it: with no literal prototype
  // in the image every call must fail at run time, not leave the label unbound.
  extras.hasCfn = hasCfn;
  extras.cfnSignatures = cfnSignatures;
  extras.clockOriginSlot = clockOriginSlot;
  extras.argsSlot = argsSlot;
  extras.hasArgv = hasArgv;
  extras.hasFiles = hasFiles;
  extras.callbackStateSlot = callbackStateSlot;
  extras.abi = target.abi;
  extras.os = target.os;
  extras.platformName = osName(target.os);
  extras.archName = archName(target.arch);
  extras.needsGlobalGetChecked = needsGlobalGetChecked;
  extras.sourcePath = debug.path.empty() ? nullptr : debug.path.c_str();
  extras.sourceText = debug.text.empty() ? nullptr : debug.text.c_str();
  extras.sourceLength = debug.text.size();
  extras.sourceLineSlot = sourceLineSlot;
  extras.sourceColSlot = sourceColSlot;
  extras.traceTopSlot = traceTopSlot;
  extras.traceRingSlot = traceRingSlot;
  extras.traceFramesSlot = traceFramesSlot;
  extras.threads = needsThreadRuntime;
  extras.mutexTableSlot = mutexTableSlot;
  extras.gcStateSlot = gcStateSlot;
  extras.channelTableSlot = channelTableSlot;
  for (const Bytecode* p : protos) {
    if (reachable.count(p) == 0) continue;
    extras.usedMethods.insert(p->usedMethods.begin(), p->usedMethods.end());
    for (const Instruction& ins : p->code) {
      if (ins.op == OpCode::POW) extras.needsPow = true;
      if (ins.op != OpCode::GETGLOBAL || ins.b < 0 ||
          static_cast<std::size_t>(ins.b) >= p->constants.size()) {
        continue;
      }
      const Value& name = p->constants[static_cast<std::size_t>(ins.b)];
      if (name.isStr() && builtins.count(name.asStr()) != 0) {
        extras.usedBuiltins.insert(name.asStr());
      }
    }
  }

  std::vector<std::uint8_t> traceRangeBytes;
  std::vector<std::uint8_t> traceNameBytes;
  if (useSourceTable) {
    for (const TraceRange& range : traceRanges) {
      while (traceNameBytes.size() % alignof(std::uint64_t) != 0) traceNameBytes.push_back(0);
      const std::uint32_t start = static_cast<std::uint32_t>(range.start - chunkOffset);
      const std::uint32_t end = static_cast<std::uint32_t>(range.end - chunkOffset);
      const std::uint32_t nameOffset = static_cast<std::uint32_t>(traceNameBytes.size());
      for (std::uint32_t word : {start, end, nameOffset}) {
        for (int i = 0; i < 4; ++i) {
          traceRangeBytes.push_back(static_cast<std::uint8_t>((word >> (8 * i)) & 0xFF));
        }
      }
      const std::uint64_t length = range.name.size();
      for (int i = 0; i < 8; ++i) {
        traceNameBytes.push_back(static_cast<std::uint8_t>((length >> (8 * i)) & 0xFF));
      }
      traceNameBytes.insert(traceNameBytes.end(), range.name.begin(), range.name.end());
    }
    extras.traceRanges = traceRangeBytes.empty() ? nullptr : traceRangeBytes.data();
    extras.traceRangeSize = traceRangeBytes.size();
    extras.traceRangeCount = traceRanges.size();
    extras.traceNames = traceNameBytes.empty() ? nullptr : traceNameBytes.data();
    extras.traceNameSize = traceNameBytes.size();
  }
  std::vector<std::uint8_t> sourceTableBytes;
  if (useSourceTable) {
    sourceTableBytes = sourceTable.bytes();
    extras.sourceTable = sourceTableBytes.data();
    extras.sourceTableSize = sourceTableBytes.size();
    extras.sourceTableEntries = sourceTable.entries.size();
    extras.sourceTableEncoding = sourceTable.encoding;
    extras.sourceStackTopSlot = sourceStackTopSlot;
    extras.sourceCodeBase = chunkEntry;
    extras.sourceProgramBytes = cg.offset() - static_cast<std::size_t>(chunkOffset);
  }
  setRuntimeUnwind(&unwind);
  emitAotRuntime(cg, rt, entry, externThunks.empty() ? nullptr : &externThunks,
                 mode == LinkMode::Hosted, hasInput, target.os == Os::Freestanding, randomStateSlot,
                 pcallHandlerSlot, extras, &callbackSignatures, pcallKeySlot, dtoaSlot);
  setRuntimeUnwind(nullptr);
  // The `asm fn` bodies are local functions called by their thunks. They are
  // emitted after the runtime so no path falls into them; their labels are
  // forward references from the thunks and are patched by `finalize`.
  for (const auto& entry : asmBodies) {
    cg.bind(entry.first);
    native_asm::emitAsmFunction(cg, *entry.second, target.abi);
  }
  // A library's export symbols are bound by the bodies emitted above, so they
  // are exported once every label is known. The module initializer was exported
  // with its body.
  for (const auto& [name, label] : libraryExports) {
    cg.exportSymbol(name, cg.labelOffset(label));
  }
  // String constants last: their bytes are addressed by `lea` from the code
  // above, and no path falls through into them.
  for (const Bytecode* child : protos) {
    if (child == &proto) continue;
    StringConstant display{displayOf.at(child), "<fn " + child->name + ">"};
    stringConstants.push_back(std::move(display));
  }
  // `traceNameOf` is an unordered map, so walk `protos` for a deterministic
  // constant order (a map walk would make two identical builds differ).
  if (!useSourceTable) {
    for (const Bytecode* child : protos) {
      if (child == &proto) continue;
      const auto it = traceNameOf.find(child);
      if (it == traceNameOf.end()) continue;
      StringConstant name{it->second, child->name};
      stringConstants.push_back(std::move(name));
    }
  }
  emitStringConstants(cg, stringConstants);

  cg.finalize();

  LoweredChunk result;
  result.code = cg.code();
  result.programEntry = chunkOffset;
  result.processEntry = startOffset;
  // The hosted mode carries the references the linker must resolve; the
  // freestanding modes never create one, so both vectors stay empty and the
  // image is closed without a linker.
  result.externals = cg.externalRefs();
  result.exports = cg.exportedSymbols();
  result.functions = std::move(unwind);
  // A library keeps its program state between C calls in a static block the
  // object places in `.data`; every other build leaves the section out, so its
  // image stays byte for byte what it was.
  if (library) result.data.assign(static_cast<std::size_t>(kLibraryStateSize), 0);
  return result;
}
