#include "native/arm64_lower.h"

#include "native/arm64.h"

namespace arm64 {

std::vector<std::uint8_t> lowerEmptyMain() {
  Encoder e;
  e.stpPre(29, 30, 31, -2);  // stp x29, x30, [sp, #-16]!
  e.addImm(29, 31, 0);       // mov x29, sp
  e.movz(0, 0);              // movz x0, #0
  e.ldpPost(29, 30, 31, 2);  // ldp x29, x30, [sp], #16
  e.ret();
  e.finalize();
  return e.code();
}

}  // namespace arm64
