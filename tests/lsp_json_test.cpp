#include "lsp_json.h"

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void expect(bool condition, const char* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

void parseCase(const std::string& text) {
  lsp::Json value;
  std::string error;
  expect(lsp::parseJson(text, value, error), ("parse " + text + ": " + error).c_str());
}

void rejectCase(const std::string& text) {
  lsp::Json value;
  std::string error;
  expect(!lsp::parseJson(text, value, error), ("reject " + text).c_str());
  expect(!error.empty(), "rejection carries a message");
}

}  // namespace

int main() {
  lsp::Json value;
  std::string error;
  const std::string text =
      "{\"a\":1,\"b\":[true,null,\"x\\n\\u00e9\\ud83d\\ude00\"],\"c\":{\"d\":-2.5}}";
  expect(lsp::parseJson(text, value, error), "parse the sample object");
  const lsp::Json* a = value.find("a");
  expect(a != nullptr && a->isNumber() && a->integer && a->intValue == 1, "integer stays integer");
  const lsp::Json* b = value.find("b");
  expect(b != nullptr && b->isArray() && b->array.size() == 3, "array shape");
  expect(b->array[0].boolean, "true");
  expect(b->array[1].isNull(), "null");
  expect(b->array[2].string == "x\n\xC3\xA9\xF0\x9F\x98\x80", "escapes and surrogate pair");
  const lsp::Json* c = value.find("c");
  expect(c != nullptr && c->find("d") != nullptr && !c->find("d")->integer, "double stays double");

  const std::string written = lsp::writeJson(value);
  expect(written.find("\"a\":1") != std::string::npos, "integer member written without a decimal");
  expect(written.find("\xC3\xA9\xF0\x9F\x98\x80") != std::string::npos,
         "non-ASCII is written as UTF-8");
  lsp::Json reparsed;
  expect(lsp::parseJson(written, reparsed, error), "reparse the written form");
  expect(lsp::writeJson(reparsed) == written, "write is stable");

  lsp::Json duplicate;
  expect(lsp::parseJson("{\"a\":1,\"a\":2}", duplicate, error), "duplicate keys parse");
  expect(duplicate.find("a") != nullptr && duplicate.find("a")->intValue == 2,
         "last duplicate wins");

  lsp::Json escaped;
  expect(lsp::parseJson("\"\\u0001\\t\"", escaped, error), "control escape parses");
  expect(escaped.string == std::string("\x01\t", 2), "control escape decodes");
  expect(lsp::writeJson(escaped) == "\"\\u0001\\t\"", "control escape writes back");

  parseCase("{}");
  parseCase("[]");
  parseCase("0");
  parseCase("-0");
  parseCase("1e3");
  parseCase("\"\"");
  parseCase("{\"id\":1,\"result\":null}");

  rejectCase("");
  rejectCase("{");
  rejectCase("[1,]");
  rejectCase("{\"a\":}");
  rejectCase("\"\\u12\"");
  rejectCase("\"\\ud800\"");
  rejectCase("\"\\udc00\"");
  rejectCase("\"a\x01\"");
  rejectCase("01");
  rejectCase("1.");
  rejectCase("1e");
  rejectCase("true false");
  rejectCase("[1]x");

  if (failures != 0) {
    std::fprintf(stderr, "%d json test(s) failed\n", failures);
    return 1;
  }
  std::printf("lsp json tests passed\n");
  return 0;
}
