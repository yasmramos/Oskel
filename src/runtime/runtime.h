#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "core/errors.h"
#include "core/value.h"
#include "frontend/lexer.h"
#include "platform.h"

// Engine interface shared by the AST interpreter (PHASE 2) and the bytecode
// VM (PHASE 3-6).
//
// Everything the standard library needs from the engine goes through this
// class, so a builtin such as `map`, `filter` or `sort` can invoke a Oskel
// function without knowing whether the caller is the interpreter or the VM.
// That is what lets PHASE 6 run the stdlib against VM closures instead of
// re-entering the AST.
//
// The per-type semantics (indexing, members, operators) live in `ops.h`; this
// class only declares the hooks that need engine state (globals, call stack,
// error reporting).
class Runtime {
 public:
  explicit Runtime(Platform& platform) : platform_(&platform) {}
  virtual ~Runtime() = default;

  // Host boundary: nothing below this class may call libc or <iostream>
  // directly. The dev engine injects `platformPosix()`; the freestanding
  // runtime injects its own implementation.
  Platform& platform() const { return *platform_; }

  // Calls `callee` with `args`, reporting errors at `line`/`col`.
  virtual Value call(const Value& callee, std::vector<Value> args, int line, int col) = 0;

  virtual void defineGlobal(const std::string& name, Value value, bool isImmutable = false) = 0;

  // Throws a RuntimeError, defaulting the position to the current expression
  // when `line`/`col` are 0.
  // Non-virtual on purpose: compilers only honour `[[noreturn]]` on direct
  // calls, so every `fail()` call site is known not to return. The actual
  // throwing is delegated to the virtual `raise()`.
  [[noreturn]] void fail(const std::string& message, int line = 0, int col = 0) const {
    raise(message, line, col);
    std::abort();  // unreachable: `raise()` must throw
  }

  // Engine-specific error reporting. Must throw and never return.
  virtual void raise(const std::string& message, int line, int col) const = 0;

  // A member write can replace a method, which invalidates any bound-method
  // cache an engine keeps (the VM caches one per receiver and name).
  virtual void invalidateBoundMethods() {}
  // A map's contents changed. The VM drops its "did you mean" namespace index,
  // which describes the global tables; an engine without that diagnostic
  // ignores it. Called on the map write path, so an override must be cheap.
  virtual void noteMapMutation() {}
  virtual Value indexGet(const Value& object, const Value& index, int line, int col) = 0;
  virtual void indexSet(const Value& object, const Value& index, Value value, int line, int col) = 0;
  virtual Value memberGet(const Value& object, const std::string& name, int line, int col) = 0;
  virtual void memberSet(const Value& object, const std::string& name, Value value, int line, int col) = 0;
  virtual Value binary(Tok op, const Value& left, const Value& right, int line, int col) = 0;
  virtual bool lessThan(const Value& left, const Value& right, int line, int col) = 0;

  // OS threads and the synchronization primitives (PHASE 15.1). The VM backs
  // them with real `std::thread`s; an engine without a thread runtime reports
  // the feature instead of pretending. The default implementations keep the
  // interface honest for any other Runtime subclass.
  virtual std::int64_t threadStart(const Value& callee, std::vector<Value> args) {
    (void)callee;
    (void)args;
    fail("threads are not available in this engine");
  }
  virtual Value threadJoin(std::int64_t id) {
    (void)id;
    fail("threads are not available in this engine");
  }
  virtual bool threadIsAlive(std::int64_t id) {
    (void)id;
    fail("threads are not available in this engine");
  }
  virtual void threadYield() {}
  virtual void threadSleep(std::int64_t ms) {
    (void)ms;
    fail("threads are not available in this engine");
  }
  virtual std::int64_t threadCurrentId() { return 0; }
  virtual std::int64_t mutexCreate() { fail("threads are not available in this engine"); }
  virtual void mutexLock(std::int64_t id) {
    (void)id;
    fail("threads are not available in this engine");
  }
  virtual void mutexUnlock(std::int64_t id) {
    (void)id;
    fail("threads are not available in this engine");
  }
  virtual std::int64_t channelCreate(std::int64_t capacity) {
    (void)capacity;
    fail("threads are not available in this engine");
  }
  virtual void channelSend(std::int64_t id, Value value) {
    (void)id;
    (void)value;
    fail("threads are not available in this engine");
  }
  virtual Value channelReceive(std::int64_t id) {
    (void)id;
    fail("threads are not available in this engine");
  }
  virtual void channelClose(std::int64_t id) {
    (void)id;
    fail("threads are not available in this engine");
  }

  void addNative(const std::string& name, NativeFn fn) {
    defineGlobal(name, makeNative(name, std::move(fn)));
  }

  // Keeps a host object alive for the engine's lifetime. A C callback stub can
  // be stored by C and invoked later (an `atexit` handler), so it must not be
  // released when the `extern "C"` call that registered it returns
  // (BACKLOG §6 item 27).
  template <typename T>
  void retainHostObject(Ref<T> object) {
    hostObjects_.push_back(Ref<RefCounted>::retaining(object.get()));
  }

  std::string sourceName;
  std::vector<std::string> scriptArgs;
  std::vector<Frame> stack;
  // Interpreted calls keep their frames on the heap, so this is a
  // runaway-recursion backstop rather than a C++ stack limit. 100000 leaves
  // room for real recursive programs while still stopping an infinite one.
  int maxDepth = 100000;
  int depth = 0;
  int currentLine = 1;
  int currentCol = 1;

 protected:
  // Derived engines that do not bring their own Platform get the development
  // implementation.
  Runtime() : platform_(&platformPosix()) {}

 private:
  Platform* platform_ = nullptr;
  std::vector<Ref<RefCounted>> hostObjects_;
};
