#include "native/arm64.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace arm64 {
namespace {

void require(bool condition, const char* what) {
  if (!condition) throw std::invalid_argument(std::string("arm64: ") + what);
}

void requireReg(int reg) {
  require(reg >= 0 && reg <= 31, "register out of range");
  // x18 is the platform register on Darwin, where libSystem keeps the thread
  // pointer: an instruction that writes it corrupts every later libc call that
  // needs TLS on macOS, while Linux leaves it free and the image still passes.
  // Rejecting it here makes "x18 is never a scratch register" structural
  // instead of a rule a new emitter has to remember.
  require(reg != 18, "x18 is the Darwin platform register, never a scratch");
}

std::uint32_t read32(const std::vector<std::uint8_t>& code, std::size_t at) {
  return static_cast<std::uint32_t>(code[at]) |
         (static_cast<std::uint32_t>(code[at + 1]) << 8) |
         (static_cast<std::uint32_t>(code[at + 2]) << 16) |
         (static_cast<std::uint32_t>(code[at + 3]) << 24);
}

void write32(std::vector<std::uint8_t>& code, std::size_t at, std::uint32_t word) {
  code[at] = static_cast<std::uint8_t>(word & 0xFF);
  code[at + 1] = static_cast<std::uint8_t>((word >> 8) & 0xFF);
  code[at + 2] = static_cast<std::uint8_t>((word >> 16) & 0xFF);
  code[at + 3] = static_cast<std::uint8_t>((word >> 24) & 0xFF);
}

}  // namespace

void Encoder::emit(std::uint32_t word) {
  code_.push_back(static_cast<std::uint8_t>(word & 0xFF));
  code_.push_back(static_cast<std::uint8_t>((word >> 8) & 0xFF));
  code_.push_back(static_cast<std::uint8_t>((word >> 16) & 0xFF));
  code_.push_back(static_cast<std::uint8_t>((word >> 24) & 0xFF));
}

Encoder::Label Encoder::newLabel() {
  require(!finalized_, "newLabel after finalize");
  labelOffsets_.push_back(-1);
  return Label{nextLabel_++};
}

void Encoder::patchAt(std::size_t at, PatchKind kind, std::int64_t byteDelta) {
  require(byteDelta % 4 == 0, "branch target is not 4-byte aligned");
  std::uint32_t word = read32(code_, at);
  if (kind == PatchKind::Adr21 || kind == PatchKind::Adrp21) {
    std::int64_t imm = byteDelta;
    if (kind == PatchKind::Adrp21) {
      const std::int64_t target = static_cast<std::int64_t>(at) + byteDelta;
      imm = ((target & ~static_cast<std::int64_t>(0xFFF)) -
             (static_cast<std::int64_t>(at) & ~static_cast<std::int64_t>(0xFFF))) >>
            12;
    }
    require(imm >= -(1 << 20) && imm < (1 << 20), "pc-relative address out of range");
    const std::uint32_t immlo = static_cast<std::uint32_t>(imm) & 3u;
    const std::uint32_t immhi = (static_cast<std::uint32_t>(imm) >> 2) & 0x7FFFFu;
    word = (word & ~((3u << 29) | (0x7FFFFu << 5))) | (immlo << 29) | (immhi << 5);
    write32(code_, at, word);
    return;
  }
  const std::int64_t units = byteDelta / 4;
  if (kind == PatchKind::Imm26) {
    require(units >= -(1 << 25) && units < (1 << 25), "branch out of range");
    word = (word & 0xFC000000u) | (static_cast<std::uint32_t>(units) & 0x03FFFFFFu);
  } else {
    require(units >= -(1 << 18) && units < (1 << 18), "conditional branch out of range");
    word = (word & ~(0x7FFFFu << 5)) |
           ((static_cast<std::uint32_t>(units) & 0x7FFFFu) << 5);
  }
  write32(code_, at, word);
}

void Encoder::bind(Label label) {
  require(!finalized_, "bind after finalize");
  require(label.id >= 0 && label.id < nextLabel_, "unknown label");
  require(labelOffsets_[static_cast<std::size_t>(label.id)] < 0, "label already bound");
  labelOffsets_[static_cast<std::size_t>(label.id)] =
      static_cast<std::int64_t>(code_.size());
  for (std::size_t i = 0; i < patches_.size();) {
    if (patches_[i].label != label.id) {
      ++i;
      continue;
    }
    const std::int64_t delta = static_cast<std::int64_t>(code_.size()) -
                               static_cast<std::int64_t>(patches_[i].at);
    patchAt(patches_[i].at, patches_[i].kind, delta);
    patches_.erase(patches_.begin() + static_cast<std::ptrdiff_t>(i));
  }
}

