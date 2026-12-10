#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "bytecode.h"

namespace oskel::native {

// A set of virtual registers, one bit each. The AOT backend keeps every value
// in a 16-byte frame slot and re-reads it at each use, so a register's live
// range is what decides whether that traffic can be dropped.
class RegSet {
 public:
  explicit RegSet(std::size_t registers = 0) : words_((registers + 63) / 64, 0) {}

  void add(int reg);
  void remove(int reg);
  bool test(int reg) const;
  bool empty() const;
  std::size_t count() const;
  std::size_t registers() const { return words_.size() * 64; }
  std::vector<int> values() const;
  void unite(const RegSet& other);
  void subtract(const RegSet& other);
  bool operator==(const RegSet& other) const { return words_ == other.words_; }
  bool operator!=(const RegSet& other) const { return !(*this == other); }

 private:
  std::vector<std::uint64_t> words_;
};

// The registers `in` reads and writes. Complete by construction: the switch
// inside has no `default`, so adding an opcode without describing its operands
// fails the build (`-Wswitch` under `-Werror`) instead of silently making the
// analysis treat it as pure.
void instrUsesWrites(const Instruction& in, std::vector<int>& reads, std::vector<int>& writes);

// The registers a proto's instructions can name.
std::size_t registerBound(const Bytecode& proto);

struct Liveness {
  std::size_t registers = 0;
  // Per instruction: the registers live on entry and on exit.
  std::vector<RegSet> liveIn;
  std::vector<RegSet> liveOut;
};

// Backward dataflow to a fixpoint over the proto's control-flow graph.
Liveness computeLiveness(const Bytecode& proto);

}  // namespace oskel::native
