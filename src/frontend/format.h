#pragma once

#include <string>
#include <vector>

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

// The command line behind `oskel-fmt` and `oskel fmt`. `args` are the arguments
// after the program (or the subcommand) name, and `program` is what the
// diagnostics call themselves (`oskel-fmt`, `oskel fmt`). Returns the process
// exit code: 0 clean, 1 `--check` found a difference, 2 usage or I/O, 65 the
// source does not lex, 74 the rewrite failed.
int runCommand(const std::vector<std::string>& args, const std::string& program);

}  // namespace oskel_fmt
