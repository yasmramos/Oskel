// The bound method vocabulary, shared by every engine.
//
// An array, a map, a string and a range each answer a fixed set of member
// names. Before this header that set was written once per engine -- `bindArray`
// /`bindString`/`bindMap`/`bindRange` in the VM, the `has*Methods` flags, the
// binder tables and the `repr` display tables in the x86-64 backend, and
// `kMethodEntries` in the WebAssembly backend -- six lists that had already
// drifted (the string binder omitted `parseIntAt`/`parseDoubleAt` while the
// display table carried them).
//
// The vocabulary lives here; the *bodies* stay per engine, because a method
// body is emitted code and only the target knows how to emit it. `selector` is
// the position of a method inside its owner's block, which is the index the
// emitters use for their dispatch and display tables: it must stay contiguous
// and in the order written, because a display table and a binder table that
// disagree print the wrong name for a bound method.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace native::methods {

enum class Owner : std::uint8_t { Array, Map, String, Range };

struct Entry {
  std::string_view name;
  Owner owner;
  std::uint8_t selector;
};

// Grouped by owner and ordered by selector. A name may belong to more than one
// owner (`contains`, `indexOf`, `clear`, `clone`, `reversed`), so look a method
// up by (owner, name), never by name alone.
inline constexpr Entry kEntries[] = {
    // Array (24)
    {"push", Owner::Array, 0},
    {"pop", Owner::Array, 1},
    {"shift", Owner::Array, 2},
    {"unshift", Owner::Array, 3},
    {"insert", Owner::Array, 4},
    {"removeAt", Owner::Array, 5},
    {"contains", Owner::Array, 6},
    {"indexOf", Owner::Array, 7},
    {"clear", Owner::Array, 8},
    {"slice", Owner::Array, 9},
    {"concat", Owner::Array, 10},
    {"reversed", Owner::Array, 11},
    {"clone", Owner::Array, 12},
    {"map", Owner::Array, 13},
    {"filter", Owner::Array, 14},
    {"each", Owner::Array, 15},
    {"find", Owner::Array, 16},
    {"any", Owner::Array, 17},
    {"all", Owner::Array, 18},
    {"reduce", Owner::Array, 19},
    {"sum", Owner::Array, 20},
    {"join", Owner::Array, 21},
    {"sort", Owner::Array, 22},
    {"sorted", Owner::Array, 23},
    // Map (10)
    {"keys", Owner::Map, 0},
    {"values", Owner::Map, 1},
    {"entries", Owner::Map, 2},
    {"has", Owner::Map, 3},
    {"get", Owner::Map, 4},
    {"set", Owner::Map, 5},
    {"delete", Owner::Map, 6},
    {"clear", Owner::Map, 7},
    {"merge", Owner::Map, 8},
    {"clone", Owner::Map, 9},
    // String (24)
    {"upper", Owner::String, 0},
    {"lower", Owner::String, 1},
    {"trim", Owner::String, 2},
    {"trimStart", Owner::String, 3},
    {"trimEnd", Owner::String, 4},
    {"contains", Owner::String, 5},
    {"startsWith", Owner::String, 6},
    {"endsWith", Owner::String, 7},
    {"indexOf", Owner::String, 8},
    {"substr", Owner::String, 9},
    {"reversed", Owner::String, 10},
    {"repeat", Owner::String, 11},
    {"split", Owner::String, 12},
    {"lines", Owner::String, 13},
    {"chars", Owner::String, 14},
    {"replace", Owner::String, 15},
    {"replaceFirst", Owner::String, 16},
    {"padStart", Owner::String, 17},
    {"padEnd", Owner::String, 18},
    {"byteAt", Owner::String, 19},
    {"byteIndexOf", Owner::String, 20},
    {"byteSlice", Owner::String, 21},
    {"parseIntAt", Owner::String, 22},
    {"parseDoubleAt", Owner::String, 23},
    // Range (2)
    {"toArray", Owner::Range, 0},
    {"contains", Owner::Range, 1},
};

inline constexpr std::size_t kCount = std::size(kEntries);

constexpr std::size_t countOf(Owner owner) {
  std::size_t count = 0;
  for (const Entry& entry : kEntries) count += entry.owner == owner ? 1 : 0;
  return count;
}

constexpr std::size_t kArrayCount = countOf(Owner::Array);
constexpr std::size_t kMapCount = countOf(Owner::Map);
constexpr std::size_t kStringCount = countOf(Owner::String);
constexpr std::size_t kRangeCount = countOf(Owner::Range);

// The name of the owner as `repr` spells it: `<native fn array.push>`.
constexpr const char* ownerName(Owner owner) {
  switch (owner) {
    case Owner::Array:
      return "array";
    case Owner::Map:
      return "map";
    case Owner::String:
      return "string";
    case Owner::Range:
      return "range";
  }
  return "";
}

// The selector a name holds inside an owner. A miss answers -1, which only a
// hand-written table that has drifted from this one can reach.
constexpr int selectorOf(Owner owner, std::string_view name) {
  for (const Entry& entry : kEntries) {
    if (entry.owner == owner && entry.name == name) return entry.selector;
  }
  return -1;
}

constexpr bool has(Owner owner, std::string_view name) { return selectorOf(owner, name) >= 0; }

}  // namespace native::methods
