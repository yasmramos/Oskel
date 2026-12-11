#include "native/codegen.h"

#include <cstddef>
#include <cstdint>
#include <stdexcept>

// Two-pass encoding: every control-flow instruction reserves a 4-byte rel32
// displacement and records a fixup; `bind()` patches all pending references
// when the label is reached. Encoding helpers follow the Intel SDM Vol. 2
// tables for the AMD64 subset used by the Oskel backend.

namespace {

constexpr std::size_t kUnbound = static_cast<std::size_t>(-1);

bool highReg(std::uint8_t reg) { return reg >= 8; }

// Raw append helper. Every emitter member routes its bytes through the
// `emitByte`/`emit32`/`emit64` methods below; this free function is the
// low-level push used by that single path (plus the placeholder bytes of
// `recordFixup()`, which belong to an already-reserved slot).
void put8(std::vector<std::uint8_t>& out, std::uint8_t value) { out.push_back(value); }

std::uint8_t aluOpcode(AluOp op, bool byteForm) {
  switch (op) {
    case AluOp::Add:
      return byteForm ? 0x00 : 0x01;
    case AluOp::Sub:
      return byteForm ? 0x28 : 0x29;
    case AluOp::And:
      return byteForm ? 0x20 : 0x21;
    case AluOp::Or:
      return byteForm ? 0x08 : 0x09;
    case AluOp::Xor:
      return byteForm ? 0x30 : 0x31;
    case AluOp::Cmp:
      return byteForm ? 0x38 : 0x39;
  }
  return 0;
}

std::uint8_t aluDigit(AluOp op) {
  switch (op) {
    case AluOp::Add:
      return 0;
    case AluOp::Or:
      return 1;
    case AluOp::And:
      return 4;
    case AluOp::Sub:
      return 5;
    case AluOp::Xor:
      return 6;
    case AluOp::Cmp:
      return 7;
  }
  return 0;
}

}  // namespace

CodeGen::CodeGen(Target target) : target_(target) { requireSupportedTarget(target_); }

CodeGen::Label CodeGen::newLabel() {
  Label label;
  label.id = static_cast<int>(labelOffset_.size());
  labelOffset_.push_back(kUnbound);
  labelBound_.push_back(false);
  return label;
}

void CodeGen::bind(Label label) {
  if (label.id < 0 || static_cast<std::size_t>(label.id) >= labelOffset_.size()) {
    throw std::logic_error("codegen: binding an unknown label");
  }
  if (labelBound_[static_cast<std::size_t>(label.id)]) {
    throw std::logic_error("codegen: label bound twice");
  }
  // Bindings are append-only: the offset of a label can never change after
  // it is bound, so fixups already resolved for backward references stay
  // valid and only forward references need to be retried here.
  labelOffset_[static_cast<std::size_t>(label.id)] = code_.size();
  labelBound_[static_cast<std::size_t>(label.id)] = true;
  resolveFixups();
}

// Resolves every reference whose label is already bound. Patching is
// idempotent by construction: a fixup leaves `fixups_` the moment it is
// patched (it is simply not re-added to `remaining`), so no reference can
// ever be applied twice -- a double patch was the source of the earlier
// backward-jump off-by-one. Forward references stay pending until their
// label is bound; `finalize()` patches the last trailing jump because the
// displacement slot is reserved eagerly by `recordFixup()`.
void CodeGen::resolveFixups() {
  std::vector<PendingFixup> remaining;
  for (const PendingFixup& fixup : fixups_) {
    if (!labelBound_[static_cast<std::size_t>(fixup.labelId)]) {
      // Label not bound yet: keep it pending for the next bind (or for
      // `finalize()`, which throws if any reference is still unresolved).
      remaining.push_back(fixup);
      continue;
    }
    patchRel32(fixup);
  }
  fixups_ = std::move(remaining);
}

// rel32 displacements are measured from the end of the instruction that
// carries them. That end is exactly `patchAt + 4`: `recordFixup()` reserves
// the four-byte displacement slot immediately after the opcode, so the
// reference point is pinned at record time and later emissions -- e.g. the
// epilogue after a loop's backward `jmp top` -- can never shift it. Deriving
// the origin from the buffer size at patch time instead would mis-target
// every jump whose instruction is not the last one emitted.
void CodeGen::patchRel32(const PendingFixup& fixup) {
  std::size_t target = labelOffset_[static_cast<std::size_t>(fixup.labelId)];
  std::size_t nextRip = fixup.patchAt + 4;
  std::int32_t distance = static_cast<std::int32_t>(static_cast<std::int64_t>(target) -
                                                    static_cast<std::int64_t>(nextRip));
  code_[fixup.patchAt + 0] = static_cast<std::uint8_t>(distance & 0xFF);
  code_[fixup.patchAt + 1] = static_cast<std::uint8_t>((distance >> 8) & 0xFF);
  code_[fixup.patchAt + 2] = static_cast<std::uint8_t>((distance >> 16) & 0xFF);
  code_[fixup.patchAt + 3] = static_cast<std::uint8_t>((distance >> 24) & 0xFF);
}

// Records a reference to `label` for a rel32 displacement. jmp/jcc call
// this right after emitting the opcode byte(s); the four placeholder bytes
// are appended here so the displacement slot exists in the buffer before
// any subsequent instruction can grow it. Backward references (the label is
// already bound) are patched immediately; forward ones stay pending until
// `bind()` or `finalize()` resolves them.
void CodeGen::recordFixup(Label label) {
  PendingFixup fixup;
  fixup.patchAt = code_.size();
  fixup.labelId = label.id;
  for (int i = 0; i < 4; ++i) put8(code_, 0);
  fixups_.push_back(fixup);
}

void CodeGen::finalize() {
  // All displacement slots were reserved eagerly, so every fixup whose
  // label got bound is patchable here regardless of where its instruction
  // sits in the buffer (including a trailing `jmp`). References to labels
  // that were never bound remain and throw below.
  resolveFixups();
  if (!fixups_.empty()) {
    throw std::logic_error("codegen: finalize with unbound label references");
  }
}

// Appends one raw byte to the code buffer. Every emitter helper funnels its
// bytes through these methods so all offsets stay consistent with the
// eagerly reserved rel32 slots of `recordFixup()`.
void CodeGen::emitByte(std::uint8_t value) { put8(code_, value); }

// Multi-byte immediates and displacements: little-endian fields written
// straight into the buffer.
void CodeGen::emit32(std::int32_t value) {
  for (int i = 0; i < 4; ++i) put8(code_, static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF));
}

void CodeGen::emit64(std::int64_t value) {
  for (int i = 0; i < 8; ++i) put8(code_, static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF));
}

void CodeGen::rex(bool w, std::uint8_t regField, bool hasIndex, std::uint8_t index, std::uint8_t rm,
                  bool force) {
  std::uint8_t byte = 0x40;
  if (w) byte |= 0x08;
  if (regField >= 8) byte |= 0x04;
  if (hasIndex && index >= 8) byte |= 0x02;
  if (rm >= 8) byte |= 0x01;
  if (byte != 0x40 || force) emitByte(byte);
}