void Encoder::finalize() {
  require(patches_.empty(), "unbound label");
  finalized_ = true;
}

void Encoder::branchTo(std::uint32_t word, Label label, PatchKind kind) {
  require(!finalized_, "branch after finalize");
  require(label.id >= 0 && label.id < nextLabel_, "unknown label");
  const std::size_t at = code_.size();
  emit(word);
  const std::int64_t target = labelOffsets_[static_cast<std::size_t>(label.id)];
  if (target >= 0) {
    patchAt(at, kind, target - static_cast<std::int64_t>(at));
  } else {
    patches_.push_back({at, label.id, kind});
  }
}

void Encoder::movz(int rd, std::uint16_t imm, int shift) {
  requireReg(rd);
  require(shift == 0 || shift == 16 || shift == 32 || shift == 48, "movz shift");
  emit(0xD2800000u | (static_cast<std::uint32_t>(shift / 16) << 21) |
       (static_cast<std::uint32_t>(imm) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::movk(int rd, std::uint16_t imm, int shift) {
  requireReg(rd);
  require(shift == 0 || shift == 16 || shift == 32 || shift == 48, "movk shift");
  emit(0xF2800000u | (static_cast<std::uint32_t>(shift / 16) << 21) |
       (static_cast<std::uint32_t>(imm) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::movn(int rd, std::uint16_t imm, int shift) {
  requireReg(rd);
  require(shift == 0 || shift == 16 || shift == 32 || shift == 48, "movn shift");
  emit(0x92800000u | (static_cast<std::uint32_t>(shift / 16) << 21) |
       (static_cast<std::uint32_t>(imm) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::addSpReg(int rm) {
  requireReg(rm);
  // The extended-register form: option 0b011 (UXTX) is what makes the operand
  // a plain 64-bit register, so the base carries it.
  emit(0x8B206000u | (static_cast<std::uint32_t>(rm) << 16) | (31u << 5) | 31u);
}

void Encoder::subSpReg(int rm) {
  requireReg(rm);
  emit(0xCB206000u | (static_cast<std::uint32_t>(rm) << 16) | (31u << 5) | 31u);
}

void Encoder::addSpToReg(int rd, int rm) {
  requireReg(rd);
  requireReg(rm);
  emit(0x8B206000u | (static_cast<std::uint32_t>(rm) << 16) | (31u << 5) |
       static_cast<std::uint32_t>(rd));
}

void Encoder::movReg(int rd, int rm) {
  requireReg(rd);
  requireReg(rm);
  emit(0xAA0003E0u | (static_cast<std::uint32_t>(rm) << 16) |
       static_cast<std::uint32_t>(rd));
}

void Encoder::movImm64(int rd, std::uint64_t value) {
  movz(rd, static_cast<std::uint16_t>(value & 0xFFFF), 0);
  for (int shift = 16; shift <= 48; shift += 16) {
    const std::uint16_t chunk = static_cast<std::uint16_t>((value >> shift) & 0xFFFF);
    if (chunk != 0) movk(rd, chunk, shift);
  }
}

void Encoder::addImm(int rd, int rn, std::uint32_t imm, bool shift12) {
  requireReg(rd);
  requireReg(rn);
  require(imm <= 0xFFF, "add immediate out of range");
  emit(0x91000000u | (shift12 ? (1u << 22) : 0u) | (imm << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::subImm(int rd, int rn, std::uint32_t imm, bool shift12) {
  requireReg(rd);
  requireReg(rn);
  require(imm <= 0xFFF, "sub immediate out of range");
  emit(0xD1000000u | (shift12 ? (1u << 22) : 0u) | (imm << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::addReg(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x8B000000u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::subReg(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0xCB000000u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::andReg(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x8A000000u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::orrReg(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0xAA000000u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::eorReg(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0xCA000000u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::cmpReg(int rn, int rm) {
  requireReg(rn);
  requireReg(rm);
  emit(0xEB00001Fu | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5));
}

void Encoder::cmpImm(int rn, std::uint32_t imm) {
  requireReg(rn);
  require(imm <= 0xFFF, "cmp immediate out of range");
  emit(0xF100001Fu | (imm << 10) | (static_cast<std::uint32_t>(rn) << 5));
}

void Encoder::mul(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x9B007C00u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::udiv(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x9AC00800u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::sdiv(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x9AC00C00u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::lslImm(int rd, int rn, int shift) {
  requireReg(rd);
  requireReg(rn);
  require(shift >= 0 && shift < 64, "lsl shift out of range");
  const std::uint32_t immr = static_cast<std::uint32_t>((64 - shift) % 64);
  const std::uint32_t imms = static_cast<std::uint32_t>(63 - shift);
  emit(0xD3400000u | (immr << 16) | (imms << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::lsrImm(int rd, int rn, int shift) {
  requireReg(rd);
  requireReg(rn);
  require(shift >= 0 && shift < 64, "lsr shift out of range");
  emit(0xD3400000u | (static_cast<std::uint32_t>(shift) << 16) | (63u << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::asrImm(int rd, int rn, int shift) {
  requireReg(rd);
  requireReg(rn);
  require(shift >= 0 && shift < 64, "asr shift out of range");
  emit(0x93400000u | (static_cast<std::uint32_t>(shift) << 16) | (63u << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fadd(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x1E602800u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fsub(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x1E603800u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fmul(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x1E600800u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fdiv(int rd, int rn, int rm) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  emit(0x1E601800u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fneg(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E614000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fcmp(int rn, int rm) {
  requireReg(rn);
  requireReg(rm);
  emit(0x1E602000u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5));
}

void Encoder::fcmpZero(int rn) {
  requireReg(rn);
  emit(0x1E602008u | (static_cast<std::uint32_t>(rn) << 5));
}

void Encoder::fmovToFp(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x9E670000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fmovFromFp(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x9E660000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fmovToFp32(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E270000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fmovFromFp32(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E260000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::scvtf(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x9E620000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fcvtToDouble(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E22C000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fcvtToSingle(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E624000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fsqrt(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E61C000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::frintp(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E64C000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::frintm(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E654000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::frinta(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x1E664000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::fcvtzs(int rd, int rn) {
  requireReg(rd);
  requireReg(rn);
  emit(0x9E780000u | (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rd));
}

void Encoder::ldrUoff(int rt, int rn, std::uint32_t off) {
  requireReg(rt);
  requireReg(rn);
  require(off % 8 == 0 && off <= 0xFFFu * 8, "ldr offset out of range");
  emit(0xF9400000u | ((off / 8) << 10) | (static_cast<std::uint32_t>(rn) << 5) |
       static_cast<std::uint32_t>(rt));
}

void Encoder::strUoff(int rt, int rn, std::uint32_t off) {
  requireReg(rt);
  requireReg(rn);
  require(off % 8 == 0 && off <= 0xFFFu * 8, "str offset out of range");
  emit(0xF9000000u | ((off / 8) << 10) | (static_cast<std::uint32_t>(rn) << 5) |
       static_cast<std::uint32_t>(rt));
}

void Encoder::stpOff(int rt, int rt2, int rn, int imm7) {
  requireReg(rt);
  requireReg(rt2);
  requireReg(rn);
  require(imm7 >= -64 && imm7 <= 63, "stp offset out of range");
  emit(0xA9000000u | ((static_cast<std::uint32_t>(imm7) & 0x7Fu) << 15) |
       (static_cast<std::uint32_t>(rt2) << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rt));
}

void Encoder::ldpOff(int rt, int rt2, int rn, int imm7) {
  requireReg(rt);
  requireReg(rt2);
  requireReg(rn);
  require(imm7 >= -64 && imm7 <= 63, "ldp offset out of range");
  emit(0xA9400000u | ((static_cast<std::uint32_t>(imm7) & 0x7Fu) << 15) |
       (static_cast<std::uint32_t>(rt2) << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rt));
}

void Encoder::stpPre(int rt, int rt2, int rn, int imm7) {
  requireReg(rt);
  requireReg(rt2);
  requireReg(rn);
  require(imm7 >= -64 && imm7 <= 63, "stp pre-index offset out of range");
  emit(0xA9800000u | ((static_cast<std::uint32_t>(imm7) & 0x7Fu) << 15) |
       (static_cast<std::uint32_t>(rt2) << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rt));
}

void Encoder::ldpPost(int rt, int rt2, int rn, int imm7) {
  requireReg(rt);
  requireReg(rt2);
  requireReg(rn);
  require(imm7 >= -64 && imm7 <= 63, "ldp post-index offset out of range");
  emit(0xA8C00000u | ((static_cast<std::uint32_t>(imm7) & 0x7Fu) << 15) |
       (static_cast<std::uint32_t>(rt2) << 10) |
       (static_cast<std::uint32_t>(rn) << 5) | static_cast<std::uint32_t>(rt));
}

void Encoder::b(Label label) { branchTo(0x14000000u, label, PatchKind::Imm26); }

void Encoder::bl(Label label) { branchTo(0x94000000u, label, PatchKind::Imm26); }

void Encoder::bCond(Cond cond, Label label) {
  require(cond <= Al, "condition out of range");
  branchTo(0x54000000u | static_cast<std::uint32_t>(cond), label, PatchKind::Imm19);
}

void Encoder::cbz(int rt, Label label) {
  requireReg(rt);
  branchTo(0xB4000000u | static_cast<std::uint32_t>(rt), label, PatchKind::Imm19);
}

void Encoder::cbnz(int rt, Label label) {
  requireReg(rt);
  branchTo(0xB5000000u | static_cast<std::uint32_t>(rt), label, PatchKind::Imm19);
}

void Encoder::ret() { emit(0xD65F03C0u); }

void Encoder::blr(int rn) { emit(0xD63F0000u | ((static_cast<std::uint32_t>(rn) & 31u) << 5)); }

void Encoder::align(std::size_t boundary) {
  while (code_.size() % boundary != 0) code_.push_back(0);
}

void Encoder::svc(std::uint16_t imm) {
  emit(0xD4000001u | (static_cast<std::uint32_t>(imm) << 5));
}

std::size_t Encoder::blExternal() {
  require(!finalized_, "branch after finalize");
  const std::size_t at = code_.size();
  emit(0x94000000u);
  return at;
}

void Encoder::adr(int rd, Label label) {
  requireReg(rd);
  branchTo(0x10000000u | static_cast<std::uint32_t>(rd), label, PatchKind::Adr21);
}

void Encoder::adrp(int rd, Label label) {
  requireReg(rd);
  branchTo(0x90000000u | static_cast<std::uint32_t>(rd), label, PatchKind::Adrp21);
}

void Encoder::ldrLiteral(int rt, Label label) {
  requireReg(rt);
  branchTo(0x58000000u | static_cast<std::uint32_t>(rt), label, PatchKind::Imm19);
}

void Encoder::msub(int rd, int rn, int rm, int ra) {
  requireReg(rd);
  requireReg(rn);
  requireReg(rm);
  requireReg(ra);
  emit(0x9B008000u | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(ra) << 10) | (static_cast<std::uint32_t>(rn) << 5) |
       static_cast<std::uint32_t>(rd));
}

void Encoder::cset(int rd, Cond cond) {
  requireReg(rd);
  require(cond <= Al, "condition out of range");
  // CSET Rd, cond is CSINC Rd, XZR, XZR, invert(cond).
  emit(0x9A9F07E0u | ((static_cast<std::uint32_t>(cond) ^ 1u) << 12) |
       static_cast<std::uint32_t>(rd));
}

void Encoder::tst(int rn, int rm) {
  requireReg(rn);
  requireReg(rm);
  // TST Rn, Rm is ANDS XZR, Rn, Rm.
  emit(0xEA00001Fu | (static_cast<std::uint32_t>(rm) << 16) |
       (static_cast<std::uint32_t>(rn) << 5));
}

void Encoder::neg(int rd, int rm) {
  requireReg(rd);
  requireReg(rm);
  // NEG Rd, Rm is SUB Rd, XZR, Rm.
  emit(0xCB0003E0u | (static_cast<std::uint32_t>(rm) << 16) | static_cast<std::uint32_t>(rd));
}

void Encoder::mvn(int rd, int rm) {
  requireReg(rd);
  requireReg(rm);
  // MVN Rd, Rm is ORN Rd, XZR, Rm.
  emit(0xAA2003E0u | (static_cast<std::uint32_t>(rm) << 16) | static_cast<std::uint32_t>(rd));
}

void Encoder::ldrb(int rt, int rn, std::uint32_t off) {
  requireReg(rt);
  requireReg(rn);
  require(off <= 0xFFFu, "ldrb offset out of range");
  emit(0x39400000u | (off << 10) | (static_cast<std::uint32_t>(rn) << 5) |
       static_cast<std::uint32_t>(rt));
}

void Encoder::strb(int rt, int rn, std::uint32_t off) {
  requireReg(rt);
  requireReg(rn);
  require(off <= 0xFFFu, "strb offset out of range");
  emit(0x39000000u | (off << 10) | (static_cast<std::uint32_t>(rn) << 5) |
       static_cast<std::uint32_t>(rt));
}

void Encoder::ldrsb(int rt, int rn, std::uint32_t off) {
  requireReg(rt);
  requireReg(rn);
  require(off <= 0xFFFu, "ldrsb offset out of range");
  emit(0x39800000u | (off << 10) | (static_cast<std::uint32_t>(rn) << 5) |
       static_cast<std::uint32_t>(rt));
}

void Encoder::rawBytes(const std::string& bytes) {
  require(!finalized_, "data after finalize");
  for (char c : bytes) code_.push_back(static_cast<std::uint8_t>(c));
}

}  // namespace arm64
