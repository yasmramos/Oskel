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

enum class RegWidth { Qword, Dword, Word, Byte };

struct AsmRegister {
  X64Reg reg;
  RegWidth width;
};

AsmRegister parseRegister(const AsmFunction& fn, const AsmInstruction& instruction,
                          const std::string& name) {
  static const std::unordered_map<std::string, AsmRegister> kRegisters = {
      {"rax", {X64Reg::Rax, RegWidth::Qword}},  {"rcx", {X64Reg::Rcx, RegWidth::Qword}},
      {"rdx", {X64Reg::Rdx, RegWidth::Qword}},  {"rbx", {X64Reg::Rbx, RegWidth::Qword}},
      {"rsp", {X64Reg::Rsp, RegWidth::Qword}},  {"rbp", {X64Reg::Rbp, RegWidth::Qword}},
      {"rsi", {X64Reg::Rsi, RegWidth::Qword}},  {"rdi", {X64Reg::Rdi, RegWidth::Qword}},
      {"r8", {X64Reg::R8, RegWidth::Qword}},    {"r9", {X64Reg::R9, RegWidth::Qword}},
      {"r10", {X64Reg::R10, RegWidth::Qword}},  {"r11", {X64Reg::R11, RegWidth::Qword}},
      {"r12", {X64Reg::R12, RegWidth::Qword}},  {"r13", {X64Reg::R13, RegWidth::Qword}},
      {"r14", {X64Reg::R14, RegWidth::Qword}},  {"r15", {X64Reg::R15, RegWidth::Qword}},
      {"eax", {X64Reg::Rax, RegWidth::Dword}},  {"ecx", {X64Reg::Rcx, RegWidth::Dword}},
      {"edx", {X64Reg::Rdx, RegWidth::Dword}},  {"ebx", {X64Reg::Rbx, RegWidth::Dword}},
      {"esp", {X64Reg::Rsp, RegWidth::Dword}},  {"ebp", {X64Reg::Rbp, RegWidth::Dword}},
      {"esi", {X64Reg::Rsi, RegWidth::Dword}},  {"edi", {X64Reg::Rdi, RegWidth::Dword}},
      {"r8d", {X64Reg::R8, RegWidth::Dword}},   {"r9d", {X64Reg::R9, RegWidth::Dword}},
      {"r10d", {X64Reg::R10, RegWidth::Dword}}, {"r11d", {X64Reg::R11, RegWidth::Dword}},
      {"r12d", {X64Reg::R12, RegWidth::Dword}}, {"r13d", {X64Reg::R13, RegWidth::Dword}},
      {"r14d", {X64Reg::R14, RegWidth::Dword}}, {"r15d", {X64Reg::R15, RegWidth::Dword}},
      {"ax", {X64Reg::Rax, RegWidth::Word}},    {"cx", {X64Reg::Rcx, RegWidth::Word}},
      {"dx", {X64Reg::Rdx, RegWidth::Word}},    {"bx", {X64Reg::Rbx, RegWidth::Word}},
      {"sp", {X64Reg::Rsp, RegWidth::Word}},    {"bp", {X64Reg::Rbp, RegWidth::Word}},
      {"si", {X64Reg::Rsi, RegWidth::Word}},    {"di", {X64Reg::Rdi, RegWidth::Word}},
      {"r8w", {X64Reg::R8, RegWidth::Word}},    {"r9w", {X64Reg::R9, RegWidth::Word}},
      {"r10w", {X64Reg::R10, RegWidth::Word}},  {"r11w", {X64Reg::R11, RegWidth::Word}},
      {"r12w", {X64Reg::R12, RegWidth::Word}},  {"r13w", {X64Reg::R13, RegWidth::Word}},
      {"r14w", {X64Reg::R14, RegWidth::Word}},  {"r15w", {X64Reg::R15, RegWidth::Word}},
      {"al", {X64Reg::Rax, RegWidth::Byte}},    {"cl", {X64Reg::Rcx, RegWidth::Byte}},
      {"dl", {X64Reg::Rdx, RegWidth::Byte}},    {"bl", {X64Reg::Rbx, RegWidth::Byte}},
      {"spl", {X64Reg::Rsp, RegWidth::Byte}},   {"bpl", {X64Reg::Rbp, RegWidth::Byte}},
      {"sil", {X64Reg::Rsi, RegWidth::Byte}},   {"dil", {X64Reg::Rdi, RegWidth::Byte}},
      {"r8b", {X64Reg::R8, RegWidth::Byte}},    {"r9b", {X64Reg::R9, RegWidth::Byte}},
      {"r10b", {X64Reg::R10, RegWidth::Byte}},  {"r11b", {X64Reg::R11, RegWidth::Byte}},
      {"r12b", {X64Reg::R12, RegWidth::Byte}},  {"r13b", {X64Reg::R13, RegWidth::Byte}},
      {"r14b", {X64Reg::R14, RegWidth::Byte}},  {"r15b", {X64Reg::R15, RegWidth::Byte}},
  };
  auto found = kRegisters.find(name);
  if (found == kRegisters.end()) {
    reject(fn, instruction,
           "unknown register '" + name +
               "' (this slice accepts the 64-bit names rax..r15 and the 32-bit names "
               "eax..r15d)");
  }
  if (found->second.width != RegWidth::Qword && found->second.width != RegWidth::Dword) {
    reject(fn, instruction,
           "register '" + name +
               "' is a 16-bit or 8-bit sub-register; this slice supports 32-bit and "
               "64-bit operands only");
  }
  return found->second;
}

