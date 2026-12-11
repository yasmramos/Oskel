// Tests for the formatter. The invariant that matters is semantic: formatting
// changes whitespace only, so the token stream of the output must equal the
// token stream of the input. A layout assertion alone would pass while a
// generic call turned into two comparisons.

#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "core/errors.h"
#include "frontend/format.h"
#include "frontend/lexer.h"

namespace {

std::string format(const std::string& source) { return oskel_fmt::formatSource(source); }

void assertSameTokens(const std::string& before, const std::string& after) {
  const std::vector<Token> left = lex(before);
  const std::vector<Token> right = lex(after);
  assert(left.size() == right.size());
  for (size_t index = 0; index < left.size(); ++index) {
    assert(left[index].type == right[index].type);
    assert(left[index].lexeme == right[index].lexeme);
    assert(left[index].intValue == right[index].intValue);
    assert(left[index].floatValue == right[index].floatValue);
    assert(left[index].parts.size() == right[index].parts.size());
    for (size_t part = 0; part < left[index].parts.size(); ++part) {
      assert(left[index].parts[part].isExpr == right[index].parts[part].isExpr);
      assert(left[index].parts[part].text == right[index].parts[part].text);
    }
  }
}

void testSimpleLayout() {
  const std::string source =
      "fn  add( a:int,b :int):int{\n"
      "let  x=a+b;\n"
      "    return x;\n"
      "}\n";
  const std::string expected =
      "fn add(a: int, b: int): int {\n"
      "  let x = a + b;\n"
      "  return x;\n"
      "}\n";
  assert(format(source) == expected);
}

void testIndentationFollowsBraces() {
  const std::string source =
      "fn main(){\n"
      "if (true){\n"
      "print(\"x\");\n"
      "}\n"
      "}\n";
  const std::string expected =
      "fn main() {\n"
      "  if (true) {\n"
      "    print(\"x\");\n"
      "  }\n"
      "}\n";
  assert(format(source) == expected);
}

void testIdempotent() {
  const std::string source = "fn main(){let xs=[1,2,3];for i in 0..=2{print(xs[i]);}}\n";
  const std::string once = format(source);
  assert(format(once) == once);
}

void testTokensArePreserved() {
  const std::string source =
      "fn main(){\n"
      "let s=\"a\\nb ${add(1, 2)} c\";\n"
      "let m={a:1,b:[2,3]};\n"
      "let t=true ? 1 : 2;\n"
      "let o:int?=nil;\n"
      "print(s,m.a,t,o ?? 5);\n"
      "}\n";
  assertSameTokens(source, format(source));
}

void testCommentsSurvive() {
  const std::string source =
      "// head\n"
      "/* block\n"
      "   body */\n"
      "fn main(){ // trailing\n"
      "  print(1); /* inline */\n"
      "}\n";
  const std::string formatted = format(source);
  assert(formatted.find("// head") != std::string::npos);
  assert(formatted.find("/* block\n   body */") != std::string::npos);
  assert(formatted.find("// trailing") != std::string::npos);
  assert(formatted.find("/* inline */") != std::string::npos);
  assertSameTokens(source, formatted);
}

void testShebangSurvives() {
  const std::string source = "#!/usr/bin/env oskel\nprint(1);\n";
  const std::string formatted = format(source);
  assert(formatted.rfind("#!/usr/bin/env oskel\n", 0) == 0);
  assert(formatted.find("print(1);") != std::string::npos);
}

void testCrlfBecomesLf() {
  const std::string source = "fn main(){\r\n  print(1);\r\n}\r\n";
  const std::string formatted = format(source);
  assert(formatted.find('\r') == std::string::npos);
  assert(formatted == "fn main() {\n  print(1);\n}\n");
}

void testGenericCallStaysTight() {
  // The regression that a spacing rule would cause: `f<T>(x)` is a generic
  // call, while `f < T > (x)` is two comparisons and a parenthesised value.
  const std::string source =
      "fn main(){\n"
      "let a=identity<int>(1);\n"
      "let b=identity<array<int>>(xs);\n"
      "if (a < b) { print(1); }\n"
      "}\n";
  const std::string formatted = format(source);
  assert(formatted.find("identity<int>(1)") != std::string::npos);
  assert(formatted.find("identity<array<int>>(xs)") != std::string::npos);
  assert(formatted.find("a < b") != std::string::npos);
  assertSameTokens(source, formatted);
}

void testTernarySpacing() {
  const std::string source = "let x=ok?1:2;\n";
  const std::string formatted = format(source);
  assert(formatted.find("ok ? 1 : 2") != std::string::npos);
  assertSameTokens(source, formatted);
}

void testOptionalTypeStaysTight() {
  const std::string source = "fn f(x:int?):int?{return x;}\n";
  const std::string formatted = format(source);
  assert(formatted.find("int?") != std::string::npos);
  assert(formatted.find("int? =") == std::string::npos);
  assertSameTokens(source, formatted);
}

void testSpreadAndVariadicStayTight() {
  // `...` is postfix in a variadic parameter and prefix in a spread; treating
  // it as always postfix rewrote `[first, ...rest]` to `[first,... rest]`.
  const std::string source =
      "fn f(rest...: int) {\n"
      "  let xs = [1, 2, 3];\n"
      "  match (xs) {\n"
      "    case [first, ...rest]: { print(first); }\n"
      "    case [...all]: { print(len(all)); }\n"
      "    default: { print(0); }\n"
      "  }\n"
      "}\n";
  const std::string formatted = format(source);
  assert(formatted.find("[first, ...rest]") != std::string::npos);
  assert(formatted.find("[...all]") != std::string::npos);
  assert(formatted.find("rest...") != std::string::npos);
  assertSameTokens(source, formatted);
  assert(format(formatted) == formatted);
}

void testMatchExpressionKeepsArmsOnTheirLine() {
  const std::string source =
      "fn label(n: int): string {\n"
      "  return match (n) {\n"
      "    case 0: \"zero\";\n"
      "    default: \"other\";\n"
      "  };\n"
      "}\n";
  const std::string formatted = format(source);
  assert(formatted.find("case 0: \"zero\";") != std::string::npos);
  assertSameTokens(source, formatted);
  assert(format(formatted) == formatted);
}

void testEmptyAndBlankSources() {
  assert(format("") == "");
  assert(format("\n\n\n") == "");
}

void testInvalidSourceThrows() {
  bool threw = false;
  try {
    format("let s = \"unterminated\n");
  } catch (const CompileError&) {
    threw = true;
  }
  assert(threw);
}

}  // namespace

int main() {
  testSimpleLayout();
  testIndentationFollowsBraces();
  testIdempotent();
  testTokensArePreserved();
  testCommentsSurvive();
  testShebangSurvives();
  testCrlfBecomesLf();
  testGenericCallStaysTight();
  testTernarySpacing();
  testOptionalTypeStaysTight();
  testSpreadAndVariadicStayTight();
  testMatchExpressionKeepsArmsOnTheirLine();
  testEmptyAndBlankSources();
  testInvalidSourceThrows();
  std::puts("format tests passed");
  return 0;
}
