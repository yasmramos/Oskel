// Stress tests for the cycle collector (src/core/gc.h), on GoogleTest.
//
// They are deterministic (they count tracked objects, never bytes), so they run
// on every platform and every build. The sanitizer configuration
// (`-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined`) turns the same cases into
// use-after-free and leak checks, which is the point of keeping them small and
// self-contained.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "core/gc.h"
#include "core/value.h"

namespace {

// A clean starting point: garbage from an earlier case cannot skew a count.
std::size_t settledCount() {
  gcCollect();
  return gcTrackedCount();
}

}  // namespace

TEST(GcStress, MassCyclesAreReclaimed) {
  const std::size_t base = settledCount();
  for (int i = 0; i < 200000; ++i) {
    ArrayPtr cycle = makeArray();
    cycle->items.push_back(Value(cycle));
    if ((i & 4095) == 0) gcCollectIfNeeded();
    // The trigger policy is bounded, so the garbage of a cycle-heavy loop
    // cannot pile up past a few thresholds.
    ASSERT_LE(gcTrackedCount(), base + 4 * kGcMinThreshold);
  }
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(GcStress, LongChainIsFreed) {
  const std::size_t base = settledCount();
  {
    ArrayPtr head;
    for (int i = 0; i < 50000; ++i) {
      ArrayPtr node = makeArray();
      node->items.push_back(Value(head));
      head = std::move(node);
    }
    EXPECT_EQ(gcTrackedCount(), base + 50000);
  }
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(GcStress, RingIsCollected) {
  const std::size_t base = settledCount();
  {
    ArrayPtr first = makeArray();
    ArrayPtr previous = first;
    for (int i = 0; i < 10000; ++i) {
      ArrayPtr node = makeArray();
      previous->items.push_back(Value(node));
      previous = node;
    }
    previous->items.push_back(Value(first));
  }
  // Reference counting alone cannot break the ring.
  EXPECT_EQ(gcTrackedCount(), base + 10001);
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(GcStress, LargeLiveSetIsCountedAndFreed) {
  const std::size_t base = settledCount();
  std::vector<MapPtr> live;
  live.reserve(20000);
  for (int i = 0; i < 20000; ++i) {
    MapPtr map = makeMap();
    map->set("i", Value(static_cast<std::int64_t>(i)));
    live.push_back(std::move(map));
  }
  EXPECT_EQ(gcTrackedCount(), base + 20000);
  live.clear();
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(GcStress, AllocationStormWithCollectionKeepsTheHeapFlat) {
  const std::size_t base = settledCount();
  for (int round = 0; round < 20; ++round) {
    std::vector<ArrayPtr> batch;
    batch.reserve(5000);
    for (int i = 0; i < 5000; ++i) {
      ArrayPtr array = makeArray();
      array->items.push_back(Value(makeMap()));
      batch.push_back(std::move(array));
    }
    batch.clear();
    gcCollectIfNeeded();
  }
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}
