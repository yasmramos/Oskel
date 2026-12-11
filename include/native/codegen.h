#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "native/target.h"

// Minimal x86-64 machine-code emitter (PHASE 7a).
//
// Emits native instructions directly as bytes, with labels resolved in two
// passes: instructions that reference a label are patched once the label is
// bound to an offset. No external assembler or JIT library is used, keeping
// the zero-dependency rule of DEVELOPMENT.md §5.1/§6.
//
// Register naming follows System V AMD64 conventions. The backend reserves
// rbx for the register window and r12-r15 for temporary operands.

enum class X64Reg {
  Rax,
  Rcx,
  Rdx,
  Rbx,
  Rsp,
  Rbp,
  Rsi,
  Rdi,
  R8,
  R9,
  R10,
  R11,
  R12,
  R13,
  R14,
  R15,
};

// General-purpose registers occupy the enum values Rax (0) through R15 (15),
// so `kGprCount` is one past the last GPR. SSE registers are encoded as
// `kGprCount + N` (xmm0..xmm15) when passed to the SSE emitters; they never
// appear in the X64Reg enum itself.
constexpr int kGprCount = 16;

// Arithmetic/logical operation selector for the sized operand helpers.
enum class AluOp { Add, Sub, And, Or, Xor, Cmp };

// Operand width for the sized helpers. A write to a narrower width leaves the
// upper bits alone, except for 32-bit writes, which zero-extend by ISA rule.
enum class OperandSize { Byte, Word, Dword, Qword };

// A reference to an undefined external symbol (PHASE 7f.4): a C function or
// object the hosted link resolves. `patchAt` is the offset of the four-byte
// PC-relative displacement slot inside the code buffer; the object emitter
// (`native/object.h`) turns the reference into an ELF relocation and the system
// linker fills the slot. The freestanding path never creates one -- every
// reference there resolves through a label -- so an image with no external
// reference carries no relocation at all.
// How an external reference is encoded in a relocatable object. The x86-64
// backend emits `PcRel32` and the `call` flag picks SIGNED vs BRANCH; the arm64
// Mach-O container needs the AArch64 shapes, which have no x86 equivalent.
enum class RelocKind {
  PcRel32,    // x86-64: a 32-bit PC-relative field
  Branch26,   // arm64: ARM64_RELOC_BRANCH26 (bl)
  Page21,     // arm64: ARM64_RELOC_PAGE21 (adrp)
  PageOff12,  // arm64: ARM64_RELOC_PAGEOFF12 (add/ldr with the page offset)
  Unsigned,   // arm64: ARM64_RELOC_UNSIGNED (an 8-byte pointer)
};

struct ExternalRef {
  std::size_t patchAt = 0;              // offset of the displacement slot in .text
  std::string symbol;                   // the undefined symbol's name (e.g. "write")
  bool call = false;                    // x86-64: true -> PLT32/BRANCH, false -> PC32/SIGNED
  RelocKind kind = RelocKind::PcRel32;  // arm64: the AArch64 relocation shape
  // A reference to this object's own writable data instead of an undefined
  // symbol: the relocation names the `.data` section and `addend` is the byte
  // offset inside it. `symbol` is unused then.
  bool sectionRelative = false;
  std::int64_t addend = 0;
};

// A symbol the object defines and exports, resolved at `finalize()` (PHASE
// 7f.4). The hosted image exports `main` so the C runtime's `_start` reaches
// the program; the freestanding image exports nothing (its entry is a fixed
// address in the ELF header).
struct ExportedSymbol {
  std::string name;
  std::size_t offset = 0;
};

// Named alias for the base of the synthetic xmm numbering: callers write
// `kXmmBase + N` for xmmN. Declared in the header so tests and the backend
// share one definition instead of relying on `kGprCount` directly.
constexpr int kXmmBase = kGprCount;

