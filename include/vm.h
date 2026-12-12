#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "bytecode.h"
#include "core/value.h"
#include "jit/jit.h"
#include "runtime/builtins.h"
#include "runtime/runtime.h"

// Register-based virtual machine (PHASE 3-6).
//
// Executes the bytecode produced by the compiler. All registers and global
// variables are `Value`; there are no per-type arrays. Arithmetic and every
// other value operation go through `ops.h`, the same code the AST interpreter
// uses, so both engines agree by construction.
//
// Globals persist across `run()` calls (useful for a REPL); registers and
// locals are reset at the start of every execution.
//
// The standard library is not registered automatically: the CLI calls
// `registerBuiltins(vm)` explicitly, which keeps the VM linkable without the
// AST interpreter (the bytecode test suites need only the compiler and VM).
struct VMShared;
class ThreadManager;

class VM : public Runtime {
 public:
  VM();
  explicit VM(Platform& platform);
  ~VM() override;

  // A worker VM shares this VM's globals and heap but owns its registers,
  // frames and debug stack. The thread manager is shared too, so a worker can
  // start another worker.
  std::shared_ptr<VM> fork();

  // Runs the bytecode from the first instruction until HALT or the end.
  // Returns the value produced by a root-level RETURN (used by the REPL for
  // expression chunks); a program that ends with HALT returns nil.
  // Throws `RuntimeError` if the bytecode attempts an invalid operation.
  Value run(const Bytecode& bytecode);

  // Returns the value of a global, or nullptr if it does not exist.
  const Value* findGlobal(const std::string& name) const;

  // All globals, used by the REPL's `:vars` command. The map is owned by the
  // shared runtime and must not outlive it. The REPL is single-threaded; a
  // worker that mutates a global while this reference is held is a data race.
  const std::unordered_map<std::string, Value>& globals() const;

  // Forgets every global. The caller re-registers the standard library when
  // it wants to keep it (the REPL's `:clear`).
  void clearGlobals();

  // Number of registers reserved by the last execution.
  int registerCount() const { return static_cast<int>(registers_.size()); }

  // Number of local cells reserved by the last execution.
  int localCount() const { return static_cast<int>(locals_.size()); }

  // Enables or disables the JIT. Off by default: the development engine turns
  // it on (`oskel`, `-e`, the REPL) and `oskelc` never does, because the AOT
  // product must not carry a JIT (DEVELOPMENT.md §6). While enabled, a call to a
  // proto the JIT accepts runs the compiled code; every other call is
  // interpreted exactly as before, so results never change.
  void setJitEnabled(bool enabled) { jitEnabled_ = enabled; }
  bool jitEnabled() const { return jitEnabled_; }
  // Number of protos compiled so far (0 when the JIT is disabled).
  std::size_t jitCompiledCount() const { return jit_.compiledCount(); }

  // Number of "did you mean" namespace walks. The hint cache is otherwise
  // transparent; this is the hook the tests use to prove a repeat is answered
  // without walking the globals again.
  std::size_t hintWalkCount() const { return hintWalks_; }

  // State of the nested-call scratch cells. A call hands its result back
  // through one of them, so the cell must be empty once the call returned and
  // the vector must not keep the slots of calls that already finished; the
  // tests use both accessors to pin that.
  std::size_t scratchCellCount() const { return scratchCells_.size(); }
  Value scratchCellValue(std::size_t depth) const {
    return depth < scratchCells_.size() && scratchCells_[depth] ? scratchCells_[depth]->value
                                                                : Value();
  }

  Value call(const Value& callee, std::vector<Value> args, int line, int col) override;
  void defineGlobal(const std::string& name, Value value, bool isImmutable = false) override;

  std::int64_t threadStart(const Value& callee, std::vector<Value> args) override;
  Value threadJoin(std::int64_t id) override;
  bool threadIsAlive(std::int64_t id) override;
  void threadYield() override;
  void threadSleep(std::int64_t ms) override;
  std::int64_t threadCurrentId() override;
  std::int64_t mutexCreate() override;
  void mutexLock(std::int64_t id) override;
  void mutexUnlock(std::int64_t id) override;
  std::int64_t channelCreate(std::int64_t capacity) override;
  void channelSend(std::int64_t id, Value value) override;
  Value channelReceive(std::int64_t id) override;
  void channelClose(std::int64_t id) override;

