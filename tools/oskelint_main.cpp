// The `oskelint` command-line tool: lint an Oskel source file.
//
//   oskelint [--fix] [--disable <rule>]... <file.oskl>...
//                                     report the diagnostics on stdout
//   oskelint --list-rules             print the rule names, one per line
//
// A project turns rules off in the `[lint]` table of the nearest `oskel.toml`;
// `--disable`/`--enable` override it for one run.
//
// The lint itself lives in `oskelint.cpp` (`oskelint::lint`); this file is only
// the CLI: argument parsing, file I/O, the `--fix` rewrite and the exit codes
// the rest of the toolchain uses (64 for a usage error, 65 for a file the
// compiler rejects, 66 for an unreadable or unwritable input). A file with
// diagnostics exits 0: a lint warning is not an error, the same way the
// compiler's own warnings do not fail a build.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "frontend/cli_internal.h"
#include "oskelint.h"
#include "toml.h"
#include "version.h"

namespace fs = std::filesystem;

namespace {

const char* kUsage =
    "usage:\n"
    "  oskelint [--fix] [--disable <rule>]... <file.oskl>...\n"
    "  oskelint --list-rules\n"
    "\n"
    "options:\n"
    "  --fix             apply the safe fixes (a never-reassigned `var`\n"
    "                    becomes `let`; a provably unused declaration is\n"
    "                    removed)\n"
    "  --disable <rule>  turn a rule off for this run\n"
    "  --enable <rule>   turn a rule on (including an opt-in rule), overriding\n"
    "                    the project config\n"
    "  -h, --help        show this help\n"
    "  -v, --version     show the version\n"
    "\n"
    "a project turns rules off in its oskel.toml, and an opt-in rule on:\n"
    "\n"
    "  [lint]\n"
    "  disabled = [\"var-never-reassigned\"]\n"
    "  enabled = [\"truthy-condition\"]\n";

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

struct Edit {
  size_t offset = 0;
  size_t length = 0;
  std::string text;
};

// The `;` that ends the declaration on the keyword's line, or npos when the
// statement does not end there. Brackets are tracked and strings skipped, so a
// `;` inside a lambda body or a string is not mistaken for the terminator.
size_t statementEnd(const std::string& source, size_t keyword, size_t lineEnd) {
  int depth = 0;
  bool inString = false;
  for (size_t i = keyword; i < lineEnd; ++i) {
    const char c = source[i];
    if (inString) {
      if (c == '\\') {
        ++i;
      } else if (c == '"') {
        inString = false;
      }
      continue;
    }
    if (c == '"') {
      inString = true;
    } else if (c == '(' || c == '[' || c == '{') {
      ++depth;
    } else if (c == ')' || c == ']' || c == '}') {
      if (depth > 0) --depth;
    } else if (c == ';' && depth == 0) {
      return i;
    }
  }
  return std::string::npos;
}

// The whole line that holds a declaration, when the declaration is the only
// thing on it. Removing a line that also holds another statement or a comment
// would change more than the unused binding, so the edit is refused.
bool declarationLineEdit(const std::string& source, size_t keyword, Edit& edit) {
  const size_t previous = keyword == 0 ? std::string::npos : source.rfind('\n', keyword - 1);
  const size_t start = previous == std::string::npos ? 0 : previous + 1;
  for (size_t i = start; i < keyword; ++i) {
    if (source[i] != ' ' && source[i] != '\t') return false;
  }
  const size_t newline = source.find('\n', keyword);
  const size_t lineEnd = newline == std::string::npos ? source.size() : newline;
  const size_t semicolon = statementEnd(source, keyword, lineEnd);
  if (semicolon == std::string::npos) return false;
  for (size_t i = semicolon + 1; i < lineEnd; ++i) {
    if (source[i] != ' ' && source[i] != '\t' && source[i] != '\r') return false;
  }
  edit.offset = start;
  edit.length = (newline == std::string::npos ? source.size() : newline + 1) - start;
  edit.text.clear();
  return true;
}

// Applies every safe fix, from the end so an earlier offset stays valid. A
// `var-never-reassigned` replaces the keyword; an `unused-declaration` deletes
// the declaration's line when the linter marked its initializer pure and the
// line holds nothing else. A position that does not match is skipped rather
// than corrupted: a fix that guesses is worse than a diagnostic that stays.
size_t applyFixes(std::string& source, const std::vector<oskelint::Diagnostic>& diagnostics) {
  std::vector<Edit> edits;
  for (const oskelint::Diagnostic& diagnostic : diagnostics) {
    if (!diagnostic.fixable) continue;
    const size_t offset = lineColumnOffset(source, diagnostic.line, diagnostic.col);
    if (offset == std::string::npos) continue;
    if (diagnostic.rule == "var-never-reassigned") {
      if (source.compare(offset, 3, "var") != 0) continue;
      edits.push_back({offset, 3, "let"});
    } else if (diagnostic.rule == "unused-declaration") {
      Edit edit;
      if (declarationLineEdit(source, offset, edit)) edits.push_back(std::move(edit));
    }
  }
  std::sort(edits.begin(), edits.end(),
            [](const Edit& left, const Edit& right) { return left.offset > right.offset; });
  for (const Edit& edit : edits) source.replace(edit.offset, edit.length, edit.text);
  return edits.size();
}

bool isRule(const std::string& name) {
  const std::vector<std::string>& rules = oskelint::ruleNames();
  return std::find(rules.begin(), rules.end(), name) != rules.end();
}

std::string knownRules() {
  std::string out;
  for (const std::string& rule : oskelint::ruleNames()) {
    if (!out.empty()) out += ", ";
    out += rule;
  }
  return out;
}

// The nearest `oskel.toml` at or above the file's directory. A lint run on a
// file outside a project has no manifest, and every rule stays on.
std::string nearestManifest(const std::string& path) {
  std::error_code ec;
  fs::path directory = fs::absolute(fs::path(path), ec);
  if (ec) directory = fs::path(path);
  directory = directory.parent_path();
  while (!directory.empty()) {
    const fs::path candidate = directory / "oskel.toml";
    if (fs::is_regular_file(candidate, ec)) return candidate.string();
    const fs::path parent = directory.parent_path();
    if (parent == directory) break;
    directory = parent;
  }
  return "";
}

// Reads the `[lint]` table. The rest of the manifest is `oskelp`'s business;
// the linter only needs the rules the project turned off.
bool loadLintConfig(const std::string& manifest, oskelint::Config& config, std::string& error) {
  std::string source;
  if (!readText(manifest, source)) {
    error = "cannot read the manifest";
    return false;
  }
  toml::TomlDocument document;
  std::string parseError;
  if (!toml::parseToml(source, document, parseError)) {
    error = parseError;
    return false;
  }
  const auto lint = document.values.find("lint");
  if (lint == document.values.end()) return true;
  if (!lint->second.isTable()) {
    error = "[lint] must be a table";
    return false;
  }
  auto readRules = [&](const char* key, std::unordered_set<std::string>& target) -> bool {
    const auto entry = lint->second.table.find(key);
    if (entry == lint->second.table.end()) return true;
    if (!entry->second.isArray()) {
      error = std::string("[lint] ") + key + " must be an array of rule names";
      return false;
    }
    for (const toml::TomlValue& value : entry->second.array) {
      if (!value.isString()) {
        error = std::string("[lint] ") + key + " must contain only rule names";
        return false;
      }
      if (!isRule(value.text)) {
        error = "unknown rule '" + value.text + "' (known: " + knownRules() + ")";
        return false;
      }
      target.insert(value.text);
    }
    return true;
  };
  return readRules("disabled", config.disabled) && readRules("enabled", config.enabled);
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> files;
  std::unordered_set<std::string> disabled;
  std::unordered_set<std::string> enabled;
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
      for (const std::string& rule : oskelint::ruleNames()) std::cout << rule << "\n";
      return 0;
    }
    if (arg == "--fix") {
      fix = true;
      continue;
    }
    if (arg == "--disable" || arg == "--enable") {
      if (i + 1 >= argc) {
        std::cerr << "oskelint: " << arg << " needs a rule name\n\n" << kUsage;
        return 64;
      }
      const std::string rule = argv[++i];
      if (!isRule(rule)) {
        std::cerr << "oskelint: unknown rule '" << rule << "' (known: " << knownRules() << ")\n";
        return 64;
      }
      if (arg == "--disable") {
        disabled.insert(rule);
        enabled.erase(rule);
      } else {
        enabled.insert(rule);
        disabled.erase(rule);
      }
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
    oskelint::Config config;
    config.disabled = disabled;
    config.enabled = enabled;
    const std::string manifest = nearestManifest(path);
    if (!manifest.empty()) {
      std::string configError;
      if (!loadLintConfig(manifest, config, configError)) {
        std::cerr << "oskelint: " << manifest << ": " << configError << "\n";
        exitCode = 64;
        continue;
      }
    }
    for (const std::string& rule : enabled) config.disabled.erase(rule);
    std::string parseError;
    std::vector<oskelint::Diagnostic> diagnostics =
        oskelint::lint(source, path, parseError, &scanners, config);
    if (!parseError.empty()) {
      // The compiler's own message, unmodified: the linter does not re-word a
      // syntax error it did not detect.
      std::cerr << path << ": " << parseError << "\n";
      exitCode = 65;
      continue;
    }
    if (fix) {
      const size_t fixed = applyFixes(source, diagnostics);
      if (fixed != 0) {
        if (!writeText(path, source)) {
          std::cerr << "oskelint: cannot write file '" << path << "'\n";
          exitCode = 66;
          continue;
        }
        // Re-lint the rewritten text so the diagnostics describe the file on
        // disk, not the one that was read.
        diagnostics = oskelint::lint(source, path, parseError, &scanners, config);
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