void CodeGen::emit16(std::uint16_t value) {
  emitByte(static_cast<std::uint8_t>(value & 0xFF));
  emitByte(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

// Encodes ModRM (+ SIB and displacement) for memory operands with a base
// register and a signed displacement. The encoding is size-optimized:
// disp8 when it fits (mod=01), disp32 otherwise (mod=10), no displacement
// for [reg] (mod=00, except rbp/r13 which always need disp8, and rsp/r12 as
// base which require a SIB byte).
//
// `rm` is the full register number; only its low three bits go into the
// ModRM/SIB bytes (the caller contributes REX.B from the full value). A
// base whose low bits are 101 is rbp/r13 -- never RIP, because this helper
// is only called with real GPR bases (`leaRip()` emits the RIP form
// explicitly) -- so it must not trigger the SIB path: rm=101 with mod!=00
// already encodes [rbp+disp]/[r13+disp] directly.
void CodeGen::modRmDisp(std::uint8_t regField, std::uint8_t rm, std::int64_t disp) {
  const std::uint8_t lowRm = static_cast<std::uint8_t>(rm & 7);
  const bool baseNeedsDisp = lowRm == 5;  // rbp/r13: mod=00 would mean disp32
  const bool needsSib = lowRm == 4;       // rsp/r12: SIB byte required as base

  std::uint8_t mod;
  if (disp == 0 && !baseNeedsDisp) {
    mod = 0x00;  // [reg] without displacement
  } else if (disp >= -128 && disp <= 127) {
    mod = 0x01;  // disp8
  } else {
    mod = 0x02;  // disp32: the mod field is bits 7-6, so the value is 2
                 // (0b10), not 0x10 -- `mod << 6` of 0x10 overflows a byte
                 // and emits mod=00, decoding as RIP-relative addressing.
  }

  if (needsSib) {
    // ModRM selects the SIB form (rm=100); the SIB byte carries scale=00,
    // index=100 ("no index") and the base register.
    emitByte(static_cast<std::uint8_t>((mod << 6) | ((regField & 7) << 3) | 0x04));
    emitByte(static_cast<std::uint8_t>((0x00 << 6) | (0x04 << 3) | lowRm));
  } else {
    emitByte(static_cast<std::uint8_t>((mod << 6) | ((regField & 7) << 3) | lowRm));
  }
  if (mod == 0x01) {
    emitByte(static_cast<std::uint8_t>(static_cast<std::int8_t>(disp)));
  } else if (mod == 0x02) {
    // Match the two-bit encoding chosen above (was compared against 0x10,
    // which no longer equals any emitted mod, silently dropping the disp32
    // payload and leaving the instruction short by four bytes).
    emit32(static_cast<std::int32_t>(disp));
  }
}

void CodeGen::modRmSib(std::uint8_t regField, std::uint8_t base, std::uint8_t index, int scale,
                       std::int64_t disp) {
  if ((index & 7) == 4) {
    throw std::logic_error("codegen: rsp/r12 cannot be a SIB index register");
  }
  std::uint8_t scaleBits = 0;
  switch (scale) {
    case 1:
      scaleBits = 0;
      break;
    case 2:
      scaleBits = 1;
      break;
    case 4:
      scaleBits = 2;
      break;
    case 8:
      scaleBits = 3;
      break;
    default:
      throw std::logic_error("codegen: invalid SIB scale");
  }

  const std::uint8_t lowBase = static_cast<std::uint8_t>(base & 7);
  const bool baseNeedsDisp = lowBase == 5;  // rbp/r13: mod=00 means no base
  std::uint8_t mod;
  if (disp == 0 && !baseNeedsDisp) {
    mod = 0x00;
  } else if (disp >= -128 && disp <= 127) {
    mod = 0x01;
  } else {
    mod = 0x02;
  }

  emitByte(static_cast<std::uint8_t>((mod << 6) | ((regField & 7) << 3) | 0x04));
  emitByte(static_cast<std::uint8_t>((scaleBits << 6) | ((index & 7) << 3) | lowBase));
  if (mod == 0x01) {
    emitByte(static_cast<std::uint8_t>(static_cast<std::int8_t>(disp)));
  } else if (mod == 0x02) {
    emit32(static_cast<std::int32_t>(disp));
  }
}

void CodeGen::movImm(X64Reg dst, std::int64_t value) {
  std::uint8_t d = enc(dst);
  if (value >= -2147483648LL && value <= 2147483647LL) {
    // mov r/m64, imm32: opcode C7 /0. The destination goes in the ModRM rm
    // field and the reg field is the /0 extension, so the byte is 0xC0|rm.
    // REX.B must select r8-r15 for the rm field as well; `rex` only emits
    // that bit when the full register number is passed as `rm`, so the
    // ModRM byte keeps just the low three bits.
    rex(true, 0, false, 0, d);
    emitByte(0xC7);
    emitByte(static_cast<std::uint8_t>(0xC0 | (d & 0x07)));
    emit32(static_cast<std::int32_t>(value));
    return;
  }
  // movabs r64, imm64: opcode B8+r encodes the register number in the low
  // nibble of the OPCODE byte itself, so there is no ModRM/SIB stage where
  // rsp's rm=100 could introduce a SIB byte. Extended registers (r8-r15)
  // need REX.B but still never a ModRM byte. The REX prefix is ONE byte
  // (0x48 = W|0001000); it used to be emitted as two bytes (0x40 and 0x08
  // separately), which decoded as `test al, imm8` followed by garbage --
  // silently corrupting every 64-bit immediate above the imm32 range
  // (pointer loads included).
  emitByte(static_cast<std::uint8_t>(0x48 | (d >= 8 ? 0x01 : 0x00)));
  emitByte(static_cast<std::uint8_t>(0xB8 + (d & 0x07)));
  emit64(value);
}

void CodeGen::movReg(X64Reg dst, X64Reg src) { aluRegOp(0x89, dst, src); }

// `mov r32, r32`: the same 89 /r opcode without REX.W, so the CPU writes the
// low 32 bits and zeroes the upper 32 -- a free mask to 32 bits.
void CodeGen::movReg32(X64Reg dst, X64Reg src) {
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  rex(false, s, false, 0, d);
  emitByte(0x89);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((s & 0x07) << 3) | (d & 0x07)));
}

void CodeGen::movImm32(X64Reg dst, std::int64_t value) {
  std::uint8_t d = enc(dst);
  if (d >= 8) emitByte(0x41);  // REX.B
  emitByte(static_cast<std::uint8_t>(0xB8 + (d & 0x07)));
  emit32(static_cast<std::int32_t>(value));
}

void CodeGen::movToMem(X64Reg base, std::int64_t disp, X64Reg src) {
  // `enc()` returns the full register number (0-15); it must be widened to
  // int64_t before being passed as the `src` byte, otherwise a value above
  // 127 is sign-truncated to a negative int and the low-byte conversion at
  // the call site corrupts REX.R detection and the ModRM reg field.
  storeToMem(base, disp, static_cast<std::uint8_t>(enc(src)), false);
}

// Shared body of the two store forms. The GPR form is `mov [base+disp], r`
// (opcode 0x89, reg field = source). The SSE form is `movsd [base+disp],
// xmm` (F2 0F 11): legacy SSE never uses REX.W, and an extended source is
// xmm8-15 (REX.R) instead of r8-r15 (which would set REX.B on the reg
// field). The base register contributes REX.B in either case.
void CodeGen::storeToMem(X64Reg base, std::int64_t disp, std::uint8_t src, bool isSse) {
  std::uint8_t b = enc(base);
  std::uint8_t byte = 0x40 | (isSse ? 0x00 : 0x08);
  if (isSse ? (src >= kXmmBase + 8) : (src >= 8)) byte |= 0x04;
  if (b >= 8) byte |= 0x01;
  if (isSse) {
    emitByte(0xF2);                    // F2 PRIMERO (canónico GNU as)
    if (byte != 0x40) emitByte(byte);  // REX después
    emitByte(0x0F);
    emitByte(0x11);
  } else {
    if (byte != 0x40) emitByte(byte);
    emitByte(0x89);
  }
  // The displacement encoding lives in `modRmDisp()` only: hand-rolling a
  // second ModRM writer here previously emitted mod=00/rm=101 for rbp/r13
  // bases with disp32, which decodes as RIP-relative addressing instead of
  // [rbp+disp32]. Routing through the shared helper keeps every memory
  // operand on one single, correct encoder.
  modRmDisp(static_cast<std::uint8_t>(src - (isSse ? kXmmBase : 0)), b, disp);
}

void CodeGen::movFromMem(X64Reg dst, X64Reg base, std::int64_t disp) {
  std::uint8_t b = enc(base);
  std::uint8_t d = enc(dst);
  rex(true, d, false, 0, b);
  emitByte(0x8B);
  modRmDisp(d, b, disp);
}

// 32-bit store/load (`89 /r` / `8B /r`, no REX.W). A 32-bit load zero-extends
// into the 64-bit register, which is exactly the bignum's limb model.
void CodeGen::movToMem32(X64Reg base, std::int64_t disp, X64Reg src) {
  std::uint8_t b = enc(base);
  std::uint8_t s = enc(src);
  std::uint8_t byte = 0x40;
  if (s >= 8) byte |= 0x04;
  if (b >= 8) byte |= 0x01;
  if (byte != 0x40) emitByte(byte);
  emitByte(0x89);
  modRmDisp(s, b, disp);
}

void CodeGen::movFromMem32(X64Reg dst, X64Reg base, std::int64_t disp) {
  std::uint8_t b = enc(base);
  std::uint8_t d = enc(dst);
  std::uint8_t byte = 0x40;
  if (d >= 8) byte |= 0x04;
  if (b >= 8) byte |= 0x01;
  if (byte != 0x40) emitByte(byte);
  emitByte(0x8B);
  modRmDisp(d, b, disp);
}