// Condition codes for `jcc`, matching the Intel opcode low nibble.
enum class Jcc : std::uint8_t {
  Eq = 0x84,
  Ne = 0x85,
  Lt = 0x8C,
  Gt = 0x8F,
  Le = 0x8E,
  Ge = 0x8D,
  // Unsigned forms, needed when a comparison is on pointers or on a
  // magnitude that must not be read as a signed value (the integer-to-text
  // routine compares buffer cursors).
  B = 0x82,   // below (jb/jc)
  Ae = 0x83,  // above or equal (jae/jnb)
  Be = 0x86,  // below or equal (jbe)
  A = 0x87,   // above (ja)
  S = 0x88,   // sign set
  Ns = 0x89,  // sign clear
  // Parity, used to reject unordered (NaN) results of `ucomisd`.
  P = 0x8A,   // parity even (PF=1, i.e. unordered)
  Np = 0x8B,  // parity odd (PF=0, i.e. ordered)
};

class CodeGen {
 public:
  // Opaque handle for a jump target. Bind it with `bind()` at the current
  // offset; every pending reference is patched with the relative distance.
  struct Label {
    int id = -1;
  };

  // CodeGen is the x86-64 backend. It takes a Target so callers never hardcode
  // the platform; another architecture gets its own backend behind the same
  // descriptor. Construction throws for a target that has no backend.
  explicit CodeGen(Target target = Target::linuxX64());

  const Target& target() const { return target_; }

  Label newLabel();
  void bind(Label label);

