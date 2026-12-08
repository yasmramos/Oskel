#pragma once

#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "bytecode.h"

// The shape of a `$class$methods$Name` builder whose method table can be shared
// by every instance of the class (DEVELOPMENT.md PHASE 6.8): `self` in, a fresh
// map, one `CLOSURE` + `SETTABLE` pair per method, the map back, and no call to
// a parent builder. Each method captures exactly the builder's `self` and
// nothing else, so its body reads the receiver from upvalue 0.
//
// Both backends read the shape here so they cannot drift apart: the AOT
// rewrites those bodies to take `self` as a hidden parameter, while the VM
// caches the table and rebinds the receiver at each call.
struct MethodTableShape {
  std::string className;
  // Method name and body, in table order.
  std::vector<std::pair<std::string, const Bytecode*>> methods;
};

bool analyzeMethodBuilder(const Bytecode& proto, MethodTableShape& out);

// Every member name the chunk reads as a value (a `GETTABLE` that is not a
// call callee). A shared table stores unbound bodies, so a class whose method
// name appears here must keep the per-instance representation: the read has to
// answer a bound closure. Both backends ask this, so the rule cannot drift.
std::unordered_set<std::string> memberNamesReadAsValue(const Bytecode& chunk);

// The builders another builder calls: a class with a child clones its table and
// reaches it through `$super$Parent`, so it keeps the per-instance table.
std::unordered_set<std::string> parentMethodBuilders(const Bytecode& chunk);

// Whether a matched builder may share its table: no `$`-prefixed entry (the
// parser's `$super$Parent`) and no method name in `readAsValue`.
bool isShareableTable(const MethodTableShape& shape,
                      const std::unordered_set<std::string>& readAsValue);