  [[noreturn]] void raise(const std::string& message, int line, int col) const override;

  Value indexGet(const Value& object, const Value& index, int line, int col) override;
  void indexSet(const Value& object, const Value& index, Value value, int line, int col) override;
  Value memberGet(const Value& object, const std::string& name, int line, int col) override;
  void memberSet(const Value& object, const std::string& name, Value value, int line, int col) override;
  Value binary(Tok op, const Value& left, const Value& right, int line, int col) override;
  bool lessThan(const Value& left, const Value& right, int line, int col) override;

 private:
  VM(Platform& platform, std::shared_ptr<VMShared> shared, std::shared_ptr<ThreadManager> threads);

  static constexpr std::size_t kNoResult = static_cast<std::size_t>(-1);

  // One activation record. Registers and local cells live in two stacks shared
  // by every live frame; `regBase`/`localBase` are the frame's windows in them.
  // `resultReg` is the absolute register that receives the return value, or
  // kNoResult for the root chunk and for calls started outside `run()`.
  struct CallFrame {
    std::shared_ptr<const Bytecode> proto;
    std::size_t pc = 0;
    // Absolute slot in `scratchCells_` receiving the return value when
    // `resultReg` is kNoResult, or kNoResult for frames without a scratch
    // destination (the root chunk).
    std::size_t resultScratch = kNoResult;
    std::size_t resultReg = kNoResult;
    std::size_t regBase = 0;
    std::size_t localBase = 0;
    // Captured cells of the running closure (PHASE 6b). Empty for the root
    // chunk and for plain calls without a closure object.
    std::vector<CellPtr> upvalues;
  };

  // Registers of every live frame, one window per frame, in call order.
  std::vector<Value> registers_;
  std::vector<CallFrame> frames_;
  std::vector<CellPtr> locals_;
  // Local cells a finished frame left behind, ready for the next call. A cell
  // no closure captured has the local stack as its only owner, so reusing it
  // removes one allocation (and one GC registration) per parameter and local
  // of every interpreted call.
  std::vector<CellPtr> cellPool_;
  // Dedicated per-call return cells for the kNoResult protocol (PHASE 6b fix).
  // The scratch used to live one slot below the callee's local window inside
  // `locals_`, where a nested call could overwrite it while its own frame was
  // still running. A separate vector indexed by frame removes that structural
  // collision entirely: the cell cannot be clobbered and survives the shrinking
  // of the shared local windows.
  std::vector<CellPtr> scratchCells_;
  // Clears the cell that carried this call's result and drops the slots of the
  // calls that already returned below it. This level's cell stays so a sibling
  // call at the same depth reuses it; the value it held must not outlive the
  // call that read it.
  void releaseScratchFrom(std::size_t depth);
  // One reusable argument vector per native call depth (BACKLOG §1 #4).
  std::deque<std::vector<Value>> nativeArgs_;
  std::size_t nativeDepth_ = 0;
  std::shared_ptr<VMShared> shared_;
  std::shared_ptr<ThreadManager> threads_;

  // Development-engine JIT (slice 1). Disabled unless the CLI turns it on, so
  // the interpreter path is unchanged when it is off.
  Jit jit_;
  // Values of the module-level globals the body being called reads, in the
  // order `JitFunction::globalNames` asks for. Refilled per JIT call; a compiled
  // body makes no call, so one buffer serves every depth.
  std::vector<Value> jitGlobals_;
  bool jitEnabled_ = false;

  // Calls that re-enter the VM through C++ (pcall, a sort comparator, an FFI
  // callback) consume the host stack. Interpreted calls use heap frames and
  // the higher `Runtime::maxDepth`; this separate guard keeps host re-entry
  // from overflowing the C++ stack.
  static constexpr int kMaxHostCallDepth = 1000;
  int hostCallDepth_ = 0;