  // Data movement.
  void movImm(X64Reg dst, std::int64_t value);  // mov r/m64, imm32 (sign-extended) or movabs
  void movReg(X64Reg dst, X64Reg src);          // mov reg, reg
  // `mov r32, r32` (89 /r without REX.W). Zero-extends the source into the
  // 64-bit destination, so it is the cheapest way to mask a value to its low
  // 32 bits -- the dtoa bignum keeps 32-bit limbs in 64-bit slots and uses
  // this after every multiply to drop the high half.
  void movReg32(X64Reg dst, X64Reg src);
  // `mov r32, imm32` (B8+r id): writes the low 32 bits and zero-extends.
  void movImm32(X64Reg dst, std::int64_t value);
  void movToMem(X64Reg base, std::int64_t disp, X64Reg src);
  void movFromMem(X64Reg dst, X64Reg base, std::int64_t disp);
  // 32-bit forms (`89 /r` / `8B /r` without REX.W). The dtoa bignum keeps
  // 32-bit limbs: a 32-bit load zero-extends into the 64-bit register, so a
  // limb is a clean machine word for the 64-bit `imul`, and a 32-bit store
  // writes exactly the limb without a mask.
  void movToMem32(X64Reg base, std::int64_t disp, X64Reg src);
  void movFromMem32(X64Reg dst, X64Reg base, std::int64_t disp);
  // `mov r/m32, imm32` (C7 /0 id): stores the low 32 bits.
  void movImmToMem32(X64Reg base, std::int64_t disp, std::int64_t value);
  // Width-selecting forms used by the inline assembler. The 64-bit and 32-bit
  // cases route to the emitters above; Word adds the 0x66 operand prefix and
  // Byte uses the byte opcodes, with REX forced so spl/bpl/sil/dil are
  // reachable. The high-byte forms (ah/ch/dh/bh) use the dedicated helpers
  // below because they must not carry REX.
  void movRegSized(X64Reg dst, X64Reg src, OperandSize size);
  void movImmSized(X64Reg dst, std::int64_t value, OperandSize size);
  void movToMemSized(X64Reg base, std::int64_t disp, X64Reg src, OperandSize size);
  void movFromMemSized(X64Reg dst, X64Reg base, std::int64_t disp, OperandSize size);
  // Indexed forms (`[base + index*scale + disp]`, scale 1/2/4/8). The SIB byte
  // carries the index; `index` must not be rsp/r12 (encoding 100 means "no
  // index"), which the inline assembler rejects before calling here.
  void movToMemIndexedSized(X64Reg base, X64Reg index, int scale, std::int64_t disp, X64Reg src,
                            OperandSize size);
  void movFromMemIndexedSized(X64Reg dst, X64Reg base, X64Reg index, int scale, std::int64_t disp,
                              OperandSize size);
  void leaMemIndexedSized(X64Reg dst, X64Reg base, X64Reg index, int scale, std::int64_t disp,
                          OperandSize size);
  void leaMemSized(X64Reg dst, X64Reg base, std::int64_t disp, OperandSize size);
  void movImmToMem(X64Reg base, std::int64_t disp, std::int64_t value);
  void movImmToMemIndexed(X64Reg base, X64Reg index, int scale, std::int64_t disp,
                          std::int64_t value);
  // Width-selecting memory-immediate forms used by the inline assembler. The
  // caller has already checked that `value` fits the width (Word uses the 0x66
  // prefix; Byte uses C6 /0 ib).
  void movImmToMemSized(X64Reg base, std::int64_t disp, std::int64_t value, OperandSize size);
  void movImmToMemIndexedSized(X64Reg base, X64Reg index, int scale, std::int64_t disp,
                               std::int64_t value, OperandSize size);
  void movImmByteToMem(X64Reg base, std::int64_t disp, std::uint8_t value);  // mov byte [m], imm8
  void movByteToMem(X64Reg base, std::int64_t disp, X64Reg src);             // mov [m], r8
  // High-byte register forms (ah/ch/dh/bh). The caller passes the ModRM code
  // 4-7 and must ensure no operand needs a REX prefix: REX reinterprets those
  // codes as spl/bpl/sil/dil. These emitters therefore never emit REX.
  void movHighByteReg(std::uint8_t dst, std::uint8_t src);
  void movHighByteImm(std::uint8_t dst, std::int64_t value);
  void movHighByteToMem(std::uint8_t src, X64Reg base, std::int64_t disp);
  void movHighByteToMemIndexed(std::uint8_t src, X64Reg base, X64Reg index, int scale,
                               std::int64_t disp);
  void movHighByteFromMem(std::uint8_t dst, X64Reg base, std::int64_t disp);
  void movHighByteFromMemIndexed(std::uint8_t dst, X64Reg base, X64Reg index, int scale,
                                 std::int64_t disp);
  void aluHighByteReg(AluOp op, std::uint8_t dst, std::uint8_t src);
  void aluHighByteImm(AluOp op, std::uint8_t dst, std::int64_t value);
  void shiftHighByte(std::uint8_t dst, bool left, bool byCl, std::uint8_t count);
  void testHighByteImm(std::uint8_t dst, std::int64_t value);
  void testHighByteReg(std::uint8_t dst, std::uint8_t src);
  void leaRip(X64Reg dst, std::int32_t ripDelta);  // lea dst, [rip + delta]
  // `lea dst, [rip + label]`, the label resolved by `finalize()`. Used to
  // address constant data emitted inline (error messages): unlike `leaRip`
  // the distance is not known when the instruction is emitted.
  void leaRipLabel(X64Reg dst, Label label);
  // `lea dst, [rip + .data + offset]`: the address of writable state the
  // object carries in `.data`. The relocation is a PC-relative reference to
  // the section, so the linker can place the block anywhere.
  void leaRipData(X64Reg dst, std::int64_t offset);
  // `lea dst, [base + disp]`: a full 64-bit address computed without touching
  // the flags or loading memory. Used to pass `&R[a]` (a register-file slot) to
  // a helper, e.g. the pointer to a call's argument window.
  void leaMem(X64Reg dst, X64Reg base, std::int64_t disp);
  // `lea r32, [base + disp]`: the address is computed as 64-bit and truncated
  // to the destination width, matching the CPU's 32-bit operand form.
  void leaMem32(X64Reg dst, X64Reg base, std::int64_t disp);