void requireOperands(const AsmFunction& fn, const AsmInstruction& instruction, std::size_t count) {
  if (instruction.operands.size() != count) {
    reject(fn, instruction,
           "'" + instruction.mnemonic + "' expects " + std::to_string(count) + " operand(s), got " +
               std::to_string(instruction.operands.size()));
  }
}

AsmRegister registerOperand(const AsmFunction& fn, const AsmInstruction& instruction,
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

// A 32-bit operand immediate is a bit pattern: both the signed and unsigned
// spellings of the same 32 bits are accepted (`-1` and `4294967295`).
std::int32_t immediate32Bits(const AsmFunction& fn, const AsmInstruction& instruction,
                             std::size_t index) {
  const std::int64_t value = immediateOperand(fn, instruction, index);
  if (value < std::numeric_limits<std::int32_t>::min() ||
      value > std::numeric_limits<std::uint32_t>::max()) {
    reject(fn, instruction,
           "immediate " + std::to_string(value) + " does not fit in a 32-bit field");
  }
  return static_cast<std::int32_t>(value);
}

bool isFrameRegister(X64Reg reg) { return reg == X64Reg::Rbp || reg == X64Reg::Rsp; }

void rejectFrameWrite(const AsmFunction& fn, const AsmInstruction& instruction, AsmRegister dst) {
  if (isFrameRegister(dst.reg)) {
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
  const AsmRegister baseReg = parseRegister(fn, instruction, operand.base);
  if (baseReg.width != RegWidth::Qword) {
    reject(fn, instruction,
           "a memory operand's base must be a 64-bit register; 32-bit addressing is not "
           "encodable in 64-bit mode");
  }
  base = baseReg.reg;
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
    const AsmRegister target = parseRegister(fn, instruction, dst.name);
    const AsmRegister source = parseRegister(fn, instruction, src.name);
    rejectFrameWrite(fn, instruction, target);
    if (target.width != source.width) {
      reject(fn, instruction, "'mov' operands must have the same width");
    }
    if (target.width == RegWidth::Qword) {
      cg.movReg(target.reg, source.reg);
    } else {
      cg.movReg32(target.reg, source.reg);
    }
  } else if (dst.kind == AsmOperand::Kind::Register && src.kind == AsmOperand::Kind::Immediate) {
    const AsmRegister target = parseRegister(fn, instruction, dst.name);
    rejectFrameWrite(fn, instruction, target);
    if (target.width == RegWidth::Qword) {
      cg.movImm(target.reg, src.imm);
    } else {
      cg.movImm32(target.reg, immediate32Bits(fn, instruction, 1));
    }
  } else if (dst.kind == AsmOperand::Kind::Register && src.kind == AsmOperand::Kind::Memory) {
    X64Reg base = X64Reg::Rax;
    std::int64_t disp = 0;
    memoryOperand(fn, instruction, 1, base, disp);
    const AsmRegister target = parseRegister(fn, instruction, dst.name);
    rejectFrameWrite(fn, instruction, target);
    if (target.width == RegWidth::Qword) {
      cg.movFromMem(target.reg, base, disp);
    } else {
      cg.movFromMem32(target.reg, base, disp);
    }
  } else if (dst.kind == AsmOperand::Kind::Memory && src.kind == AsmOperand::Kind::Register) {
    X64Reg base = X64Reg::Rax;
    std::int64_t disp = 0;
    memoryOperand(fn, instruction, 0, base, disp);
    const AsmRegister source = parseRegister(fn, instruction, src.name);
    if (source.width == RegWidth::Qword) {
      cg.movToMem(base, disp, source.reg);
    } else {
      cg.movToMem32(base, disp, source.reg);
    }
  } else if (dst.kind == AsmOperand::Kind::Memory && src.kind == AsmOperand::Kind::Immediate) {
    X64Reg base = X64Reg::Rax;
    std::int64_t disp = 0;
    memoryOperand(fn, instruction, 0, base, disp);
    cg.movImmToMem(base, disp, src.imm);
  } else {
    reject(fn, instruction, "unsupported 'mov' operand combination");
  }
}

AluOp aluOp(const std::string& op) {
  if (op == "add") return AluOp::Add;
  if (op == "sub") return AluOp::Sub;
  if (op == "and") return AluOp::And;
  if (op == "or") return AluOp::Or;
  if (op == "xor") return AluOp::Xor;
  return AluOp::Cmp;
}

void emitAlu(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  requireOperands(fn, instruction, 2);
  const AsmRegister dst = registerOperand(fn, instruction, 0);
  const AsmOperand& src = instruction.operands[1];
  const std::string& op = instruction.mnemonic;
  if (op != "cmp") rejectFrameWrite(fn, instruction, dst);
  if (src.kind == AsmOperand::Kind::Register) {
    const AsmRegister rhs = parseRegister(fn, instruction, src.name);
    if (dst.width != rhs.width) {
      reject(fn, instruction, "'" + op + "' operands must have the same width");
    }
    if (dst.width == RegWidth::Dword) {
      cg.aluReg32(aluOp(op), dst.reg, rhs.reg);
    } else if (op == "add") {
      cg.addReg(dst.reg, rhs.reg);
    } else if (op == "sub") {
      cg.subReg(dst.reg, rhs.reg);
    } else if (op == "and") {
      cg.andReg(dst.reg, rhs.reg);
    } else if (op == "or") {
      cg.orReg(dst.reg, rhs.reg);
    } else if (op == "xor") {
      cg.xorReg(dst.reg, rhs.reg);
    } else if (op == "cmp") {
      cg.cmpReg(dst.reg, rhs.reg);
    }
  } else if (src.kind == AsmOperand::Kind::Immediate) {
    if (dst.width == RegWidth::Dword) {
      cg.aluImm32(aluOp(op), dst.reg, immediate32Bits(fn, instruction, 1));
      return;
    }
    const std::int32_t value = immediate32(fn, instruction, 1);
    if (op == "add") {
      cg.addImm32(dst.reg, value);
    } else if (op == "sub") {
      cg.subRegImm32(dst.reg, value);
    } else if (op == "and") {
      cg.andImm32(dst.reg, value);
    } else if (op == "or") {
      cg.orImm32(dst.reg, value);
    } else if (op == "xor") {
      cg.xorImm32(dst.reg, value);
    } else if (op == "cmp") {
      cg.cmpImm32(dst.reg, value);
    }
  } else {
    reject(fn, instruction,
           "the second operand of '" + op + "' must be a register or an immediate");
  }
}

void emitShift(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  requireOperands(fn, instruction, 2);
  const AsmRegister dst = registerOperand(fn, instruction, 0);
  rejectFrameWrite(fn, instruction, dst);
  const AsmOperand& src = instruction.operands[1];
  const bool left = instruction.mnemonic == "shl";
  if (src.kind == AsmOperand::Kind::Register) {
    if (src.name != "cl") {
      reject(fn, instruction, "a variable shift must use 'cl' as the count");
    }
    if (dst.width == RegWidth::Dword) {
      cg.shift32(dst.reg, left, true, 0);
    } else if (left) {
      cg.shlCl(dst.reg);
    } else {
      cg.shrCl(dst.reg);
    }
    return;
  }
  if (src.kind != AsmOperand::Kind::Immediate) {
    reject(fn, instruction, "the shift count must be 'cl' or an immediate");
  }
  if (src.imm < 0 || src.imm > 255) {
    reject(fn, instruction, "the shift count must fit in an unsigned byte");
  }
  if (dst.width == RegWidth::Dword) {
    cg.shift32(dst.reg, left, false, static_cast<std::uint8_t>(src.imm));
  } else if (left) {
    cg.shlImm8(dst.reg, static_cast<std::uint8_t>(src.imm));
  } else {
    cg.shrImm8(dst.reg, static_cast<std::uint8_t>(src.imm));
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
    const AsmRegister dst = registerOperand(fn, instruction, 0);
    rejectFrameWrite(fn, instruction, dst);
    X64Reg base = X64Reg::Rax;
    std::int64_t disp = 0;
    memoryOperand(fn, instruction, 1, base, disp);
    if (dst.width == RegWidth::Qword) {
      cg.leaMem(dst.reg, base, disp);
    } else {
      cg.leaMem32(dst.reg, base, disp);
    }
    return;
  }
  if (op == "push" || op == "pop") {
    requireOperands(fn, instruction, 1);
    const AsmRegister reg = registerOperand(fn, instruction, 0);
    if (reg.width != RegWidth::Qword) {
      reject(fn, instruction, "'" + op + "' requires a 64-bit register in long mode");
    }
    if (op == "push") {
      cg.push(reg.reg);
    } else {
      rejectFrameWrite(fn, instruction, reg);
      cg.pop(reg.reg);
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
