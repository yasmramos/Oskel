#pragma once

#include <string>

// The builtins that keep no reference to the value they are handed.
//
// Two static analyses ask the same question and must answer it identically: the
// AOT frame rewind (`protoReleasesArena`) may hand a whole frame's arena back on
// return only when nothing the frame called kept a pointer into it, and the
// compiler's implicit loop mark (`Compiler::arenaStmtIsClean`) may rewind an
// iteration only when the same holds for the body. A builtin that stores its
// argument -- every array and map mutator (`push`, `insert`, `set`, `sort`), the
// string builder helpers, `pcall`, a file handle -- must never be added here: an
// entry on this list is a promise that freeing the arena above the mark cannot
// leave the builtin holding a stale pointer.
//
// The list is deliberately short and conservative. A builtin that is not here
// only makes a frame or a loop ineligible for the rewind, which costs memory and
// nothing else; the reverse mistake frees a live value.
inline bool builtinKeepsNoArguments(const std::string& name) {
  static const char* const kNames[] = {
      "print",  "len",  "type",    "str",    "repr", "ord",   "chr",    "int",
      "double", "bool", "isError", "abs",    "min",  "max",   "floor",  "ceil",
      "round",  "sqrt", "seed",    "random", "exit", "error", "assert",
  };
  for (const char* candidate : kNames) {
    if (name == candidate) return true;
  }
  return false;
}