  // Arithmetic/logical on registers (64-bit unless noted).
  void addReg(X64Reg dst, X64Reg src);
  void addImm32(X64Reg dst, std::int32_t value);  // add r/m64, imm32
  void subReg(X64Reg dst, X64Reg src);
  void subRegImm32(X64Reg dst, std::int32_t value);  // sub r/m64, imm32
  void imulReg(X64Reg dst, X64Reg src);
  // `imul dst, src, imm32` (69 /r id): dst = src * imm, without needing src in
  // dst first. The dtoa power-of-ten scaling multiplies by 10 repeatedly.
  void imulImm32(X64Reg dst, X64Reg src, std::int32_t imm);
  void idiv(X64Reg divisor);         // signed divide rdx:rax by divisor -> rax, remainder rdx
  void cdq();                        // sign-extend rax into rdx:rax (CQO, 64-bit)
  void divReg(X64Reg divisor);       // cdq + idiv: rax / divisor -> rax, remainder rdx
  void divUnsigned(X64Reg divisor);  // rdx=0 + div: unsigned rax / divisor
  // `div r/m64` with the caller-supplied rdx:rax dividend (opcode F7 /6). The
  // bignum long division keeps a running remainder in rdx, so it cannot use
  // `divUnsigned`, which zeroes rdx.
  void divRaw(X64Reg divisor);
  void negReg(X64Reg dst);
  void notReg(X64Reg dst);
  void andReg(X64Reg dst, X64Reg src);
  // `and dst, imm32` (81 /4 id). The float/double unpack masks the exponent
  // and fraction fields out of the raw bit pattern.
  void andImm32(X64Reg dst, std::int32_t value);
  // `or`/`xor dst, imm32` (81 /1 and 81 /6). The inline-assembly backend
  // supports the immediate forms of the logical operators, so a body can build
  // a flag or a bit mask without a scratch register.
  void orImm32(X64Reg dst, std::int32_t value);
  void xorImm32(X64Reg dst, std::int32_t value);
  void orReg(X64Reg dst, X64Reg src);
  void xorReg(X64Reg dst, X64Reg src);
  void shlCl(X64Reg dst);  // dst <<= cl
  void shrCl(X64Reg dst);  // dst >>= cl (logical)
  void sarCl(X64Reg dst);  // dst >>= cl (arithmetic)
  // Shift by an immediate count (`C1 /4 ib` / `C1 /5 ib`). The dtoa bignum
  // splits a 32-bit limb with `>> 32` and shifts a limb by `rem` bits, both
  // with a count known at emit time, so no `cl` setup is needed.
  void shlImm8(X64Reg dst, std::uint8_t count);
  void shrImm8(X64Reg dst, std::uint8_t count);
  // `sar r/m64, imm8` (C1 /7 ib): arithmetic (sign-preserving) shift. A
  // `shl`/`sar` pair re-extends a value from a declared width, which is how the
  // hosted FFI thunk normalizes a narrow C `int` result (PHASE 7f.5).
  void sarImm8(X64Reg dst, std::uint8_t count);
  // 32-bit operand forms (no REX.W). A write zero-extends the result into the
  // 64-bit register, which is what the inline-assembly sub-registers expose.
  void aluReg32(AluOp op, X64Reg dst, X64Reg src);
  void aluImm32(AluOp op, X64Reg dst, std::int32_t value);
  // `shl`/`shr r/m32, imm8|cl`: the 32-bit counterpart of `shlImm8`/`shlCl`.
  void shift32(X64Reg dst, bool left, bool byCl, std::uint8_t count);
  // Width-selecting forms. `aluImmSized` takes the immediate as a bit pattern
  // in `int64_t`; the caller has already range-checked it for the width.
  void aluRegSized(AluOp op, X64Reg dst, X64Reg src, OperandSize size);
  void aluImmSized(AluOp op, X64Reg dst, std::int64_t value, OperandSize size);
  void shiftSized(X64Reg dst, bool left, bool byCl, std::uint8_t count, OperandSize size);
  // `push`/`pop` accept Qword and Word only; long mode has no 32-bit push/pop
  // and no byte form.
  void pushSized(X64Reg reg, OperandSize size);
  void popSized(X64Reg reg, OperandSize size);
  // `bsr dst, src`: index of the most significant set bit of `src` (0 for bit
  // 0). Undefined for src == 0, so the caller must test first. The dtoa
  // generator uses it to measure the mantissa's bit length for the decimal
  // exponent estimate.
  void bsrReg(X64Reg dst, X64Reg src);
  // `bsf dst, src`: index of the least significant set bit of `src`.
  // Undefined for src == 0, so the caller tests first.
  void bsfReg(X64Reg dst, X64Reg src);
  // `rep movsb`: copy rcx bytes from [rsi] to [rdi], advancing both. Assumes
  // DF=0 (the ABI guarantees it). The string concatenation uses it to join two
  // byte ranges without a per-byte loop.
  void repMovsb();

