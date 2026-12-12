#include "vm.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>

#include "ffi_marshal.h"
#include "runtime/builtins.h"
#include "native/method_table.h"

#include "runtime/ops.h"
#include "runtime/threading.h"

// Globals are shared by every worker VM; the execution state (registers,
// frames, locals) is not. The lock only covers the table lookup and the Value
// copy, never a call or an opcode, so two workers can run in parallel.
struct VMShared {
  mutable std::recursive_mutex mutex;
  std::unordered_map<std::string, Value> globals;
  std::unordered_set<std::string> immutableGlobals;
  // Bumped by every write to `globals`. The "did you mean" hint depends on the
  // whole table, so a VM caches its walk against this generation and rebuilds
  // when this VM or a worker moves it.
  std::atomic<std::uint64_t> globalsGeneration{0};
  // True once any VM has built a hint. Only then does a map write invalidate
  // the cache, so a program that never hits an undefined global pays nothing
  // on the map write path.
  std::atomic<bool> hintCacheActive{false};
};

VM::VM()
    : Runtime(),
      shared_(std::make_shared<VMShared>()),
      threads_(std::make_shared<ThreadManager>()) {
  registerBuiltins(*this);
}

VM::VM(Platform& platform)
    : Runtime(platform),
      shared_(std::make_shared<VMShared>()),
      threads_(std::make_shared<ThreadManager>()) {
  registerBuiltins(*this);
}

VM::VM(Platform& platform, std::shared_ptr<VMShared> shared, std::shared_ptr<ThreadManager> threads)
    : Runtime(platform), shared_(std::move(shared)), threads_(std::move(threads)) {}

VM::~VM() = default;

std::shared_ptr<VM> VM::fork() {
  auto child = std::shared_ptr<VM>(new VM(platform(), shared_, threads_));
  child->sourceName = sourceName;
  child->scriptArgs = scriptArgs;
  child->maxDepth = maxDepth;
  // The JIT cache and its executable mappings are not shared with workers;
  // the interpreter path is the reference and needs no per-thread state.
  child->jitEnabled_ = false;
  return child;
}

// ---------------------------------------------------------------- diagnostics

void VM::raise(const std::string& message, int line, int col) const {
  RuntimeError error;
  error.message = message;
  error.line = line > 0 ? line : currentLine;
  error.col = col > 0 ? col : currentCol;
  error.stack = stack;
  throw error;
}

const Value& VM::constantAt(const Bytecode& bytecode, int index) const {
  if (index < 0 || static_cast<size_t>(index) >= bytecode.constants.size()) {
    fail("constant index out of range: " + std::to_string(index));
  }
  return bytecode.constants[static_cast<size_t>(index)];
}

const std::string& VM::nameAt(const Bytecode& bytecode, int index) const {
  const Value& value = constantAt(bytecode, index);
  if (!value.isStr()) fail("global name is not a string constant");
  return value.asStr();
}

// ------------------------------------------------------------------ registers

namespace {

// A pool bound keeps the recycled cells from holding memory a program no longer
// uses; the VM's peak frame depth is what it really needs.
constexpr std::size_t kMaxPooledCells = 512;

}  // namespace

#if defined(_MSC_VER)
#define OSKEL_COLD __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define OSKEL_COLD __attribute__((noinline, cold))
#else
#define OSKEL_COLD
#endif

OSKEL_COLD void VM::regFail(int index) {
  if (frames_.empty()) fail("register access outside of a call frame");
  fail("register index out of range: " + std::to_string(index));
}

OSKEL_COLD void VM::localFail(int index) {
  if (frames_.empty()) fail("local access outside of a call frame");
  fail("local index out of range: " + std::to_string(index));
}

// -------------------------------------------------------------------- runtime

void VM::defineGlobal(const std::string& name, Value value, bool isImmutable) {
  // A host binding (a builtin, a native fn, an extern symbol) is declared here.
  // The compiler's own declarations arrive as `SETGLOBAL` in a `Declare*` mode
  // and go through the same table, so both paths agree on immutability.
  std::lock_guard<std::recursive_mutex> lock(shared_->mutex);
  shared_->globals[name] = std::move(value);
  shared_->globalsGeneration.fetch_add(1, std::memory_order_relaxed);
  if (isImmutable) {
    shared_->immutableGlobals.insert(name);
  } else {
    shared_->immutableGlobals.erase(name);
  }
}

const std::unordered_map<std::string, Value>& VM::globals() const { return shared_->globals; }

void VM::clearGlobals() {
  std::lock_guard<std::recursive_mutex> lock(shared_->mutex);
  shared_->globals.clear();
  shared_->globalsGeneration.fetch_add(1, std::memory_order_relaxed);
  shared_->immutableGlobals.clear();
}

void VM::noteMapMutation() {
  if (shared_->hintCacheActive.load(std::memory_order_relaxed)) {
    shared_->globalsGeneration.fetch_add(1, std::memory_order_relaxed);
  }
}

const Bytecode* VM::rootChunk() const {
  if (frames_.empty()) return nullptr;
  return frames_.front().proto.get();
}

JitFunction* VM::jitFor(const std::shared_ptr<const Bytecode>& proto, const Value* args,
                        std::size_t argc, const Bytecode* chunk) {
  if (!jitEnabled_ || !proto) return nullptr;
  // The compiled body reads the tags its parameter annotations declare, so it
  // is only a valid drop-in when every argument has that tag and the count
  // matches exactly. A widening call (int to float/double) or anything else
  // stays interpreted. `getHot` keeps the first eligible calls interpreted and
  // compiles only once the proto is hot; either way the result is the same.
  if (!jitAcceptsArguments(*proto, args, argc)) return nullptr;
  JitFunction* jitted = jit_.getHot(proto, chunk);
  if (jitted == nullptr) return nullptr;
  // A body that reads module-level globals assumes the kind the chunk's writes
  // prove. The value is looked up by name here, on every call, and a name that
  // is gone or no longer holds that kind sends the call to the interpreter --
  // which is also what raises "undefined variable" when the name is missing.
  const std::vector<std::string>& names = jitted->globalNames();
  if (names.empty()) {
    jitGlobals_.clear();
    return jitted;
  }
  const std::vector<VType>& tags = jitted->globalTags();
  jitGlobals_.clear();
  jitGlobals_.reserve(names.size());
  {
    std::unique_lock<std::recursive_mutex> lock(shared_->mutex, std::defer_lock);
    if (runtimeThreadCount() > 0) lock.lock();
    for (std::size_t i = 0; i < names.size(); ++i) {
      const auto it = shared_->globals.find(names[i]);
      if (it == shared_->globals.end() || it->second.type() != tags[i]) {
        jitGlobals_.clear();
        return nullptr;
      }
      jitGlobals_.push_back(it->second);
    }
  }
  return jitted;
}

std::vector<Value>& VM::nativeArgsSlot() {
  // A call that reaches a native from C++ (`map` invoking its callback) skips
  // the depths below it, so the pool grows to the depth in use, not by one.
  while (nativeDepth_ >= nativeArgs_.size()) nativeArgs_.emplace_back();
  return nativeArgs_[nativeDepth_];
}

Value VM::callNative(Function& fn, std::vector<Value> args, int line, int col) {
  return callNativeAt(fn, args, line, col);
}

