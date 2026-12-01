#pragma once

#include "bytecode.h"
#include "native/codegen.h"

// x86-64 inline-assembly backend (PHASE 13).
//
// `asm fn` is a native binding whose body is a list of target-neutral
// instructions parsed by the front end (a mnemonic, registers, immediates and
// `[base+disp]` memory operands). This module is the only place that maps those
// spellings to machine code: it emits the function's prologue and epilogue and
// translates each instruction through the same `CodeGen` primitives the rest of
// the AOT backend uses, so the assembly shares the emitter's encoding rules and
// label fixups.
//
// The first slice is deliberately straight-line and GPR-only: no labels,
// branches, 16/8-bit sub-registers or SSE. A form outside that surface is a
// `LoweringError` with the instruction's source position, never a silently
// mis-encoded instruction. The 32-bit sub-registers (`eax`..`r15d`) are
// supported; a write to one zero-extends into the 64-bit register.

namespace native_asm {

// Emits `fn`'s prologue, body and epilogue at the current position. The caller
// binds the function's label first. The body sees the target's argument
// registers -- System V AMD64 (`rdi`, `rsi`, `rdx`, `rcx`, `r8`, `r9`) or
// Win64 (`rcx`, `rdx`, `r8`, `r9`) -- and returns in `rax`; the compiler emits
// the epilogue, so a body must not `ret`, `leave` or write `rbp`/`rsp`.
void emitAsmFunction(CodeGen& cg, const AsmFunction& fn);

}  // namespace native_asm