  // SSE scalar double helpers (used by the float fast paths).
  void movsdToXmm(int xmm, X64Reg base, std::int64_t disp);    // movsd xmm, [base+disp]
  void movsdFromXmm(X64Reg base, std::int64_t disp, int xmm);  // movsd [base+disp], xmm
  void movsdToXmmIndexed(int xmm, X64Reg base, X64Reg index, int scale, std::int64_t disp);
  void movsdFromXmmIndexed(X64Reg base, X64Reg index, int scale, std::int64_t disp, int xmm);
  void movsdReg(int dstXmm, int srcXmm);  // movsd xmm, xmm
  // Bit-exact moves between a GPR and an xmm register (`movq`). They are how
  // the runtime gets a float's payload bits into and out of an SSE register
  // without going through memory: the payload of a Float/Double value is the
  // IEEE-754 bit pattern, and `movq` moves it verbatim.
  void movqToXmm(int xmm, X64Reg src);    // movq xmm, r64
  void movqFromXmm(X64Reg dst, int xmm);  // movq r64, xmm
  // The 128-bit byte-search primitives: load 16 unaligned bytes, compare them
  // against a broadcast byte, and turn the per-byte mask into a GPR bit mask.
  void movdquToXmm(int xmm, X64Reg base, std::int64_t disp);  // movdqu xmm, [base+disp]
  void movdToXmm(int xmm, X64Reg src);                        // movd xmm, r32
  void pshufd(int dstXmm, int srcXmm, std::uint8_t imm);      // pshufd xmm, xmm, imm8
  void pcmpeqb(int dstXmm, int srcXmm);                       // pcmpeqb xmm, xmm
  void pmovmskb(X64Reg dst, int xmm);                         // pmovmskb r32, xmm
  void addsd(int dstXmm, int srcXmm);
  void subsd(int dstXmm, int srcXmm);
  void mulsd(int dstXmm, int srcXmm);
  void divsd(int dstXmm, int srcXmm);
  // `sqrtsd dst, src`: the IEEE-754 square root of a binary64 value. Correctly
  // rounded for every input, so it reproduces `std::sqrt` bit for bit (a
  // negative operand yields the canonical NaN). The freestanding `sqrt` builtin
  // is the only user.
  void sqrtsd(int dstXmm, int srcXmm);
  // Narrowing/widening conversions between the two binary floating-point
  // formats. `cvtsd2ss` rounds to binary32 using the current MXCSR mode
  // (round-to-nearest-even by default), which is exactly what a C++ `float`
  // cast does, so a `float` operation rounds the same way the hosted engine's
  // `Value::fromFloat` does.
  void cvtsd2ss(int dstXmm, int srcXmm);  // double -> float
  void cvtss2sd(int dstXmm, int srcXmm);  // float -> double
  void ucomisd(int a, int b);
  void cvttsd2si(X64Reg dst, int srcXmm);  // truncate toward zero
  void cvtsi2sd(int dstXmm, X64Reg src);
  void xorps(int dstXmm, int srcXmm);  // also zeroes the upper bits of xmm