Value VM::callNativeAt(Function& fn, std::vector<Value>& args, int line, int col) {
  int savedLine = currentLine;
  int savedCol = currentCol;
  // A native that receives Oskel closures (map/filter/forEach/...) may invoke
  // them through this very entry point. Each depth owns its own vector
  // (`nativeArgsSlot`), so a nested call fills a different one instead of
  // reallocating the storage its caller is still reading (PHASE 6b).
  ++nativeDepth_;
  struct RestoreDepth {
    std::size_t& depth;
    ~RestoreDepth() { --depth; }
  } restore{nativeDepth_};
  currentLine = line;
  currentCol = col;
  try {
    Value result = fn.native(*this, args);
    currentLine = savedLine;
    currentCol = savedCol;
    args.clear();
    return result;
  } catch (RuntimeError& error) {
    if (error.line == 0) {
      error.line = line;
      error.col = col;
    }
    currentLine = savedLine;
    currentCol = savedCol;
    args.clear();
    throw;
  }
}

void VM::recycleLocalsFrom(std::size_t base) {
  for (std::size_t i = base; i < locals_.size(); ++i) {
    CellPtr& cell = locals_[i];
    if (!cell) continue;
    if (!cell.unique() || cellPool_.size() >= kMaxPooledCells) continue;
    cell->value = Value();
    cellPool_.push_back(std::move(cell));
  }
}

bool VM::boundMethodFor(const Value& receiver, const std::string& name, Value& out) {
  const void* identity = nullptr;
  if (receiver.isArray()) {
    identity = &receiver.arr();
  } else if (receiver.isStr()) {
    identity = &receiver.asStr();
  } else if (receiver.isMap()) {
    // A stored field wins over a bound builtin, exactly as `memberGet` orders
    // them, so the fused path must leave it alone. A class method from a
    // shared table is bound here so the call reuses the cached closure; one
    // from a per-instance table is already bound and falls through.
    if (receiver.map().get(name)) return false;
    if (receiver.map().methods && receiver.map().methods->get(name) &&
        !receiver.map().methods->sharedMethods) {
      return false;
    }
    identity = &receiver.map();
  } else if (receiver.isRange()) {
    identity = &receiver.range();
  } else {
    return false;
  }
  if (lastBoundIdentity_ == identity && lastBoundName_ == name) {
    out = lastBoundMethod_;
    return true;
  }
  if (boundMethods_.empty()) boundMethods_.resize(kBoundMethodSlots);
  const std::size_t slot =
      (std::hash<const void*>{}(identity) ^ std::hash<std::string>{}(name)) % kBoundMethodSlots;
  BoundMethod& entry = boundMethods_[slot];
  if (entry.identity == identity && entry.name == name) {
    lastBoundReceiver_ = entry.receiver;
    lastBoundIdentity_ = identity;
    lastBoundName_ = name;
    lastBoundMethod_ = entry.method;
    out = entry.method;
    return true;
  }
  Value method;
  // A class method wins over a bound builtin of the same name, exactly as
  // `memberGet` orders them (`c.set(x)` is the class's `set`, not the map's).
  const Value* userMethod =
      receiver.isMap() && receiver.map().methods ? receiver.map().methods->get(name) : nullptr;
  if (userMethod != nullptr) {
    if (!receiver.map().methods->sharedMethods) return false;
    method = ops::bindUserMethod(*userMethod, receiver);
    if (method.isNil()) return false;
  } else if (!bindMethod(*this, receiver, name, method)) {
    return false;
  }
  entry.receiver = receiver;
  entry.identity = identity;
  entry.name = name;
  entry.method = method;
  lastBoundReceiver_ = receiver;
  lastBoundIdentity_ = identity;
  lastBoundName_ = name;
  lastBoundMethod_ = method;
  out = std::move(method);
  return true;
}

void VM::unwindFramesTo(std::size_t stopDepth) {
  while (frames_.size() > stopDepth) {
    CallFrame finished = std::move(frames_.back());
    frames_.pop_back();
    registers_.resize(finished.regBase);
    recycleLocalsFrom(finished.localBase);
    locals_.resize(finished.localBase);
    if (!stack.empty()) stack.pop_back();
    if (depth > 0) --depth;
  }
}

void VM::pushOskelFrame(FuncPtr function, const std::vector<Value>& args, std::size_t resultReg,
                        int line, int col) {
  pushFrameImpl(
      std::move(function), args.size(), [&](std::size_t i) -> const Value& { return args[i]; },
      resultReg, line, col);
}

void VM::pushOskelFrameFromWindow(FuncPtr function, std::size_t argBase, int argc,
                                  std::size_t resultReg, int line, int col) {
  pushFrameImpl(
      std::move(function), static_cast<std::size_t>(argc),
      [&](std::size_t i) -> const Value& { return registers_[argBase + i]; }, resultReg, line, col);
}

template <typename ArgAt>
void VM::pushFrameImpl(FuncPtr function, std::size_t argCount, ArgAt argAt, std::size_t resultReg,
                       int line, int col) {
  if (!function->proto) {
    // An AST function (or a bare `Function`) has no bytecode to run; the VM
    // never falls back to executing the AST.
    fail("cannot call '" + function->name + "' from the bytecode VM yet", line, col);
  }

  const Bytecode& proto = *function->proto;
  // A bound method shares its body with every instance of the class: the
  // receiver replaces the captured `self` cell in *this* frame only, so the
  // shared closure is never mutated and a reentrant call cannot clobber it.
  std::vector<CellPtr> frameUpvalues = function->upvalues;
  if (function->hasSelf && !frameUpvalues.empty()) {
    CellPtr self = makeRef<Cell>();
    self->value = function->selfReceiver;
    frameUpvalues[0] = std::move(self);
  }
  // A variadic function accepts `numParams - 1` or more arguments: the extras
  // are packed into an array bound to the last parameter (PHASE 6.5). A
  // non-variadic one needs the exact count. A variadic proto with no parameter
  // at all is malformed: `numParams - 1` would underflow, so reject it before
  // the subtraction.
  const std::size_t paramCount = static_cast<std::size_t>(proto.numParams);
  if (proto.variadic && paramCount == 0) {
    fail(function->name + "(): a variadic function needs at least one parameter", line, col);
  }
  const std::size_t required = paramCount - (proto.variadic ? 1 : 0);
  const bool arityOk = proto.variadic ? argCount >= required : argCount == required;
  if (!arityOk) {
    fail(function->name + "() expects " + std::to_string(required) + " argument" +
             (required == 1 ? "" : "s") + (proto.variadic ? " or more" : "") + ", got " +
             std::to_string(argCount),
         line, col);
  }
  if (depth >= maxDepth) {
    fail("maximum call depth exceeded (possible infinite recursion)", line, col);
  }

  // The new window starts where the caller's data ends. Arguments are copied
  // into R0 .. R(n-1), which is exactly the parameter layout the compiler
  // expects; the prologue then boxes them into local cells. A variadic
  // function packs its extra arguments into an array in the last slot instead.
  const std::size_t regBase = registers_.size();
  registers_.resize(regBase + static_cast<std::size_t>(proto.frameRegisters()));
  if (proto.variadic) {
    const std::size_t fixed = required;  // numParams - 1
    for (std::size_t i = 0; i < fixed; ++i) registers_[regBase + i] = argAt(i);
    std::vector<Value> rest;
    rest.reserve(argCount - fixed);
    for (std::size_t i = fixed; i < argCount; ++i) rest.push_back(argAt(i));
    registers_[regBase + fixed] = Value(makeArray(std::move(rest)));
  } else {
    for (std::size_t i = 0; i < argCount; ++i) registers_[regBase + i] = argAt(i);
  }

  const std::size_t localBase = locals_.size();
  locals_.resize(localBase + static_cast<std::size_t>(proto.frameLocals()));

  // The closure's captured cells become the frame's upvalue window, so
  // GETUPVAL/SETUPVAL and nested CLOSUREs resolve through it (PHASE 6b).
  // `resultScratch` defaults to kNoResult; `call` overwrites it with the
  // dedicated scratch slot right after pushing the frame.
  CallFrame frame{function->proto,         0, kNoResult, resultReg, regBase, localBase,
                  std::move(frameUpvalues)};
  // Push the debug stack entry first, then the frame, then bump `depth`: if any
  // of the three allocations throws, the frame stack, the debug stack and
  // `depth` must all still agree with each other, because `call`'s unwind and
  // `run`'s reset both rely on that. `frames_` grows last, so a throw leaves it
  // at the caller's depth; the rollback below undoes the two entries that did
  // land and the two window resizes.
  stack.push_back(Frame{function->name, line, col});
  ++depth;
  try {
    frames_.push_back(std::move(frame));
  } catch (...) {
    stack.pop_back();
    --depth;
    registers_.resize(regBase);
    locals_.resize(localBase);
    throw;
  }
}

