#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <memory>
#include <unordered_map>
#include <vector>

#include "bytecode.h"
#include "core/value.h"

// Just-in-time compiler for the development engine.
//
// The JIT belongs to `oskel` (run, REPL, `-e`) only. `oskelc` and the AOT runtime
// never link it: the product is compiled ahead of time, so a JIT there would
// violate the "no VM-only features" rule (DEVELOPMENT.md §6). It is also the reason
// the AOT backend must stay able to reject this header (the compiler boundary
// check forbids it there).
//
// The compiled subset is a *leaf* proto -- no `CALL`, no `CLOSURE`, no
// collections, no globals -- whose body a dataflow analysis proves only ever
// manipulates `nil`, `bool`, `int`, `float` and `double`. Those values carry no
// reference count, so the generated code touches neither the heap nor the
// cycle collector: it is a pure scalar function that makes no call back into
// the runtime. A proto outside the subset is simply not compiled and keeps
// running on the interpreter, so the JIT can never change a program's result;
// it only changes how fast the subset runs.
//
// The bytecode contract is untouched: no new opcode, no superinstruction, no
// inline cache and no runtime specialization (DEVELOPMENT.md §3.3/§6). The lowering
// has the same 1:1 shape the AOT backend uses and goes through the same
// `native/codegen.h` x86-64 assembler, so no external JIT library is needed
// (DEVELOPMENT.md §5.1).

// Executable memory holding one compiled function. It is mapped read/write,
// filled, then re-protected read/execute, so the mapping is never writable and
// executable at the same time.
class JitCode {
 public:
  JitCode() = default;
  ~JitCode();
  JitCode(JitCode&& other) noexcept;
  JitCode& operator=(JitCode&& other) noexcept;
  JitCode(const JitCode&) = delete;
  JitCode& operator=(const JitCode&) = delete;

  // Copies `bytes` into fresh executable memory. Returns false on failure or
  // when this host has no JIT backend (the caller then interprets the proto).
  bool assign(const std::vector<std::uint8_t>& bytes);

  void* entry() const { return entry_; }
  bool empty() const { return entry_ == nullptr; }

 private:
  void release();

  void* mapping_ = nullptr;
  std::size_t mappingSize_ = 0;
  void* entry_ = nullptr;
};

// One compiled proto: an executable entry point plus the arity it was compiled
// for. The native convention is `void entry(const Value* args, int64_t argc,
// Value* out)`: it reads `args[0 .. numParams - 1]` and writes the returned
// value to `*out`.
class JitFunction {
 public:
  using Entry = void (*)(const Value* args, std::int64_t argc, Value* out);

  JitFunction(JitCode code, int numParams, std::vector<VType> paramTags)
      : code_(std::move(code)), numParams_(numParams), paramTags_(std::move(paramTags)) {}

  int numParams() const { return numParams_; }

  // Runs the native code. `args` must hold exactly `numParams` values and each
  // value must have the tag the proto was compiled for. Both are checked here;
  // a mismatch throws `std::logic_error` (`VM::jitFor` checks the same contract
  // before calling).
  Value call(const std::vector<Value>& args) const;

  // The same contract over a borrowed window: `CALL` passes the caller's
  // register slice, so a JIT-eligible call allocates no temporary vector.
  Value call(const Value* args, std::size_t argc) const;

 private:
  JitCode code_;
  int numParams_ = 0;
  std::vector<VType> paramTags_;
};

// True when this host has a JIT backend at all: x86-64 Linux and x86-64 macOS,
// because the emitter produces x86-64 System V code. False everywhere else,
// including Windows and Apple Silicon, where every proto keeps running on the
// interpreter.
bool jitHostSupported();

// Why `jitHostSupported()` is false, phrased for the user; empty when the
// backend exists. A build that cannot JIT says so at startup instead of
// silently interpreting (BACKLOG §5 item 6).
std::string jitUnsupportedReason();

// Compiles `proto` to machine code, or returns nullptr when it is outside the
// supported subset or this host has no backend. Exposed for tests; production
// goes through `Jit::get`, which caches the result.
std::unique_ptr<JitFunction> jitCompile(const Bytecode& proto);

// True when `args` have exactly the tags the compiled proto expects. The VM
// uses this before entering a JIT function; an unannotated parameter accepts
// only `int`, preserving the pre-float contract.
bool jitAcceptsArguments(const Bytecode& proto, const std::vector<Value>& args);

// The same check over a borrowed window (see `JitFunction::call`).
bool jitAcceptsArguments(const Bytecode& proto, const Value* args, std::size_t argc);

// Per-VM cache of compiled protos. The cache holds a strong reference to each
// proto it compiled, so a proto address can never be reused by a different
// proto while its entry is cached. Single-threaded, like the VM.
//
// The cache is bounded: a long REPL session creates a fresh `Bytecode` per
// entry, and an unbounded cache would hold every one of them (and its
// executable mapping) alive forever. When the cap is reached the oldest entry
// is dropped, mapping included; a proto that comes back later is simply
// recompiled. `get` returns a pointer that stays valid until the next `get`
// that evicts it, which is all a caller needs — the VM uses it immediately.
class Jit {
 public:
  Jit() = default;

  // Returns the compiled function for `proto`, compiling it on first call.
  // Returns nullptr when the proto is outside the subset. This is the direct
  // API: tools and tests that already decided to compile use it.
  JitFunction* get(const std::shared_ptr<const Bytecode>& proto);

  // Tiered entry used by the VM. A proto whose body has a loop is compiled on
  // its first eligible call: a call counter never fires for a function called
  // once that loops for millions of iterations, and the loop repays the
  // compilation immediately. A leaf without a loop stays interpreted for the
  // first `kHotThreshold - 1` calls and is compiled at the threshold. A proto
  // outside the subset is analyzed once and then reported as a miss without
  // recompiling. Returns nullptr for a cold or rejected proto.
  JitFunction* getHot(const std::shared_ptr<const Bytecode>& proto);

  // Drops every compiled function.
  void clear() {
    functions_.clear();
    order_.clear();
  }

  // Entries kept before the oldest is evicted. A REPL entry is small, so this
  // is far more than a session compiles in practice; it exists to bound a
  // session that never ends, not to bound a hot path.
  static constexpr std::size_t kMaxEntries = 256;

  // Eligible calls a loop-free proto receives before the VM compiles it. Four
  // keeps a one-off call out of the JIT; a proto with a loop does not wait,
  // because one call can run the loop millions of times. The first calls run
  // on the interpreter, so tiering cannot change a result.
  static constexpr std::uint32_t kHotThreshold = 4;

  std::size_t size() const { return functions_.size(); }

  // Number of protos that were successfully compiled (a proto outside the
  // subset is cached as a miss but not counted).
  std::size_t compiledCount() const {
    std::size_t count = 0;
    for (const auto& item : functions_) {
      if (item.second.function) ++count;
    }
    return count;
  }

 private:
  struct Entry {
    std::shared_ptr<const Bytecode> proto;  // keeps the address stable
    std::unique_ptr<JitFunction> function;
    // The proto's `revision` when `function` was compiled. A mismatch means
    // the caller edited the proto after the entry was built, so the compiled
    // body no longer describes it and must be replaced.
    std::uint64_t revision = 0;
    std::uint32_t calls = 0;
    bool attempted = false;  // compiled, or known outside the subset
  };
  std::unordered_map<const Bytecode*, Entry> functions_;
  std::deque<const Bytecode*> order_;  // insertion order, oldest first
};
