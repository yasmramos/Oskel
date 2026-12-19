// Encoding test for the AArch64 encoder (PHASE 10.3f). Every expected word
// below is the output of an independent assembler for the same instruction, so
// a wrong bit field fails here before any arm64 runtime exists.

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <vector>

#include "native/arm64.h"

static int g_failures = 0;

static void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  } else {
    std::printf("ok: %s\n", what);
  }
}

static std::uint32_t read32(const std::vector<std::uint8_t>& b, std::size_t off) {
  return static_cast<std::uint32_t>(b[off]) |
         (static_cast<std::uint32_t>(b[off + 1]) << 8) |
         (static_cast<std::uint32_t>(b[off + 2]) << 16) |
         (static_cast<std::uint32_t>(b[off + 3]) << 24);
}

template <typename F>
static void expectWord(const char* what, std::uint32_t expected, F emitFn) {
  arm64::Encoder e;
  emitFn(e);
  check(e.code().size() == 4, what);
  if (e.code().size() != 4) return;
  const std::uint32_t got = read32(e.code(), 0);
  if (got != expected) {
    std::printf("  expected %08x, got %08x\n", expected, got);
  }
  check(got == expected, what);
}

static void testInstructions() {
  expectWord("movz x0, #0x1234", 0xD2824680u,
             [](arm64::Encoder& e) { e.movz(0, 0x1234); });
  expectWord("movz x0, #0x1234, lsl #16", 0xD2A24680u,
             [](arm64::Encoder& e) { e.movz(0, 0x1234, 16); });
  expectWord("movk x1, #0xabcd", 0xF29579A1u,
             [](arm64::Encoder& e) { e.movk(1, 0xABCD); });
  expectWord("movn x2, #0", 0x92800002u,
             [](arm64::Encoder& e) { e.movn(2, 0); });
  expectWord("mov x3, x4", 0xAA0403E3u,
             [](arm64::Encoder& e) { e.movReg(3, 4); });

  expectWord("add x0, x1, #0x10", 0x91004020u,
             [](arm64::Encoder& e) { e.addImm(0, 1, 0x10); });
  expectWord("add x0, x1, #1, lsl #12", 0x91400420u,
             [](arm64::Encoder& e) { e.addImm(0, 1, 1, true); });
  expectWord("sub x0, x1, #0x10", 0xD1004020u,
             [](arm64::Encoder& e) { e.subImm(0, 1, 0x10); });
  expectWord("add x0, x1, x2", 0x8B020020u,
             [](arm64::Encoder& e) { e.addReg(0, 1, 2); });
  expectWord("sub x0, x1, x2", 0xCB020020u,
             [](arm64::Encoder& e) { e.subReg(0, 1, 2); });
  expectWord("add sp, sp, x9", 0x8B2963FFu, [](arm64::Encoder& e) { e.addSpReg(9); });
  expectWord("and x0, x1, x2", 0x8A020020u,
             [](arm64::Encoder& e) { e.andReg(0, 1, 2); });
  expectWord("orr x0, x1, x2", 0xAA020020u,
             [](arm64::Encoder& e) { e.orrReg(0, 1, 2); });
  expectWord("eor x0, x1, x2", 0xCA020020u,
             [](arm64::Encoder& e) { e.eorReg(0, 1, 2); });
  expectWord("cmp x0, x1", 0xEB01001Fu,
             [](arm64::Encoder& e) { e.cmpReg(0, 1); });
  expectWord("cmp x0, #5", 0xF100141Fu,
             [](arm64::Encoder& e) { e.cmpImm(0, 5); });
  expectWord("fadd d0, d0, d1", 0x1E612800u, [](arm64::Encoder& e) { e.fadd(0, 0, 1); });
  expectWord("fsub d0, d0, d1", 0x1E613800u, [](arm64::Encoder& e) { e.fsub(0, 0, 1); });
  expectWord("fmul d0, d0, d1", 0x1E610800u, [](arm64::Encoder& e) { e.fmul(0, 0, 1); });
  expectWord("fdiv d0, d0, d1", 0x1E611800u, [](arm64::Encoder& e) { e.fdiv(0, 0, 1); });
  expectWord("fneg d0, d0", 0x1E614000u, [](arm64::Encoder& e) { e.fneg(0, 0); });
  expectWord("fcmp d0, d1", 0x1E612000u, [](arm64::Encoder& e) { e.fcmp(0, 1); });
  expectWord("fcmp d1, #0.0", 0x1E602028u, [](arm64::Encoder& e) { e.fcmpZero(1); });
  expectWord("fmov d0, x1", 0x9E670020u, [](arm64::Encoder& e) { e.fmovToFp(0, 1); });
  expectWord("fmov x1, d0", 0x9E660001u, [](arm64::Encoder& e) { e.fmovFromFp(1, 0); });
  expectWord("fmov s0, w0", 0x1E270000u, [](arm64::Encoder& e) { e.fmovToFp32(0, 0); });
  expectWord("fmov w0, s0", 0x1E260000u, [](arm64::Encoder& e) { e.fmovFromFp32(0, 0); });
  expectWord("fmov s3, w5", 0x1E2700A3u, [](arm64::Encoder& e) { e.fmovToFp32(3, 5); });
  expectWord("fmov w5, s3", 0x1E260065u, [](arm64::Encoder& e) { e.fmovFromFp32(5, 3); });
  expectWord("scvtf d0, x1", 0x9E620020u, [](arm64::Encoder& e) { e.scvtf(0, 1); });
  expectWord("fcvtzs x9, d10", 0x9E780149u, [](arm64::Encoder& e) { e.fcvtzs(9, 10); });
  expectWord("fcvt d0, s0", 0x1E22C000u, [](arm64::Encoder& e) { e.fcvtToDouble(0, 0); });
  expectWord("fcvt s0, d0", 0x1E624000u, [](arm64::Encoder& e) { e.fcvtToSingle(0, 0); });
  // `std.math`'s four exact primitives. Each expected word is the output of an
  // independent assembler for the same instruction (keystone, `ks.asm`), not a
  // re-derivation of the encoder's own arithmetic.
  expectWord("add sp, sp, x9", 0x8B2963FFu, [](arm64::Encoder& e) { e.addSpReg(9); });
  expectWord("sub sp, sp, x9", 0xCB2963FFu, [](arm64::Encoder& e) { e.subSpReg(9); });
  expectWord("add x28, sp, x9", 0x8B2963FCu, [](arm64::Encoder& e) { e.addSpToReg(28, 9); });
  expectWord("fsqrt d0, d1", 0x1E61C020u, [](arm64::Encoder& e) { e.fsqrt(0, 1); });
  expectWord("frintp d0, d1", 0x1E64C020u, [](arm64::Encoder& e) { e.frintp(0, 1); });
  expectWord("frintm d0, d1", 0x1E654020u, [](arm64::Encoder& e) { e.frintm(0, 1); });
  expectWord("frinta d0, d1", 0x1E664020u, [](arm64::Encoder& e) { e.frinta(0, 1); });
  expectWord("mul x0, x1, x2", 0x9B027C20u,
             [](arm64::Encoder& e) { e.mul(0, 1, 2); });
  expectWord("udiv x0, x1, x2", 0x9AC20820u,
             [](arm64::Encoder& e) { e.udiv(0, 1, 2); });
  expectWord("sdiv x0, x1, x2", 0x9AC20C20u,
             [](arm64::Encoder& e) { e.sdiv(0, 1, 2); });
  expectWord("lsl x0, x1, #3", 0xD37DF020u,
             [](arm64::Encoder& e) { e.lslImm(0, 1, 3); });
  expectWord("lsr x0, x1, #3", 0xD343FC20u,
             [](arm64::Encoder& e) { e.lsrImm(0, 1, 3); });
  expectWord("asr x0, x1, #3", 0x9343FC20u,
             [](arm64::Encoder& e) { e.asrImm(0, 1, 3); });

  expectWord("ldr x0, [x1, #8]", 0xF9400420u,
             [](arm64::Encoder& e) { e.ldrUoff(0, 1, 8); });
  expectWord("str x0, [x1, #8]", 0xF9000420u,
             [](arm64::Encoder& e) { e.strUoff(0, 1, 8); });
  expectWord("stp x29, x30, [sp, #-16]!", 0xA9BF7BFDu,
             [](arm64::Encoder& e) { e.stpPre(29, 30, 31, -2); });
  expectWord("ldp x29, x30, [sp], #16", 0xA8C17BFDu,
             [](arm64::Encoder& e) { e.ldpPost(29, 30, 31, 2); });
  expectWord("stp x0, x1, [x2, #16]", 0xA9010440u,
             [](arm64::Encoder& e) { e.stpOff(0, 1, 2, 2); });
  expectWord("ldp x0, x1, [x2, #16]", 0xA9410440u,
             [](arm64::Encoder& e) { e.ldpOff(0, 1, 2, 2); });

  expectWord("ret", 0xD65F03C0u, [](arm64::Encoder& e) { e.ret(); });
  expectWord("svc #0", 0xD4000001u, [](arm64::Encoder& e) { e.svc(0); });
}