Value VM::call(const Value& callee, std::vector<Value> args, int line, int col) {
  if (!callee.isFunc()) {
    fail(std::string("cannot call a value of type '") + callee.typeName() + "'", line, col);
  }

  // Keep the callee alive for the whole call: a temporary bound method owns
  // the only strong reference to its `Function` (see Interpreter::call).
  FuncPtr function = callee.funcPtr();

  if (function->isNative()) return callNative(*function, std::move(args), line, col);

  // The JIT, when enabled, runs an accepted proto natively. The arguments were
  // already validated by `jitFor`, so the compiled code is a drop-in for the
  // interpreted body: same arity, same integer-only inputs.
  if (JitFunction* jitted = jitFor(function->proto, args.data(), args.size(), rootChunk())) {
    return jitted->call(args.data(), args.size(),
                        jitGlobals_.empty() ? nullptr : jitGlobals_.data());
  }

  // `Runtime::maxDepth` bounds interpreted frames, which live on the heap.
  // This call re-enters the VM from C++ (pcall, a comparator or an FFI
  // callback), so each level also consumes host stack; keep that recursion
  // well below the old 2000-frame guard while direct recursion uses the higher
  // interpreted limit.
  if (hostCallDepth_ >= kMaxHostCallDepth) {
    fail("maximum re-entrant call depth exceeded (possible infinite recursion)", line, col);
  }
  struct HostDepthGuard {
    int& depth;
    explicit HostDepthGuard(int& d) : depth(d) { ++depth; }
    ~HostDepthGuard() { --depth; }
  } hostDepthGuard(hostCallDepth_);

  const int savedLine = currentLine;
  const int savedCol = currentCol;
  // The nested loop must stop when the frame it pushed is popped. Comparing
  // against the caller's frame count would only stop after the caller itself
  // returns, running the outer chunk past its epilogue with a dangling frame
  // reference (PHASE 6b fix). The result always travels back through
  // `runFrames`' return value, so the new frame gets `kNoResult`: writing
  // into `registers_` would be unsafe anyway, because `leaveFrame` truncates
  // the shared register stack to the callee's regBase before any outer code
  // could observe the slot.
  // The callee's frame index (0-based) inside `runFrames`. A RETURN pops the
  // callee and leaves the caller's loop running; a nested call returning from
  // its own callee must not pop this frame again.
  const std::size_t stopDepth = frames_.size();
  // The scratch cell for the kNoResult protocol lives in a dedicated vector,
  // one slot per nested call, so no callee or nested frame can ever overwrite
  // it while this call is running (PHASE 6b fix: sharing `locals_` for the
  // scratch allowed nested calls to clobber the return value). `leaveFrame`
  // writes the returned value into this cell; `call` reads it back below.
  if (scratchCells_.size() <= stopDepth) scratchCells_.resize(stopDepth + 1);
  if (!scratchCells_[stopDepth]) scratchCells_[stopDepth] = makeRef<Cell>();
  pushOskelFrame(std::move(function), args, kNoResult, line, col);
  // Tag the freshly pushed frame with its scratch destination.
  frames_.back().resultScratch = stopDepth;
  Value result;
  try {
    // `runFrames` returns the callee's value directly when its frame pops
    // past `stopDepth`; reading only the scratch cell would miss that path
    // (the cell is written exclusively by `leaveFrame`). Use whichever of
    // the two channels carries the value: the returned Value is authoritative
    // when non-empty, otherwise fall back to the scratch cell (root-chunk
    // implicit-return edge cases).
    Value returned = runFrames(stopDepth + 1);
    // `runFrames` returns a default-constructed (Nil) Value when it exits
    // without crossing `stopDepth` (e.g. the frame stack emptied through an
    // unrelated path). In that case fall back to the dedicated scratch cell,
    // which `leaveFrame` wrote before shrinking any shared windows. A real
    // Nil return from the callee is indistinguishable here, and both channels
    // agree on Nil, so the fallback is safe either way.
    if (returned.isNil()) {
      if (scratchCells_.size() > stopDepth && scratchCells_[stopDepth]) {
        result = scratchCells_[stopDepth]->value;
      }
      // Otherwise keep the Nil `returned` value as the result.
    } else {
      result = std::move(returned);
    }
  } catch (...) {
    // Unwind: drop every frame this call pushed (and any deeper ones) so the
    // VM stays consistent for a subsequent run(). `leaveFrame` normally does
    // this bookkeeping; on an exception `unwindFramesTo` replicates it,
    // shrinking the shared windows. `stopDepth` is the index of the callee
    // frame, so we unwind while frames remain at or above it.
    unwindFramesTo(stopDepth);
    // The result never reaches the caller, but a `leaveFrame` that ran before
    // the raise may have written a partial value into the cell: release it
    // with the frames it belonged to.
    releaseScratchFrom(stopDepth);
    currentLine = savedLine;
    currentCol = savedCol;
    throw;
  }
  // Note: if the root chunk happened to finish within this nested loop its
  // frame was popped by `leaveFrame`; the next `run()` rebuilds all windows
  // from scratch, so no restoration is needed here.
  currentLine = savedLine;
  currentCol = savedCol;
  releaseScratchFrom(stopDepth);
  return result;
}

void VM::releaseScratchFrom(std::size_t depth) {
  if (scratchCells_.size() <= depth) return;
  if (scratchCells_[depth]) scratchCells_[depth]->value = Value();
  // Deeper slots belonged to calls that returned before this one; keeping them
  // would grow the vector with the deepest nesting a program ever reached.
  if (scratchCells_.size() > depth + 1) scratchCells_.resize(depth + 1);
}

Value VM::indexGet(const Value& object, const Value& index, int line, int col) {
  return ops::indexGet(*this, object, index, line, col);
}

void VM::indexSet(const Value& object, const Value& index, Value value, int line, int col) {
  ops::indexSet(*this, object, index, std::move(value), line, col);
}

Value VM::memberGet(const Value& object, const std::string& name, int line, int col) {
  return ops::memberGet(*this, object, name, line, col);
}

void VM::memberSet(const Value& object, const std::string& name, Value value, int line, int col) {
  ops::memberSet(*this, object, name, std::move(value), line, col);
}