void CodeGen::movImmToMem(X64Reg base, std::int64_t disp, std::int64_t value) {
  std::uint8_t b = enc(base);
  rex(true, 0, false, 0, b);
  emitByte(0xC7);
  modRmDisp(0, b, disp);
  emit32(static_cast<std::int32_t>(value));
}

void CodeGen::movImmToMem32(X64Reg base, std::int64_t disp, std::int64_t value) {
  std::uint8_t b = enc(base);
  if (b >= 8) emitByte(0x41);
  emitByte(0xC7);
  modRmDisp(0, b, disp);
  emit32(static_cast<std::int32_t>(value));
}

void CodeGen::movImmToMemSized(X64Reg base, std::int64_t disp, std::int64_t value,
                               OperandSize size) {
  if (size == OperandSize::Qword) {
    movImmToMem(base, disp, value);
    return;
  }
  if (size == OperandSize::Dword) {
    movImmToMem32(base, disp, value);
    return;
  }
  std::uint8_t b = enc(base);
  const bool byteForm = size == OperandSize::Byte;
  if (!byteForm) emitByte(0x66);
  rex(false, 0, false, 0, b);
  emitByte(byteForm ? 0xC6 : 0xC7);
  modRmDisp(0, b, disp);
  if (byteForm) {
    emitByte(static_cast<std::uint8_t>(value));
  } else {
    emit16(static_cast<std::uint16_t>(value));
  }
}

// mov r/m8, imm8: opcode C6 /0. `storeToMem` covers 64-bit stores only; the
// integer-to-text routine writes individual characters, so it needs the
// byte form. No REX.W, but a REX prefix still selects spl/bpl/sil/dil.
void CodeGen::movImmByteToMem(X64Reg base, std::int64_t disp, std::uint8_t value) {
  std::uint8_t b = enc(base);
  if (b >= 8) emitByte(0x41);
  emitByte(0xC6);
  modRmDisp(0, b, disp);
  emitByte(value);
}

// mov r/m8, r8: opcode 88 /r, the byte-sized counterpart of `movToMem`. A REX
// prefix is always emitted: it is harmless for the classic byte registers and
// required to reach spl/bpl/sil/dil (registers 4-7).
void CodeGen::movByteToMem(X64Reg base, std::int64_t disp, X64Reg src) {
  std::uint8_t b = enc(base);
  std::uint8_t s = enc(src);
  std::uint8_t byte = 0x40;
  if (s >= 8) byte |= 0x04;  // REX.R selects the byte register
  if (b >= 8) byte |= 0x01;  // REX.B selects the base
  emitByte(byte);
  emitByte(0x88);
  modRmDisp(s, b, disp);
}

// High-byte forms. A REX prefix is never emitted: with one, ModRM codes 4-7
// name spl/bpl/sil/dil instead of ah/ch/dh/bh. The caller has already rejected
// every operand that would require REX (r8-r15, or spl/bpl/sil/dil).
void CodeGen::movHighByteReg(std::uint8_t dst, std::uint8_t src) {
  emitByte(0x88);  // mov r/m8, r8
  emitByte(static_cast<std::uint8_t>(0xC0 | ((src & 7) << 3) | (dst & 7)));
}

void CodeGen::movHighByteImm(std::uint8_t dst, std::int64_t value) {
  emitByte(static_cast<std::uint8_t>(0xB0 + (dst & 7)));  // mov r8, imm8
  emitByte(static_cast<std::uint8_t>(value));
}

void CodeGen::movHighByteToMem(std::uint8_t src, X64Reg base, std::int64_t disp) {
  emitByte(0x88);
  modRmDisp(src, enc(base), disp);
}

void CodeGen::movHighByteToMemIndexed(std::uint8_t src, X64Reg base, X64Reg index, int scale,
                                      std::int64_t disp) {
  emitByte(0x88);
  modRmSib(src, enc(base), enc(index), scale, disp);
}

void CodeGen::movHighByteFromMem(std::uint8_t dst, X64Reg base, std::int64_t disp) {
  emitByte(0x8A);
  modRmDisp(dst, enc(base), disp);
}

void CodeGen::movHighByteFromMemIndexed(std::uint8_t dst, X64Reg base, X64Reg index, int scale,
                                        std::int64_t disp) {
  emitByte(0x8A);
  modRmSib(dst, enc(base), enc(index), scale, disp);
}

void CodeGen::aluHighByteReg(AluOp op, std::uint8_t dst, std::uint8_t src) {
  emitByte(aluOpcode(op, true));
  emitByte(static_cast<std::uint8_t>(0xC0 | ((src & 7) << 3) | (dst & 7)));
}

void CodeGen::aluHighByteImm(AluOp op, std::uint8_t dst, std::int64_t value) {
  emitByte(0x80);
  emitByte(static_cast<std::uint8_t>(0xC0 | (aluDigit(op) << 3) | (dst & 7)));
  emitByte(static_cast<std::uint8_t>(value));
}

void CodeGen::shiftHighByte(std::uint8_t dst, bool left, bool byCl, std::uint8_t count) {
  emitByte(byCl ? 0xD2 : 0xC0);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((left ? 4 : 5) << 3) | (dst & 7)));
  if (!byCl) emitByte(count);
}

void CodeGen::testHighByteImm(std::uint8_t dst, std::int64_t value) {
  emitByte(0xF6);  // test r/m8, imm8 (/0)
  emitByte(static_cast<std::uint8_t>(0xC0 | (dst & 7)));
  emitByte(static_cast<std::uint8_t>(value));
}

void CodeGen::testHighByteReg(std::uint8_t dst, std::uint8_t src) {
  emitByte(0x84);  // test r/m8, r8
  emitByte(static_cast<std::uint8_t>(0xC0 | ((src & 7) << 3) | (dst & 7)));
}

void CodeGen::leaRip(X64Reg dst, std::int32_t ripDelta) {
  std::uint8_t d = enc(dst);
  rex(true, d, false, 0, 5);  // rm = 101 without SIB => RIP-relative
  emitByte(0x8D);
  emitByte(static_cast<std::uint8_t>((0x00 << 6) | ((d & 0x07) << 3) | 0x05));
  emit32(ripDelta);
}

// lea dst, [rip + label]. Same encoding as `leaRip`, but the four-byte
// displacement is a fixup patched by `finalize()`: `recordFixup` measures
// from the slot's end, which is the next instruction -- exactly the RIP base
// the CPU uses. `leaRip` cannot express this because the target offset is
// unknown when the instruction is emitted.
void CodeGen::leaRipLabel(X64Reg dst, Label label) {
  std::uint8_t d = enc(dst);
  rex(true, d, false, 0, 5);
  emitByte(0x8D);
  emitByte(static_cast<std::uint8_t>((0x00 << 6) | ((d & 0x07) << 3) | 0x05));
  recordFixup(label);
}

// lea dst, [base + disp]: opcode 8D /r with a ModRM memory operand. The
// displacement encoding (disp8/disp32/SIB, rbp/r13 forcing a displacement)
// lives entirely in `modRmDisp`, the single memory-operand encoder.
void CodeGen::leaMem(X64Reg dst, X64Reg base, std::int64_t disp) {
  std::uint8_t d = enc(dst);
  std::uint8_t b = enc(base);
  rex(true, d, false, 0, b);
  emitByte(0x8D);
  modRmDisp(d, b, disp);
}

void CodeGen::leaMem32(X64Reg dst, X64Reg base, std::int64_t disp) {
  std::uint8_t d = enc(dst);
  std::uint8_t b = enc(base);
  rex(false, d, false, 0, b);
  emitByte(0x8D);
  modRmDisp(d, b, disp);
}

void CodeGen::aluRegOp(std::uint8_t opcode, X64Reg dst, X64Reg src) {
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  rex(true, s, false, 0, d);
  emitByte(opcode);
  // ModRM carries only the low three bits of each register; the high bit is
  // REX.R (reg field) or REX.B (rm field). Without the masks, r8-r15 leak
  // their bit 3 into the neighbouring field and corrupt the instruction.
  emitByte(static_cast<std::uint8_t>(0xC0 | ((s & 0x07) << 3) | (d & 0x07)));
}

void CodeGen::addReg(X64Reg dst, X64Reg src) { aluRegOp(0x01, dst, src); }
void CodeGen::subReg(X64Reg dst, X64Reg src) { aluRegOp(0x29, dst, src); }