static void testMoreInstructions() {
  expectWord("msub x0, x1, x2, x3", 0x9B028C20u, [](arm64::Encoder& e) { e.msub(0, 1, 2, 3); });
  expectWord("cset x0, eq", 0x9A9F17E0u, [](arm64::Encoder& e) { e.cset(0, arm64::Encoder::Eq); });
  expectWord("cset x0, ne", 0x9A9F07E0u, [](arm64::Encoder& e) { e.cset(0, arm64::Encoder::Ne); });
  expectWord("tst x0, x1", 0xEA01001Fu, [](arm64::Encoder& e) { e.tst(0, 1); });
  expectWord("neg x0, x1", 0xCB0103E0u, [](arm64::Encoder& e) { e.neg(0, 1); });
  expectWord("mvn x0, x1", 0xAA2103E0u, [](arm64::Encoder& e) { e.mvn(0, 1); });
  expectWord("ldrb w0, [x1, #3]", 0x39400C20u, [](arm64::Encoder& e) { e.ldrb(0, 1, 3); });
  expectWord("strb w0, [x1, #3]", 0x39000C20u, [](arm64::Encoder& e) { e.strb(0, 1, 3); });
  expectWord("ldrsb x0, [x1, #3]", 0x39800C20u, [](arm64::Encoder& e) { e.ldrsb(0, 1, 3); });
}

