#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "core/value.h"

// Number of live worker threads (not counting the main thread). The cycle
// collector uses it to stay quiescent while workers can still mutate the heap.
// The counter lives in core (gc.cpp) so `oskelc`, which links the front end
// without the runtime, still resolves it.
std::size_t runtimeThreadCount();
void runtimeThreadStarted();
void runtimeThreadFinished();

// OS-thread runtime for the development VM (PHASE 15.1).
//
// Threads share the VM's heap and global table. The VM itself is forked per
// worker, so each thread has its own registers and frames while the values it
// reads and writes are shared. `Mutex` and `Channel` are the language-level
// synchronization points; the atomic refcount in `value.h` makes moving a
// value across a thread boundary safe.
class ThreadManager {
 public:
  using Body = std::function<Value()>;

  ThreadManager() = default;
  ~ThreadManager();
  ThreadManager(const ThreadManager&) = delete;
  ThreadManager& operator=(const ThreadManager&) = delete;

  std::int64_t start(Body body);
  Value join(std::int64_t id);
  bool isAlive(std::int64_t id);

  std::int64_t createMutex();
  void lockMutex(std::int64_t id);
  void unlockMutex(std::int64_t id);

  std::int64_t createChannel(std::int64_t capacity);
  void sendChannel(std::int64_t id, Value value);
  Value receiveChannel(std::int64_t id);
  void closeChannel(std::int64_t id);

 private:
  struct Record {
    std::thread thread;
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    bool joined = false;
    Value result;
  };

  struct ChannelState {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Value> queue;
    std::size_t capacity = 0;
    bool closed = false;
  };

  std::mutex mutex_;
  std::unordered_map<std::int64_t, std::shared_ptr<Record>> threads_;
  std::unordered_map<std::int64_t, std::shared_ptr<std::mutex>> mutexes_;
  std::unordered_map<std::int64_t, std::shared_ptr<ChannelState>> channels_;
  std::int64_t nextId_ = 1;
};
