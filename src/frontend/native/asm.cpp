#include "native/asm.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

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

OperandSize operandSize(RegWidth width) {
  switch (width) {
    case RegWidth::Qword:
      return OperandSize::Qword;
    case RegWidth::Dword:
      return OperandSize::Dword;
    case RegWidth::Word:
      return OperandSize::Word;
    case RegWidth::Byte:
      return OperandSize::Byte;
  }
  return OperandSize::Qword;
}

struct AsmRegister {
  X64Reg reg;
  RegWidth width;
  int xmm = -1;
  bool highByte = false;

  bool isXmm() const { return xmm >= 0; }
};

AsmRegister parseRegister(const AsmFunction& fn, const AsmInstruction& instruction,
                          const std::string& name) {
  static const std::unordered_map<std::string, AsmRegister> kRegisters = {
      {"rax", {X64Reg::Rax, RegWidth::Qword}},
      {"rcx", {X64Reg::Rcx, RegWidth::Qword}},
      {"rdx", {X64Reg::Rdx, RegWidth::Qword}},
      {"rbx", {X64Reg::Rbx, RegWidth::Qword}},
      {"rsp", {X64Reg::Rsp, RegWidth::Qword}},
      {"rbp", {X64Reg::Rbp, RegWidth::Qword}},
      {"rsi", {X64Reg::Rsi, RegWidth::Qword}},
      {"rdi", {X64Reg::Rdi, RegWidth::Qword}},
      {"r8", {X64Reg::R8, RegWidth::Qword}},
      {"r9", {X64Reg::R9, RegWidth::Qword}},
      {"r10", {X64Reg::R10, RegWidth::Qword}},
      {"r11", {X64Reg::R11, RegWidth::Qword}},
      {"r12", {X64Reg::R12, RegWidth::Qword}},
      {"r13", {X64Reg::R13, RegWidth::Qword}},
      {"r14", {X64Reg::R14, RegWidth::Qword}},
      {"r15", {X64Reg::R15, RegWidth::Qword}},
      {"eax", {X64Reg::Rax, RegWidth::Dword}},
      {"ecx", {X64Reg::Rcx, RegWidth::Dword}},
      {"edx", {X64Reg::Rdx, RegWidth::Dword}},
      {"ebx", {X64Reg::Rbx, RegWidth::Dword}},
      {"esp", {X64Reg::Rsp, RegWidth::Dword}},
      {"ebp", {X64Reg::Rbp, RegWidth::Dword}},
      {"esi", {X64Reg::Rsi, RegWidth::Dword}},
      {"edi", {X64Reg::Rdi, RegWidth::Dword}},
      {"r8d", {X64Reg::R8, RegWidth::Dword}},
      {"r9d", {X64Reg::R9, RegWidth::Dword}},
      {"r10d", {X64Reg::R10, RegWidth::Dword}},
      {"r11d", {X64Reg::R11, RegWidth::Dword}},
      {"r12d", {X64Reg::R12, RegWidth::Dword}},
      {"r13d", {X64Reg::R13, RegWidth::Dword}},
      {"r14d", {X64Reg::R14, RegWidth::Dword}},
      {"r15d", {X64Reg::R15, RegWidth::Dword}},
      {"ax", {X64Reg::Rax, RegWidth::Word}},
      {"cx", {X64Reg::Rcx, RegWidth::Word}},
      {"dx", {X64Reg::Rdx, RegWidth::Word}},
      {"bx", {X64Reg::Rbx, RegWidth::Word}},
      {"sp", {X64Reg::Rsp, RegWidth::Word}},
      {"bp", {X64Reg::Rbp, RegWidth::Word}},
      {"si", {X64Reg::Rsi, RegWidth::Word}},
      {"di", {X64Reg::Rdi, RegWidth::Word}},
      {"r8w", {X64Reg::R8, RegWidth::Word}},
      {"r9w", {X64Reg::R9, RegWidth::Word}},
      {"r10w", {X64Reg::R10, RegWidth::Word}},
      {"r11w", {X64Reg::R11, RegWidth::Word}},
      {"r12w", {X64Reg::R12, RegWidth::Word}},
      {"r13w", {X64Reg::R13, RegWidth::Word}},
      {"r14w", {X64Reg::R14, RegWidth::Word}},
      {"r15w", {X64Reg::R15, RegWidth::Word}},
      {"al", {X64Reg::Rax, RegWidth::Byte}},
      {"cl", {X64Reg::Rcx, RegWidth::Byte}},
      {"dl", {X64Reg::Rdx, RegWidth::Byte}},
      {"bl", {X64Reg::Rbx, RegWidth::Byte}},
      {"spl", {X64Reg::Rsp, RegWidth::Byte}},
      {"bpl", {X64Reg::Rbp, RegWidth::Byte}},
      {"sil", {X64Reg::Rsi, RegWidth::Byte}},
      {"dil", {X64Reg::Rdi, RegWidth::Byte}},
      {"r8b", {X64Reg::R8, RegWidth::Byte}},
      {"r9b", {X64Reg::R9, RegWidth::Byte}},
      {"r10b", {X64Reg::R10, RegWidth::Byte}},
      {"r11b", {X64Reg::R11, RegWidth::Byte}},
      {"r12b", {X64Reg::R12, RegWidth::Byte}},
      {"r13b", {X64Reg::R13, RegWidth::Byte}},
      {"r14b", {X64Reg::R14, RegWidth::Byte}},
      {"r15b", {X64Reg::R15, RegWidth::Byte}},
      {"ah", {X64Reg::Rax, RegWidth::Byte, -1, true}},
      {"ch", {X64Reg::Rcx, RegWidth::Byte, -1, true}},
      {"dh", {X64Reg::Rdx, RegWidth::Byte, -1, true}},
      {"bh", {X64Reg::Rbx, RegWidth::Byte, -1, true}},
      {"xmm0", {X64Reg::Rax, RegWidth::Qword, 0}},
      {"xmm1", {X64Reg::Rax, RegWidth::Qword, 1}},
      {"xmm2", {X64Reg::Rax, RegWidth::Qword, 2}},
      {"xmm3", {X64Reg::Rax, RegWidth::Qword, 3}},
      {"xmm4", {X64Reg::Rax, RegWidth::Qword, 4}},
      {"xmm5", {X64Reg::Rax, RegWidth::Qword, 5}},
      {"xmm6", {X64Reg::Rax, RegWidth::Qword, 6}},
      {"xmm7", {X64Reg::Rax, RegWidth::Qword, 7}},
      {"xmm8", {X64Reg::Rax, RegWidth::Qword, 8}},
      {"xmm9", {X64Reg::Rax, RegWidth::Qword, 9}},
      {"xmm10", {X64Reg::Rax, RegWidth::Qword, 10}},
      {"xmm11", {X64Reg::Rax, RegWidth::Qword, 11}},
      {"xmm12", {X64Reg::Rax, RegWidth::Qword, 12}},
      {"xmm13", {X64Reg::Rax, RegWidth::Qword, 13}},
      {"xmm14", {X64Reg::Rax, RegWidth::Qword, 14}},
      {"xmm15", {X64Reg::Rax, RegWidth::Qword, 15}},
  };
  auto found = kRegisters.find(name);
  if (found == kRegisters.end()) {
    reject(fn, instruction,
           "unknown register '" + name +
               "' (the assembler accepts rax..r15, eax..r15d, ax..r15w, al..r15b, "
               "ah/ch/dh/bh and xmm0..xmm15)");
  }
  return found->second;
}

