// The fuzz corpus as a regression suite, on GoogleTest.
//
// Every seed is lexed, parsed and compiled on every CI job, with or without
// clang and libFuzzer. A seed that makes the front end throw or hang fails
// here; the libFuzzer harnesses (tests/fuzz/) then explore around them.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "compiler.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"

namespace fs = std::filesystem;

namespace {

std::vector<fs::path> corpusSeeds() {
  std::vector<fs::path> seeds;
  const fs::path dir = "tests/fuzz/corpus";
  if (!fs::exists(dir)) return seeds;
  for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
    if (entry.path().extension() == ".oskl") seeds.push_back(entry.path());
  }
  std::sort(seeds.begin(), seeds.end());
  return seeds;
}

std::string readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

}  // namespace

TEST(FrontendCorpus, EverySeedLexesParsesAndCompiles) {
  const std::vector<fs::path> seeds = corpusSeeds();
  ASSERT_FALSE(seeds.empty()) << "tests/fuzz/corpus is missing or empty";
  for (const fs::path& seed : seeds) {
    SCOPED_TRACE(seed.string());
    const std::string source = readFile(seed);
    EXPECT_NO_THROW({
      std::vector<Token> tokens = lex(source);
      Parser parser(std::move(tokens), seed.string());
      StmtPtr program = parser.parseProgram();
      Compiler compiler;
      compiler.setStrictTypes(false);
      (void)compiler.compile(program);
    });
  }
}