namespace {

// The dispatch inlines the `int`/`int` case of the arithmetic and comparison
// opcodes; every other tag pair falls back to `ops::binary`/`ops::lessThan`,
// which own the numeric promotions, the string and array cases and the
// operand-type message. The arithmetic matches `ops::binary` bit for bit: it
// wraps through `uint64_t`, and the guards (a zero divisor, `INT64_MIN / -1`)
// stay in the helper so the failure text and the result are identical.
int64_t wrapAdd(int64_t a, int64_t b) {
  return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
}
int64_t wrapSub(int64_t a, int64_t b) {
  return static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
}
int64_t wrapMul(int64_t a, int64_t b) {
  return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}

}  // namespace

Value VM::binary(Tok op, const Value& left, const Value& right, int line, int col) {
  return ops::binary(*this, op, left, right, line, col);
}

bool VM::lessThan(const Value& left, const Value& right, int line, int col) {
  return ops::lessThan(*this, left, right, line, col);
}

// ------------------------------------------------------------------ execution

void VM::installExtern(const ExternSymbol& symbol) {
  // The compiler already validated the signature, so a failure here is about
  // the symbol, not the types. `defineGlobal` overwrites, so a repeated run
  // (REPL) simply re-binds the same native.
  void* address = platform().lookupSymbol(symbol.name.c_str());
  if (address == nullptr) {
    fail("extern \"C\" symbol '" + symbol.name + "' was not found in the host");
  }
  defineGlobal(symbol.name, ffi::makeExternNative(*this, symbol.name, address, symbol.paramTypes,
                                                  symbol.returnType, symbol.variadic));
}

void VM::installAsmTraps(const Bytecode& proto) {
  // Iterative for the same reason as `installExterns`: a deep module tree must
  // not overflow the C++ stack. A trap is a native function, so the declaration
  // path (`GETGLOBAL name; SETGLOBAL name`) finds a value and a call reaches the
  // message below instead of "undefined variable".
  std::vector<const Bytecode*> pending{&proto};
  while (!pending.empty()) {
    const Bytecode* current = pending.back();
    pending.pop_back();
    for (const AsmFunction& fn : current->asmFns) {
      const std::string name = fn.name;
      defineGlobal(name, makeNative(name, [name](Runtime& rt, std::vector<Value>&) -> Value {
                     rt.fail("asm function '" + name +
                                 "' requires a native build (`oskel build`); the VM cannot "
                                 "execute x86-64 assembly",
                             0, 0);
                   }));
    }
    for (const std::shared_ptr<Bytecode>& child : current->children) {
      if (child) pending.push_back(child.get());
    }
  }
}

void VM::installExterns(const Bytecode& proto) {
  // Iterative so a deep module tree cannot overflow the C++ stack. A proto's
  // externs are installed before its children's, matching the recursive order;
  // installation only binds globals, so the relative order does not matter.
  std::vector<const Bytecode*> pending{&proto};
  while (!pending.empty()) {
    const Bytecode* current = pending.back();
    pending.pop_back();
    for (const ExternSymbol& symbol : current->externs) installExtern(symbol);
    for (const std::shared_ptr<Bytecode>& child : current->children) {
      if (child) pending.push_back(child.get());
    }
  }
}

void VM::prepareSharedMethodTables(const Bytecode& proto) {
  // A REPL entry can call a class builder compiled in an earlier entry, so an
  // existing slot must stay valid across `run()` calls: clearing the vector
  // here made `Point(3, 4)` in a later entry index an empty table.
  // A class whose method name is read as a value keeps the per-instance table,
  // exactly as the AOT backend does: the stored closure is then the value, so
  // two reads answer the same object and a reassignment cannot reach the
  // class's other instances through a closure the program already holds.
  const std::unordered_set<std::string> readAsValue = memberNamesReadAsValue(proto);
  const std::unordered_set<std::string> parents = parentMethodBuilders(proto);
  std::vector<const Bytecode*> stack{&proto};
  while (!stack.empty()) {
    const Bytecode* current = stack.back();
    stack.pop_back();
    MethodTableShape shape;
    current->sharedMethodSlot = -1;
    if (analyzeMethodBuilder(*current, shape) && isShareableTable(shape, readAsValue) &&
        parents.count(current->name) == 0) {
      current->sharedMethodSlot = static_cast<int>(sharedMethodTables_.size());
      sharedMethodTables_.emplace_back();
    }
    for (const std::shared_ptr<Bytecode>& child : current->children) {
      if (child) stack.push_back(child.get());
    }
  }
}

Value VM::run(const Bytecode& bytecode) {
  // Resolve `extern "C"` symbols before executing anything: the module bodies
  // (children) that declare them run as part of this chunk, so their bindings
  // must exist first.
  installExterns(bytecode);
  installAsmTraps(bytecode);
  prepareSharedMethodTables(bytecode);
  const int registerCount = bytecode.numRegisters > 0 ? bytecode.numRegisters : 0;
  const int localCount = bytecode.numLocals > 0 ? bytecode.numLocals : 0;
  registers_.assign(static_cast<size_t>(registerCount), Value{});
  locals_.assign(static_cast<size_t>(localCount), CellPtr{});
  frames_.clear();
  depth = 0;
  stack.clear();
  scratchCells_.clear();
  std::shared_ptr<const Bytecode> root(&bytecode, [](const Bytecode*) {});
  frames_.push_back(CallFrame{std::move(root), 0, kNoResult, kNoResult, 0, 0, {}});
  Value result;
  try {
    result = runFrames(1);
  } catch (...) {
    // `fail()` raised outside `call()` (a bad opcode, an out-of-range index, a
    // type error in a binary op) leaves the frames, the debug stack and
    // `depth` populated. `call()` unwinds its own frames, but the root chunk
    // has no owner, so clear everything here: a later `run()` on the same VM
    // must start from a clean state.
    unwindFramesTo(0);
    stack.clear();
    depth = 0;
    throw;
  }
  // `HALT` pops the root frame and shrinks `registers_` / `locals_` to the
  // root's bases (0), so `registerCount()` / `localCount()` would report 0
  // after `run()`. Restore the proto's counts so the public accessors keep
  // reporting what the last execution reserved.
  registers_.resize(static_cast<size_t>(registerCount));
  locals_.resize(static_cast<size_t>(localCount));
  if (!frames_.empty()) {
    frames_.clear();
    registers_.clear();
    locals_.clear();
    scratchCells_.clear();
    fail("VM::run: HALT left frames on the stack (malformed bytecode)");
  }
  return result;
}