std::uint8_t registerCode(AsmRegister reg) {
  const auto code = static_cast<std::uint8_t>(reg.reg);
  return reg.highByte ? static_cast<std::uint8_t>(code + 4) : code;
}

std::string highByteName(AsmRegister reg) {
  switch (reg.reg) {
    case X64Reg::Rax:
      return "ah";
    case X64Reg::Rcx:
      return "ch";
    case X64Reg::Rdx:
      return "dh";
    case X64Reg::Rbx:
      return "bh";
    default:
      return "high-byte";
  }
}

// A high-byte register shares ModRM codes 4-7 with spl/bpl/sil/dil: only the
// absence of REX decides which name the CPU sees. Every other byte register
// outside al/cl/dl/bl needs REX, so it cannot appear in the same instruction.
void requireHighByteCompatible(const AsmFunction& fn, const AsmInstruction& instruction,
                               AsmRegister high, AsmRegister other, const std::string& otherName) {
  if (other.highByte) return;
  if (static_cast<std::uint8_t>(other.reg) >= 4) {
    reject(fn, instruction,
           "high-byte register '" + highByteName(high) + "' cannot be used with '" + otherName +
               "' because it needs a REX prefix");
  }
}

AsmRegister parseGpr(const AsmFunction& fn, const AsmInstruction& instruction,
                     const std::string& name) {
  AsmRegister reg = parseRegister(fn, instruction, name);
  if (reg.isXmm()) {
    reject(fn, instruction,
           "'" + name + "' is an xmm register; this instruction needs a general-purpose register");
  }
  return reg;
}