  // Returns the compiled function for `proto` when the JIT is enabled and
  // accepts it, or nullptr to interpret. The arguments must have the tags the
  // proto declares and the arity must match, because the native code reads
  // those slots only. A body that reads module-level globals has their live
  // values staged in `jitGlobals_` here, and a global whose tag no longer
  // matches the kind the body was compiled for makes this return nullptr, so
  // the interpreter (which reads the name properly) runs instead.
  JitFunction* jitFor(const std::shared_ptr<const Bytecode>& proto, const Value* args,
                      std::size_t argc, const Bytecode* chunk);

  // The root proto of the running chunk, or null when no frame is active. The
  // JIT reads its writes to decide what kind a module-level global holds.
  const Bytecode* rootChunk() const;

  // Binds a trap for every `asm fn` in the proto tree (PHASE 13). The VM has
  // no x86-64 execution path, so a call reports that the function needs a
  // native build instead of failing with an undefined global. An unused
  // declaration is harmless: it binds the trap and nothing calls it.
  void installAsmTraps(const Bytecode& proto);
  // Marks every `$class$methods$Name` builder whose table can be shared and
  // sizes `sharedMethodTables_` (PHASE 6.8). The first call to such a builder
  // fills its slot; every later construction of the class reuses the table.
  void prepareSharedMethodTables(const Bytecode& proto);

  // Returns the dotted path to `name` when it exists as a member of a visible
  // global table, or "" when it does not. A forgotten namespace root is a
  // common mistake (`import std.math;` binds `std.math`, not `math`), so a
  // failed global read reports `std.math` instead of a bare "undefined
  // variable". Only globals that are maps are searched, hidden globals
  // (`$module$...`) are skipped, and a table that contains itself terminates.
  std::string namespaceHint(const std::string& name) const;

  // The hint depends on the whole globals table, so its answer is cached per
  // queried name and dropped when `VMShared::globalsGeneration` moves. A
  // repeated typo in a loop or a REPL then costs a hash lookup instead of a
  // walk over every namespace.
  mutable std::unordered_map<std::string, std::string> hintCache_;
  mutable std::uint64_t hintCacheGeneration_ = 0;
  mutable std::size_t hintWalks_ = 0;
  static constexpr std::size_t kMaxHintCacheEntries = 256;

  Value& getReg(int index) {
    if (frames_.empty()) regFail(index);
    const std::size_t absolute = frames_.back().regBase + static_cast<std::size_t>(index);
    if (index < 0 || absolute >= registers_.size()) regFail(index);
    return registers_[absolute];
  }
  void setReg(int index, Value value) { getReg(index) = std::move(value); }
  CellPtr& localAt(int index) {
    if (frames_.empty()) localFail(index);
    const std::size_t absolute = frames_.back().localBase + static_cast<std::size_t>(index);
    if (index < 0 || absolute >= locals_.size()) localFail(index);
    return locals_[absolute];
  }

  // The out-of-range and out-of-frame failures live outside the accessors so
  // they inline to a load and a compare: building the message (a virtual
  // `fail` plus `std::to_string`) is what made every register access a call.
  // They never return -- `fail` throws -- and only a malformed chunk or a
  // compiler bug reaches them.
  [[noreturn]] void regFail(int index);
  [[noreturn]] void localFail(int index);

  // Moves the uniquely-owned cells of `locals_[base..]` into `cellPool_`; a
  // cell a closure captured stays with the closure.
  void recycleLocalsFrom(std::size_t base);