// add r/m64, imm32: opcode 0x81 with /0 in the reg field of ModRM. The
// immediate is sign-extended to 64 bits by the CPU.
void CodeGen::addImm32(X64Reg dst, std::int32_t value) {
  std::uint8_t d = enc(dst);
  rex(true, 0, false, 0, d);
  emitByte(0x81);
  emitByte(static_cast<std::uint8_t>(0xC0 | (0 << 3) | (d & 0x07)));
  emit32(value);
}

// sub r/m64, imm32: opcode 0x81 with /5 in the reg field of ModRM. The
// immediate is sign-extended to 64 bits by the CPU.
void CodeGen::subRegImm32(X64Reg dst, std::int32_t value) {
  std::uint8_t d = enc(dst);
  rex(true, 5, false, 0, d);
  emitByte(0x81);
  emitByte(static_cast<std::uint8_t>(0xC0 | (5 << 3) | (d & 0x07)));
  emit32(value);
}
void CodeGen::andReg(X64Reg dst, X64Reg src) { aluRegOp(0x21, dst, src); }

// and r/m64, imm32: opcode 0x81 with /4 in the ModRM reg field.
void CodeGen::andImm32(X64Reg dst, std::int32_t value) {
  std::uint8_t d = enc(dst);
  rex(true, 4, false, 0, d);
  emitByte(0x81);
  emitByte(static_cast<std::uint8_t>(0xC0 | (4 << 3) | (d & 0x07)));
  emit32(value);
}

void CodeGen::orImm32(X64Reg dst, std::int32_t value) {
  std::uint8_t d = enc(dst);
  rex(true, 1, false, 0, d);
  emitByte(0x81);
  emitByte(static_cast<std::uint8_t>(0xC0 | (1 << 3) | (d & 0x07)));
  emit32(value);
}

void CodeGen::xorImm32(X64Reg dst, std::int32_t value) {
  std::uint8_t d = enc(dst);
  rex(true, 6, false, 0, d);
  emitByte(0x81);
  emitByte(static_cast<std::uint8_t>(0xC0 | (6 << 3) | (d & 0x07)));
  emit32(value);
}

void CodeGen::orReg(X64Reg dst, X64Reg src) { aluRegOp(0x09, dst, src); }
void CodeGen::xorReg(X64Reg dst, X64Reg src) { aluRegOp(0x31, dst, src); }
void CodeGen::cmpReg(X64Reg lhs, X64Reg rhs) { aluRegOp(0x39, lhs, rhs); }

// cmp r/m64, imm32: opcode 0x81 with /7 in the ModRM reg field. The immediate
// is sign-extended by the CPU, so it is a full 64-bit compare against a small
// constant -- exactly what a tag check needs.
void CodeGen::cmpImm32(X64Reg lhs, std::int32_t value) {
  std::uint8_t d = enc(lhs);
  rex(true, 7, false, 0, d);
  emitByte(0x81);
  emitByte(static_cast<std::uint8_t>(0xC0 | (7 << 3) | (d & 0x07)));
  emit32(value);
}

void CodeGen::imulReg(X64Reg dst, X64Reg src) {
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  rex(true, d, false, 0, s);
  emitByte(0x0F);
  emitByte(0xAF);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

// `imul dst, src, imm32` (69 /r id). `dst` may equal `src`.
void CodeGen::imulImm32(X64Reg dst, X64Reg src, std::int32_t imm) {
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  rex(true, d, false, 0, s);
  emitByte(0x69);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
  emit32(imm);
}

void CodeGen::idiv(X64Reg divisor) {
  std::uint8_t e = enc(divisor);
  rex(true, 7, false, 0, e);
  emitByte(0xF7);
  emitByte(static_cast<std::uint8_t>(0xC0 | (7 << 3) | (e & 0x07)));
}

void CodeGen::cdq() {
  // 64-bit sign-extension (CQO, REX.W + 0x99): sign-extend rax into rdx:rax.
  // The bare 0x99 form (CDQ) only widens eax, so a dividend outside the 32-bit
  // range would be divided with a wrong high half. Oskel's integers are 64-bit
  // (`Value` stores `int64_t`), so the widening must be 64-bit too.
  rex(true, 0, false, 0, 0);
  emitByte(0x99);
}

void CodeGen::unaryAlu(std::uint8_t ext, X64Reg dst) {
  std::uint8_t d = enc(dst);
  rex(true, ext, false, 0, d);
  emitByte(0xF7);
  emitByte(static_cast<std::uint8_t>(0xC0 | (ext << 3) | (d & 0x07)));
}

void CodeGen::negReg(X64Reg dst) { unaryAlu(3, dst); }
void CodeGen::notReg(X64Reg dst) { unaryAlu(2, dst); }

void CodeGen::shiftCl(std::uint8_t ext, X64Reg dst) {
  std::uint8_t d = enc(dst);
  rex(true, ext, false, 0, d);
  emitByte(0xD3);
  emitByte(static_cast<std::uint8_t>(0xC0 | (ext << 3) | (d & 0x07)));
}

void CodeGen::shlCl(X64Reg dst) { shiftCl(4, dst); }
void CodeGen::shrCl(X64Reg dst) { shiftCl(5, dst); }
void CodeGen::sarCl(X64Reg dst) { shiftCl(7, dst); }

// Shift by an immediate count: C1 /4 ib (shl) and C1 /5 ib (shr). REX.W makes
// it 64-bit. Used by the dtoa bignum, where the count is a compile-time
// constant (splitting a limb, shifting by `rem`).
void CodeGen::shiftImm8(std::uint8_t ext, X64Reg dst, std::uint8_t count) {
  std::uint8_t d = enc(dst);
  rex(true, ext, false, 0, d);
  emitByte(0xC1);
  emitByte(static_cast<std::uint8_t>(0xC0 | (ext << 3) | (d & 0x07)));
  emitByte(count);
}

void CodeGen::shlImm8(X64Reg dst, std::uint8_t count) { shiftImm8(4, dst, count); }
void CodeGen::shrImm8(X64Reg dst, std::uint8_t count) { shiftImm8(5, dst, count); }
void CodeGen::sarImm8(X64Reg dst, std::uint8_t count) { shiftImm8(7, dst, count); }

void CodeGen::aluReg32(AluOp op, X64Reg dst, X64Reg src) {
  std::uint8_t opcode = 0;
  switch (op) {
    case AluOp::Add:
      opcode = 0x01;
      break;
    case AluOp::Sub:
      opcode = 0x29;
      break;
    case AluOp::And:
      opcode = 0x21;
      break;
    case AluOp::Or:
      opcode = 0x09;
      break;
    case AluOp::Xor:
      opcode = 0x31;
      break;
    case AluOp::Cmp:
      opcode = 0x39;
      break;
  }
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  rex(false, s, false, 0, d);
  emitByte(opcode);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((s & 0x07) << 3) | (d & 0x07)));
}

void CodeGen::aluImm32(AluOp op, X64Reg dst, std::int32_t value) {
  std::uint8_t digit = 0;
  switch (op) {
    case AluOp::Add:
      digit = 0;
      break;
    case AluOp::Or:
      digit = 1;
      break;
    case AluOp::And:
      digit = 4;
      break;
    case AluOp::Sub:
      digit = 5;
      break;
    case AluOp::Xor:
      digit = 6;
      break;
    case AluOp::Cmp:
      digit = 7;
      break;
  }
  std::uint8_t d = enc(dst);
  rex(false, 0, false, 0, d);
  emitByte(0x81);
  emitByte(static_cast<std::uint8_t>(0xC0 | (digit << 3) | (d & 0x07)));
  emit32(value);
}

void CodeGen::shift32(X64Reg dst, bool left, bool byCl, std::uint8_t count) {
  std::uint8_t d = enc(dst);
  rex(false, 0, false, 0, d);
  emitByte(byCl ? 0xD3 : 0xC1);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((left ? 4 : 5) << 3) | (d & 0x07)));
  if (!byCl) emitByte(count);
}

void CodeGen::movRegSized(X64Reg dst, X64Reg src, OperandSize size) {
  if (size == OperandSize::Qword) {
    movReg(dst, src);
    return;
  }
  if (size == OperandSize::Dword) {
    movReg32(dst, src);
    return;
  }
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  const bool byteForm = size == OperandSize::Byte;
  if (!byteForm) emitByte(0x66);
  rex(false, s, false, 0, d, byteForm);
  emitByte(byteForm ? 0x88 : 0x89);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((s & 0x07) << 3) | (d & 0x07)));
}

