// Tests for the lexer's source validation. The lexer works on bytes, so a
// source that is not valid UTF-8 must be rejected at the first bad byte instead
// of reaching a string literal and splitting into non-characters later.

// Release builds define NDEBUG, which would compile every assert() out and
// leave the suite green without testing anything.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cstdio>
#include <string>

#include "frontend/lexer.h"

namespace {

// Returns the error the lexer reports for `source`, or an empty message when it
// lexes.
CompileError lexError(const std::string& source) {
  try {
    lex(source);
  } catch (const CompileError& error) {
    return error;
  }
  return CompileError{};
}

void testValidAsciiLexes() {
  auto tokens = lex("let x = 1;\n");
  assert(tokens.back().type == Tok::Eof);
  assert(lexError("let x = 1;\n").message.empty());
}

void testValidUtf8Lexes() {
  // A two-byte, a three-byte and a four-byte sequence, each inside a string
  // literal and in a comment.
  assert(lexError("let s = \"\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80\";\n").message.empty());
  assert(lexError("// \xC3\xA9\nlet x = 1;\n").message.empty());
}

void testInvalidLeadByteIsRejected() {
  CompileError error = lexError("let s = \"\xFF\";\n");
  assert(error.message == "source is not valid UTF-8");
  assert(error.line == 1);
  assert(error.col == 10);  // the `\xFF` byte, 1-based, after `let s = "`
}

void testOverlongEncodingIsRejected() {
  // C0 80 is an overlong NUL; C1 BF is an overlong 0x7F.
  assert(lexError("let s = \"\xC0\x80\";\n").message == "source is not valid UTF-8");
  assert(lexError("let s = \"\xC1\xBF\";\n").message == "source is not valid UTF-8");
  // E0 80 80 is an overlong three-byte sequence.
  assert(lexError("let s = \"\xE0\x80\x80\";\n").message == "source is not valid UTF-8");
  // F0 80 80 80 is an overlong four-byte sequence.
  assert(lexError("let s = \"\xF0\x80\x80\x80\";\n").message == "source is not valid UTF-8");
}

void testSurrogateIsRejected() {
  // ED A0 80 encodes U+D800, a UTF-16 surrogate half.
  assert(lexError("let s = \"\xED\xA0\x80\";\n").message == "source is not valid UTF-8");
}

void testAboveUnicodeMaxIsRejected() {
  // F4 90 80 80 encodes U+110000, one past the last code point.
  assert(lexError("let s = \"\xF4\x90\x80\x80\";\n").message == "source is not valid UTF-8");
}

void testTruncatedSequenceIsRejected() {
  // A lead byte with no continuation at the end of the source.
  assert(lexError("let s = \"\xC3").message == "source is not valid UTF-8");
  // A three-byte lead followed by only one continuation.
  assert(lexError("let s = \"\xE2\x82").message == "source is not valid UTF-8");
}

void testPositionCountsLinesAndBytes() {
  CompileError error = lexError("let a = 1;\nlet b = \"\xFF\";\n");
  assert(error.line == 2);
  assert(error.col == 10);
}

void testEscapedBytesAreNotSourceBytes() {
  // `\xFF` is an escape, not a raw byte: the source itself is valid UTF-8 and
  // the escape is decoded by the string reader, not by this validator.
  assert(lexError("let s = \"\\xFF\";\n").message.empty());
}

// A string literal nested inside `${...}` may itself interpolate; the scan that
// skips the inner string has to track the nested `${...}` or it closes the
// outer interpolation early.
void testNestedInterpolation() {
  auto tokens = lex("let s = \"a ${ \"b ${ c }\" } d\";\n");
  const Token* str = nullptr;
  for (const Token& token : tokens) {
    if (token.type == Tok::Str) str = &token;
  }
  assert(str != nullptr);
  assert(str->parts.size() == 3);
  assert(!str->parts[0].isExpr && str->parts[0].text == "a ");
  assert(str->parts[1].isExpr);
  assert(str->parts[1].text.find("b ${ c }") != std::string::npos);
  assert(!str->parts[2].isExpr && str->parts[2].text == " d");
}

}  // namespace

int main() {
  testValidAsciiLexes();
  testValidUtf8Lexes();
  testInvalidLeadByteIsRejected();
  testOverlongEncodingIsRejected();
  testSurrogateIsRejected();
  testAboveUnicodeMaxIsRejected();
  testTruncatedSequenceIsRejected();
  testPositionCountsLinesAndBytes();
  testEscapedBytesAreNotSourceBytes();
  testNestedInterpolation();
  std::puts("lexer tests passed");
  return 0;
}
