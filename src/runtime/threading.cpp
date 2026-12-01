#include "runtime/threading.h"

#include <exception>
#include <utility>

#include "core/errors.h"

ThreadManager::~ThreadManager() {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto& entry : threads_) {
    if (entry.second->thread.joinable()) entry.second->thread.detach();
  }
}

std::int64_t ThreadManager::start(Body body) {
  auto record = std::make_shared<Record>();
  std::int64_t id;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    id = nextId_++;
    threads_[id] = record;
  }

  runtimeThreadStarted();
  try {
    record->thread = std::thread([record, body = std::move(body)]() mutable {
      Value result;
      try {
        result = body();
      } catch (const RuntimeError& error) {
        result = makeError(error.message);
      } catch (const std::exception& error) {
        result = makeError(error.what());
      } catch (...) {
        result = makeError("worker thread failed with an unknown error");
      }
      // Release the child VM (and the values it rooted) before the worker is
      // removed from the active set, so a collection after the join cannot see
      // a half-destroyed runtime.
      body = Body();
      {
        std::lock_guard<std::mutex> lock(record->mutex);
        record->result = std::move(result);
        record->done = true;
      }
      record->cv.notify_all();
      runtimeThreadFinished();
    });
  } catch (...) {
    runtimeThreadFinished();
    std::lock_guard<std::mutex> lock(mutex_);
    threads_.erase(id);
    throw;
  }
  return id;
}

Value ThreadManager::join(std::int64_t id) {
  std::shared_ptr<Record> record;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = threads_.find(id);
    if (it == threads_.end()) return makeError("thread " + std::to_string(id) + " is not running");
    record = it->second;
  }
  {
    std::lock_guard<std::mutex> lock(record->mutex);
    if (record->joined) return makeError("thread " + std::to_string(id) + " was already joined");
    record->joined = true;
  }

  Value result;
  {
    std::unique_lock<std::mutex> lock(record->mutex);
    record->cv.wait(lock, [&record] { return record->done; });
    result = record->result;
  }
  if (record->thread.joinable()) record->thread.join();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    threads_.erase(id);
  }
  return result;
}

bool ThreadManager::isAlive(std::int64_t id) {
  std::shared_ptr<Record> record;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = threads_.find(id);
    if (it == threads_.end()) return false;
    record = it->second;
  }
  std::lock_guard<std::mutex> lock(record->mutex);
  return !record->done;
}

std::int64_t ThreadManager::createMutex() {
  auto mutex = std::make_shared<std::mutex>();
  std::lock_guard<std::mutex> lock(mutex_);
  const std::int64_t id = nextId_++;
  mutexes_[id] = std::move(mutex);
  return id;
}

void ThreadManager::lockMutex(std::int64_t id) {
  std::shared_ptr<std::mutex> mutex;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = mutexes_.find(id);
    if (it == mutexes_.end()) throw RuntimeError("mutex " + std::to_string(id) + " does not exist");
    mutex = it->second;
  }
  mutex->lock();
}

void ThreadManager::unlockMutex(std::int64_t id) {
  std::shared_ptr<std::mutex> mutex;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = mutexes_.find(id);
    if (it == mutexes_.end()) throw RuntimeError("mutex " + std::to_string(id) + " does not exist");
    mutex = it->second;
  }
  mutex->unlock();
}

std::int64_t ThreadManager::createChannel(std::int64_t capacity) {
  auto channel = std::make_shared<ChannelState>();
  if (capacity > 0) channel->capacity = static_cast<std::size_t>(capacity);
  std::lock_guard<std::mutex> lock(mutex_);
  const std::int64_t id = nextId_++;
  channels_[id] = std::move(channel);
  return id;
}

void ThreadManager::sendChannel(std::int64_t id, Value value) {
  std::shared_ptr<ChannelState> channel;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = channels_.find(id);
    if (it == channels_.end())
      throw RuntimeError("channel " + std::to_string(id) + " does not exist");
    channel = it->second;
  }
  std::unique_lock<std::mutex> lock(channel->mutex);
  if (channel->capacity > 0) {
    channel->cv.wait(
        lock, [&channel] { return channel->closed || channel->queue.size() < channel->capacity; });
  }
  if (channel->closed) throw RuntimeError("channel " + std::to_string(id) + " is closed");
  channel->queue.push_back(std::move(value));
  channel->cv.notify_all();
}

Value ThreadManager::receiveChannel(std::int64_t id) {
  std::shared_ptr<ChannelState> channel;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = channels_.find(id);
    if (it == channels_.end())
      throw RuntimeError("channel " + std::to_string(id) + " does not exist");
    channel = it->second;
  }
  std::unique_lock<std::mutex> lock(channel->mutex);
  channel->cv.wait(lock, [&channel] { return channel->closed || !channel->queue.empty(); });
  if (channel->queue.empty()) return makeError("channel " + std::to_string(id) + " is closed");
  Value value = channel->queue.front();
  channel->queue.pop_front();
  channel->cv.notify_all();
  return value;
}

void ThreadManager::closeChannel(std::int64_t id) {
  std::shared_ptr<ChannelState> channel;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = channels_.find(id);
    if (it == channels_.end())
      throw RuntimeError("channel " + std::to_string(id) + " does not exist");
    channel = it->second;
  }
  std::lock_guard<std::mutex> lock(channel->mutex);
  channel->closed = true;
  channel->cv.notify_all();
}