void CodeGen::movImmSized(X64Reg dst, std::int64_t value, OperandSize size) {
  if (size == OperandSize::Qword) {
    movImm(dst, value);
    return;
  }
  if (size == OperandSize::Dword) {
    movImm32(dst, value);
    return;
  }
  std::uint8_t d = enc(dst);
  const bool byteForm = size == OperandSize::Byte;
  if (!byteForm) emitByte(0x66);
  rex(false, 0, false, 0, d, byteForm);
  emitByte(static_cast<std::uint8_t>((byteForm ? 0xB0 : 0xB8) + (d & 0x07)));
  if (byteForm) {
    emitByte(static_cast<std::uint8_t>(value));
  } else {
    emit16(static_cast<std::uint16_t>(value));
  }
}

void CodeGen::movToMemSized(X64Reg base, std::int64_t disp, X64Reg src, OperandSize size) {
  if (size == OperandSize::Qword) {
    movToMem(base, disp, src);
    return;
  }
  if (size == OperandSize::Dword) {
    movToMem32(base, disp, src);
    return;
  }
  std::uint8_t b = enc(base);
  std::uint8_t s = enc(src);
  const bool byteForm = size == OperandSize::Byte;
  if (!byteForm) emitByte(0x66);
  rex(false, s, false, 0, b, byteForm);
  emitByte(byteForm ? 0x88 : 0x89);
  modRmDisp(s, b, disp);
}

void CodeGen::movFromMemSized(X64Reg dst, X64Reg base, std::int64_t disp, OperandSize size) {
  if (size == OperandSize::Qword) {
    movFromMem(dst, base, disp);
    return;
  }
  if (size == OperandSize::Dword) {
    movFromMem32(dst, base, disp);
    return;
  }
  std::uint8_t d = enc(dst);
  std::uint8_t b = enc(base);
  const bool byteForm = size == OperandSize::Byte;
  if (!byteForm) emitByte(0x66);
  rex(false, d, false, 0, b, byteForm);
  emitByte(byteForm ? 0x8A : 0x8B);
  modRmDisp(d, b, disp);
}

void CodeGen::leaMemSized(X64Reg dst, X64Reg base, std::int64_t disp, OperandSize size) {
  if (size == OperandSize::Qword) {
    leaMem(dst, base, disp);
    return;
  }
  if (size == OperandSize::Dword) {
    leaMem32(dst, base, disp);
    return;
  }
  if (size == OperandSize::Byte) {
    throw std::logic_error("codegen: lea has no byte form");
  }
  std::uint8_t d = enc(dst);
  std::uint8_t b = enc(base);
  emitByte(0x66);
  rex(false, d, false, 0, b);
  emitByte(0x8D);
  modRmDisp(d, b, disp);
}

void CodeGen::movToMemIndexedSized(X64Reg base, X64Reg index, int scale, std::int64_t disp,
                                   X64Reg src, OperandSize size) {
  std::uint8_t b = enc(base);
  std::uint8_t i = enc(index);
  std::uint8_t s = enc(src);
  const bool byteForm = size == OperandSize::Byte;
  if (size == OperandSize::Word) emitByte(0x66);
  rex(size == OperandSize::Qword, s, true, i, b, byteForm);
  emitByte(byteForm ? 0x88 : 0x89);
  modRmSib(s, b, i, scale, disp);
}

void CodeGen::movFromMemIndexedSized(X64Reg dst, X64Reg base, X64Reg index, int scale,
                                     std::int64_t disp, OperandSize size) {
  std::uint8_t d = enc(dst);
  std::uint8_t b = enc(base);
  std::uint8_t i = enc(index);
  const bool byteForm = size == OperandSize::Byte;
  if (size == OperandSize::Word) emitByte(0x66);
  rex(size == OperandSize::Qword, d, true, i, b, byteForm);
  emitByte(byteForm ? 0x8A : 0x8B);
  modRmSib(d, b, i, scale, disp);
}

void CodeGen::leaMemIndexedSized(X64Reg dst, X64Reg base, X64Reg index, int scale,
                                 std::int64_t disp, OperandSize size) {
  if (size == OperandSize::Byte) {
    throw std::logic_error("codegen: lea has no byte form");
  }
  std::uint8_t d = enc(dst);
  std::uint8_t b = enc(base);
  std::uint8_t i = enc(index);
  if (size == OperandSize::Word) emitByte(0x66);
  rex(size == OperandSize::Qword, d, true, i, b);
  emitByte(0x8D);
  modRmSib(d, b, i, scale, disp);
}

void CodeGen::movImmToMemIndexed(X64Reg base, X64Reg index, int scale, std::int64_t disp,
                                 std::int64_t value) {
  std::uint8_t b = enc(base);
  std::uint8_t i = enc(index);
  rex(true, 0, true, i, b);
  emitByte(0xC7);
  modRmSib(0, b, i, scale, disp);
  emit32(static_cast<std::int32_t>(value));
}

void CodeGen::movImmToMemIndexedSized(X64Reg base, X64Reg index, int scale, std::int64_t disp,
                                      std::int64_t value, OperandSize size) {
  if (size == OperandSize::Qword) {
    movImmToMemIndexed(base, index, scale, disp, value);
    return;
  }
  std::uint8_t b = enc(base);
  std::uint8_t i = enc(index);
  const bool byteForm = size == OperandSize::Byte;
  if (size == OperandSize::Word) emitByte(0x66);
  rex(false, 0, true, i, b);
  emitByte(byteForm ? 0xC6 : 0xC7);
  modRmSib(0, b, i, scale, disp);
  if (byteForm) {
    emitByte(static_cast<std::uint8_t>(value));
  } else if (size == OperandSize::Word) {
    emit16(static_cast<std::uint16_t>(value));
  } else {
    emit32(static_cast<std::int32_t>(value));
  }
}

void CodeGen::aluRegSized(AluOp op, X64Reg dst, X64Reg src, OperandSize size) {
  if (size == OperandSize::Qword) {
    switch (op) {
      case AluOp::Add:
        addReg(dst, src);
        return;
      case AluOp::Sub:
        subReg(dst, src);
        return;
      case AluOp::And:
        andReg(dst, src);
        return;
      case AluOp::Or:
        orReg(dst, src);
        return;
      case AluOp::Xor:
        xorReg(dst, src);
        return;
      case AluOp::Cmp:
        cmpReg(dst, src);
        return;
    }
  }
  if (size == OperandSize::Dword) {
    aluReg32(op, dst, src);
    return;
  }
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  const bool byteForm = size == OperandSize::Byte;
  if (!byteForm) emitByte(0x66);
  rex(false, s, false, 0, d, byteForm);
  emitByte(aluOpcode(op, byteForm));
  emitByte(static_cast<std::uint8_t>(0xC0 | ((s & 0x07) << 3) | (d & 0x07)));
}

void CodeGen::aluImmSized(AluOp op, X64Reg dst, std::int64_t value, OperandSize size) {
  if (size == OperandSize::Qword) {
    switch (op) {
      case AluOp::Add:
        addImm32(dst, static_cast<std::int32_t>(value));
        return;
      case AluOp::Sub:
        subRegImm32(dst, static_cast<std::int32_t>(value));
        return;
      case AluOp::And:
        andImm32(dst, static_cast<std::int32_t>(value));
        return;
      case AluOp::Or:
        orImm32(dst, static_cast<std::int32_t>(value));
        return;
      case AluOp::Xor:
        xorImm32(dst, static_cast<std::int32_t>(value));
        return;
      case AluOp::Cmp:
        cmpImm32(dst, static_cast<std::int32_t>(value));
        return;
    }
  }
  if (size == OperandSize::Dword) {
    aluImm32(op, dst, static_cast<std::int32_t>(value));
    return;
  }
  std::uint8_t d = enc(dst);
  const bool byteForm = size == OperandSize::Byte;
  if (!byteForm) emitByte(0x66);
  rex(false, 0, false, 0, d, byteForm);
  emitByte(byteForm ? 0x80 : 0x81);
  emitByte(static_cast<std::uint8_t>(0xC0 | (aluDigit(op) << 3) | (d & 0x07)));
  if (byteForm) {
    emitByte(static_cast<std::uint8_t>(value));
  } else {
    emit16(static_cast<std::uint16_t>(value));
  }
}

