#pragma once

#include <string>
#include <vector>

#include "bytecode.h"
#include "core/errors.h"
#include "frontend/cli_internal.h"

// The compile half of `oskel --check`, shared by the VM entry point and by the
// language server. It lexes, parses with the module probes installed, compiles
// the bytecode and stops there: no program runs, and no AOT code is emitted.
struct CompileCheck {
  bool ok = false;
  Bytecode bytecode;
  // Parse warnings first, then compiler warnings, in the order the CLI prints
  // them. On a compile error this holds the parse warnings collected before
  // the failure, so the caller's output order matches `runSource`.
  std::vector<Warning> warnings;
  // Valid when `ok` is false: the lexer, parser or compiler error.
  CompileError error;
};

CompileCheck checkProgram(const std::string& source, const std::string& name,
                          const std::string& argv0, TypeRule typeRule);
