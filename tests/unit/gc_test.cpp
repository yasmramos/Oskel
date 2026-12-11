// Tests for the cycle collector (src/core/gc.h), on GoogleTest.
//
// The checks are active in Release: GoogleTest does not compile them out.
// They count tracked objects instead of measuring memory, so the results are
// deterministic and independent of the allocator.

#include <gtest/gtest.h>

#include <cstdio>
#include <memory>

#include "core/gc.h"
#include "core/value.h"

namespace {

// Collects first so that garbage left by earlier tests does not skew a count.
std::size_t settledCount() {
  gcCollect();
  return gcTrackedCount();
}

TEST(Gc, SelfReferencingArray) {
  const std::size_t base = settledCount();
  {
    ArrayPtr array = makeArray();
    array->items.push_back(Value(array));
  }
  // Reference counting alone leaks it: the array still owns itself.
  EXPECT_EQ(gcTrackedCount(), base + 1);
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(Gc, SelfReferencingMap) {
  const std::size_t base = settledCount();
  {
    MapPtr map = makeMap();
    map->set("self", Value(map));
  }
  EXPECT_EQ(gcTrackedCount(), base + 1);
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(Gc, MutualCycle) {
  const std::size_t base = settledCount();
  {
    ArrayPtr a = makeArray();
    MapPtr b = makeMap();
    a->items.push_back(Value(b));
    b->set("back", Value(a));
  }
  EXPECT_EQ(gcTrackedCount(), base + 2);
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(Gc, AcyclicObjectsFreedWithoutTheCollector) {
  const std::size_t base = settledCount();
  {
    ArrayPtr outer = makeArray();
    outer->items.push_back(Value(makeArray()));
    outer->items.push_back(Value(makeMap()));
  }
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(Gc, ReferencedCycleSurvives) {
  const std::size_t base = settledCount();
  ArrayPtr array = makeArray();
  array->items.push_back(Value(array));
  array->items.push_back(Value(int64_t{7}));
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base + 1);
  EXPECT_EQ(array->items.size(), 2);
  EXPECT_EQ(array->items[1].asInt(), 7);
  EXPECT_TRUE(array->items[0].isArray() && &array->items[0].arr() == array.get());

  array = ArrayPtr();
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(Gc, EverythingReachableFromAnOutsideReferenceSurvives) {
  const std::size_t base = settledCount();
  ArrayPtr root = makeArray();
  {
    MapPtr child = makeMap();
    root->items.push_back(Value(child));
    child->set("parent", Value(root));
  }
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base + 2);
  EXPECT_TRUE(root->items[0].isMap());
  EXPECT_TRUE(root->items[0].map().get("parent") != nullptr);

  root = ArrayPtr();
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(Gc, GarbageNextToLiveObjects) {
  const std::size_t base = settledCount();
  ArrayPtr live = makeArray();
  live->items.push_back(Value(int64_t{1}));
  {
    ArrayPtr garbage = makeArray();
    garbage->items.push_back(Value(garbage));
  }
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base + 1);
  EXPECT_EQ(live->items.size(), 1);
}

// The shape behind every leak this collector exists for: a function stored in
// the cell it captures (a recursive closure).
TEST(Gc, FunctionAndCellCycle) {
  const std::size_t base = settledCount();
  {
    CellPtr cell = makeRef<Cell>();
    FuncPtr function = makeRef<Function>();
    function->name = "f";
    cell->value = Value(function);
    function->upvalues.push_back(cell);
    cell->track();
  }
  EXPECT_EQ(gcTrackedCount(), base + 2);
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

// `track()` is idempotent: an object already in the registry must not be linked
// a second time. A second link would splice the doubly linked list onto
// itself (the node would point at itself, `prev`/`next` corrupting the
// neighbours), and `trackedCount` would count it twice -- the collector would
// then free an object that is still reachable. Only `link()` lacks the guard;
// `track()` has it, and this pins it (BACKLOG §8 item 3).
TEST(Gc, TrackIsIdempotent) {
  const std::size_t base = settledCount();
  {
    ArrayPtr array = makeArray();
    array->track();
    array->track();
    array->track();
    EXPECT_EQ(gcTrackedCount(), base + 1);
  }
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(Gc, CellStaysAliveThroughAClosure) {
  const std::size_t base = settledCount();
  FuncPtr escaped;
  {
    CellPtr cell = makeRef<Cell>();
    cell->track();
    ArrayPtr captured = makeArray();
    captured->items.push_back(Value(int64_t{42}));
    cell->value = Value(captured);
    // The closure stores itself in the cell it captures, so cell and function
    // form a cycle that only the collector can break.
    escaped = makeRef<Function>();
    escaped->upvalues.push_back(cell);
    captured->items.push_back(Value(escaped));
  }
  gcCollect();
  // The outside handle keeps the function, its cell and the captured array
  // alive: three tracked objects reachable from `escaped`.
  EXPECT_EQ(gcTrackedCount(), base + 3);
  EXPECT_EQ(escaped->upvalues.size(), 1);
  EXPECT_TRUE(escaped->upvalues[0]->value.isArray());
  EXPECT_EQ(escaped->upvalues[0]->value.arr().items[0].asInt(), 42);

  escaped = FuncPtr();
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

TEST(Gc, RecursiveFunctionsSharingACellIsCollected) {
  const std::size_t base = settledCount();
  for (int i = 0; i < 100; ++i) {
    CellPtr cell = makeRef<Cell>();
    cell->track();
    FuncPtr even = makeRef<Function>();
    FuncPtr odd = makeRef<Function>();
    even->name = "even";
    odd->name = "odd";
    even->upvalues.push_back(cell);
    odd->upvalues.push_back(cell);
    // The cell holds a scope binding both functions, so the two functions and
    // the cell reference each other.
    MapPtr scope = makeMap();
    scope->set("even", Value(even));
    scope->set("odd", Value(odd));
    cell->value = Value(scope);
  }
  EXPECT_EQ(gcTrackedCount(), base + 400);
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

// State captured inside a std::function is invisible to the collector. Such an
// object looks referenced from outside, so it is kept (a leak at worst), never
// freed while something can still reach it.
TEST(Gc, ReferencesHiddenInNativesAreNeverFreed) {
  const std::size_t base = settledCount();
  FuncPtr method = makeRef<Function>();
  {
    ArrayPtr array = makeArray();
    array->items.push_back(Value(method));
    method->native = [array](Runtime&, std::vector<Value>&) { return Value(array); };
  }
  method = FuncPtr();
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base + 2);
}

// The trigger policy: the live count, clamped. The cap is what bounds the
// memory a program can accumulate in unreachable cycles -- without it the
// threshold grew with the live set, so a program holding ten million objects
// let ten million garbage ones pile up before the next pass.
TEST(Gc, ThresholdPolicyIsCapped) {
  EXPECT_EQ(gcThresholdFor(0), kGcMinThreshold);
  EXPECT_EQ(gcThresholdFor(1), kGcMinThreshold);
  EXPECT_EQ(gcThresholdFor(kGcMinThreshold), kGcMinThreshold);
  // Between the bounds it follows the live count, so a collection every
  // O(live) allocations keeps its cost per allocation constant.
  EXPECT_EQ(gcThresholdFor(500000), 500000);
  // Past the cap it stays flat.
  EXPECT_EQ(gcThresholdFor(10 * kGcMaxThreshold), kGcMaxThreshold);
  EXPECT_EQ(gcThresholdFor(1000 * kGcMaxThreshold), gcThresholdFor(10 * kGcMaxThreshold));
}

#ifdef OSKEL_GC_STRESS
// In stress mode the collector ignores the threshold and runs at every safe
// point, which is how a missed root shows up in the CI job that builds with
// `-DOSKEL_GC_STRESS=ON`. One call must therefore be enough to reclaim a
// cycle: below the threshold the normal build collects nothing here, which is
// the difference this pins.
TEST(Gc, StressModeCollectsAtEverySafePoint) {
  const std::size_t base = settledCount();
  ArrayPtr array = makeArray();
  array->items.push_back(Value(array));
  array = ArrayPtr();  // the cycle is the only reference left
  EXPECT_EQ(gcTrackedCount(), base + 1);
  gcCollectIfNeeded();
  EXPECT_EQ(gcTrackedCount(), base);
}
#endif

#ifndef OSKEL_GC_STRESS
TEST(Gc, CollectionRunsAutomaticallyAfterEnoughAllocations) {
  const std::size_t base = settledCount();
  for (int i = 0; i < 5000; ++i) {
    ArrayPtr array = makeArray();
    array->items.push_back(Value(array));
    gcCollectIfNeeded();
  }
  // Below the threshold nothing has been collected yet.
  EXPECT_EQ(gcTrackedCount(), base + 5000);

  for (int i = 0; i < 20000; ++i) {
    ArrayPtr array = makeArray();
    array->items.push_back(Value(array));
    gcCollectIfNeeded();
  }
  // Past it, the garbage is reclaimed without an explicit gcCollect().
  EXPECT_TRUE(gcTrackedCount() < base + 15000);
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}
#endif

// A `clear` that allocates. `GcNode::ops` is a public pointer, so a plain map
// can be given a table whose clear registers a new tracked array, which moves
// `registryHead` mid-pass. The collector gathers the garbage into vectors and
// pins it before clearing, so nothing is walking the live registry while it
// grows (BACKLOG §8 item 4).
std::vector<ArrayPtr>* spawnGraveyard = nullptr;

void allocatingClear(GcNode& node) {
  static_cast<Map&>(node).clear();
  if (spawnGraveyard) spawnGraveyard->push_back(makeArray());
}

std::shared_ptr<void> retainingPin(GcNode& node) {
  Ref<Map> handle = Ref<Map>::retaining(static_cast<Map*>(&node));
  return std::shared_ptr<void>(new Ref<Map>(std::move(handle)),
                               [](void* p) { delete static_cast<Ref<Map>*>(p); });
}

std::size_t plainRefCount(const GcNode& node) { return static_cast<const Map&>(node).refs; }

void mapVisitChildren(const GcNode& node, GcNode::Visitor visitor, void* context) {
  for (const auto& entry : static_cast<const Map&>(node).entries) {
    gcVisit(entry.second, visitor, context);
  }
}

const GcNode::Ops allocatingMapOps = {plainRefCount, mapVisitChildren, allocatingClear,
                                      retainingPin};

TEST(Gc, ObjectsCreatedDuringCollection) {
  const std::size_t base = settledCount();
  {
    MapPtr map = makeMap();
    map->set("self", Value(map));
    map->ops = &allocatingMapOps;
  }
  EXPECT_EQ(gcTrackedCount(), base + 1);

  // The map is garbage, so the pass clears it, and each clear allocates a
  // tracked array. Those arrays are held outside the collector, so they are
  // alive; the pass must finish with them intact and the count honest.
  std::vector<ArrayPtr> spawned;
  spawnGraveyard = &spawned;
  gcCollect();
  spawnGraveyard = nullptr;

  EXPECT_EQ(spawned.size(), 1);
  EXPECT_EQ(gcTrackedCount(), base + 1);
  // Once the outside reference is gone the next pass reclaims it, so an object
  // created during a collection is not leaked.
  spawned.clear();
  gcCollect();
  EXPECT_EQ(gcTrackedCount(), base);
}

}  // namespace