  // x87 FPU helpers, used only by float `%`. SSE and x87 do not share
  // registers, so a value crosses through memory: the caller stores the
  // operand with `movsdFromXmm`, loads it with `fldM64`, and reads the result
  // back with `movsdToXmm`. Every path drains the x87 stack before returning,
  // so no x87 state survives a call and the rest of the backend stays SSE.
  void fldM64(X64Reg base, std::int64_t disp);   // DD /0: push st(0) = double [base+disp]
  void fstpM64(X64Reg base, std::int64_t disp);  // DD /3: store st(0) to [base+disp] and pop
  void fstpSt0();                                // DD D8: pop st(0)
  void fprem();                                  // D9 F8: st(0) = partial remainder st(0)/st(1)
  void fnstswAx();                               // DF E0: FPU status word -> ax
  // `test ah, imm8` (F6 /0): the x87 status word's condition flags live in
  // `ah` after `fnstsw ax`, and `fprem`'s C2 (incomplete) bit is bit 2 of `ah`.
  void testAhImm8(std::uint8_t value);

  // Comparisons and control flow.
  void cmpReg(X64Reg lhs, X64Reg rhs);
  void cmpImm32(X64Reg lhs, std::int32_t value);  // cmp r/m64, imm32
  void testReg(X64Reg reg);
  // `85 /r`: test r/m64, r64. `testReg` above tests a register against
  // itself, which sets ZF only when the whole register is zero.
  void testRegReg(X64Reg rm, X64Reg reg);
  void testImm32(X64Reg reg, std::int32_t value);  // test r/m64, imm32 (F7 /0)
  // `test al, imm8` (A8 ib): the 8-bit form the serial prelude needs to poll
  // the 16550 line-status register, whose ready bit lives in the low byte.
  // The symmetric `testAhImm8` below serves the x87 status word.
  void testAlImm8(std::uint8_t value);
  void setcc(Jcc cc, X64Reg dst);      // setcc r/m8: dst low byte = 0/1
  void movzx(X64Reg dst, X64Reg src);  // movzx r64, r/m8 (zero-extend)
  // movzx r64, byte [base+disp]: loads one byte and zero-extends it. The
  // string helpers walk bytes with this; a plain `mov` would need a separate
  // mask to clear the upper bits.
  void movzxFromMem(X64Reg dst, X64Reg base, std::int64_t disp);
  void jmp(Label label);
  void jcc(Jcc cc, Label label);
  void callRel(std::int32_t offsetBytes);  // call rel32 (caller resolves the target)
  // call rel32 to a label in the same buffer. `callRel` cannot express this
  // because the target's offset is not known when the call is emitted; the
  // displacement is patched by `finalize()`, exactly like a jump.
  void callLabel(Label label);
  // `call r/m64` (FF /2): an indirect call through a register. The lowering
  // uses it to dispatch a bytecode `CALL`, whose callee (and therefore its
  // code address) is only known at run time.
  void callReg(X64Reg target);
  // `jmp r/m64` (FF /4): an indirect jump through a register. `pcall` uses it to
  // resume after a runtime error: the error sink restores the caller's frame and
  // jumps to the address the handler record saved, which is only known at run
  // time (the record lives on the stack, one per active `pcall`).
  void jmpReg(X64Reg target);
  // `call qword ptr [rip + delta]` (FF 15). An indirect call through a
  // RIP-relative pointer, used by the Windows prelude to call an imported
  // function through its IAT slot: the slot's RVA is known when the
  // instruction is emitted, so the displacement is a constant and needs no
  // fixup. The caller computes `delta` from `offset()`.
  void callRipRel(std::int32_t ripDelta);

  // --- External references (PHASE 7f.4, the hosted mode) ---
  //
  // `callExternal` emits `call rel32` to an undefined symbol and records an
  // `ExternalRef` the object emitter turns into an `R_X86_64_PLT32` relocation;
  // the system linker fills the displacement with the symbol's PLT entry (or
  // the resolved address for a `-no-pie` link). The freestanding path never
  // calls these, so its image stays relocation-free.
  void callExternal(const std::string& symbol);
  // `lea dst, [rip + symbol]`: the address of an undefined symbol (or of one the
  // object defines) computed without loading memory. Records an `R_X86_64_PC32`
  // relocation. Used to pass a C string constant the object defines, or an
  // external object's address, to a helper.
  void leaRipExternal(X64Reg dst, const std::string& symbol);

