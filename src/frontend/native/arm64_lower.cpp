#include "native/arm64_lower.h"

#include <cstdint>
#include <string>
#include <vector>

#include "native/arm64.h"
#include "native/lower.h"
#include "native/value.h"

namespace arm64 {
namespace {

constexpr int kRegFileBase = 19;  // x19 holds the register-file base
constexpr int kMaxFileRegisters = 2047;  // 16 * (n - 1) + 8 fits a scaled uoff

// `add`/`sub` on sp by an arbitrary amount, split when the 12-bit immediate is
// too small.
void adjustStack(Encoder& e, std::uint32_t amount, bool add) {
  const std::uint32_t high = amount >> 12;
  const std::uint32_t low = amount & 0xFFFu;
  if (add) {
    if (high != 0) e.addImm(31, 31, high, true);
    if (low != 0) e.addImm(31, 31, low);
  } else {
    if (high != 0) e.subImm(31, 31, high, true);
    if (low != 0) e.subImm(31, 31, low);
  }
}

}  // namespace

std::vector<std::uint8_t> lowerArm64Chunk(const Bytecode& proto) {
  if (proto.numRegisters > kMaxFileRegisters) {
    throw LoweringError("arm64: " + std::to_string(proto.numRegisters) +
                        " registers exceed the register-file addressing range");
  }
  const std::uint32_t fileBytes =
      static_cast<std::uint32_t>(16 * proto.numRegisters);
  const bool hasFile = proto.numRegisters > 0;

  Encoder e;
  e.stpPre(29, 30, 31, -2);  // stp x29, x30, [sp, #-16]!
  e.addImm(29, 31, 0);       // mov x29, sp
  if (hasFile) {
    e.stpPre(19, 20, 31, -2);          // stp x19, x20, [sp, #-16]!
    adjustStack(e, fileBytes, false);  // sub sp, sp, #fileBytes
    e.addImm(kRegFileBase, 31, 0);     // mov x19, sp
  }

  const auto emitReturn = [&]() {
    e.movz(0, 0);  // the program's exit status is 0
    if (hasFile) {
      adjustStack(e, fileBytes, true);  // add sp, sp, #fileBytes
      e.ldpPost(19, 20, 31, 2);         // ldp x19, x20, [sp], #16
    }
    e.ldpPost(29, 30, 31, 2);  // ldp x29, x30, [sp], #16
    e.ret();
  };

  for (const Instruction& ins : proto.code) {
    switch (ins.op) {
      case OpCode::LOADK: {
        const Value& value = proto.constants.at(static_cast<std::size_t>(ins.b));
        std::uint64_t payload = 0;
        AotTag tag = AotTag::Nil;
        if (value.isNil()) {
          tag = AotTag::Nil;
        } else if (value.isBool()) {
          tag = AotTag::Bool;
          payload = value.asBool() ? 1 : 0;
        } else if (value.isInt()) {
          tag = AotTag::Int;
          payload = static_cast<std::uint64_t>(value.asInt());
        } else {
          throw LoweringError(
              "arm64: LOADK of a non-scalar constant is not supported yet");
        }
        e.movImm64(0, payload);
        e.movz(1, static_cast<std::uint16_t>(static_cast<std::uint64_t>(tag)));
        e.strUoff(1, kRegFileBase, static_cast<std::uint32_t>(16 * ins.a));
        e.strUoff(0, kRegFileBase, static_cast<std::uint32_t>(16 * ins.a + 8));
        break;
      }
      case OpCode::MOVE:
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(16 * ins.b));
        e.strUoff(0, kRegFileBase, static_cast<std::uint32_t>(16 * ins.a));
        e.ldrUoff(0, kRegFileBase, static_cast<std::uint32_t>(16 * ins.b + 8));
        e.strUoff(0, kRegFileBase, static_cast<std::uint32_t>(16 * ins.a + 8));
        break;
      case OpCode::RETURN:
      case OpCode::HALT:
        emitReturn();
        e.finalize();
        return e.code();
      default:
        throw LoweringError("arm64: opcode " +
                            std::to_string(static_cast<int>(ins.op)) +
                            " is not lowered yet");
    }
  }
  emitReturn();
  e.finalize();
  return e.code();
}

std::vector<std::uint8_t> lowerEmptyMain() {
  Bytecode proto;
  return lowerArm64Chunk(proto);
}

RuntimePrelude emitRuntimePrelude(const std::string& message) {
  Encoder e;
  const Encoder::Label writeHelper = e.newLabel();
  const Encoder::Label exitHelper = e.newLabel();
  const Encoder::Label messageLabel = e.newLabel();

  // long oskel_write(long fd, const void* ptr, unsigned long len)
  e.bind(writeHelper);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  const std::size_t writeCall = e.blExternal();
  e.ldpPost(29, 30, 31, 2);
  e.ret();

  // void oskel_exit(long code)
  e.bind(exitHelper);
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  const std::size_t exitCall = e.blExternal();
  e.ldpPost(29, 30, 31, 2);
  e.ret();

  // int main(void)
  const std::size_t mainOffset = e.offset();
  e.stpPre(29, 30, 31, -2);
  e.addImm(29, 31, 0);
  e.movz(0, 1);  // stdout
  e.adr(1, messageLabel);
  e.movImm64(2, message.size());
  e.bl(writeHelper);
  e.movz(0, 0);
  e.ldpPost(29, 30, 31, 2);
  e.ret();

  e.bind(messageLabel);
  e.rawBytes(message);
  e.finalize();

  RuntimePrelude prelude;
  prelude.text = e.code();
  prelude.externals = {
      ExternalRef{writeCall, "write", true, RelocKind::Branch26},
      ExternalRef{exitCall, "exit", true, RelocKind::Branch26},
  };
  prelude.exports = {ExportedSymbol{"main", mainOffset}};
  return prelude;
}

}  // namespace arm64