AsmRegister parseXmm(const AsmFunction& fn, const AsmInstruction& instruction,
                     const std::string& name) {
  AsmRegister reg = parseRegister(fn, instruction, name);
  if (!reg.isXmm()) {
    reject(fn, instruction, "'" + name + "' is not an xmm register");
  }
  return reg;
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
  return parseGpr(fn, instruction, operand.name);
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

std::int64_t immediate16Bits(const AsmFunction& fn, const AsmInstruction& instruction,
                             std::size_t index) {
  const std::int64_t value = immediateOperand(fn, instruction, index);
  if (value < std::numeric_limits<std::int16_t>::min() ||
      value > std::numeric_limits<std::uint16_t>::max()) {
    reject(fn, instruction,
           "immediate " + std::to_string(value) + " does not fit in a 16-bit field");
  }
  return value;
}

std::int64_t immediate8Bits(const AsmFunction& fn, const AsmInstruction& instruction,
                            std::size_t index) {
  const std::int64_t value = immediateOperand(fn, instruction, index);
  if (value < std::numeric_limits<std::int8_t>::min() ||
      value > std::numeric_limits<std::uint8_t>::max()) {
    reject(fn, instruction,
           "immediate " + std::to_string(value) + " does not fit in an 8-bit field");
  }
  return value;
}

bool isFrameRegister(X64Reg reg) { return reg == X64Reg::Rbp || reg == X64Reg::Rsp; }

void rejectFrameWrite(const AsmFunction& fn, const AsmInstruction& instruction, AsmRegister dst) {
  if (isFrameRegister(dst.reg)) {
    reject(fn, instruction,
           "the body must not write rbp or rsp; the prologue and epilogue own the frame");
  }
}

struct AsmMemory {
  X64Reg base;
  std::optional<X64Reg> index;
  int scale = 1;
  std::int64_t disp = 0;
  std::optional<RegWidth> width;
};

void requireHighByteMemory(const AsmFunction& fn, const AsmInstruction& instruction,
                           AsmRegister high, const AsmMemory& memory) {
  if (static_cast<std::uint8_t>(memory.base) >= 8 ||
      (memory.index && static_cast<std::uint8_t>(*memory.index) >= 8)) {
    reject(fn, instruction,
           "high-byte register '" + highByteName(high) +
               "' cannot be used with a memory operand whose base or index needs "
               "a REX prefix");
  }
}

std::optional<RegWidth> memoryWidth(const AsmOperand& operand) {
  switch (operand.width) {
    case AsmOperand::Width::None:
      return std::nullopt;
    case AsmOperand::Width::Byte:
      return RegWidth::Byte;
    case AsmOperand::Width::Word:
      return RegWidth::Word;
    case AsmOperand::Width::Dword:
      return RegWidth::Dword;
    case AsmOperand::Width::Qword:
      return RegWidth::Qword;
  }
  return std::nullopt;
}

AsmMemory memoryOperand(const AsmFunction& fn, const AsmInstruction& instruction,
                        std::size_t index) {
  const AsmOperand& operand = instruction.operands[index];
  if (operand.kind != AsmOperand::Kind::Memory) {
    reject(fn, instruction, "operand " + std::to_string(index + 1) + " must be a memory operand");
  }
  const AsmRegister baseReg = parseGpr(fn, instruction, operand.base);
  if (baseReg.width != RegWidth::Qword) {
    reject(fn, instruction,
           "a memory operand's base must be a 64-bit register; narrower addressing is not "
           "encodable in 64-bit mode");
  }
  AsmMemory memory;
  memory.base = baseReg.reg;
  memory.disp = operand.disp;
  memory.width = memoryWidth(operand);
  if (memory.width && instruction.mnemonic != "mov") {
    reject(fn, instruction, "an explicit memory width is only supported on a 'mov' memory operand");
  }
  if (!operand.index.empty()) {
    const AsmRegister indexReg = parseGpr(fn, instruction, operand.index);
    if (indexReg.width != RegWidth::Qword) {
      reject(fn, instruction,
             "a memory operand's index must be a 64-bit register; narrower addressing is not "
             "encodable in 64-bit mode");
    }
    if (indexReg.reg == X64Reg::Rsp || indexReg.reg == X64Reg::R12) {
      reject(fn, instruction,
             "rsp/r12 cannot be an index register; the SIB index field uses that encoding for "
             "'no index'");
    }
    if (operand.scale != 1 && operand.scale != 2 && operand.scale != 4 && operand.scale != 8) {
      reject(fn, instruction,
             "index scale must be 1, 2, 4 or 8, got " + std::to_string(operand.scale));
    }
    memory.index = indexReg.reg;
    memory.scale = operand.scale;
  }
  // x86-64 has only a sign-extended disp32 in a memory operand; a wider value
  // would be silently truncated by the encoder.
  if (memory.disp < std::numeric_limits<std::int32_t>::min() ||
      memory.disp > std::numeric_limits<std::int32_t>::max()) {
    reject(
        fn, instruction,
        "displacement " + std::to_string(memory.disp) + " does not fit in a signed 32-bit field");
  }
  return memory;
}

void emitMov(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  requireOperands(fn, instruction, 2);
  const AsmOperand& dst = instruction.operands[0];
  const AsmOperand& src = instruction.operands[1];
  if (dst.kind == AsmOperand::Kind::Register && src.kind == AsmOperand::Kind::Register) {
    const AsmRegister target = parseGpr(fn, instruction, dst.name);
    const AsmRegister source = parseGpr(fn, instruction, src.name);
    rejectFrameWrite(fn, instruction, target);
    if (target.width != source.width) {
      reject(fn, instruction, "'mov' operands must have the same width");
    }
    if (target.highByte || source.highByte) {
      if (target.highByte) {
        requireHighByteCompatible(fn, instruction, target, source, src.name);
      } else {
        requireHighByteCompatible(fn, instruction, source, target, dst.name);
      }
      cg.movHighByteReg(registerCode(target), registerCode(source));
      return;
    }
    cg.movRegSized(target.reg, source.reg, operandSize(target.width));
  } else if (dst.kind == AsmOperand::Kind::Register && src.kind == AsmOperand::Kind::Immediate) {
    const AsmRegister target = parseGpr(fn, instruction, dst.name);
    rejectFrameWrite(fn, instruction, target);
    if (target.highByte) {
      cg.movHighByteImm(registerCode(target), immediate8Bits(fn, instruction, 1));
      return;
    }
    std::int64_t value = src.imm;
    if (target.width == RegWidth::Dword) {
      value = immediate32Bits(fn, instruction, 1);
    } else if (target.width == RegWidth::Word) {
      value = immediate16Bits(fn, instruction, 1);
    } else if (target.width == RegWidth::Byte) {
      value = immediate8Bits(fn, instruction, 1);
    }
    cg.movImmSized(target.reg, value, operandSize(target.width));
  } else if (dst.kind == AsmOperand::Kind::Register && src.kind == AsmOperand::Kind::Memory) {
    const AsmMemory memory = memoryOperand(fn, instruction, 1);
    const AsmRegister target = parseGpr(fn, instruction, dst.name);
    rejectFrameWrite(fn, instruction, target);
    if (memory.width && *memory.width != target.width) {
      reject(fn, instruction, "explicit memory width does not match '" + dst.name + "'");
    }
    if (target.highByte) {
      requireHighByteMemory(fn, instruction, target, memory);
      if (memory.index) {
        cg.movHighByteFromMemIndexed(registerCode(target), memory.base, *memory.index, memory.scale,
                                     memory.disp);
      } else {
        cg.movHighByteFromMem(registerCode(target), memory.base, memory.disp);
      }
      return;
    }
    if (memory.index) {
      cg.movFromMemIndexedSized(target.reg, memory.base, *memory.index, memory.scale, memory.disp,
                                operandSize(target.width));
    } else {
      cg.movFromMemSized(target.reg, memory.base, memory.disp, operandSize(target.width));
    }
  } else if (dst.kind == AsmOperand::Kind::Memory && src.kind == AsmOperand::Kind::Register) {
    const AsmMemory memory = memoryOperand(fn, instruction, 0);
    const AsmRegister source = parseGpr(fn, instruction, src.name);
    if (memory.width && *memory.width != source.width) {
      reject(fn, instruction, "explicit memory width does not match '" + src.name + "'");
    }
    if (source.highByte) {
      requireHighByteMemory(fn, instruction, source, memory);
      if (memory.index) {
        cg.movHighByteToMemIndexed(registerCode(source), memory.base, *memory.index, memory.scale,
                                   memory.disp);
      } else {
        cg.movHighByteToMem(registerCode(source), memory.base, memory.disp);
      }
      return;
    }
    if (memory.index) {
      cg.movToMemIndexedSized(memory.base, *memory.index, memory.scale, memory.disp, source.reg,
                              operandSize(source.width));
    } else {
      cg.movToMemSized(memory.base, memory.disp, source.reg, operandSize(source.width));
    }
  } else if (dst.kind == AsmOperand::Kind::Memory && src.kind == AsmOperand::Kind::Immediate) {
    const AsmMemory memory = memoryOperand(fn, instruction, 0);
    const RegWidth width = memory.width.value_or(RegWidth::Qword);
    std::int64_t value = 0;
    switch (width) {
      case RegWidth::Qword:
        value = immediate32(fn, instruction, 1);
        break;
      case RegWidth::Dword:
        value = immediate32Bits(fn, instruction, 1);
        break;
      case RegWidth::Word:
        value = immediate16Bits(fn, instruction, 1);
        break;
      case RegWidth::Byte:
        value = immediate8Bits(fn, instruction, 1);
        break;
    }
    if (memory.index) {
      cg.movImmToMemIndexedSized(memory.base, *memory.index, memory.scale, memory.disp, value,
                                 operandSize(width));
    } else {
      cg.movImmToMemSized(memory.base, memory.disp, value, operandSize(width));
    }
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
    const AsmRegister rhs = parseGpr(fn, instruction, src.name);
    if (dst.width != rhs.width) {
      reject(fn, instruction, "'" + op + "' operands must have the same width");
    }
    if (dst.highByte || rhs.highByte) {
      if (dst.highByte) {
        requireHighByteCompatible(fn, instruction, dst, rhs, src.name);
      } else {
        requireHighByteCompatible(fn, instruction, rhs, dst, instruction.operands[0].name);
      }
      cg.aluHighByteReg(aluOp(op), registerCode(dst), registerCode(rhs));
      return;
    }
    cg.aluRegSized(aluOp(op), dst.reg, rhs.reg, operandSize(dst.width));
  } else if (src.kind == AsmOperand::Kind::Immediate) {
    if (dst.highByte) {
      cg.aluHighByteImm(aluOp(op), registerCode(dst), immediate8Bits(fn, instruction, 1));
      return;
    }
    std::int64_t value = 0;
    if (dst.width == RegWidth::Qword) {
      value = immediate32(fn, instruction, 1);
    } else if (dst.width == RegWidth::Dword) {
      value = immediate32Bits(fn, instruction, 1);
    } else if (dst.width == RegWidth::Word) {
      value = immediate16Bits(fn, instruction, 1);
    } else {
      value = immediate8Bits(fn, instruction, 1);
    }
    cg.aluImmSized(aluOp(op), dst.reg, value, operandSize(dst.width));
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
    if (dst.highByte) {
      cg.shiftHighByte(registerCode(dst), left, true, 0);
    } else {
      cg.shiftSized(dst.reg, left, true, 0, operandSize(dst.width));
    }
    return;
  }
  if (src.kind != AsmOperand::Kind::Immediate) {
    reject(fn, instruction, "the shift count must be 'cl' or an immediate");
  }
  if (src.imm < 0 || src.imm > 255) {
    reject(fn, instruction, "the shift count must fit in an unsigned byte");
  }
  if (dst.highByte) {
    cg.shiftHighByte(registerCode(dst), left, false, static_cast<std::uint8_t>(src.imm));
  } else {
    cg.shiftSized(dst.reg, left, false, static_cast<std::uint8_t>(src.imm), operandSize(dst.width));
  }
}

// `test` sets the flags from a bitwise AND without writing a destination, which
// is what a poll loop needs: `and al, 0x20` would destroy the byte under test.
// Only the forms `CodeGen` emits exactly are accepted.
void emitTest(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  requireOperands(fn, instruction, 2);
  const AsmOperand& dst = instruction.operands[0];
  const AsmOperand& src = instruction.operands[1];
  if (dst.kind != AsmOperand::Kind::Register) {
    reject(fn, instruction, "'test' needs a register destination");
  }
  if (dst.name == "al" && src.kind == AsmOperand::Kind::Immediate) {
    cg.testAlImm8(static_cast<std::uint8_t>(immediate8Bits(fn, instruction, 1)));
    return;
  }
  const AsmRegister target = parseGpr(fn, instruction, dst.name);
  if (target.highByte) {
    if (src.kind == AsmOperand::Kind::Immediate) {
      cg.testHighByteImm(registerCode(target), immediate8Bits(fn, instruction, 1));
      return;
    }
    if (src.kind == AsmOperand::Kind::Register) {
      const AsmRegister source = parseGpr(fn, instruction, src.name);
      if (source.width != RegWidth::Byte) {
        reject(fn, instruction, "'test' operands must have the same width");
      }
      requireHighByteCompatible(fn, instruction, target, source, src.name);
      cg.testHighByteReg(registerCode(target), registerCode(source));
      return;
    }
    reject(fn, instruction, "unsupported 'test' operand combination");
  }
  std::optional<AsmRegister> sourceReg;
  if (src.kind == AsmOperand::Kind::Register) {
    sourceReg = parseGpr(fn, instruction, src.name);
    if (sourceReg->highByte) {
      if (target.width != RegWidth::Byte) {
        reject(fn, instruction, "'test' operands must have the same width");
      }
      requireHighByteCompatible(fn, instruction, *sourceReg, target, dst.name);
      cg.testHighByteReg(registerCode(target), registerCode(*sourceReg));
      return;
    }
  }
  if (target.width != RegWidth::Qword && target.width != RegWidth::Dword) {
    reject(fn, instruction,
           "the supported forms are 'test al, imm8', 'test r64, imm' and 'test r64, r64'");
  }
  if (sourceReg) {
    if (sourceReg->width != RegWidth::Qword) {
      reject(fn, instruction, "'test' with two registers takes 64-bit registers");
    }
    cg.testRegReg(target.reg, sourceReg->reg);
    return;
  }
  if (src.kind == AsmOperand::Kind::Immediate) {
    cg.testImm32(target.reg, immediate32Bits(fn, instruction, 1));
    return;
  }
  reject(fn, instruction, "unsupported 'test' operand combination");
}

// `jmp`/`jcc` take a label operand; a label is never data.
using LabelMap = std::unordered_map<std::string, CodeGen::Label>;

CodeGen::Label labelOperand(const AsmFunction& fn, const AsmInstruction& instruction,
                            const LabelMap& labels) {
  requireOperands(fn, instruction, 1);
  const AsmOperand& operand = instruction.operands[0];
  if (operand.kind != AsmOperand::Kind::Label) {
    reject(fn, instruction, "'" + instruction.mnemonic + "' expects a label, written '@name'");
  }
  const auto it = labels.find(operand.name);
  if (it == labels.end()) {
    reject(fn, instruction, "unknown label '@" + operand.name + "'");
  }
  return it->second;
}

// The condition-code spellings, mapped to the opcode low nibble. The aliases
// follow Intel's pairs (`je`/`jz`), so a body written either way assembles.
std::optional<Jcc> conditionCode(const std::string& op) {
  if (op == "je" || op == "jz") return Jcc::Eq;
  if (op == "jne" || op == "jnz") return Jcc::Ne;
  if (op == "jl" || op == "jnge") return Jcc::Lt;
  if (op == "jle" || op == "jng") return Jcc::Le;
  if (op == "jg" || op == "jnle") return Jcc::Gt;
  if (op == "jge" || op == "jnl") return Jcc::Ge;
  if (op == "jb" || op == "jc" || op == "jnae") return Jcc::B;
  if (op == "jbe" || op == "jna") return Jcc::Be;
  if (op == "ja" || op == "jnbe") return Jcc::A;
  if (op == "jae" || op == "jnb" || op == "jnc") return Jcc::Ae;
  if (op == "jp" || op == "jpe") return Jcc::P;
  if (op == "jnp" || op == "jpo") return Jcc::Np;
  return std::nullopt;
}

int xmmCode(const AsmRegister& reg) { return kXmmBase + reg.xmm; }

AsmRegister gprQword(const AsmFunction& fn, const AsmInstruction& instruction,
                     const std::string& name) {
  const AsmRegister reg = parseGpr(fn, instruction, name);
  if (reg.width != RegWidth::Qword) {
    reject(fn, instruction, "'" + name + "' must be a 64-bit register");
  }
  return reg;
}

void emitSse(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction) {
  requireOperands(fn, instruction, 2);
  const std::string& op = instruction.mnemonic;
  const AsmOperand& dst = instruction.operands[0];
  const AsmOperand& src = instruction.operands[1];

  if (op == "movsd") {
    if (dst.kind == AsmOperand::Kind::Register && src.kind == AsmOperand::Kind::Register) {
      const AsmRegister target = parseXmm(fn, instruction, dst.name);
      const AsmRegister source = parseXmm(fn, instruction, src.name);
      cg.movsdReg(xmmCode(target), xmmCode(source));
      return;
    }
    if (dst.kind == AsmOperand::Kind::Register && src.kind == AsmOperand::Kind::Memory) {
      const AsmRegister target = parseXmm(fn, instruction, dst.name);
      const AsmMemory memory = memoryOperand(fn, instruction, 1);
      if (memory.index) {
        cg.movsdToXmmIndexed(xmmCode(target), memory.base, *memory.index, memory.scale,
                             memory.disp);
      } else {
        cg.movsdToXmm(xmmCode(target), memory.base, memory.disp);
      }
      return;
    }
    if (dst.kind == AsmOperand::Kind::Memory && src.kind == AsmOperand::Kind::Register) {
      const AsmMemory memory = memoryOperand(fn, instruction, 0);
      const AsmRegister source = parseXmm(fn, instruction, src.name);
      if (memory.index) {
        cg.movsdFromXmmIndexed(memory.base, *memory.index, memory.scale, memory.disp,
                               xmmCode(source));
      } else {
        cg.movsdFromXmm(memory.base, memory.disp, xmmCode(source));
      }
      return;
    }
    reject(fn, instruction,
           "the supported 'movsd' forms are xmm, xmm; xmm, [base+disp]; and [base+disp], xmm "
           "(the memory operand may also be indexed)");
  }

  if (op == "movq") {
    if (dst.kind != AsmOperand::Kind::Register || src.kind != AsmOperand::Kind::Register) {
      reject(fn, instruction, "the supported 'movq' forms are xmm, r64 and r64, xmm");
    }
    const AsmRegister target = parseRegister(fn, instruction, dst.name);
    const AsmRegister source = parseRegister(fn, instruction, src.name);
    if (target.isXmm() && !source.isXmm()) {
      cg.movqToXmm(xmmCode(target), gprQword(fn, instruction, src.name).reg);
      return;
    }
    if (!target.isXmm() && source.isXmm()) {
      cg.movqFromXmm(gprQword(fn, instruction, dst.name).reg, xmmCode(source));
      return;
    }
    reject(fn, instruction, "the supported 'movq' forms are xmm, r64 and r64, xmm");
  }

  if (op == "addsd" || op == "subsd" || op == "mulsd" || op == "divsd" || op == "sqrtsd" ||
      op == "ucomisd" || op == "xorps" || op == "cvtsd2ss" || op == "cvtss2sd") {
    if (dst.kind != AsmOperand::Kind::Register || src.kind != AsmOperand::Kind::Register) {
      reject(fn, instruction, "'" + op + "' takes two xmm registers");
    }
    const AsmRegister target = parseXmm(fn, instruction, dst.name);
    const AsmRegister source = parseXmm(fn, instruction, src.name);
    if (op == "addsd") {
      cg.addsd(xmmCode(target), xmmCode(source));
    } else if (op == "subsd") {
      cg.subsd(xmmCode(target), xmmCode(source));
    } else if (op == "mulsd") {
      cg.mulsd(xmmCode(target), xmmCode(source));
    } else if (op == "divsd") {
      cg.divsd(xmmCode(target), xmmCode(source));
    } else if (op == "sqrtsd") {
      cg.sqrtsd(xmmCode(target), xmmCode(source));
    } else if (op == "ucomisd") {
      cg.ucomisd(xmmCode(target), xmmCode(source));
    } else if (op == "xorps") {
      cg.xorps(xmmCode(target), xmmCode(source));
    } else if (op == "cvtsd2ss") {
      cg.cvtsd2ss(xmmCode(target), xmmCode(source));
    } else {
      cg.cvtss2sd(xmmCode(target), xmmCode(source));
    }
    return;
  }

  if (op == "cvtsi2sd") {
    if (dst.kind != AsmOperand::Kind::Register || src.kind != AsmOperand::Kind::Register) {
      reject(fn, instruction, "'cvtsi2sd' takes an xmm destination and a 64-bit GPR source");
    }
    const AsmRegister target = parseXmm(fn, instruction, dst.name);
    cg.cvtsi2sd(xmmCode(target), gprQword(fn, instruction, src.name).reg);
    return;
  }

  if (op == "cvttsd2si") {
    if (dst.kind != AsmOperand::Kind::Register || src.kind != AsmOperand::Kind::Register) {
      reject(fn, instruction, "'cvttsd2si' takes a 64-bit GPR destination and an xmm source");
    }
    const AsmRegister target = gprQword(fn, instruction, dst.name);
    const AsmRegister source = parseXmm(fn, instruction, src.name);
    cg.cvttsd2si(target.reg, xmmCode(source));
    return;
  }

  reject(fn, instruction, "unknown mnemonic '" + op + "'");
}

void emitInstruction(CodeGen& cg, const AsmFunction& fn, const AsmInstruction& instruction,
                     const LabelMap& labels) {
  const std::string& op = instruction.mnemonic;
  if (op == "jmp") {
    cg.jmp(labelOperand(fn, instruction, labels));
    return;
  }
  if (const std::optional<Jcc> cc = conditionCode(op)) {
    cg.jcc(*cc, labelOperand(fn, instruction, labels));
    return;
  }
  for (const AsmOperand& operand : instruction.operands) {
    if (operand.kind == AsmOperand::Kind::Label) {
      reject(fn, instruction, "a label is only the target of a jump");
    }
  }
  if (op == "movsd" || op == "movq" || op == "addsd" || op == "subsd" || op == "mulsd" ||
      op == "divsd" || op == "sqrtsd" || op == "ucomisd" || op == "xorps" || op == "cvtsi2sd" ||
      op == "cvttsd2si" || op == "cvtsd2ss" || op == "cvtss2sd") {
    return emitSse(cg, fn, instruction);
  }
  if (op == "test") return emitTest(cg, fn, instruction);
  if (op == "mov") return emitMov(cg, fn, instruction);
  if (op == "add" || op == "sub" || op == "and" || op == "or" || op == "xor" || op == "cmp") {
    return emitAlu(cg, fn, instruction);
  }
  if (op == "shl" || op == "shr") return emitShift(cg, fn, instruction);
  if (op == "lea") {
    requireOperands(fn, instruction, 2);
    const AsmRegister dst = registerOperand(fn, instruction, 0);
    rejectFrameWrite(fn, instruction, dst);
    const AsmMemory memory = memoryOperand(fn, instruction, 1);
    if (dst.width == RegWidth::Byte) {
      reject(fn, instruction, "'lea' has no 8-bit form");
    }
    if (memory.index) {
      cg.leaMemIndexedSized(dst.reg, memory.base, *memory.index, memory.scale, memory.disp,
                            operandSize(dst.width));
    } else {
      cg.leaMemSized(dst.reg, memory.base, memory.disp, operandSize(dst.width));
    }
    return;
  }
  if (op == "push" || op == "pop") {
    requireOperands(fn, instruction, 1);
    const AsmRegister reg = registerOperand(fn, instruction, 0);
    if (reg.width == RegWidth::Dword || reg.width == RegWidth::Byte) {
      reject(fn, instruction,
             "'" + op +
                 "' accepts a 64-bit or a 16-bit register; long mode has no 32-bit "
                 "or byte form");
    }
    if (op == "push") {
      cg.pushSized(reg.reg, operandSize(reg.width));
    } else {
      rejectFrameWrite(fn, instruction, reg);
      cg.popSized(reg.reg, operandSize(reg.width));
    }
    return;
  }
  if (op == "call") {
    requireOperands(fn, instruction, 1);
    const AsmRegister target = registerOperand(fn, instruction, 0);
    if (target.width != RegWidth::Qword) {
      reject(fn, instruction, "'call' takes a 64-bit register holding the target address");
    }
    cg.callReg(target.reg);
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

// Where the target ABI delivers one declared parameter. The normalized body
// contract is described in `native/asm.h`; this table is the translation from
// that contract to the registers/stack the thunk actually filled.
struct AsmParamSource {
  enum class Kind { Gpr, Xmm, Stack, StructReg, StructStack, Win64Inline, Win64ByRef };
  Kind kind = Kind::Gpr;
  int gpr = -1;            // index into the saved GPR slots (not an X64Reg)
  int xmm = -1;            // index into the saved XMM slots
  std::int64_t stack = 0;  // rbp-relative for a stack value
  std::vector<int> eightbyteGpr;
  std::vector<int> eightbyteXmm;
  int pointerGpr = -1;  // Win64 by-reference source pointer
  std::int64_t pointerStack = 0;
  ffi::StructLayout layout;
};

std::int64_t roundUp(std::int64_t value, std::int64_t alignment) {
  return (value + alignment - 1) / alignment * alignment;
}

void copyFrameBytes(CodeGen& cg, std::int64_t dstDisp, std::int64_t srcDisp, std::int64_t size) {
  cg.cld();
  cg.leaMem(X64Reg::Rdi, X64Reg::Rbp, dstDisp);
  cg.leaMem(X64Reg::Rsi, X64Reg::Rbp, srcDisp);
  cg.movImm(X64Reg::Rcx, size);
  cg.repMovsb();
}

void copyPointerBytes(CodeGen& cg, std::int64_t dstDisp, X64Reg src, std::int64_t size) {
  cg.cld();
  cg.leaMem(X64Reg::Rdi, X64Reg::Rbp, dstDisp);
  cg.movReg(X64Reg::Rsi, src);
  cg.movImm(X64Reg::Rcx, size);
  cg.repMovsb();
}

void zeroFrameBytes(CodeGen& cg, std::int64_t disp, std::int64_t bytes) {
  cg.xorReg(X64Reg::R11, X64Reg::R11);
  for (std::int64_t offset = 0; offset < bytes; offset += 8) {
    cg.movToMem(X64Reg::Rbp, disp + offset, X64Reg::R11);
  }
}

// `asm fn` bodies with a struct/callback parameter, a struct return or a C
// variadic. The thunk has already marshalled the call into the target ABI; this
// prologue stages those values, rebuilds each struct into a private frame copy,
// loads the target-neutral body registers, and after the body converts a struct
// result back into the target's return registers (or its hidden `sret` buffer).
void emitAsmFunctionWithAggregates(CodeGen& cg, const AsmFunction& fn, Abi abi) {
  const bool win64 = abi == Abi::Win64;
  static constexpr X64Reg kSysVArgGprs[6] = {X64Reg::Rdi, X64Reg::Rsi, X64Reg::Rdx,
                                             X64Reg::Rcx, X64Reg::R8,  X64Reg::R9};
  static constexpr X64Reg kWin64ArgGprs[4] = {X64Reg::Rcx, X64Reg::Rdx, X64Reg::R8, X64Reg::R9};
  static constexpr X64Reg kBodyGprs[6] = {X64Reg::Rdi, X64Reg::Rsi, X64Reg::Rdx,
                                          X64Reg::Rcx, X64Reg::R8,  X64Reg::R9};
  const X64Reg* argGprs = win64 ? kWin64ArgGprs : kSysVArgGprs;
  const int argGprCount = win64 ? 4 : 6;
  const int argXmmCount = win64 ? 4 : 8;
  const int gprLimit = win64 ? 4 : 6;
  const int sseLimit = win64 ? 4 : 8;

  ffi::StructLayout returnLayout;
  const bool returnStruct = fn.returnType.isStruct;
  bool returnMemory = false;
  if (returnStruct) {
    std::string reason;
    if (!ffi::buildStructLayout(fn.returnType.fields, returnLayout, reason)) {
      throw LoweringError("lowering: asm function '" + fn.name + "': " + reason);
    }
    returnMemory = win64 ? !ffi::win64StructInRegister(returnLayout) : returnLayout.isMemory;
  }

  // Frame layout: metadata (`r11`/`r12` for a variadic tail), the saved incoming
  // argument registers, one private buffer per struct parameter, and the struct
  // return buffer when the result comes back in registers.
  constexpr std::int64_t kMetaBytes = 16;
  constexpr std::int64_t kSavedGprBytes = 6 * 8;
  constexpr std::int64_t kSavedXmmBytes = 8 * 8;
  constexpr std::int64_t kMetaR11 = 0;
  constexpr std::int64_t kMetaR12 = 8;
  constexpr std::int64_t kSavedGpr = kMetaBytes;
  constexpr std::int64_t kSavedXmm = kSavedGpr + kSavedGprBytes;
  std::int64_t cursor = kSavedXmm + kSavedXmmBytes;
  std::vector<std::int64_t> structBufOffsets(fn.paramTypes.size(), -1);
  std::vector<ffi::StructLayout> structLayouts(fn.paramTypes.size());
  for (std::size_t i = 0; i < fn.paramTypes.size(); ++i) {
    if (!fn.paramTypes[i].isStruct) continue;
    std::string reason;
    if (!ffi::buildStructLayout(fn.paramTypes[i].fields, structLayouts[i], reason)) {
      throw LoweringError("lowering: asm function '" + fn.name + "': " + reason);
    }
    cursor = roundUp(cursor, 8);
    structBufOffsets[i] = cursor;
    cursor +=
        roundUp(std::max<std::int64_t>(8, static_cast<std::int64_t>(structLayouts[i].size)), 8);
  }
  std::int64_t returnBufOffset = -1;
  if (returnStruct && !returnMemory) {
    cursor = roundUp(cursor, 16);
    returnBufOffset = cursor;
    cursor += roundUp(std::max<std::int64_t>(16, static_cast<std::int64_t>(returnLayout.size)), 16);
  }
  const std::int64_t frameBytes = roundUp(cursor, 16);
  // The nine callee-saved pushes sit between `rbp` and the local area, so the
  // local offsets are measured past both.
  constexpr std::int64_t kSavedPushBytes = 72;
  const std::int64_t localBase = -(kSavedPushBytes + frameBytes);
  auto asmLocalOffset = [localBase](std::int64_t offset) { return localBase + offset; };

  // Save every incoming argument register before any copy uses a scratch
  // register. The body contract is target-neutral, so the copies read only this
  // frame, never a live argument register.
  cg.push(X64Reg::Rbp);
  cg.movReg(X64Reg::Rbp, X64Reg::Rsp);
  cg.push(X64Reg::Rbx);
  cg.push(X64Reg::Rdi);
  cg.push(X64Reg::Rsi);
  cg.push(X64Reg::R11);
  cg.push(X64Reg::R12);
  cg.push(X64Reg::R13);
  cg.push(X64Reg::R14);
  cg.push(X64Reg::R15);
  // Entry rsp is 8 mod 16; `rbp` plus the nine pushes leave it 8 mod 16
  // again, so the frame adds one more eight-byte slot to restore the alignment
  // a body's `call` (a callback) requires.
  cg.push(X64Reg::R10);
  cg.subRegImm32(X64Reg::Rsp, 8);
  cg.subRegImm32(X64Reg::Rsp, static_cast<std::int32_t>(frameBytes));
  if (fn.variadic) {
    cg.movToMem(X64Reg::Rbp, asmLocalOffset(kMetaR11), X64Reg::R11);
    cg.movToMem(X64Reg::Rbp, asmLocalOffset(kMetaR12), X64Reg::R12);
  }
  for (int i = 0; i < argGprCount; ++i) {
    cg.movToMem(X64Reg::Rbp, asmLocalOffset(kSavedGpr + 8LL * i), argGprs[i]);
  }
  for (int i = 0; i < argXmmCount; ++i) {
    cg.movqFromXmm(X64Reg::R11, kXmmBase + i);
    cg.movToMem(X64Reg::Rbp, asmLocalOffset(kSavedXmm + 8LL * i), X64Reg::R11);
  }

  // Classify each parameter against the target ABI. The System V counters are
  // independent per register class; Win64 assigns by argument position and
  // shifts everything by one for a hidden `sret` pointer.
  std::vector<AsmParamSource> sources(fn.paramTypes.size());
  if (win64) {
    int position = returnMemory ? 1 : 0;
    for (std::size_t i = 0; i < fn.paramTypes.size(); ++i) {
      const ffi::TypeSpec& spec = fn.paramTypes[i];
      AsmParamSource& source = sources[i];
      if (spec.isStruct) {
        source.layout = structLayouts[i];
        const bool inRegister = ffi::win64StructInRegister(source.layout);
        source.kind =
            inRegister ? AsmParamSource::Kind::Win64Inline : AsmParamSource::Kind::Win64ByRef;
        if (position < 4) {
          if (inRegister) {
            source.gpr = position;
          } else {
            source.pointerGpr = position;
          }
        } else if (inRegister) {
          source.stack = 48 + 8LL * (position - 4);
        } else {
          source.pointerStack = 48 + 8LL * (position - 4);
        }
        ++position;
        continue;
      }
      const bool floating =
          !spec.isCallback && (spec.scalarType == "float" || spec.scalarType == "double");
      if (position < 4) {
        if (floating) {
          source.kind = AsmParamSource::Kind::Xmm;
          source.xmm = position;
        } else {
          source.kind = AsmParamSource::Kind::Gpr;
          source.gpr = position;
        }
      } else {
        source.kind = AsmParamSource::Kind::Stack;
        source.stack = 48 + 8LL * (position - 4);
      }
      ++position;
    }
  } else {
    int gpr = returnMemory ? 1 : 0;
    int sse = 0;
    std::int64_t stack = 0;
    for (std::size_t i = 0; i < fn.paramTypes.size(); ++i) {
      const ffi::TypeSpec& spec = fn.paramTypes[i];
      AsmParamSource& source = sources[i];
      if (spec.isStruct) {
        source.layout = structLayouts[i];
        const int count = source.layout.eightbyteCount;
        int needGpr = 0;
        int needSse = 0;
        for (int e = 0; e < count; ++e) {
          if (source.layout.eightbyte[e] == 'S') {
            ++needSse;
          } else {
            ++needGpr;
          }
        }
        if (source.layout.isMemory || gpr + needGpr > gprLimit || sse + needSse > sseLimit) {
          source.kind = AsmParamSource::Kind::StructStack;
          source.stack = 16 + stack;
          stack += roundUp(static_cast<std::int64_t>(source.layout.size), 8);
        } else {
          source.kind = AsmParamSource::Kind::StructReg;
          source.eightbyteGpr.assign(static_cast<std::size_t>(count), -1);
          source.eightbyteXmm.assign(static_cast<std::size_t>(count), -1);
          for (int e = 0; e < count; ++e) {
            if (source.layout.eightbyte[e] == 'S') {
              source.eightbyteXmm[static_cast<std::size_t>(e)] = sse++;
            } else {
              source.eightbyteGpr[static_cast<std::size_t>(e)] = gpr++;
            }
          }
        }
        continue;
      }
      const bool floating =
          !spec.isCallback && (spec.scalarType == "float" || spec.scalarType == "double");
      if (floating && sse < sseLimit) {
        source.kind = AsmParamSource::Kind::Xmm;
        source.xmm = sse++;
      } else if (!floating && gpr < gprLimit) {
        source.kind = AsmParamSource::Kind::Gpr;
        source.gpr = gpr++;
      } else {
        source.kind = AsmParamSource::Kind::Stack;
        source.stack = 16 + stack;
        stack += 8;
      }
    }
  }

  // Rebuild each struct parameter in its private frame copy.
  for (std::size_t i = 0; i < fn.paramTypes.size(); ++i) {
    if (!fn.paramTypes[i].isStruct) continue;
    const AsmParamSource& source = sources[i];
    const std::int64_t dst = asmLocalOffset(structBufOffsets[i]);
    const std::int64_t bytes =
        roundUp(std::max<std::int64_t>(8, static_cast<std::int64_t>(source.layout.size)), 8);
    zeroFrameBytes(cg, dst, bytes);
    switch (source.kind) {
      case AsmParamSource::Kind::StructReg:
        for (int e = 0; e < source.layout.eightbyteCount; ++e) {
          const int gprIndex = source.eightbyteGpr[static_cast<std::size_t>(e)];
          const int xmmIndex = source.eightbyteXmm[static_cast<std::size_t>(e)];
          const std::int64_t slot =
              gprIndex >= 0 ? kSavedGpr + 8LL * gprIndex : kSavedXmm + 8LL * xmmIndex;
          cg.movFromMem(X64Reg::R11, X64Reg::Rbp, asmLocalOffset(slot));
          cg.movToMem(X64Reg::Rbp, dst + 8LL * e, X64Reg::R11);
        }
        break;
      case AsmParamSource::Kind::StructStack:
        copyFrameBytes(cg, dst, source.stack, source.layout.size);
        break;
      case AsmParamSource::Kind::Win64Inline:
        if (source.gpr >= 0) {
          cg.movFromMem(X64Reg::R11, X64Reg::Rbp, asmLocalOffset(kSavedGpr + 8LL * source.gpr));
        } else {
          cg.movFromMem(X64Reg::R11, X64Reg::Rbp, source.stack);
        }
        cg.movToMem(X64Reg::Rbp, dst, X64Reg::R11);
        break;
      case AsmParamSource::Kind::Win64ByRef:
        if (source.pointerGpr >= 0) {
          cg.movFromMem(X64Reg::Rsi, X64Reg::Rbp,
                        asmLocalOffset(kSavedGpr + 8LL * source.pointerGpr));
        } else {
          cg.movFromMem(X64Reg::Rsi, X64Reg::Rbp, source.pointerStack);
        }
        copyPointerBytes(cg, dst, X64Reg::Rsi, source.layout.size);
        break;
      default:
        throw LoweringError("lowering: asm function '" + fn.name +
                            "': internal error classifying a struct parameter");
    }
  }

  if (returnStruct && !returnMemory) {
    zeroFrameBytes(
        cg, asmLocalOffset(returnBufOffset),
        roundUp(std::max<std::int64_t>(16, static_cast<std::int64_t>(returnLayout.size)), 16));
  }

  // Load the normalized body registers. Every source is the frame, so a
  // destination may reuse an argument register without losing a later value.
  int bodyGpr = 0;
  int bodySse = 0;
  for (std::size_t i = 0; i < fn.paramTypes.size(); ++i) {
    const ffi::TypeSpec& spec = fn.paramTypes[i];
    const AsmParamSource& source = sources[i];
    if (spec.isStruct) {
      if (bodyGpr >= 6) {
        throw LoweringError("lowering: asm function '" + fn.name +
                            "': too many integer/pointer/struct parameters for the body "
                            "contract (at most six)");
      }
      cg.leaMem(kBodyGprs[bodyGpr++], X64Reg::Rbp, asmLocalOffset(structBufOffsets[i]));
      continue;
    }
    const bool floating =
        !spec.isCallback && (spec.scalarType == "float" || spec.scalarType == "double");
    if (floating) {
      if (bodySse >= 8) {
        throw LoweringError("lowering: asm function '" + fn.name +
                            "': too many floating-point parameters for the body contract "
                            "(at most eight)");
      }
      if (source.kind == AsmParamSource::Kind::Xmm) {
        cg.movFromMem(X64Reg::R11, X64Reg::Rbp, asmLocalOffset(kSavedXmm + 8LL * source.xmm));
      } else {
        cg.movFromMem(X64Reg::R11, X64Reg::Rbp, source.stack);
      }
      cg.movqToXmm(kXmmBase + bodySse++, X64Reg::R11);
      continue;
    }
    if (bodyGpr >= 6) {
      throw LoweringError("lowering: asm function '" + fn.name +
                          "': too many integer/pointer/callback parameters for the body "
                          "contract (at most six)");
    }
    if (source.kind == AsmParamSource::Kind::Gpr) {
      cg.movFromMem(kBodyGprs[bodyGpr], X64Reg::Rbp, asmLocalOffset(kSavedGpr + 8LL * source.gpr));
    } else {
      cg.movFromMem(kBodyGprs[bodyGpr], X64Reg::Rbp, source.stack);
    }
    ++bodyGpr;
  }

  if (returnStruct) {
    if (returnMemory) {
      cg.movFromMem(X64Reg::R10, X64Reg::Rbp, asmLocalOffset(kSavedGpr));
    } else {
      cg.leaMem(X64Reg::R10, X64Reg::Rbp, asmLocalOffset(returnBufOffset));
    }
  } else {
    cg.xorReg(X64Reg::R10, X64Reg::R10);
  }
  if (fn.variadic) {
    cg.movFromMem(X64Reg::R11, X64Reg::Rbp, asmLocalOffset(kMetaR11));
    cg.movFromMem(X64Reg::R12, X64Reg::Rbp, asmLocalOffset(kMetaR12));
  } else {
    cg.xorReg(X64Reg::R11, X64Reg::R11);
    cg.xorReg(X64Reg::R12, X64Reg::R12);
  }

  LabelMap labels;
  for (const AsmInstruction& instruction : fn.body) {
    if (instruction.label.empty()) continue;
    const auto [it, inserted] = labels.try_emplace(instruction.label, cg.newLabel());
    if (!inserted) reject(fn, instruction, "duplicate label '@" + instruction.label + "'");
  }
  for (const AsmInstruction& instruction : fn.body) {
    if (!instruction.label.empty()) {
      cg.bind(labels.at(instruction.label));
      continue;
    }
    emitInstruction(cg, fn, instruction, labels);
  }

  if (returnStruct && !returnMemory) {
    const std::int64_t base = asmLocalOffset(returnBufOffset);
    if (win64) {
      if (returnLayout.size == 1) {
        cg.movzxFromMem(X64Reg::Rax, X64Reg::Rbp, base);
      } else if (returnLayout.size == 2) {
        cg.movFromMem32(X64Reg::Rax, X64Reg::Rbp, base);
        cg.andImm32(X64Reg::Rax, 0xffff);
      } else if (returnLayout.size == 4) {
        cg.movFromMem32(X64Reg::Rax, X64Reg::Rbp, base);
      } else {
        cg.movFromMem(X64Reg::Rax, X64Reg::Rbp, base);
      }
    } else {
      int intReg = 0;
      int sseReg = 0;
      for (int e = 0; e < returnLayout.eightbyteCount; ++e) {
        const std::int64_t offset = base + 8LL * e;
        if (returnLayout.eightbyte[e] == 'S') {
          cg.movFromMem(X64Reg::R11, X64Reg::Rbp, offset);
          cg.movqToXmm(kXmmBase + sseReg++, X64Reg::R11);
        } else {
          cg.movFromMem(intReg == 0 ? X64Reg::Rax : X64Reg::Rdx, X64Reg::Rbp, offset);
          ++intReg;
        }
      }
    }
  }

  cg.addImm32(X64Reg::Rsp, static_cast<std::int32_t>(frameBytes + 8));
  cg.pop(X64Reg::R10);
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

}  // namespace

void emitAsmFunction(CodeGen& cg, const AsmFunction& fn, Abi abi) {
  bool aggregates = fn.returnType.isStruct || fn.variadic;
  for (const ffi::TypeSpec& spec : fn.paramTypes) {
    if (spec.isStruct || spec.isCallback) aggregates = true;
  }
  if (aggregates) {
    emitAsmFunctionWithAggregates(cg, fn, abi);
    return;
  }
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

  // A body names its integer/pointer arguments with the System V GPRs and its
  // float/double arguments with the XMM registers in declaration order. The
  // System V ABI already delivers them that way. Microsoft x64 numbers its
  // argument registers by position instead, so remap both classes. The values
  // are staged on the stack and restored in reverse: an argument's source may
  // be another argument's destination, and a direct move would clobber it.
  int sseOrdinal = 0;
  for (std::size_t i = 0; i < fn.paramTypes.size(); ++i) {
    ffi::ParamClass cls = ffi::ParamClass::Int;
    if (!ffi::classifyParam(fn.paramTypes[i].scalarType, cls)) continue;
    const bool floating = cls == ffi::ParamClass::Float || cls == ffi::ParamClass::Double;
    if (!floating) continue;
    const bool stack = abi == Abi::Win64 ? i >= 4 : sseOrdinal >= 8;
    if (stack) {
      throw LoweringError("lowering: asm function '" + fn.name + "': floating-point argument " +
                          std::to_string(i + 1) +
                          " is passed on the stack, which the asm prologue does not expose");
    }
    ++sseOrdinal;
  }

  if (abi == Abi::Win64) {
    static constexpr X64Reg kWin64Gprs[4] = {X64Reg::Rcx, X64Reg::Rdx, X64Reg::R8, X64Reg::R9};
    static constexpr X64Reg kSysVGprs[6] = {X64Reg::Rdi, X64Reg::Rsi, X64Reg::Rdx,
                                            X64Reg::Rcx, X64Reg::R8,  X64Reg::R9};
    struct Move {
      bool floating;
      X64Reg gpr;
      int xmm;
    };
    std::vector<Move> moves;
    int gprOrdinal = 0;
    int xmmOrdinal = 0;
    for (std::size_t i = 0; i < fn.paramTypes.size(); ++i) {
      ffi::ParamClass cls = ffi::ParamClass::Int;
      if (!ffi::classifyParam(fn.paramTypes[i].scalarType, cls)) continue;
      const bool floating = cls == ffi::ParamClass::Float || cls == ffi::ParamClass::Double;
      if (i < 4) {
        if (floating) {
          cg.movqFromXmm(X64Reg::R11, static_cast<int>(i));
          cg.push(X64Reg::R11);
          moves.push_back({true, X64Reg::Rax, xmmOrdinal});
        } else {
          cg.push(kWin64Gprs[i]);
          moves.push_back({false, kSysVGprs[gprOrdinal], -1});
        }
      }
      if (floating) {
        ++xmmOrdinal;
      } else {
        ++gprOrdinal;
      }
    }
    for (auto it = moves.rbegin(); it != moves.rend(); ++it) {
      if (it->floating) {
        cg.pop(X64Reg::R11);
        cg.movqToXmm(it->xmm, X64Reg::R11);
      } else {
        cg.pop(it->gpr);
      }
    }
  }

  // Every label is bound to a `CodeGen::Label` before the first instruction is
  // emitted, so a forward jump resolves. An unused label emits nothing.
  LabelMap labels;
  for (const AsmInstruction& instruction : fn.body) {
    if (instruction.label.empty()) continue;
    const auto [it, inserted] = labels.try_emplace(instruction.label, cg.newLabel());
    if (!inserted) reject(fn, instruction, "duplicate label '@" + instruction.label + "'");
  }

  for (const AsmInstruction& instruction : fn.body) {
    if (!instruction.label.empty()) {
      cg.bind(labels.at(instruction.label));
      continue;
    }
    emitInstruction(cg, fn, instruction, labels);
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
