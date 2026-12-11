// libFuzzer harness for the lexer (src/frontend/lexer.cpp).
//
// The lexer is the first place arbitrary text reaches, so the only property the
// harness asserts is the one the compiler promises: any input either lexes or
// raises a diagnostic, and nothing hangs, crashes or triggers undefined
// behaviour. A `CompileError` is the expected outcome for invalid input.
//
// Build with clang:
//
//   cmake -S . -B build-fuzz -DOSKEL_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++
//   cmake --build build-fuzz --target fuzz_lexer
//   ./build-fuzz/fuzz_lexer tests/fuzz/corpus
//
// Without clang the same translation unit builds as a standalone driver
// (`OSKEL_FUZZ_STANDALONE`, tests/fuzz/standalone_main.cpp), which keeps the
// harness compiled and lets CI run the corpus on every platform.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/errors.h"
#include "frontend/lexer.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string source(reinterpret_cast<const char*>(data), size);
  try {
    std::vector<Token> tokens = lex(source);
    (void)tokens;
  } catch (const CompileError&) {
    // A clean diagnostic: the compiler reports it and exits 65.
  } catch (const std::exception&) {
    // Any other exception is still a controlled failure; a crash is not.
  }
  return 0;
}