static void testPcRelative() {
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.adr(1, l);
    e.bind(l);
    e.finalize();
    check(read32(e.code(), 0) == 0x10000021u, "adr x1, +4");
  }
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.adrp(0, l);
    e.bind(l);
    e.finalize();
    check(read32(e.code(), 0) == 0x90000000u, "adrp x0, same page");
  }
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.ldrLiteral(0, l);
    e.bind(l);
    e.finalize();
    check(read32(e.code(), 0) == 0x58000020u, "ldr x0, literal +4");
  }
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.bind(l);
    e.ret();
    e.adr(1, l);
    e.finalize();
    check(read32(e.code(), 4) == 0x10FFFFE1u, "adr x1, -4");
  }
  {
    arm64::Encoder e;
    const std::size_t at = e.blExternal();
    e.finalize();
    check(at == 0 && read32(e.code(), 0) == 0x94000000u, "blExternal emits an unpatched bl");
  }
}

static void testMovImm64() {
  arm64::Encoder e;
  e.movImm64(0, 0x0000000100020003ull);
  check(e.code().size() == 12, "movImm64 emits three words");
  if (e.code().size() == 12) {
    check(read32(e.code(), 0) == 0xD2800060u, "movImm64: movz x0, #3");
    check(read32(e.code(), 4) == 0xF2A00040u, "movImm64: movk x0, #2, lsl #16");
    check(read32(e.code(), 8) == 0xF2C00020u, "movImm64: movk x0, #1, lsl #32");
  }

  arm64::Encoder skip;
  skip.movImm64(5, 0x0000000000000007ull);
  check(skip.code().size() == 4, "movImm64 skips zero high chunks");
  if (skip.code().size() == 4) {
    check(read32(skip.code(), 0) == 0xD28000E5u, "movImm64: movz x5, #7");
  }
}

static void testBranches() {
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.b(l);
    e.ret();
    e.bind(l);
    e.finalize();
    check(e.code().size() == 8, "forward b: two words");
    check(read32(e.code(), 0) == 0x14000002u, "forward b: +8");
  }
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.bl(l);
    e.ret();
    e.bind(l);
    e.finalize();
    check(read32(e.code(), 0) == 0x94000002u, "forward bl: +8");
  }
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.bCond(arm64::Encoder::Eq, l);
    e.ret();
    e.bind(l);
    e.finalize();
    check(read32(e.code(), 0) == 0x54000040u, "forward b.eq: +8");
  }
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.cbz(0, l);
    e.ret();
    e.bind(l);
    e.finalize();
    check(read32(e.code(), 0) == 0xB4000040u, "forward cbz x0: +8");
  }
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.cbnz(0, l);
    e.ret();
    e.bind(l);
    e.finalize();
    check(read32(e.code(), 0) == 0xB5000040u, "forward cbnz x0: +8");
  }
  {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.ret();
    e.bind(l);
    e.b(l);
    e.finalize();
    check(e.code().size() == 8, "backward b: two words");
    check(read32(e.code(), 4) == 0x14000000u, "backward b: self target");
  }
}

static void testUnboundLabel() {
  bool threw = false;
  try {
    arm64::Encoder e;
    auto l = e.newLabel();
    e.b(l);
    e.finalize();
  } catch (const std::logic_error&) {
    threw = true;
  }
  check(threw, "finalize rejects an unbound label");
}

// x18 is the platform register on Darwin, where libSystem keeps the thread
// pointer: an instruction that writes it corrupts every later libc call that
// needs TLS on macOS and runs correctly on Linux, which is how the formatter's
// exponent loop shipped garbage doubles on Apple Silicon only. The encoder
// refuses it so a new emitter cannot reintroduce the shape.
static void testPlatformRegisterRejected() {
  bool threw = false;
  try {
    arm64::Encoder e;
    e.movReg(18, 0);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  check(threw, "movReg rejects x18");
  threw = false;
  try {
    arm64::Encoder e;
    e.subImm(18, 15, 1);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  check(threw, "subImm rejects x18");
}

int main() {
  testInstructions();
  testMoreInstructions();
  testPcRelative();
  testMovImm64();
  testBranches();
  testUnboundLabel();
  testPlatformRegisterRejected();
  if (g_failures != 0) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("all arm64 encoder checks passed\n");
  return 0;
}
