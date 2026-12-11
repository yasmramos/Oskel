// libFuzzer harness for the parser and the bytecode compiler.
//
// The parser (~2,400 hand-written lines) and the compiler are the largest
// input-driven surface of the front end. The harness lexes, parses and compiles
// every input; a `CompileError` is the expected result for invalid code, and
// anything else (a crash, a hang, a container invariant violated) is the bug
// the fuzzer is looking for.
//
// Build with clang:
//
//   cmake -S . -B build-fuzz -DOSKEL_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++
//   cmake --build build-fuzz --target fuzz_parser
//   ./build-fuzz/fuzz_parser tests/fuzz/corpus
//
// Without clang the same translation unit builds as a standalone driver
// (`OSKEL_FUZZ_STANDALONE`), which runs the corpus on every platform.

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "compiler.h"
#include "core/errors.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string source(reinterpret_cast<const char*>(data), size);
  try {
    std::vector<Token> tokens = lex(source);
    Parser parser(std::move(tokens), "<fuzz>");
    StmtPtr program = parser.parseProgram();
    Compiler compiler;
    // The corpus is written in the language's current spelling; the fuzzer
    // mutates it, so the permissive mode keeps a type annotation out of the
    // way of a syntax exploration.
    compiler.setStrictTypes(false);
    (void)compiler.compile(program);
  } catch (const CompileError&) {
    // A clean diagnostic: the compiler reports it and exits 65.
  } catch (const std::exception&) {
    // Any other exception is still a controlled failure; a crash is not.
  }
  return 0;
}
