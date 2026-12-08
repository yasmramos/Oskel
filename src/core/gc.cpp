#include "core/gc.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <mutex>
#include <vector>

#include "runtime/threading.h"

namespace {

// Every live tracked object, as an intrusive doubly linked list. Worker
// threads can track cells and collections while the collector is idle, so the
// list and its counters are guarded. A collection itself only runs when no
// worker is alive (see gcCollect), which keeps the per-node scratch fields
// single-threaded.
std::recursive_mutex registryMutex;
GcNode* registryHead = nullptr;
std::atomic<std::size_t> workerThreads{0};
std::atomic<std::size_t> trackedCount{0};

// Tracked objects created since the last collection, and how many it takes to
// trigger the next one (see `gcThresholdFor`).
std::atomic<std::size_t> createdSinceCollect{0};
std::size_t threshold = kGcMinThreshold;

bool collecting = false;

}  // namespace

std::size_t runtimeThreadCount() { return workerThreads.load(); }
void runtimeThreadStarted() { ++workerThreads; }
void runtimeThreadFinished() { --workerThreads; }

namespace {

void subtractReference(GcNode& child, void*) { --child.trial; }

void markReachable(GcNode& child, void* context) {
  if (child.reachable) return;
  child.reachable = true;
  static_cast<std::vector<GcNode*>*>(context)->push_back(&child);
}

}  // namespace

GcNode::GcNode(const Ops& opsTable, bool tracked) : ops(&opsTable) {
  if (tracked) link();
}

GcNode::GcNode(const GcNode& other) : ops(other.ops) {
  if (other.linked) link();
}

GcNode::~GcNode() {
  if (linked) unlink();
}

void GcNode::track() {
  if (!linked) link();
}

void GcNode::link() {
  std::lock_guard<std::recursive_mutex> lock(registryMutex);
  next = registryHead;
  if (registryHead) registryHead->prev = this;
  registryHead = this;
  ++trackedCount;
  ++createdSinceCollect;
  linked = true;
}

void GcNode::unlink() {
  std::lock_guard<std::recursive_mutex> lock(registryMutex);
  if (prev) {
    prev->next = next;
  } else {
    registryHead = next;
  }
  if (next) next->prev = prev;
  prev = nullptr;
  next = nullptr;
  --trackedCount;
  linked = false;
}

void gcCollect() {
  // Cycles are only collected while the program is single-threaded. A worker
  // may hold a cycle that is unreachable from the main root set, and the
  // collector has no stop-the-world protocol yet; skipping the collection is
  // safe (it only delays freeing) and lets a worker allocate freely. The next
  // safe point after the last join reclaims those cycles.
  if (runtimeThreadCount() > 0) return;
  std::lock_guard<std::recursive_mutex> registryLock(registryMutex);
  // A collection may release an object whose destructor reaches back into the
  // collector; that nested call has nothing safe to do, so it is ignored in
  // release builds and asserted in debug builds.
  if (collecting) {
    assert(false && "gcCollect is not reentrant");
    return;
  }
  collecting = true;
  struct Done {
    ~Done() { collecting = false; }
  } done;

  // 1. Every object starts with all of its references counted as external.
  for (GcNode* node = registryHead; node; node = node->next) {
    node->trial = static_cast<long>(node->ops->refCount(*node));
    node->reachable = false;
  }

  // 2. Remove the references that come from other tracked objects.
  for (GcNode* node = registryHead; node; node = node->next) {
    node->ops->visit(*node, subtractReference, nullptr);
  }

  // 3. What still has references is held from outside: it and everything it
  //    can reach is alive.
  std::vector<GcNode*> pending;
  for (GcNode* node = registryHead; node; node = node->next) {
    if (node->trial > 0) {
      node->reachable = true;
      pending.push_back(node);
    }
  }
  while (!pending.empty()) {
    GcNode* node = pending.back();
    pending.pop_back();
    node->ops->visit(*node, markReachable, &pending);
  }

  // 4. The rest only references itself. Pin every garbage object first so that
  //    clearing one cannot free another while it is still being visited, then
  //    clear them all and let the pins release the memory.
  std::vector<GcNode*> garbage;
  for (GcNode* node = registryHead; node; node = node->next) {
    if (!node->reachable) garbage.push_back(node);
  }
  std::vector<std::shared_ptr<void>> pins;
  pins.reserve(garbage.size());
  for (GcNode* node : garbage) pins.push_back(node->ops->pin(*node));
  for (GcNode* node : garbage) node->ops->clear(*node);
  pins.clear();

  createdSinceCollect = 0;
  threshold = gcThresholdFor(trackedCount.load());
}

std::size_t gcThresholdFor(std::size_t liveObjects) {
  return std::clamp(liveObjects, kGcMinThreshold, kGcMaxThreshold);
}

void gcCollectIfNeeded() {
  if (runtimeThreadCount() > 0) return;
#ifdef OSKEL_GC_STRESS
  // Test builds collect at every safe point to flush out objects the collector
  // would free while they are still in use.
  gcCollect();
#else
  if (createdSinceCollect.load() >= threshold) gcCollect();
#endif
}

std::size_t gcTrackedCount() { return trackedCount.load(); }