Value VM::runFrames(std::size_t stopDepth) {
  // Pops the current frame, publishing its result into the caller's window.
  // Returns true when the pop crossed `stopDepth`, so the nested `call()`
  // that owns this loop must return the value to its caller.
  auto leaveFrame = [&](const Value& result) {
    CallFrame finished = std::move(frames_.back());
    frames_.pop_back();
    // A shared class method table is built once (PHASE 6.8): the builder's
    // result is cached on the way out, so every later construction of the class
    // reuses it instead of rebuilding the table and its closures.
    if (finished.proto && finished.proto->sharedMethodSlot >= 0 && result.isMap()) {
      MapPtr& slot =
          sharedMethodTables_[static_cast<std::size_t>(finished.proto->sharedMethodSlot)];
      if (!slot) {
        result.map().sharedMethods = true;
        for (auto& entry : result.map().entries) {
          if (entry.second.isFunc()) entry.second.func().isMethodBody = true;
        }
        slot = result.mapPtr();
      }
    }
    if (finished.resultReg != kNoResult) {
      registers_[finished.resultReg] = result;
    } else if (finished.resultScratch != kNoResult) {
      // kNoResult protocol (nested `call`): hand the value back through the
      // dedicated scratch cell owned by the caller. The cell lives outside
      // the shared local window, so it is immune to clobbering by nested
      // frames and survives the shrink below (PHASE 6b fix).
      scratchCells_[finished.resultScratch]->value = result;
    }
    // Captured cells need no special handling here: every closure owns a
    // reference to each cell it captured, so shrinking the shared cell stack
    // only drops this frame's own reference.
    registers_.resize(finished.regBase);
    recycleLocalsFrom(finished.localBase);
    locals_.resize(finished.localBase);
    // Keep every scratch slot alive: outer nested-call loops still read
    // their own cell after this frame is popped (PHASE 6b fix).
    // Slots are reclaimed lazily by the owning `call` scope, never here.
    if (!stack.empty()) stack.pop_back();
    if (depth > 0) --depth;
    return frames_.size() < stopDepth;
  };

  // The current frame's chunk and instruction count are read once per frame,
  // not once per instruction: a call or a return is the only thing that
  // changes the current frame, and both change `frames_.size()`, so one size
  // comparison decides whether the cache still describes the top frame.
  const Bytecode* chunkPtr = nullptr;
  std::size_t frameIndex = 0;
  std::size_t size = 0;
  std::size_t cachedFrameCount = 0;
  Value* cachedRegisters = nullptr;
  CellPtr* cachedLocals = nullptr;
  Value* window = nullptr;
  CellPtr* localWindow = nullptr;

  while (!frames_.empty()) {
    // A frame change or a reallocation of the shared stacks invalidates the
    // cached chunk and windows: a call pushes, a return pops, and a nested
    // `call()` that grows and shrinks the stack leaves the same frame count
    // behind a different data pointer, which is why the pointer is compared
    // too and not only the count.
    if (frames_.size() != cachedFrameCount || registers_.data() != cachedRegisters ||
        locals_.data() != cachedLocals) {
      cachedFrameCount = frames_.size();
      cachedRegisters = registers_.data();
      cachedLocals = locals_.data();
      frameIndex = cachedFrameCount - 1;
      chunkPtr = frames_[frameIndex].proto.get();
      size = chunkPtr->code.size();
      window = cachedRegisters + frames_[frameIndex].regBase;
      localWindow = cachedLocals + frames_[frameIndex].localBase;
    }
    const Bytecode& chunk = *chunkPtr;

    // The register and local windows are for the opcodes that cannot call back
    // into the VM: a native, a builtin or a closure may push a frame and
    // reallocate the shared stacks, so those cases keep the checked accessors.
    // The assert catches a window used after such a reallocation in debug
    // builds; the refresh above is what keeps it correct in every build.
    auto reg = [&](int index) -> Value& {
      assert(window == registers_.data() + frames_[frameIndex].regBase);
      return window[index];
    };
    auto loc = [&](int index) -> CellPtr& {
      assert(localWindow == locals_.data() + frames_[frameIndex].localBase);
      return localWindow[index];
    };

    if (frames_[frameIndex].pc >= size) {
      // Falling off the end is an implicit `return nil`.
      Value result;
      if (leaveFrame(result)) return result;
      continue;
    }

    const Instruction& instruction = chunk.code[frames_[frameIndex].pc++];
    if (instruction.line > 0) {
      currentLine = instruction.line;
      currentCol = instruction.col;
    }

    // Position of the current instruction, for the shared value semantics.
    const int line = instruction.line;
    const int col = instruction.col;

    switch (instruction.op) {
      case OpCode::LOADK:
        reg(instruction.a) = constantAt(chunk, instruction.b);
        break;

      case OpCode::MOVE:
        reg(instruction.a) = reg(instruction.b);
        break;

      case OpCode::ADD: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        if (left.isInt() && right.isInt()) {
          reg(instruction.a) = Value(wrapAdd(left.asInt(), right.asInt()));
        } else {
          reg(instruction.a) = binary(Tok::Plus, left, right, line, col);
        }
        break;
      }

      case OpCode::SUB: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        if (left.isInt() && right.isInt()) {
          reg(instruction.a) = Value(wrapSub(left.asInt(), right.asInt()));
        } else {
          reg(instruction.a) = binary(Tok::Minus, left, right, line, col);
        }
        break;
      }

      case OpCode::MUL: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        if (left.isInt() && right.isInt()) {
          reg(instruction.a) = Value(wrapMul(left.asInt(), right.asInt()));
        } else {
          reg(instruction.a) = binary(Tok::Star, left, right, line, col);
        }
        break;
      }

      case OpCode::DIV: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        // A zero divisor and `INT64_MIN / -1` keep the helper's paths, so the
        // "division by zero" failure and the overflow guard stay identical.
        if (left.isInt() && right.isInt() && right.asInt() != 0) {
          const int64_t a = left.asInt();
          const int64_t b = right.asInt();
          reg(instruction.a) = Value(a == INT64_MIN && b == -1 ? a : a / b);
        } else {
          reg(instruction.a) = binary(Tok::Slash, left, right, line, col);
        }
        break;
      }

      case OpCode::MOD: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        if (left.isInt() && right.isInt() && right.asInt() != 0) {
          const int64_t a = left.asInt();
          const int64_t b = right.asInt();
          reg(instruction.a) = Value(a == INT64_MIN && b == -1 ? 0 : a % b);
        } else {
          reg(instruction.a) = binary(Tok::Percent, left, right, line, col);
        }
        break;
      }

      case OpCode::POW:
        setReg(instruction.a,
               binary(Tok::StarStar, getReg(instruction.b), getReg(instruction.c), line, col));
        break;

      case OpCode::UNOP: {
        Tok op;
        switch (static_cast<UnaryOp>(instruction.c)) {
          case UnaryOp::Negate:
            op = Tok::Minus;
            break;
          case UnaryOp::Not:
            op = Tok::Bang;
            break;
          case UnaryOp::BitNot:
            op = Tok::Tilde;
            break;
          default:
            fail("invalid unary operator: " + std::to_string(instruction.c), line, col);
        }
        setReg(instruction.a, ops::unary(*this, op, getReg(instruction.b), line, col));
        break;
      }

      case OpCode::BAND:
        setReg(instruction.a, binary(Tok::Amp, getReg(instruction.b), getReg(instruction.c), line, col));
        break;

      case OpCode::BOR:
        setReg(instruction.a, binary(Tok::Pipe, getReg(instruction.b), getReg(instruction.c), line, col));
        break;

      case OpCode::BXOR:
        setReg(instruction.a, binary(Tok::Caret, getReg(instruction.b), getReg(instruction.c), line, col));
        break;

      case OpCode::SHL:
        setReg(instruction.a, binary(Tok::Shl, getReg(instruction.b), getReg(instruction.c), line, col));
        break;

      case OpCode::SHR:
        setReg(instruction.a, binary(Tok::Shr, getReg(instruction.b), getReg(instruction.c), line, col));
        break;

      case OpCode::EQ:
        setReg(instruction.a, Value(getReg(instruction.b).equals(getReg(instruction.c))));
        break;

      case OpCode::NEQ:
        setReg(instruction.a, Value(!getReg(instruction.b).equals(getReg(instruction.c))));
        break;

      case OpCode::LT: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        if (left.isInt() && right.isInt()) {
          reg(instruction.a) = Value(left.asInt() < right.asInt());
        } else {
          reg(instruction.a) = Value(lessThan(left, right, line, col));
        }
        break;
      }

      case OpCode::LTE: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        if (left.isInt() && right.isInt()) {
          reg(instruction.a) = Value(right.asInt() >= left.asInt());
        } else {
          reg(instruction.a) = Value(!lessThan(right, left, line, col));
        }
        break;
      }

      case OpCode::GT: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        if (left.isInt() && right.isInt()) {
          reg(instruction.a) = Value(right.asInt() < left.asInt());
        } else {
          reg(instruction.a) = Value(lessThan(right, left, line, col));
        }
        break;
      }

      case OpCode::GTE: {
        const Value& left = reg(instruction.b);
        const Value& right = reg(instruction.c);
        if (left.isInt() && right.isInt()) {
          reg(instruction.a) = Value(left.asInt() >= right.asInt());
        } else {
          reg(instruction.a) = Value(!lessThan(left, right, line, col));
        }
        break;
      }

      case OpCode::JMP:
        if (instruction.jump < 0 || static_cast<size_t>(instruction.jump) > size) {
          fail("invalid jump target: " + std::to_string(instruction.jump));
        }
        frames_[frameIndex].pc = static_cast<size_t>(instruction.jump);
        break;

      case OpCode::JMP_IF_FALSE:
        if (!reg(instruction.a).truthy()) {
          if (instruction.jump < 0 || static_cast<size_t>(instruction.jump) > size) {
            fail("invalid jump target: " + std::to_string(instruction.jump));
          }
          frames_[frameIndex].pc = static_cast<size_t>(instruction.jump);
        }
        break;

      case OpCode::JMP_IF_TRUE:
        if (reg(instruction.a).truthy()) {
          if (instruction.jump < 0 || static_cast<size_t>(instruction.jump) > size) {
            fail("invalid jump target: " + std::to_string(instruction.jump));
          }
          frames_[frameIndex].pc = static_cast<size_t>(instruction.jump);
        }
        break;

      case OpCode::SETGLOBAL: {
        const std::string& name = nameAt(chunk, instruction.b);
        const auto mode = static_cast<GlobalWrite>(instruction.c);
        std::unique_lock<std::recursive_mutex> lock(shared_->mutex, std::defer_lock);
        if (runtimeThreadCount() > 0) lock.lock();
        if (mode == GlobalWrite::Assign &&
            shared_->immutableGlobals.find(name) != shared_->immutableGlobals.end()) {
          fail("cannot assign to immutable variable '" + name + "'", line, col);
        }
        shared_->globals[name] = reg(instruction.a);
        shared_->globalsGeneration.fetch_add(1, std::memory_order_relaxed);
        if (mode == GlobalWrite::DeclareImmutable) {
          shared_->immutableGlobals.insert(name);
        } else if (mode == GlobalWrite::DeclareMutable) {
          shared_->immutableGlobals.erase(name);
        }
        break;
      }

      case OpCode::GETGLOBAL: {
        const std::string& name = nameAt(chunk, instruction.b);
        std::unique_lock<std::recursive_mutex> lock(shared_->mutex, std::defer_lock);
        if (runtimeThreadCount() > 0) lock.lock();
        auto it = shared_->globals.find(name);
        if (it == shared_->globals.end()) {
          std::string hint = namespaceHint(name);
          if (!hint.empty()) {
            fail("undefined variable '" + name + "' (did you mean '" + hint + "'?)", line, col);
          }
          fail("undefined variable '" + name + "'", line, col);
        }
        reg(instruction.a) = it->second;
        break;
      }

      case OpCode::DECLLOCAL: {
        CellPtr& cell = loc(instruction.b);
        if (cell && cell.unique()) {
          // A loop body redeclaring the same slot: nothing else holds the cell.
          cell->value = reg(instruction.a);
          break;
        }
        if (cellPool_.empty()) {
          cell = makeRef<Cell>();
        } else {
          cell = std::move(cellPool_.back());
          cellPool_.pop_back();
        }
        cell->value = reg(instruction.a);
        break;
      }

      case OpCode::SETLOCAL: {
        CellPtr& cell = loc(instruction.b);
        if (!cell) fail("undefined local variable", line, col);
        cell->value = reg(instruction.a);
        break;
      }

      case OpCode::GETLOCAL: {
        CellPtr& cell = loc(instruction.b);
        if (!cell) fail("undefined local variable", line, col);
        reg(instruction.a) = cell->value;
        break;
      }

      case OpCode::CALL: {
        // The callee and its arguments occupy a contiguous window:
        // R[a] = callee, R[a+1 .. a+b] = arguments. Copy them before entering
        // the callee, since the register stack may be resized by the call.
        const Value& calleeValue = getReg(instruction.a);
        if (!calleeValue.isFunc()) {
          fail(std::string("cannot call a value of type '") + calleeValue.typeName() + "'", line,
               col);
        }
        FuncPtr function = calleeValue.funcPtr();
        // A shared class method table is built once: the first construction
        // caches it, every later one answers from the cache without a frame.
        if (function->proto && function->proto->sharedMethodSlot >= 0 && !function->hasSelf) {
          const MapPtr& table =
              sharedMethodTables_[static_cast<std::size_t>(function->proto->sharedMethodSlot)];
          if (table) {
            setReg(instruction.a, Value(table));
            break;
          }
        }
        const int argc = instruction.b;
        // The arguments are the caller's own window, R[a+1 .. a+argc]. Reading
        // them in place is what keeps a call allocation-free: only a native
        // takes a vector, because it owns its arguments across a re-entry.
        const std::size_t argBase =
            frames_[frameIndex].regBase + static_cast<std::size_t>(instruction.a) + 1;

        if (function->isNative()) {
          std::vector<Value>& args = nativeArgsSlot();
          args.assign(registers_.begin() + static_cast<std::ptrdiff_t>(argBase),
                      registers_.begin() + static_cast<std::ptrdiff_t>(argBase + argc));
          setReg(instruction.a, callNativeAt(*function, args, line, col));
        } else if (JitFunction* jitted =
                       jitFor(function->proto, registers_.data() + argBase, argc, rootChunk())) {
          // The JIT, when enabled and the proto is accepted, runs the call
          // natively; the argument tags and the arity match, so the compiled
          // body is a drop-in for the interpreted one.
          setReg(instruction.a,
                 jitted->call(registers_.data() + argBase, argc,
                              jitGlobals_.empty() ? nullptr : jitGlobals_.data()));
        } else {
          // A bytecode function gets a new frame; its RETURN publishes the
          // result into the caller's R[a].
          const std::size_t resultReg =
              frames_[frameIndex].regBase + static_cast<std::size_t>(instruction.a);
          pushOskelFrameFromWindow(std::move(function), argBase, argc, resultReg, line, col);
        }
        break;
      }

      case OpCode::RETURN: {
        Value result = getReg(instruction.a);
        // `RETURN` at the root chunk has no caller to return to: only `HALT`
        // ends the program. Accept it as a normal end (hand-built bytecode,
        // and `return` at the top level of a REPL entry compiles to `RETURN`)
        // by treating it exactly like `HALT`.
        if (leaveFrame(result)) return result;
        break;
      }

      case OpCode::CLOSURE: {
        // A safe point: everything the running program can still reach is held by
        // a register, a local cell, a frame or a global, so only unreachable
        // cycles are freed. Closures are where such cycles are born.
        gcCollectIfNeeded();

        const int child = instruction.b;
        if (child < 0 || static_cast<std::size_t>(child) >= chunk.children.size()) {
          fail("invalid function prototype index: " + std::to_string(child), line, col);
        }
        std::shared_ptr<const Bytecode> proto = chunk.children[static_cast<std::size_t>(child)];
        FuncPtr function = makeRef<Function>();
        function->name = proto->name;
        function->proto = proto;
        // Bind the capture list (PHASE 6b). Each descriptor points either at
        // an open local cell of this frame or at one of its upvalues; both
        // share the same `Cell`, so mutations stay visible across closures.
        const CallFrame& frame = frames_.back();
        function->upvalues.reserve(proto->upvalues.size());
        for (const UpvalDesc& desc : proto->upvalues) {
          CellPtr cell;
          if (desc.inParentLocal) {
            // The captured slot may sit past the frame's declared `numLocals`
            // window when a block-scoped variable left its scope before this
            // closure was instantiated. Grow the shared cell stack so the
            // descriptor stays valid (PHASE 6b).
            const std::size_t absolute = frame.localBase + static_cast<std::size_t>(desc.index);
            if (desc.index < 0) {
              fail("upvalue local index out of range: " + std::to_string(desc.index), line, col);
            }
            if (absolute >= locals_.size()) locals_.resize(absolute + 1);
            cell = locals_[absolute];
            if (!cell) {
              // A captured slot that was never declared still needs a cell so
              // the closure can read/write it; treat it as an open upvalue.
              cell = makeRef<Cell>();
              locals_[absolute] = cell;
            }
          } else {
            if (desc.index < 0 || static_cast<std::size_t>(desc.index) >= frame.upvalues.size()) {
              fail("upvalue index out of range: " + std::to_string(desc.index), line, col);
            }
            cell = frame.upvalues[static_cast<std::size_t>(desc.index)];
          }
          // The closure now shares the cell, so the cell can end up in a cycle
          // (a closure stored in a variable it captures). Let the collector see it.
          cell->track();
          function->upvalues.push_back(std::move(cell));
        }
        setReg(instruction.a, Value(std::move(function)));
        break;
      }

      case OpCode::GETUPVAL: {
        const std::vector<CellPtr>& upvalues = frames_.back().upvalues;
        if (instruction.b < 0 || static_cast<std::size_t>(instruction.b) >= upvalues.size()) {
          fail("upvalue index out of range: " + std::to_string(instruction.b), line, col);
        }
        const CellPtr& cell = upvalues[static_cast<std::size_t>(instruction.b)];
        // A closure built by hand or by a malformed chunk can carry a null
        // upvalue; dereferencing it would crash instead of raising.
        if (!cell) fail("undefined upvalue: " + std::to_string(instruction.b), line, col);
        setReg(instruction.a, cell->value);
        break;
      }

      case OpCode::SETUPVAL: {
        std::vector<CellPtr>& upvalues = frames_.back().upvalues;
        if (instruction.b < 0 || static_cast<std::size_t>(instruction.b) >= upvalues.size()) {
          fail("upvalue index out of range: " + std::to_string(instruction.b), line, col);
        }
        CellPtr& cell = upvalues[static_cast<std::size_t>(instruction.b)];
        if (!cell) fail("undefined upvalue: " + std::to_string(instruction.b), line, col);
        cell->value = getReg(instruction.a);
        break;
      }

      case OpCode::NEWTABLE: {
        // A safe point, like CLOSURE: tables are what cycles are made of, and a
        // program that only builds self-referencing tables creates no closure.
        gcCollectIfNeeded();
        if (instruction.c == 0) {
          // `b` is a capacity hint, not the number of elements. The array
          // starts empty; `SETTABLE` with an index equal to the current
          // length grows it, and `push` grows it from the end. Creating `b`
          // nils would make `len(arr)` report the hint instead of the real
          // size (PHASE 6c fix).
          setReg(instruction.a, Value(makeArray()));
        } else if (instruction.c == 1) {
          setReg(instruction.a, Value(makeMap()));
        } else {
          fail("invalid table kind: " + std::to_string(instruction.c), line, col);
        }
        break;
      }

      case OpCode::GETTABLE: {
        // A safe point: a long-running loop that only mutates self-referencing
        // tables creates cycles without allocating a new table or closure, so
        // without this point the collector never runs. The operands live in
        // registers, so the collector sees them.
        gcCollectIfNeeded();
        const Value& object = getReg(instruction.b);
        if (instruction.c >= 0) {
          const Value& index = getReg(instruction.c);
          setReg(instruction.a, ops::indexGet(*this, object, index, line, col));
        } else {
          const std::string& name = nameAt(chunk, -instruction.c - 1);
          // The compiler marks a member access that is only a call callee
          // (`xs.push(i)`): its value never escapes, so the bound method comes
          // from the cache and no closure is allocated per call. A member that
          // is not a builtin method (a field, a class method, `length`) falls
          // through to the ordinary read.
          if (instruction.e != 0) {
            Value method;
            if (boundMethodFor(object, name, method)) {
              setReg(instruction.a, std::move(method));
              break;
            }
          }
          setReg(instruction.a, ops::memberGet(*this, object, name, line, col));
        }
        break;
      }

      case OpCode::SETTABLE: {
        // The write half of the table safe point above: a cycle born here is
        // collected even when the program creates no further table.
        gcCollectIfNeeded();
        Value value = getReg(instruction.a);
        const Value& object = getReg(instruction.b);
        if (instruction.c >= 0) {
          const Value& index = getReg(instruction.c);
          ops::indexSet(*this, object, index, std::move(value), line, col);
        } else {
          const std::string& name = nameAt(chunk, -instruction.c - 1);
          ops::memberSet(*this, object, name, std::move(value), line, col);
        }
        break;
      }

      case OpCode::ITER: {
        // The cursor starts as nil (the compiler loads it that way), so the
        // first ITER can initialize it from the iterable's own shape.
        const Value iterable = getReg(instruction.b);
        Value cursor = getReg(instruction.c);
        // `d >= 0` means the loop has a value variable (`for k, v in map`), so
        // ITER yields the paired value too; `-1` means the loop only wants the
        // item. Only a map has a paired value, so any other iterable is an
        // error rather than a silent nil.
        const bool wantValue = instruction.d >= 0;
        // Only a map has a paired value, so a `for k, v` over any other
        // iterable is the same runtime error the retired `$mapValue` helper
        // raised, worded from the iterable's own type name.
        auto rejectKeyValue = [&]() {
          fail(std::string("key/value iteration ('for k, v in ...') requires a map, got '") +
                   iterable.typeName() + "'",
               line, col);
        };
        Value value;
        Value item;
        bool done = false;

        if (iterable.isArray()) {
          if (wantValue) rejectKeyValue();
          if (!cursor.isNil() && !cursor.isInt()) {
            fail("invalid array iteration state", line, col);
          }
          const int64_t index = cursor.isNil() ? 0 : cursor.asInt();
          if (index < 0 || static_cast<std::size_t>(index) >= iterable.arr().items.size()) {
            done = true;
          } else {
            item = iterable.arr().items[static_cast<std::size_t>(index)];
            cursor = Value(static_cast<int64_t>(index + 1));
          }
        } else if (iterable.isStr()) {
          if (wantValue) rejectKeyValue();
          if (!cursor.isNil() && !cursor.isInt()) {
            fail("invalid string iteration state", line, col);
          }
          // The cursor is a byte offset, not a character index: the step only
          // reads the lead byte at the cursor and skips its continuation bytes,
          // so a loop over an n-character string costs O(n) rather than
          // rescanning from the start (and rebuilding the whole character
          // vector) on every turn, which was O(n^2). The WASM backend has
          // always used this shape. `nil` still means "start at the first byte".
          const std::string& text = iterable.asStr();
          const std::size_t size = text.size();
          const int64_t offset = cursor.isNil() ? 0 : cursor.asInt();
          if (offset < 0 || static_cast<std::size_t>(offset) >= size) {
            done = true;
          } else {
            std::size_t end = static_cast<std::size_t>(offset) + 1;
            while (end < size && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) ++end;
            item = Value(text.substr(static_cast<std::size_t>(offset),
                                     end - static_cast<std::size_t>(offset)));
            cursor = Value(static_cast<int64_t>(end));
          }
        } else if (iterable.isMap()) {
          if (!cursor.isNil() && !cursor.isInt()) {
            fail("invalid map iteration state", line, col);
          }
          const int64_t index = cursor.isNil() ? 0 : cursor.asInt();
          if (index < 0 || static_cast<std::size_t>(index) >= iterable.map().entries.size()) {
            done = true;
          } else {
            const auto& entry = iterable.map().entries[static_cast<std::size_t>(index)];
            item = Value(entry.first);
            if (wantValue) value = entry.second;
            cursor = Value(static_cast<int64_t>(index + 1));
          }
        } else if (iterable.isRange()) {
          if (wantValue) rejectKeyValue();
          const Range& range = iterable.range();
          if (cursor.isNil()) cursor = Value(range.start);
          if (!cursor.isInt()) fail("invalid range iteration state", line, col);

          const bool ascending = range.start <= range.end;
          const int64_t current = cursor.asInt();
          const bool inBounds =
              ascending ? (range.inclusive ? current <= range.end : current < range.end)
                        : (range.inclusive ? current >= range.end : current > range.end);
          if (!inBounds) {
            done = true;
          } else {
            item = Value(current);
            // Unsigned arithmetic keeps INT64_MIN/MAX bounds well-defined.
            const int64_t next =
                ascending ? static_cast<int64_t>(static_cast<uint64_t>(current) + 1ULL)
                          : static_cast<int64_t>(static_cast<uint64_t>(current) - 1ULL);
            cursor = Value(next);
          }
        } else {
          fail(std::string("cannot iterate over a value of type '") + iterable.typeName() + "'",
               line, col);
        }
        // Persist the advanced cursor; without this the loop would restart
        setReg(instruction.c, std::move(cursor));
        if (wantValue) setReg(instruction.d, done ? Value() : std::move(value));
        setReg(instruction.a, done ? Value() : std::move(item));
        setReg(instruction.e, Value(done));
        break;
      }

      case OpCode::IN: {
        const Value& needle = getReg(instruction.b);
        const Value& haystack = getReg(instruction.c);
        setReg(instruction.a, Value(ops::contains(*this, needle, haystack, line, col)));
        break;
      }

      // The arena scope (PHASE 14.1, the implicit loop mark). The interpreter
      // reclaims through the cycle collector, so it has no arena: the mark is
      // `0` and the release is a no-op, exactly as the `arenaMark()`/
      // `arenaRelease()` builtins answer here.
      case OpCode::ARENA_MARK:
        reg(instruction.a) = Value(static_cast<std::int64_t>(0));
        break;

      case OpCode::ARENA_RELEASE:
        break;

      case OpCode::HALT:
        leaveFrame(Value());
        return Value();
    }
  }
  return Value();
}