void CodeGen::shiftSized(X64Reg dst, bool left, bool byCl, std::uint8_t count, OperandSize size) {
  if (size == OperandSize::Qword) {
    if (byCl) {
      left ? shlCl(dst) : shrCl(dst);
    } else {
      left ? shlImm8(dst, count) : shrImm8(dst, count);
    }
    return;
  }
  if (size == OperandSize::Dword) {
    shift32(dst, left, byCl, count);
    return;
  }
  std::uint8_t d = enc(dst);
  const bool byteForm = size == OperandSize::Byte;
  if (!byteForm) emitByte(0x66);
  rex(false, 0, false, 0, d, byteForm);
  emitByte(byCl ? (byteForm ? 0xD2 : 0xD3) : (byteForm ? 0xC0 : 0xC1));
  emitByte(static_cast<std::uint8_t>(0xC0 | ((left ? 4 : 5) << 3) | (d & 0x07)));
  if (!byCl) emitByte(count);
}

void CodeGen::pushSized(X64Reg reg, OperandSize size) {
  if (size == OperandSize::Qword) {
    push(reg);
    return;
  }
  if (size != OperandSize::Word) {
    throw std::logic_error("codegen: push has no 32-bit or byte form");
  }
  std::uint8_t r = enc(reg);
  emitByte(0x66);
  rex(false, 0, false, 0, r);
  emitByte(static_cast<std::uint8_t>(0x50 + (r & 0x07)));
}

void CodeGen::popSized(X64Reg reg, OperandSize size) {
  if (size == OperandSize::Qword) {
    pop(reg);
    return;
  }
  if (size != OperandSize::Word) {
    throw std::logic_error("codegen: pop has no 32-bit or byte form");
  }
  std::uint8_t r = enc(reg);
  emitByte(0x66);
  rex(false, 0, false, 0, r);
  emitByte(static_cast<std::uint8_t>(0x58 + (r & 0x07)));
}

// bsr r64, r/m64: 0F BD /r with REX.W. The destination is the reg field.
void CodeGen::bsrReg(X64Reg dst, X64Reg src) {
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  rex(true, d, false, 0, s);
  emitByte(0x0F);
  emitByte(0xBD);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

// bsf r64, r/m64: 0F BC /r with REX.W.
void CodeGen::bsfReg(X64Reg dst, X64Reg src) {
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  rex(true, d, false, 0, s);
  emitByte(0x0F);
  emitByte(0xBC);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

void CodeGen::repMovsb() {
  emitByte(0xF3);  // REP prefix
  emitByte(0xA4);  // MOVSB
}

// Signed divide rdx:rax by `divisor`, quotient in rax and remainder in rdx
// (the `idiv` contract). rax must already hold the dividend; the helper
// sign-extends it into rdx first, so a caller cannot forget the `cdq`.
void CodeGen::divReg(X64Reg divisor) {
  cdq();
  idiv(divisor);
}

// Unsigned divide rdx:rax by `divisor`: quotient in rax, remainder in rdx.
// `rdx` is zeroed first, which is the unsigned contract (no sign extension).
// The integer-to-text routine divides a magnitude, where a value above
// INT64_MAX must be treated as unsigned rather than as a negative number.
void CodeGen::divUnsigned(X64Reg divisor) {
  xorReg(X64Reg::Rdx, X64Reg::Rdx);
  std::uint8_t e = enc(divisor);
  rex(true, 6, false, 0, e);  // F7 /6 is `div`, /7 is `idiv`
  emitByte(0xF7);
  emitByte(static_cast<std::uint8_t>(0xC0 | (6 << 3) | (e & 0x07)));
}

// `div r/m64` (F7 /6) with the caller's rdx:rax dividend, so the quotient is
// rax and the remainder rdx. `divUnsigned` is this with rdx zeroed first.
void CodeGen::divRaw(X64Reg divisor) {
  std::uint8_t e = enc(divisor);
  rex(true, 6, false, 0, e);
  emitByte(0xF7);
  emitByte(static_cast<std::uint8_t>(0xC0 | (6 << 3) | (e & 0x07)));
}

void CodeGen::testReg(X64Reg reg) {
  std::uint8_t r = enc(reg);
  rex(true, r, false, 0, r);
  emitByte(0x85);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((r & 0x07) << 3) | (r & 0x07)));
}

void CodeGen::testRegReg(X64Reg rmReg, X64Reg regReg) {
  // 85 /r: the reg field holds the second operand, rm the first.
  std::uint8_t rm = enc(rmReg);
  std::uint8_t reg = enc(regReg);
  rex(true, reg, false, 0, rm);
  emitByte(0x85);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((reg & 0x07) << 3) | (rm & 0x07)));
}

void CodeGen::testImm32(X64Reg reg, std::int32_t value) {
  // F7 /0: test r/m64, imm32. The /0 extension sits in the reg field, the
  // operand in rm; REX.W makes it a 64-bit test.
  std::uint8_t r = enc(reg);
  rex(true, 0, false, 0, r);
  emitByte(0xF7);
  emitByte(static_cast<std::uint8_t>(0xC0 | (0 << 3) | (r & 0x07)));
  emit32(value);
}

// setcc r/m8: 0F 90+cc /0. The condition code is the low nibble of the Jcc
// value (0x84 -> 4, `sete`). Only the low byte of `dst` is written, so the
// caller zero-extends with `movzx` to get a clean 0/1 in the full register.
//
// The low-byte registers spl/bpl/sil/dil (numbers 4-7) are only reachable
// through a REX prefix: without one, ModRM rm=100..111 still means
// ah/ch/dh/bh. Registers 8-15 additionally need REX.B.
void CodeGen::setcc(Jcc cc, X64Reg dst) {
  std::uint8_t d = enc(dst);
  if (d >= 4) {
    std::uint8_t byte = 0x40;
    if (d >= 8) byte |= 0x01;
    emitByte(byte);
  }
  emitByte(0x0F);
  emitByte(static_cast<std::uint8_t>(0x90 | (static_cast<std::uint8_t>(cc) & 0x0F)));
  emitByte(static_cast<std::uint8_t>(0xC0 | (d & 0x07)));
}

