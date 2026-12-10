// The C ABI is the seam between the C++ front end and the Oskel tooling that
// will replace the C++ language server. These tests pin the JSON shape and the
// ownership rule before a second caller exists: a tool reads `ok`, the
// diagnostics and the formatted text, and releases every result with
// `oskel_frontend_result_free`.

#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <string>

#include "oskel_frontend_c.h"

namespace {

std::string callCheck(const std::string& source, const std::string& name = "test.oskl") {
  oskel_frontend_result* result = oskel_frontend_check(source.c_str(), name.c_str(), "oskel");
  assert(result != nullptr);
  const char* json = oskel_frontend_result_json(result);
  assert(json != nullptr);
  std::string text(json);
  oskel_frontend_result_free(result);
  return text;
}

std::string callFormat(const std::string& source) {
  oskel_frontend_result* result = oskel_frontend_format(source.c_str());
  assert(result != nullptr);
  const char* json = oskel_frontend_result_json(result);
  assert(json != nullptr);
  std::string text(json);
  oskel_frontend_result_free(result);
  return text;
}

bool contains(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

void testAbiVersion() { assert(oskel_frontend_abi_version() == OSKEL_FRONTEND_C_ABI_VERSION); }

void testCleanCheck() {
  const std::string json = callCheck("fn main(): void {\n  let x: int = 1;\n}\n");
  assert(contains(json, "\"ok\":true"));
  assert(contains(json, "\"diagnostics\":[]"));
}

void testCheckReportsAnError() {
  const std::string json = callCheck("fn main(): void {\n  let x: int = ;\n}\n");
  assert(contains(json, "\"ok\":false"));
  assert(contains(json, "\"severity\":1"));
  assert(contains(json, "\"line\":2"));
}

void testCheckReportsAWarning() {
  const std::string json = callCheck("@MustUse fn f(): int { return 1; }\nf();\n");
  assert(contains(json, "\"ok\":true"));
  assert(contains(json, "\"severity\":2"));
  assert(contains(json, "f"));
}

void testCheckResolvesTheStandardLibrary() {
  const std::string json = callCheck(
      "import std.math;\n"
      "fn main(): void {\n"
      "  print(std.math.PI);\n"
      "}\n");
  assert(contains(json, "\"ok\":true"));
}

void testFormatReturnsCanonicalText() {
  const std::string json = callFormat("fn  main( ) : void {print( 1 );}");
  assert(contains(json, "\"ok\":true"));
  assert(contains(json, "fn main(): void"));
  assert(contains(json, "print(1);"));
}

void testFormatEscapesJson() {
  const std::string json = callFormat("fn main(): void { print(\"a\\\"b\"); }");
  assert(contains(json, "a\\\\\\\"b"));
}

void testFormatReportsALexError() {
  const std::string json = callFormat("let s = \"unterminated");
  assert(contains(json, "\"ok\":false"));
  assert(contains(json, "\"message\":"));
}

void testNullHandle() {
  assert(oskel_frontend_result_json(nullptr) == nullptr);
  oskel_frontend_result_free(nullptr);
}

}  // namespace

int main() {
  testAbiVersion();
  testCleanCheck();
  testCheckReportsAnError();
  testCheckReportsAWarning();
  testCheckResolvesTheStandardLibrary();
  testFormatReturnsCanonicalText();
  testFormatEscapesJson();
  testFormatReportsALexError();
  testNullHandle();
  return 0;
}