const Value* VM::findGlobal(const std::string& name) const {
  std::lock_guard<std::recursive_mutex> lock(shared_->mutex);
  auto it = shared_->globals.find(name);
  return it == shared_->globals.end() ? nullptr : &it->second;
}

std::string VM::namespaceHint(const std::string& name) const {
  std::lock_guard<std::recursive_mutex> lock(shared_->mutex);
  const std::uint64_t generation = shared_->globalsGeneration.load(std::memory_order_relaxed);
  if (generation != hintCacheGeneration_) {
    hintCache_.clear();
    hintCacheGeneration_ = generation;
  } else if (auto cached = hintCache_.find(name); cached != hintCache_.end()) {
    // The hint depends on the globals table only, so the same name asked twice
    // with no write in between is answered without walking the namespaces
    // again. That is the repeated-typo case a REPL hits.
    return cached->second;
  }
  ++hintWalks_;
  // Breadth-first over the visible global tables, so the shortest path to
  // `name` wins and the shallowest namespace is suggested first. Only maps are
  // descended into, `visited` makes a table that contains itself (or a cycle of
  // tables) terminate, and the depth cap keeps a deeply nested user map from
  // turning the diagnostic into a long walk.
  struct Frame {
    const Map* map;
    std::string path;
    int depth;
  };
  constexpr int kMaxDepth = 8;
  std::vector<Frame> queue;
  std::unordered_set<const Map*> visited;
  // Seeds are visited in sorted order so the suggestion is deterministic: the
  // globals table is an unordered_map, and two tables holding the same member
  // must not make the message depend on hash order.
  std::vector<std::string> roots;
  for (const auto& entry : shared_->globals) {
    // Hidden globals (`$module$...`, `$imp$...` and the `$`-helpers) are not
    // reachable from source, so they are never a useful suggestion.
    if (!entry.first.empty() && entry.first[0] == '$') continue;
    if (entry.second.isMap()) roots.push_back(entry.first);
  }
  std::sort(roots.begin(), roots.end());
  for (const std::string& root : roots) {
    const Map* map = &shared_->globals.at(root).map();
    if (visited.insert(map).second) queue.push_back({map, root, 1});
  }
  std::string hint;
  for (std::size_t i = 0; i < queue.size(); ++i) {
    const Frame frame = queue[i];
    if (frame.map->get(name) != nullptr) {
      hint = frame.path + "." + name;
      break;
    }
    if (frame.depth >= kMaxDepth) continue;
    for (const auto& entry : frame.map->entries) {
      if (!entry.second.isMap()) continue;
      const Map* child = &entry.second.map();
      if (visited.insert(child).second) {
        queue.push_back({child, frame.path + "." + entry.first, frame.depth + 1});
      }
    }
  }
  // Store the answer, the empty "no hint" one included, so a repeated miss is
  // a lookup. Bounded so a long session cannot grow the cache without limit.
  shared_->hintCacheActive.store(true, std::memory_order_relaxed);
  if (hintCache_.size() >= kMaxHintCacheEntries) hintCache_.clear();
  hintCache_.emplace(name, hint);
  return hint;
}