// movzx r64, r/m8: REX.W 0F B6 /r. Zero-extends the low byte of `src` into
// the full 64-bit `dst`, which turns the byte written by `setcc` into a
// canonical 0/1 integer.
void CodeGen::movzx(X64Reg dst, X64Reg src) {
  std::uint8_t d = enc(dst);
  std::uint8_t s = enc(src);
  rex(true, d, false, 0, s);
  emitByte(0x0F);
  emitByte(0xB6);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

void CodeGen::movzxFromMem(X64Reg dst, X64Reg base, std::int64_t disp) {
  // movzx r64, r/m8: REX.W 0F B6 /r with a memory operand. Same opcode as the
  // register form; only the ModRM stage differs.
  std::uint8_t d = enc(dst);
  std::uint8_t b = enc(base);
  rex(true, d, false, 0, b);
  emitByte(0x0F);
  emitByte(0xB6);
  modRmDisp(d, b, disp);
}

void CodeGen::sseRegOp(std::uint8_t prefix, std::uint8_t opcode, int dstXmm, int srcXmm) {
  // dstXmm/srcXmm are register indices in [kXmmBase, kXmmBase+16). SSE reg
  // ops use the reg<-rm direction: the destination is the ModRM reg field
  // (REX.R) and the source is the rm field (REX.B).
  std::uint8_t d = static_cast<std::uint8_t>(dstXmm & 0x0F);
  std::uint8_t s = static_cast<std::uint8_t>(srcXmm & 0x0F);
  // Legacy SSE never needs REX.W; xmm8-15 are selected through REX.R (the
  // ModRM reg field) and REX.B (the ModRM rm field). No REX byte at all for
  // xmm0-7 keeps the encoding canonical.
  std::uint8_t byte = 0x40;
  if (d >= 8) byte |= 0x04;
  if (s >= 8) byte |= 0x01;
  if (prefix != 0) emitByte(prefix);
  if (byte != 0x40) emitByte(byte);
  emitByte(0x0F);
  emitByte(opcode);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

void CodeGen::addsd(int dstXmm, int srcXmm) { sseRegOp(0xF2, 0x58, dstXmm, srcXmm); }
void CodeGen::subsd(int dstXmm, int srcXmm) { sseRegOp(0xF2, 0x5C, dstXmm, srcXmm); }
void CodeGen::mulsd(int dstXmm, int srcXmm) { sseRegOp(0xF2, 0x59, dstXmm, srcXmm); }
void CodeGen::divsd(int dstXmm, int srcXmm) { sseRegOp(0xF2, 0x5E, dstXmm, srcXmm); }
void CodeGen::sqrtsd(int dstXmm, int srcXmm) { sseRegOp(0xF2, 0x51, dstXmm, srcXmm); }
void CodeGen::movsdReg(int dstXmm, int srcXmm) { sseRegOp(0xF2, 0x10, dstXmm, srcXmm); }
void CodeGen::cvtsd2ss(int dstXmm, int srcXmm) { sseRegOp(0xF2, 0x5A, dstXmm, srcXmm); }
void CodeGen::cvtss2sd(int dstXmm, int srcXmm) { sseRegOp(0xF3, 0x5A, dstXmm, srcXmm); }
void CodeGen::ucomisd(int a, int b) { sseRegOp(0x66, 0x2E, a, b); }
void CodeGen::xorps(int dstXmm, int srcXmm) { sseRegOp(0x00, 0x57, dstXmm, srcXmm); }

// x87 FPU: memory operands take no REX prefix (the FPU is legacy), so the
// ModRM/SIB/displacement encoding is shared with `modRmDisp`.
void CodeGen::fldM64(X64Reg base, std::int64_t disp) {
  std::uint8_t b = enc(base);
  emitByte(0xDD);
  modRmDisp(0, b, disp);  // DD /0 loads a 64-bit double (D9 /0 would be a 32-bit float)
}

void CodeGen::fstpM64(X64Reg base, std::int64_t disp) {
  std::uint8_t b = enc(base);
  emitByte(0xDD);
  modRmDisp(3, b, disp);  // DD /3
}

void CodeGen::fstpSt0() {
  emitByte(0xDD);  // DD D8: fstp st(0)
  emitByte(0xD8);
}

void CodeGen::fprem() {
  emitByte(0xD9);  // D9 F8: fprem
  emitByte(0xF8);
}

void CodeGen::fnstswAx() {
  emitByte(0xDF);  // DF E0: fnstsw ax
  emitByte(0xE0);
}

void CodeGen::testAhImm8(std::uint8_t value) {
  emitByte(0xF6);  // F6 /0: test r/m8, imm8 -- ModRM rm=100 (ah), reg=/0
  emitByte(0xC4);
  emitByte(value);
}

void CodeGen::testAlImm8(std::uint8_t value) {
  emitByte(0xA8);  // A8 ib: test al, imm8
  emitByte(value);
}

void CodeGen::movqToXmm(int xmm, X64Reg src) {
  // 66 REX.W 0F 6E /r: reg field = xmm (REX.R), rm field = GPR (REX.B).
  std::uint8_t d = static_cast<std::uint8_t>(xmm - kXmmBase);
  std::uint8_t s = enc(src);
  std::uint8_t byte = 0x40 | 0x08;  // W=1
  if (d >= 8) byte |= 0x04;
  if (s >= 8) byte |= 0x01;
  emitByte(0x66);
  if (byte != 0x40) emitByte(byte);
  emitByte(0x0F);
  emitByte(0x6E);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

void CodeGen::movqFromXmm(X64Reg dst, int xmm) {
  // 66 REX.W 0F 7E /r: reg field = xmm (REX.R), rm field = GPR (REX.B).
  std::uint8_t d = enc(dst);
  std::uint8_t s = static_cast<std::uint8_t>(xmm - kXmmBase);
  std::uint8_t byte = 0x40 | 0x08;  // W=1
  if (s >= 8) byte |= 0x04;
  if (d >= 8) byte |= 0x01;
  emitByte(0x66);
  if (byte != 0x40) emitByte(byte);
  emitByte(0x0F);
  emitByte(0x7E);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((s & 0x07) << 3) | (d & 0x07)));
}

void CodeGen::movdquToXmm(int xmm, X64Reg base, std::int64_t disp) {
  sseMemOp(0xF3, 0x6F, xmm, base, disp);
}

void CodeGen::movdToXmm(int xmm, X64Reg src) {
  // 66 0F 6E /r: reg field = xmm (REX.R), rm field = GPR (REX.B). No REX.W:
  // the low 32 bits of the GPR are the source.
  std::uint8_t d = static_cast<std::uint8_t>(xmm - kXmmBase);
  std::uint8_t s = enc(src);
  std::uint8_t byte = 0x40;
  if (d >= 8) byte |= 0x04;
  if (s >= 8) byte |= 0x01;
  emitByte(0x66);
  if (byte != 0x40) emitByte(byte);
  emitByte(0x0F);
  emitByte(0x6E);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

void CodeGen::pshufd(int dstXmm, int srcXmm, std::uint8_t imm) {
  sseRegOp(0x66, 0x70, dstXmm, srcXmm);
  emitByte(imm);
}

void CodeGen::pcmpeqb(int dstXmm, int srcXmm) { sseRegOp(0x66, 0x74, dstXmm, srcXmm); }

void CodeGen::pmovmskb(X64Reg dst, int xmm) {
  // 66 0F D7 /r: reg field = GPR destination (REX.R), rm field = xmm (REX.B).
  std::uint8_t d = enc(dst);
  std::uint8_t s = static_cast<std::uint8_t>(xmm - kXmmBase);
  std::uint8_t byte = 0x40;
  if (d >= 8) byte |= 0x04;
  if (s >= 8) byte |= 0x01;
  emitByte(0x66);
  if (byte != 0x40) emitByte(byte);
  emitByte(0x0F);
  emitByte(0xD7);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

void CodeGen::sseMemOp(std::uint8_t prefix, std::uint8_t opcode, int xmm, X64Reg base,
                       std::int64_t disp) {
  std::uint8_t d = static_cast<std::uint8_t>(xmm - kXmmBase);
  std::uint8_t b = enc(base);
  // REX.R selects xmm8-15 in the reg field; REX.B is only for GPR r12-r15.
  std::uint8_t byte = 0x40;
  if (d >= 8) byte |= 0x04;
  if (b >= 8) byte |= 0x01;
  if (prefix != 0) emitByte(prefix);
  if (byte != 0x40) emitByte(byte);
  emitByte(0x0F);
  emitByte(opcode);
  modRmDisp(d, b, disp);
}

void CodeGen::movsdToXmm(int xmm, X64Reg base, std::int64_t disp) {
  sseMemOp(0xF2, 0x10, xmm, base, disp);
}

void CodeGen::movsdFromXmm(X64Reg base, std::int64_t disp, int xmm) {
  // The store form (F2 0F 11) has the source in the reg field, which is
  // exactly what `storeToMem` emits; routing through it keeps one single
  // implementation of the SSE store encoding.
  storeToMem(base, disp, static_cast<std::uint8_t>(xmm), true);
}

void CodeGen::sseMemOpIndexed(std::uint8_t prefix, std::uint8_t opcode, int xmm, X64Reg base,
                              X64Reg index, int scale, std::int64_t disp) {
  std::uint8_t d = static_cast<std::uint8_t>(xmm - kXmmBase);
  std::uint8_t b = enc(base);
  std::uint8_t i = enc(index);
  // REX.R selects xmm8-15 in the reg field; REX.X/REX.B select r8-r15 in the
  // SIB index/base fields.
  std::uint8_t byte = 0x40;
  if (d >= 8) byte |= 0x04;
  if (i >= 8) byte |= 0x02;
  if (b >= 8) byte |= 0x01;
  if (prefix != 0) emitByte(prefix);
  if (byte != 0x40) emitByte(byte);
  emitByte(0x0F);
  emitByte(opcode);
  modRmSib(d, b, i, scale, disp);
}

void CodeGen::movsdToXmmIndexed(int xmm, X64Reg base, X64Reg index, int scale, std::int64_t disp) {
  sseMemOpIndexed(0xF2, 0x10, xmm, base, index, scale, disp);
}

void CodeGen::movsdFromXmmIndexed(X64Reg base, X64Reg index, int scale, std::int64_t disp,
                                  int xmm) {
  sseMemOpIndexed(0xF2, 0x11, xmm, base, index, scale, disp);
}

void CodeGen::cvttsd2si(X64Reg dst, int srcXmm) {
  std::uint8_t d = enc(dst);
  std::uint8_t s = static_cast<std::uint8_t>(srcXmm - kXmmBase);
  std::uint8_t byte = 0x40 | 0x08;  // W=1: a 64-bit destination, not a 32-bit one
  // F2 0F 2C /r: the GPR destination is the ModRM *reg* field and the xmm source
  // is the *rm* field (the reverse of `movqToXmm`), so a GPR r8-r15 needs REX.R
  // and an xmm8-15 needs REX.B.
  if (d >= 8) byte |= 0x04;
  if (s >= 8) byte |= 0x01;
  // F2 is the mandatory prefix and must precede REX; a REX separated from the
  // opcode by a legacy prefix is ignored, which would silently select the
  // 32-bit form (the result zero-extends instead of sign-extending).
  emitByte(0xF2);
  emitByte(byte);
  emitByte(0x0F);
  emitByte(0x2C);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

void CodeGen::cvtsi2sd(int dstXmm, X64Reg src) {
  std::uint8_t d = static_cast<std::uint8_t>(dstXmm - kXmmBase);
  std::uint8_t s = enc(src);
  std::uint8_t byte = 0x40 | 0x08;  // W=1
  if (d >= 8) byte |= 0x04;
  if (s >= 8) byte |= 0x01;
  // GNU as emits the F2 legacy prefix before REX for this instruction
  // (`f2 48 0f 2a c0`); both orders decode identically on x86-64 CPUs, but
  // matching the assembler keeps our byte-exact tests aligned with objdump.
  emitByte(0xF2);
  emitByte(byte);
  emitByte(0x0F);
  emitByte(0x2A);
  emitByte(static_cast<std::uint8_t>(0xC0 | ((d & 0x07) << 3) | (s & 0x07)));
}

void CodeGen::jmp(Label label) {
  emitByte(0xE9);
  // `recordFixup` appends the four zero placeholder bytes itself, so no
  // extra displacement emission happens here (emitting them again would
  // duplicate the slot and drift every following offset by four bytes).
  recordFixup(label);
}

void CodeGen::jcc(Jcc cc, Label label) {
  emitByte(0x0F);
  emitByte(static_cast<std::uint8_t>(cc));
  // The displacement placeholders belong to `recordFixup` (see `jmp`).
  recordFixup(label);
}

void CodeGen::callRel(std::int32_t offsetBytes) {
  emitByte(0xE8);
  emit32(offsetBytes);
}

void CodeGen::callLabel(Label label) {
  emitByte(0xE8);
  recordFixup(label);
}

// `call rel32` to an undefined symbol (PHASE 7f.4). The four-byte displacement
// is left zero and recorded as an external reference; the object emitter turns
// it into an `R_X86_64_PLT32` relocation and the system linker fills it. The
// emitter's own `finalize()` never touches these slots -- a label fixup and an
// external reference are disjoint -- so an image with no external reference
// carries no relocation.
void CodeGen::callExternal(const std::string& symbol) {
  emitByte(0xE8);
  ExternalRef ref;
  ref.patchAt = code_.size();
  ref.symbol = symbol;
  ref.call = true;
  for (int i = 0; i < 4; ++i) put8(code_, 0);
  externalRefs_.push_back(std::move(ref));
}

// `lea dst, [rip + symbol]` for an undefined symbol: the same encoding as
// `leaRipLabel`, but the displacement slot is an external reference
// (`R_X86_64_PC32`) instead of a label fixup.
void CodeGen::leaRipExternal(X64Reg dst, const std::string& symbol) {
  std::uint8_t d = enc(dst);
  rex(true, d, false, 0, 5);
  emitByte(0x8D);
  emitByte(static_cast<std::uint8_t>((0x00 << 6) | ((d & 0x07) << 3) | 0x05));
  ExternalRef ref;
  ref.patchAt = code_.size();
  ref.symbol = symbol;
  ref.call = false;
  for (int i = 0; i < 4; ++i) put8(code_, 0);
  externalRefs_.push_back(std::move(ref));
}

// `lea dst, [rip + .data + offset]`: the same encoding as `leaRipExternal`,
// but the relocation names the object's own `.data` section and carries the
// offset as its addend.
void CodeGen::leaRipData(X64Reg dst, std::int64_t offset) {
  std::uint8_t d = enc(dst);
  rex(true, d, false, 0, 5);
  emitByte(0x8D);
  emitByte(static_cast<std::uint8_t>((0x00 << 6) | ((d & 0x07) << 3) | 0x05));
  ExternalRef ref;
  ref.patchAt = code_.size();
  ref.call = false;
  ref.sectionRelative = true;
  ref.addend = offset;
  for (int i = 0; i < 4; ++i) put8(code_, 0);
  externalRefs_.push_back(std::move(ref));
}

void CodeGen::exportSymbol(const std::string& name, std::size_t offset) {
  exportedSymbols_.push_back(ExportedSymbol{name, offset});
}

// call r/m64: opcode FF /2. The reg field carries the /2 extension; the target
// register goes in the ModRM rm field (and REX.B when it is r8-r15).
void CodeGen::callReg(X64Reg target) {
  std::uint8_t t = enc(target);
  if (t >= 8) emitByte(0x41);
  emitByte(0xFF);
  emitByte(static_cast<std::uint8_t>(0xD0 | (t & 0x07)));
}

// `jmp r/m64`: opcode FF /4 with the same REX/ModRM shape as `callReg`.
void CodeGen::jmpReg(X64Reg target) {
  std::uint8_t t = enc(target);
  if (t >= 8) emitByte(0x41);
  emitByte(0xFF);
  emitByte(static_cast<std::uint8_t>(0xE0 | (t & 0x07)));
}

// `call qword ptr [rip + disp32]`: opcode FF /2 with rm = 101 (RIP-relative)
// and a mandatory disp32. The displacement is relative to the end of the
// instruction, so the caller supplies it already measured from the next
// instruction (it can, because the target RVA and the current offset are both
// known when the call is emitted).
void CodeGen::callRipRel(std::int32_t ripDelta) {
  emitByte(0xFF);
  emitByte(0x15);
  emit32(ripDelta);
}

void CodeGen::push(X64Reg reg) {
  std::uint8_t r = enc(reg);
  if (highReg(r)) emitByte(0x41);
  emitByte(static_cast<std::uint8_t>(0x50 + (r & 0x07)));
}

void CodeGen::pop(X64Reg reg) {
  std::uint8_t r = enc(reg);
  if (highReg(r)) emitByte(0x41);
  emitByte(static_cast<std::uint8_t>(0x58 + (r & 0x07)));
}

void CodeGen::syscallInsn() {
  emitByte(0x0F);
  emitByte(0x05);
}

void CodeGen::retInsn() { emitByte(0xC3); }

void CodeGen::leaveInsn() { emitByte(0xC9); }

void CodeGen::ud2() {
  emitByte(0x0F);
  emitByte(0x0B);
}

void CodeGen::cli() { emitByte(0xFA); }

void CodeGen::sti() { emitByte(0xFB); }

void CodeGen::cld() { emitByte(0xFC); }

void CodeGen::iretq() {
  emitByte(0x48);  // REX.W: the 64-bit `iret` form
  emitByte(0xCF);
}

void CodeGen::pushImm8(std::int32_t value) {
  emitByte(0x6A);
  emitByte(static_cast<std::uint8_t>(static_cast<std::int8_t>(value)));
}

void CodeGen::hlt() { emitByte(0xF4); }

void CodeGen::nop() { emitByte(0x90); }

void CodeGen::intImm8(std::uint8_t vector) {
  emitByte(0xCD);
  emitByte(vector);
}

void CodeGen::cpuid() {
  emitByte(0x0F);
  emitByte(0xA2);
}

void CodeGen::rdtsc() {
  emitByte(0x0F);
  emitByte(0x31);
}

void CodeGen::outDxAl() { emitByte(0xEE); }

void CodeGen::inDxAl() { emitByte(0xEC); }

// lidt [rip + label]: 0F 01 /3 with a RIP-relative ModRM (rm = 101). The
// four-byte displacement is a fixup resolved by `finalize()`, measured from
// the slot's end (the next instruction), exactly like `leaRipLabel`.
void CodeGen::lidtRipLabel(Label label) {
  emitByte(0x0F);
  emitByte(0x01);
  emitByte(0x1D);  // ModRM: mod=00, reg=/3, rm=101 (RIP-relative)
  recordFixup(label);
}

void CodeGen::emitBytes(const std::uint8_t* data, std::size_t length) {
  // Byte-at-a-time on purpose: raw payloads must advance the emission
  // cursor through `emitByte` so pending rel32 fixups keep exact
  // instruction-end offsets instead of silently skipping notification.
  for (std::size_t i = 0; i < length; ++i) emitByte(data[i]);
}
