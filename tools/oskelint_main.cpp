// The `oskelint` command-line tool: lint an Oskel source file.
//
//   oskelint [--fix] <file.oskl>...   report the diagnostics on stdout
//   oskelint --list-rules             print the rule names, one per line
//
// The lint itself lives in `oskelint.cpp` (`oskelint::lint`); this file is only
// the CLI: argument parsing, file I/O, the `--fix` rewrite and the exit codes
// the rest of the toolchain uses (64 for a usage error, 65 for a file the
// compiler rejects, 66 for an unreadable or unwritable input). A file with
// diagnostics exits 0: a lint warning is not an error, the same way the
// compiler's own warnings do not fail a build.

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "frontend/cli_internal.h"
#include "oskelint.h"
#include "version.h"

namespace {

const char* kUsage =
    "usage:\n"
    "  oskelint [--fix] <file.oskl>...   lint one or more files\n"
    "  oskelint --list-rules             list the rule names\n"
    "\n"
    "options:\n"
    "  --fix           rewrite a `var` that is never reassigned as `let`\n"
    "  -h, --help      show this help\n"
    "  -v, --version   show the version\n";

bool readText(const std::string& path, std::string& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  std::ostringstream buffer;
  buffer << file.rdbuf();
  out = buffer.str();
  return true;
}

bool writeText(const std::string& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) return false;
  file << text;
  return static_cast<bool>(file);
}

// The byte offset of a 1-based (line, col). The compiler counts columns in
// UTF-8 bytes, so the offset is a direct index into the source.
size_t lineColumnOffset(const std::string& source, int line, int col) {
  size_t offset = 0;
  for (int current = 1; current < line; ++current) {
    const size_t newline = source.find('\n', offset);
    if (newline == std::string::npos) return std::string::npos;
    offset = newline + 1;
  }
  if (col < 1) return std::string::npos;
  const size_t position = offset + static_cast<size_t>(col - 1);
  if (position > source.size()) return std::string::npos;
  return position;
}

// Rewrites every `var-never-reassigned` diagnostic's `var` keyword as `let`.
// The diagnostics are applied from the end so an earlier offset stays valid.
// A position that does not hold `var` is skipped rather than corrupted: the
// rule and the source cannot disagree, but a fix that guesses is worse than a
// diagnostic that stays.
size_t applyVarFixes(std::string& source, const std::vector<oskelint::Diagnostic>& diagnostics) {
  std::vector<size_t> offsets;
  for (const oskelint::Diagnostic& diagnostic : diagnostics) {
    if (diagnostic.rule != "var-never-reassigned") continue;
    const size_t offset = lineColumnOffset(source, diagnostic.line, diagnostic.col);
    if (offset == std::string::npos) continue;
    if (source.compare(offset, 3, "var") != 0) continue;
    offsets.push_back(offset);
  }
  std::sort(offsets.begin(), offsets.end());
  offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());
  for (auto offset = offsets.rbegin(); offset != offsets.rend(); ++offset) {
    source.replace(*offset, 3, "let");
  }
  return offsets.size();
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> files;
  bool fix = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-h" || arg == "--help") {
      std::cout << "oskelint " << OSKEL_VERSION << "\n\n" << kUsage;
      return 0;
    }
    if (arg == "-v" || arg == "--version") {
      std::cout << "oskelint " << OSKEL_VERSION << "\n";
      return 0;
    }
    if (arg == "--list-rules") {
      std::cout << "builtin-shadow\n"
                   "unused-declaration\n"
                   "var-never-reassigned\n";
      return 0;
    }
    if (arg == "--fix") {
      fix = true;
      continue;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::cerr << "oskelint: unknown option '" << arg << "'\n\n" << kUsage;
      return 64;
    }
    files.push_back(arg);
  }
  if (files.empty()) {
    std::cerr << "oskelint: no input given\n\n" << kUsage;
    return 64;
  }

  int exitCode = 0;
  for (const std::string& path : files) {
    std::string source;
    if (!readText(path, source)) {
      std::cerr << "oskelint: cannot read file '" << path << "'\n";
      exitCode = 66;
      continue;
    }
    // The file is linted with the same module probes the compiler uses, so an
    // imported enum, interface or class name is a valid annotation here too.
    const ModuleResolver resolver = resolverFor(path, argv[0]);
    const ModuleScanners scanners = makeModuleScanners(resolver);
    std::string parseError;
    std::vector<oskelint::Diagnostic> diagnostics =
        oskelint::lint(source, path, parseError, &scanners);
    if (!parseError.empty()) {
      // The compiler's own message, unmodified: the linter does not re-word a
      // syntax error it did not detect.
      std::cerr << path << ": " << parseError << "\n";
      exitCode = 65;
      continue;
    }
    if (fix) {
      const size_t fixed = applyVarFixes(source, diagnostics);
      if (fixed != 0) {
        if (!writeText(path, source)) {
          std::cerr << "oskelint: cannot write file '" << path << "'\n";
          exitCode = 66;
          continue;
        }
        // Re-lint the rewritten text so the diagnostics describe the file on
        // disk, not the one that was read.
        diagnostics = oskelint::lint(source, path, parseError, &scanners);
        if (!parseError.empty()) {
          std::cerr << path << ": " << parseError << "\n";
          exitCode = 65;
          continue;
        }
      }
    }
    for (const oskelint::Diagnostic& diagnostic : diagnostics) {
      std::cout << oskelint::format(diagnostic, path) << "\n";
    }
  }
  return exitCode;
}
