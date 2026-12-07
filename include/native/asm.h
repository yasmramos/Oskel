#pragma once

#include "bytecode.h"
#include "native/codegen.h"
#include "native/target.h"

// x86-64 inline-assembly backend (PHASE 13).
//
// `asm fn` is a native binding whose body is a list of target-neutral
// instructions parsed by the front end (a mnemonic, registers, immediates and
// `[base+disp]` or `[base+index*scale+disp]` memory operands). This module is
// the only place that maps those spellings to machine code: it emits the
// function's prologue and epilogue and translates each instruction through the
// same `CodeGen` primitives the rest of the AOT backend uses, so the assembly
// shares the emitter's encoding rules and label fixups.
//
// The supported surface is straight-line, GPR plus scalar SSE. A form outside
// that surface is a `LoweringError` with the instruction's source position,
// never a silently mis-encoded instruction. The 32-bit (`eax`..`r15d`),
// 16-bit (`ax`..`r15w`) and 8-bit (`al`..`r15b`, `spl`/`bpl`/`sil`/`dil` and
// `ah`/`ch`/`dh`/`bh`) sub-registers are supported; a 32-bit write
// zero-extends into the 64-bit register, a 16/8-bit write leaves the upper bits
// alone. A memory operand is `[base+disp]` or `[base+index*scale+disp]`, with
// scale 1/2/4/8; rsp/r12 cannot be the index. High-byte forms are encoded
// without REX, so they cannot share an instruction with an extended register
// or a memory base/index that needs REX; that combination is rejected with the
// instruction's position.

namespace native_asm {

// Emits `fn`'s prologue, body and epilogue at the current position. The caller
// binds the function's label first. The body names integer/pointer arguments
// with the System V GPRs (`rdi`, `rsi`, `rdx`, `rcx`, `r8`, `r9`) and
// float/double arguments with the XMM registers in declaration order; an
// integer/pointer result returns in `rax` and a floating-point result in
// `xmm0`. The compiler emits the epilogue, so a body must not `ret`, `leave` or
// write `rbp`/`rsp`. `abi` decides how the incoming arguments are normalized:
// a Microsoft x64 target remaps its positional GPR and XMM registers into that
// contract before the body runs.
void emitAsmFunction(CodeGen& cg, const AsmFunction& fn, Abi abi);

}  // namespace native_asm
