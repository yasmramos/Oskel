#include "native/asm.h"

#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>

#include "native/lower.h"

namespace native_asm {
namespace {

std::string at(const AsmFunction& fn, const AsmInstruction& instruction) {
  return "asm function '" + fn.name + "' at " + std::to_string(instruction.line) + ":" +
         std::to_string(instruction.col) + ": ";
}

[[noreturn]] void reject(const AsmFunction& fn, const AsmInstruction& instruction,
                         const std::string& message) {
  throw LoweringError("lowering: " + at(fn, instruction) + message);
}

X64Reg parseRegister(const AsmFunction& fn, const AsmInstruction& instruction,
                     const std::string& name) {
  static const std::unordered_map<std::string, X64Reg> kRegisters = {
      {"rax", X64Reg::Rax}, {"rcx", X64Reg::Rcx}, {"rdx", X64Reg::Rdx},
      {"rbx", X64Reg::Rbx}, {"rsp", X64Reg::Rsp}, {"rbp", X64Reg::Rbp},
      {"rsi", X64Reg::Rsi}, {"rdi", X64Reg::Rdi}, {"r8", X64Reg::R8},
      {"r9", X64Reg::R9},   {"r10", X64Reg::R10}, {"r11", X64Reg::R11},
      {"r12", X64Reg::R12}, {"r13", X64Reg::R13}, {"r14", X64Reg::R14},
      {"r15", X64Reg::R15},
  };
  auto found = kRegisters.find(name);
  if (found == kRegisters.end()) {
    reject(fn, instruction,
           "unknown register '" + name +
               "' (this slice accepts the 64-bit names rax..r15; 32-bit spellings are later)");
  }
  return found->second;
}

void requireOperands(const AsmFunction& fn, const AsmInstruction& instruction, std::size_t count) {
  if (instruction.operands.size() != count) {
    reject(fn, instruction,
           "'" + instruction.mnemonic + "' expects " + std::to_string(count) +
               " operand(s), got " + std::to_string(instruction.operands.size()));
  }
}

X64Reg registerOperand(const AsmFunction& fn, const AsmInstruction& instruction,
                       std::size_t index) {
  const AsmOperand& operand = instruction.operands[index];
  if (operand.kind != AsmOperand::Kind::Register) {
    reject(fn, instruction, "operand " + std::to_string(index + 1) + " must be a register");
  }
  return parseRegister(fn, instruction, operand.name);
}

std::int64_t immediateOperand(const AsmFunction& fn, const AsmInstruction& instruction,
                              std::size_t index) {
  const AsmOperand& operand = instruction.operands[index];
  if (operand.kind != AsmOperand::Kind::Immediate) {
    reject(fn, instruction, "operand " + std::to_string(index + 1) + " must be an immediate");
  }
  return operand.imm;
}

std::int32_t immediate32(const AsmFunction& fn, const AsmInstruction& instruction,
                         std::size_t index) {
  const std::int64_t value = immediateOperand(fn, instruction, index);
  if (value < std::numeric_limits<std::int32_t>::min() ||
      value > std::numeric_limits<std::int32_t>::max()) {
    reject(fn, instruction,
           "immediate " + std::to_string(value) + " does not fit in a signed 32-bit field");
  }
  return static_cast<std::int32_t>(value);
}

bool isFrameRegister(X64Reg reg) { return reg == X64Reg::Rbp || reg == X64Reg::Rsp; }

void rejectFrameWrite(const AsmFunction& fn, const AsmInstruction& instruction, X64Reg dst) {
  if (isFrameRegister(dst)) {
    reject(fn, instruction,
           "the body must not write rbp or rsp; the prologue and epilogue own the frame");
  }
}

void memoryOperand(const AsmFunction& fn, const AsmInstruction& instruction, std::size_t index,
                   X64Reg& base, std::int64_t& disp) {
  const AsmOperand& operand = instruction.operands[index];
  if (operand.kind != AsmOperand::Kind::Memory) {
    reject(fn, instruction, "operand " + std::to_string(index + 1) + " must be a memory operand");
  }
  base = parseRegister(fn, instruction, operand.base);
  disp = operand.disp;
  // x86-64 has only a sign-extended disp32 in a `[base+disp]` operand; a wider
  // value would be silently truncated by the encoder.
  if (disp < std::numeric_limits<std::int32_t>::min() ||
      disp > std::numeric_limits<std::int32_t>::max()) {
    reject(fn, instruction,
           "displacement " + std::to_string(disp) + " does not fit in a signed 32-bit field");
  }
}

void emitMov(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  requireOperands(fn, instruction, 2);
  const AsmOperand& dst = instruction.operands[0];
  const AsmOperand& src = instruction.operands[1];
  if (dst.kind == AsmOperand::Kind::Register && src.kind == AsmOperand::Kind::Register) {
    const X64Reg target = parseRegister(fn, instruction, dst.name);
    rejectFrameWrite(fn, instruction, target);
    cg.movReg(target, parseRegister(fn, instruction, src.name));
  } else if (dst.kind == AsmOperand::Kind::Register &&
             src.kind == AsmOperand::Kind::Immediate) {
    const X64Reg target = parseRegister(fn, instruction, dst.name);
    rejectFrameWrite(fn, instruction, target);
    cg.movImm(target, src.imm);
  } else if (dst.kind == AsmOperand::Kind::Register &&
             src.kind == AsmOperand::Kind::Memory) {
    X64Reg base = X64Reg::Rax;
    std::int64_t disp = 0;
    memoryOperand(fn, instruction, 1, base, disp);
    const X64Reg target = parseRegister(fn, instruction, dst.name);
    rejectFrameWrite(fn, instruction, target);
    cg.movFromMem(target, base, disp);
  } else if (dst.kind == AsmOperand::Kind::Memory &&
             src.kind == AsmOperand::Kind::Register) {
    X64Reg base = X64Reg::Rax;
    std::int64_t disp = 0;
    memoryOperand(fn, instruction, 0, base, disp);
    cg.movToMem(base, disp, parseRegister(fn, instruction, src.name));
  } else if (dst.kind == AsmOperand::Kind::Memory &&
             src.kind == AsmOperand::Kind::Immediate) {
    X64Reg base = X64Reg::Rax;
    std::int64_t disp = 0;
    memoryOperand(fn, instruction, 0, base, disp);
    cg.movImmToMem(base, disp, src.imm);
  } else {
    reject(fn, instruction, "unsupported 'mov' operand combination");
  }
}

void emitAlu(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  requireOperands(fn, instruction, 2);
  const X64Reg dst = registerOperand(fn, instruction, 0);
  const AsmOperand& src = instruction.operands[1];
  const std::string& op = instruction.mnemonic;
  if (op != "cmp") rejectFrameWrite(fn, instruction, dst);
  if (src.kind == AsmOperand::Kind::Register) {
    const X64Reg rhs = parseRegister(fn, instruction, src.name);
    if (op == "add") {
      cg.addReg(dst, rhs);
    } else if (op == "sub") {
      cg.subReg(dst, rhs);
    } else if (op == "and") {
      cg.andReg(dst, rhs);
    } else if (op == "or") {
      cg.orReg(dst, rhs);
    } else if (op == "xor") {
      cg.xorReg(dst, rhs);
    } else if (op == "cmp") {
      cg.cmpReg(dst, rhs);
    }
  } else if (src.kind == AsmOperand::Kind::Immediate) {
    const std::int32_t value = immediate32(fn, instruction, 1);
    if (op == "add") {
      cg.addImm32(dst, value);
    } else if (op == "sub") {
      cg.subRegImm32(dst, value);
    } else if (op == "and") {
      cg.andImm32(dst, value);
    } else if (op == "or") {
      cg.orImm32(dst, value);
    } else if (op == "xor") {
      cg.xorImm32(dst, value);
    } else if (op == "cmp") {
      cg.cmpImm32(dst, value);
    }
  } else {
    reject(fn, instruction, "the second operand of '" + op + "' must be a register or an immediate");
  }
}

void emitShift(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  requireOperands(fn, instruction, 2);
  const X64Reg dst = registerOperand(fn, instruction, 0);
  rejectFrameWrite(fn, instruction, dst);
  const AsmOperand& src = instruction.operands[1];
  const bool left = instruction.mnemonic == "shl";
  if (src.kind == AsmOperand::Kind::Register) {
    if (src.name != "cl") {
      reject(fn, instruction, "a variable shift must use 'cl' as the count");
    }
    if (left) {
      cg.shlCl(dst);
    } else {
      cg.shrCl(dst);
    }
    return;
  }
  if (src.kind != AsmOperand::Kind::Immediate) {
    reject(fn, instruction, "the shift count must be 'cl' or an immediate");
  }
  if (src.imm < 0 || src.imm > 255) {
    reject(fn, instruction, "the shift count must fit in an unsigned byte");
  }
  if (left) {
    cg.shlImm8(dst, static_cast<std::uint8_t>(src.imm));
  } else {
    cg.shrImm8(dst, static_cast<std::uint8_t>(src.imm));
  }
}

void emitInstruction(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  const std::string& op = instruction.mnemonic;
  if (op == "mov") return emitMov(cg, fn, instruction);
  if (op == "add" || op == "sub" || op == "and" || op == "or" || op == "xor" || op == "cmp") {
    return emitAlu(cg, fn, instruction);
  }
  if (op == "shl" || op == "shr") return emitShift(cg, fn, instruction);
  if (op == "lea") {
    requireOperands(fn, instruction, 2);
    const X64Reg dst = registerOperand(fn, instruction, 0);
    rejectFrameWrite(fn, instruction, dst);
    X64Reg base = X64Reg::Rax;
    std::int64_t disp = 0;
    memoryOperand(fn, instruction, 1, base, disp);
    cg.leaMem(dst, base, disp);
    return;
  }
  if (op == "push" || op == "pop") {
    requireOperands(fn, instruction, 1);
    const X64Reg reg = registerOperand(fn, instruction, 0);
    if (op == "push") {
      cg.push(reg);
    } else {
      rejectFrameWrite(fn, instruction, reg);
      cg.pop(reg);
    }
    return;
  }
  if (op == "syscall") {
    requireOperands(fn, instruction, 0);
    cg.syscallInsn();
    return;
  }
  if (op == "nop") {
    requireOperands(fn, instruction, 0);
    cg.nop();
    return;
  }
  if (op == "hlt") {
    requireOperands(fn, instruction, 0);
    cg.hlt();
    return;
  }
  if (op == "cli") {
    requireOperands(fn, instruction, 0);
    cg.cli();
    return;
  }
  if (op == "sti") {
    requireOperands(fn, instruction, 0);
    cg.sti();
    return;
  }
  if (op == "cld") {
    requireOperands(fn, instruction, 0);
    cg.cld();
    return;
  }
  if (op == "iretq") {
    requireOperands(fn, instruction, 0);
    cg.iretq();
    return;
  }
  if (op == "cpuid") {
    requireOperands(fn, instruction, 0);
    cg.cpuid();
    return;
  }
  if (op == "rdtsc") {
    requireOperands(fn, instruction, 0);
    cg.rdtsc();
    return;
  }
  if (op == "int") {
    requireOperands(fn, instruction, 1);
    const std::int64_t vector = immediateOperand(fn, instruction, 0);
    if (vector < 0 || vector > 255) {
      reject(fn, instruction, "the interrupt vector must fit in an unsigned byte");
    }
    cg.intImm8(static_cast<std::uint8_t>(vector));
    return;
  }
  if (op == "in") {
    requireOperands(fn, instruction, 2);
    if (instruction.operands[0].kind != AsmOperand::Kind::Register ||
        instruction.operands[0].name != "al" ||
        instruction.operands[1].kind != AsmOperand::Kind::Register ||
        instruction.operands[1].name != "dx") {
      reject(fn, instruction, "the supported form is 'in al, dx'");
    }
    cg.inDxAl();
    return;
  }
  if (op == "out") {
    requireOperands(fn, instruction, 2);
    if (instruction.operands[0].kind != AsmOperand::Kind::Register ||
        instruction.operands[0].name != "dx" ||
        instruction.operands[1].kind != AsmOperand::Kind::Register ||
        instruction.operands[1].name != "al") {
      reject(fn, instruction, "the supported form is 'out dx, al'");
    }
    cg.outDxAl();
    return;
  }
  if (op == "ret" || op == "leave") {
    reject(fn, instruction, "the compiler emits the epilogue; omit '" + op + "'");
  }
  reject(fn, instruction, "unknown mnemonic '" + op + "'");
}

}  // namespace

void emitAsmFunction(CodeGen& cg, const AsmFunction& fn) {
  // The prologue saves every callee-saved register of both x86-64 ABIs and
  // keeps the stack 16-byte aligned at a `call` (entry rsp % 16 == 8; nine
  // pushes bring it back to 0). `r11` is caller-saved on both, but is pushed as
  // the alignment filler. `rbp` gives the body a frame: the seventh System V
  // argument and later live at [rbp+16], [rbp+24], ...
  cg.push(X64Reg::Rbp);
  cg.movReg(X64Reg::Rbp, X64Reg::Rsp);
  cg.push(X64Reg::Rbx);
  // `rdi`/`rsi` are caller-saved on System V but callee-saved on Win64, and the
  // body is assembled for both x86-64 ABIs. Saving them costs two pushes and
  // keeps the thunk's state intact on Windows.
  cg.push(X64Reg::Rdi);
  cg.push(X64Reg::Rsi);
  cg.push(X64Reg::R11);
  cg.push(X64Reg::R12);
  cg.push(X64Reg::R13);
  cg.push(X64Reg::R14);
  cg.push(X64Reg::R15);

  for (const AsmInstruction& instruction : fn.body) {
    emitInstruction(cg, fn, instruction);
  }

  cg.pop(X64Reg::R15);
  cg.pop(X64Reg::R14);
  cg.pop(X64Reg::R13);
  cg.pop(X64Reg::R12);
  cg.pop(X64Reg::R11);
  cg.pop(X64Reg::Rsi);
  cg.pop(X64Reg::Rdi);
  cg.pop(X64Reg::Rbx);
  cg.pop(X64Reg::Rbp);
  cg.retInsn();
}

}  // namespace native_asm
