#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

// AArch64 machine-code encoder (PHASE 10.3f).
//
// The first piece of the arm64 backend: a small, dependency-free instruction
// encoder with the same two-pass label model as the x86-64 `CodeGen`. It is not
// wired into `lower.cpp` yet -- the arm64 runtime and lowering come in later
// steps (docs/phase10-arm64-design.md). Keeping it a separate type means the
// x86-64 path stays byte-identical.
//
// Registers are numbered 0..31 (`x0`..`x30`; 31 means `xzr` or `sp` depending
// on the instruction). Conditions use the AArch64 `cond` encoding.

namespace arm64 {

class Encoder {
 public:
  struct Label {
    int id = -1;
  };

  enum Cond : std::uint8_t {
    Eq = 0,
    Ne = 1,
    Cs = 2,
    Cc = 3,
    Mi = 4,
    Pl = 5,
    Vs = 6,
    Vc = 7,
    Hi = 8,
    Ls = 9,
    Ge = 10,
    Lt = 11,
    Gt = 12,
    Le = 13,
    Al = 14,
  };

  std::size_t offset() const { return code_.size(); }
  const std::vector<std::uint8_t>& code() const { return code_; }

  Label newLabel();
  void bind(Label label);
  // Throws `std::logic_error` when a branch still names an unbound label.
  void finalize();

  // Moves.
  void movz(int rd, std::uint16_t imm, int shift = 0);
  void movk(int rd, std::uint16_t imm, int shift = 0);
  void movn(int rd, std::uint16_t imm, int shift = 0);
  void movReg(int rd, int rm);
  // Materialises a 64-bit constant with one movz and one movk per non-zero
  // 16-bit chunk above the lowest.
  void movImm64(int rd, std::uint64_t value);

  // Arithmetic and logical.
  void addImm(int rd, int rn, std::uint32_t imm, bool shift12 = false);
  void subImm(int rd, int rn, std::uint32_t imm, bool shift12 = false);
  void addReg(int rd, int rn, int rm);
  void subReg(int rd, int rn, int rm);
  void andReg(int rd, int rn, int rm);
  void orrReg(int rd, int rn, int rm);
  void eorReg(int rd, int rn, int rm);
  void cmpReg(int rn, int rm);
  void cmpImm(int rn, std::uint32_t imm);
  void mul(int rd, int rn, int rm);
  void udiv(int rd, int rn, int rm);
  void sdiv(int rd, int rn, int rm);
  void lslImm(int rd, int rn, int shift);
  void lsrImm(int rd, int rn, int shift);
  void asrImm(int rd, int rn, int shift);

  // Scalar double arithmetic (AAPCS64 d0..d7). The Oskel Float payload is a
  // binary32 widened to binary64, so every numeric helper works in double and
  // rounds a Float result back through `fcvtToSingle`/`fcvtToDouble`.
  void fadd(int rd, int rn, int rm);
  void fsub(int rd, int rn, int rm);
  void fmul(int rd, int rn, int rm);
  void fdiv(int rd, int rn, int rm);
  void fneg(int rd, int rn);
  void fcmp(int rn, int rm);
  void fcmpZero(int rn);
  void fmovToFp(int rd, int rn);      // fmov d<rd>, x<rn>
  void fmovFromFp(int rd, int rn);    // fmov x<rd>, d<rn>
  void fmovToFp32(int rd, int rn);    // fmov s<rd>, w<rn>
  void fmovFromFp32(int rd, int rn);  // fmov w<rd>, s<rn>
  void scvtf(int rd, int rn);         // scvtf d<rd>, x<rn>
  void fcvtToDouble(int rd, int rn);  // fcvt d<rd>, s<rn>
  void fcvtToSingle(int rd, int rn);  // fcvt s<rd>, d<rn>

  // Loads and stores, 64-bit.
  void ldrUoff(int rt, int rn, std::uint32_t off);
  void strUoff(int rt, int rn, std::uint32_t off);
  void stpOff(int rt, int rt2, int rn, int imm7);
  void ldpOff(int rt, int rt2, int rn, int imm7);
  void stpPre(int rt, int rt2, int rn, int imm7);
  void ldpPost(int rt, int rt2, int rn, int imm7);

  // Branches.
  void b(Label label);
  void bl(Label label);
  // Emits a `bl` whose target is an external symbol, and answers the offset of
  // the instruction so the object writer can record a `BRANCH26` relocation.
  std::size_t blExternal();
  void bCond(Cond cond, Label label);
  void cbz(int rt, Label label);
  void cbnz(int rt, Label label);
  void ret();
  void blr(int rn);
  void svc(std::uint16_t imm);
  // Pads with zero bytes until the code is a multiple of `boundary`. Only for
  // data placed after the final `ret`: the padding is not executable.
  void align(std::size_t boundary);

  // PC-relative addresses and literal loads. `adr` reaches +/-1 MiB,
  // `ldrLiteral` +/-1 MiB in 4-byte units and `adrp` a 4 GiB page range; a
  // target out of range throws instead of truncating.
  void adr(int rd, Label label);
  void adrp(int rd, Label label);
  void ldrLiteral(int rt, Label label);

  // Remaining integer instructions the runtime prelude needs.
  void msub(int rd, int rn, int rm, int ra);
  void cset(int rd, Cond cond);
  void tst(int rn, int rm);
  void neg(int rd, int rm);
  void mvn(int rd, int rm);
  void ldrb(int rt, int rn, std::uint32_t off);
  void strb(int rt, int rn, std::uint32_t off);
  void ldrsb(int rt, int rn, std::uint32_t off);

  // Appends raw bytes (a string literal) after the code. The caller is
  // responsible for keeping any later instruction 4-byte aligned.
  void rawBytes(const std::string& bytes);

 private:
  enum class PatchKind { Imm26, Imm19, Adr21, Adrp21 };

  struct Patch {
    std::size_t at;
    int label;
    PatchKind kind;
  };

  void emit(std::uint32_t word);
  void branchTo(std::uint32_t word, Label label, PatchKind kind);
  void patchAt(std::size_t at, PatchKind kind, std::int64_t byteDelta);

  std::vector<std::uint8_t> code_;
  std::vector<Patch> patches_;
  std::vector<std::int64_t> labelOffsets_;
  int nextLabel_ = 0;
  bool finalized_ = false;
};

}  // namespace arm64