// ------------------------------------------------------------------- threads

std::int64_t VM::threadStart(const Value& callee, std::vector<Value> args) {
  if (!callee.isFunc()) {
    fail(std::string("threadStart() expects a function, got '") + callee.typeName() + "'");
  }
  std::shared_ptr<VM> child = fork();
  return threads_->start([child, callee, args = std::move(args)]() mutable {
    return child->call(callee, std::move(args), 0, 0);
  });
}

Value VM::threadJoin(std::int64_t id) { return threads_->join(id); }

bool VM::threadIsAlive(std::int64_t id) { return threads_->isAlive(id); }

void VM::threadYield() { std::this_thread::yield(); }

void VM::threadSleep(std::int64_t ms) {
  if (ms <= 0) {
    std::this_thread::yield();
    return;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

std::int64_t VM::threadCurrentId() {
  return static_cast<std::int64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
}

std::int64_t VM::mutexCreate() { return threads_->createMutex(); }

void VM::mutexLock(std::int64_t id) { threads_->lockMutex(id); }

void VM::mutexUnlock(std::int64_t id) { threads_->unlockMutex(id); }

std::int64_t VM::channelCreate(std::int64_t capacity) { return threads_->createChannel(capacity); }

void VM::channelSend(std::int64_t id, Value value) { threads_->sendChannel(id, std::move(value)); }

Value VM::channelReceive(std::int64_t id) { return threads_->receiveChannel(id); }

void VM::channelClose(std::int64_t id) { threads_->closeChannel(id); }