  // The undefined external symbols this code references, in emission order.
  // Duplicates are kept: each reference is a separate relocation site.
  const std::vector<ExternalRef>& externalRefs() const { return externalRefs_; }

  // Records a symbol this code defines, so the object emitter exports it with
  // the offset it had at `finalize()`. The caller binds it after emitting the
  // defining instruction.
  void exportSymbol(const std::string& name, std::size_t offset);

  // The symbols this code defines and exports, in registration order.
  const std::vector<ExportedSymbol>& exportedSymbols() const { return exportedSymbols_; }

  // Stack.
  void push(X64Reg reg);
  void pop(X64Reg reg);

  // Linux x86-64 syscall gate: arguments must already be in rax, rdi, rsi,
  // rdx, r10, r8, r9 (System V order with r10 in place of rcx).
  void syscallInsn();
  void retInsn();
  // `leave` is `mov rsp, rbp; pop rbp` in one byte: the frame teardown every
  // function epilogue ends with.
  void leaveInsn();
  void ud2();

  // Privileged and port-I/O instructions the bare-metal prelude needs. A
  // kernel has no libc to reach the hardware with, so these are the only way
  // to talk to a device: `cli`/`sti` mask and unmask interrupts, `hlt` stops
  // the CPU until the next interrupt (an exit with no OS to return to is a
  // `cli; hlt` loop), `iretq` is how an interrupt handler gives the CPU back
  // to the interrupted code, and `out dx, al` / `in al, dx` are the x86
  // port-I/O pair the 16550 serial port, the 8259 PIC and the 8254 PIT are
  // driven through. Each is one instruction, so they keep the 1:1 budget.
  void cli();  // FA: clear interrupt flag
  void sti();  // FB: set interrupt flag
  void hlt();  // F4: halt until the next interrupt
  // Instructions the inline-assembly backend exposes directly. `nop` is a
  // no-op placeholder, `int` raises a software interrupt and `iretq` returns
  // from one; `cpuid` and `rdtsc` are the two leaves a program can read
  // without a host. Each is one instruction, so it keeps the 1:1 budget.
  void nop();                         // 90
  void intImm8(std::uint8_t vector);  // CD ib
  void cpuid();                       // 0F A2
  void rdtsc();                       // 0F 31
  void cld();                         // FC: clear direction flag (rep movsb runs upward)
  // `iretq` (REX.W + CF): pop RIP, CS and RFLAGS (and RSP, SS when returning
  // to a different ring) off the interrupt frame and resume. Only a handler
  // that ends here returns; the fault handler deliberately does not.
  void iretq();
  // `push imm8` (6A ib): the interrupt stubs push their vector number and a
  // dummy error code. The immediate is sign-extended to 64 bits, which is
  // harmless -- the fault handler only reads the low byte.
  void pushImm8(std::int32_t value);
  void outDxAl();  // EE: write al to the I/O port in dx
  void inDxAl();   // EC: read the I/O port in dx into al
  // `lidt [rip + label]` (0F 01 /3): load the interrupt descriptor table
  // register from the 10-byte pseudo-descriptor (limit + base) at `label`.
  // The bare-metal prelude installs its own IDT so a CPU exception reports
  // instead of escalating to a triple fault. Like `leaRipLabel`, the distance
  // is a fixup resolved by `finalize()`, because the descriptor is emitted
  // after the entry point that loads it.
  void lidtRipLabel(Label label);

  // Raw bytes, used by the runtime blob and constant payloads.
  void emitBytes(const std::uint8_t* data, std::size_t length);

  std::size_t offset() const { return code_.size(); }