  // Bound builtin methods the compiler marks as a call callee, keyed by
  // receiver identity and member name. Binding allocates a Function, so
  // `xs.push(i)` in a loop would allocate per call; the cache turns the
  // repeated access into a lookup. A member read as a value is not marked and
  // still binds a fresh closure, which keeps `xs.push == xs.push` false.
  struct BoundMethod {
    // The receiver is held strongly: it is what the identity below points at,
    // and a string's bound method copies the text instead of owning the string.
    Value receiver;
    const void* identity = nullptr;
    std::string name;
    Value method;
  };
  static constexpr std::size_t kBoundMethodSlots = 32;
  std::vector<BoundMethod> boundMethods_;
  // The previous hit, checked before the table: a loop over one receiver asks
  // for the same method on every turn.
  Value lastBoundReceiver_;
  const void* lastBoundIdentity_ = nullptr;
  std::string lastBoundName_;
  Value lastBoundMethod_;
  // Fills `out` with the bound method for `receiver.name` and returns true, or
  // returns false when the member is not a builtin method of that receiver.
  bool boundMethodFor(const Value& receiver, const std::string& name, Value& out);
  void invalidateBoundMethods() override {
    boundMethods_.clear();
    lastBoundIdentity_ = nullptr;
    lastBoundName_.clear();
    lastBoundMethod_ = Value();
  }
  // Drops the namespace-hint cache only once a hint has been asked for: a
  // program that never hits an undefined global pays one relaxed load per map
  // write, and the index is only built by the diagnostic that needs it.
  void noteMapMutation() override;
  // One shared class method table per builder, indexed by `sharedMethodSlot`.
  std::vector<MapPtr> sharedMethodTables_;

  // Runs until HALT or until a RETURN drops below `stopDepth`; the latter
  // returns the value produced by the frame that crossed the boundary.
  Value runFrames(std::size_t stopDepth);

  // Pops every frame still at or above `stopDepth`, shrinking the shared
  // register and local windows and the debug stack and `depth` with each one.
  // Shared by `call`'s exception unwind and `run`'s post-`fail` reset, so the
  // two cannot drift apart. Leaves the scratch slots alone: an outer nested
  // call still reads its own cell after the frame is popped.
  void unwindFramesTo(std::size_t stopDepth);

  // Pushes the frame for a bytecode function, copying its arguments into the
  // new window. Throws on arity, depth or a function without a proto.
  void pushOskelFrame(FuncPtr function, const std::vector<Value>& args, std::size_t resultReg,
                      int line, int col);

  // The same over the caller's register window `R[argBase .. argBase + argc)`,
  // which `CALL` passes instead of building a temporary vector per call. The
  // window is read after the new frame is reserved, so the two never overlap.
  void pushOskelFrameFromWindow(FuncPtr function, std::size_t argBase, int argc,
                                std::size_t resultReg, int line, int col);

  // Shared body of the two above: `argAt(i)` yields argument `i`.
  template <typename ArgAt>
  void pushFrameImpl(FuncPtr function, std::size_t argCount, ArgAt argAt, std::size_t resultReg,
                     int line, int col);

  // Calls a native with a vector the caller already owns.
  Value callNative(Function& fn, std::vector<Value> args, int line, int col);

  // Calls a native over `args`, which this call borrows and clears on the way
  // out. `CALL` fills the depth's own slot (`nativeArgsSlot`) instead of
  // building a vector per call, so a builtin in a loop allocates nothing.
  Value callNativeAt(Function& fn, std::vector<Value>& args, int line, int col);

  // The argument vector of the native call in progress at this depth. A native
  // that re-enters the VM (`map`, `filter`, a comparator) runs one level deeper
  // and takes the next slot, so the vector its caller is reading is never the
  // one the nested call fills. A deque keeps every slot's address stable as the
  // depth grows, which a vector of vectors would not.
  std::vector<Value>& nativeArgsSlot();

  // Resolves every `extern "C"` symbol in `proto` and its children and binds
  // each to a marshalling native, before the proto runs. A symbol the platform
  // cannot resolve is a clear runtime error, so a program never calls a wild
  // address. Idempotent: a REPL entry that re-runs a proto re-binds the same
  // globals.
  void installExterns(const Bytecode& proto);
  void installExtern(const ExternSymbol& symbol);

  const Value& constantAt(const Bytecode& bytecode, int index) const;
  const std::string& nameAt(const Bytecode& bytecode, int index) const;
};
