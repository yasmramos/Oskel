#pragma once

#include <string>

namespace oskel_fmt {

// Formats `source` and returns the canonical text. The token stream is the
// compiler's own (`lexWithTrivia`), so the formatter cannot see a token the
// compiler does not: it only changes whitespace, indentation, blank lines and
// the trailing newline, and it re-emits every token from its raw source range,
// so strings, escapes, interpolations and comments survive byte for byte.
//
// It throws `CompileError` when the source does not lex. A caller that formats
// a buffer it did not write (an editor) must catch it and leave the text alone.
std::string formatSource(const std::string& source);

}  // namespace oskel_fmt