  // Offset of an already-bound label (throws if the label is unknown or
  // still unbound). Exposed for tests that need to verify jump
  // displacements against the emitter's own bookkeeping.
  std::size_t labelOffset(Label label) const {
    if (label.id < 0 || static_cast<std::size_t>(label.id) >= labelOffset_.size() ||
        !labelBound_[static_cast<std::size_t>(label.id)]) {
      throw std::logic_error("codegen: labelOffset of an unbound label");
    }
    return labelOffset_[static_cast<std::size_t>(label.id)];
  }

  // Patches every pending rel32 fixup whose label is already bound. Call
  // once after emitting the whole function; any reference to an unbound
  // label throws (the backend must bind all labels before finishing).
  void finalize();

  const std::vector<std::uint8_t>& code() const { return code_; }

 private:
  struct PendingFixup {
    std::size_t patchAt = 0;  // offset of the 4-byte displacement slot
    int labelId = -1;
  };

  // Records a reference to `label` for a rel32 displacement: reserves the
  // four-byte displacement slot at the current buffer end (the opcode byte
  // is already emitted by the caller). The reference is patched later, when
  // the label gets bound or at `finalize()`.
  void recordFixup(Label label);

  // Patches one rel32 displacement, measured from `patchAt + 4`, which is
  // the end of the instruction carrying the slot (next RIP). The slot is
  // reserved up front by `recordFixup()`, so no later emission can shift
  // this reference point -- that pinning is what keeps backward jumps with
  // trailing code (e.g. a loop epilogue after `jmp top`) off-by-one free.
  void patchRel32(const PendingFixup& fixup);

  // Appends bytes to the buffer. All emitter helpers funnel through these
  // so every byte takes part in exactly one instruction boundary.
  void emitByte(std::uint8_t value);
  void emit16(std::uint16_t value);
  void emit32(std::int32_t value);
  void emit64(std::int64_t value);

  std::vector<std::uint8_t> code_;
  std::vector<std::size_t> labelOffset_;  // label id -> offset, kUnbound until bound
  std::vector<bool> labelBound_;          // label id -> bound (offset 0 is valid)
  std::vector<PendingFixup> fixups_;
  std::vector<ExternalRef> externalRefs_;  // undefined symbols (hosted mode)
  std::vector<ExportedSymbol> exportedSymbols_;
  Target target_;

  static std::uint8_t enc(X64Reg reg) { return static_cast<std::uint8_t>(reg); }

  void rex(bool w, std::uint8_t regField, bool hasIndex, std::uint8_t index, std::uint8_t rm,
           bool force = false);
  // ModRM (+ SIB + disp8/disp32) for [base+disp] memory operands. Never
  // emits the RIP form; `leaRip()` handles that addressing explicitly.
  void modRmDisp(std::uint8_t regField, std::uint8_t rm, std::int64_t disp);
  // ModRM + SIB + disp8/disp32 for [base + index*scale + disp]. The caller
  // contributes REX.B and REX.X from the full register numbers.
  void modRmSib(std::uint8_t regField, std::uint8_t base, std::uint8_t index, int scale,
                std::int64_t disp);
  // Shared body of `movToMem`/`movsdFromXmm`: store `src` (a GPR or, when
  // `isSse` is set, an xmm register encoded as kXmmBase + N) to [base+disp].
  void storeToMem(X64Reg base, std::int64_t disp, std::uint8_t src, bool isSse);
  void aluRegOp(std::uint8_t opcode, X64Reg dst, X64Reg src);
  void unaryAlu(std::uint8_t ext, X64Reg dst);
  void shiftCl(std::uint8_t ext, X64Reg dst);
  void shiftImm8(std::uint8_t ext, X64Reg dst, std::uint8_t count);
  void sseRegOp(std::uint8_t prefix, std::uint8_t opcode, int dstXmm, int srcXmm);
  void sseMemOp(std::uint8_t prefix, std::uint8_t opcode, int xmm, X64Reg base, std::int64_t disp);
  void sseMemOpIndexed(std::uint8_t prefix, std::uint8_t opcode, int xmm, X64Reg base, X64Reg index,
                       int scale, std::int64_t disp);
  void resolveFixups();
};
