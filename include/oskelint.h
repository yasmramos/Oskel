#pragma once

#include <string>
#include <unordered_set>
#include <vector>

// `oskelint`: the Oskel linter.
//
// A lint rule answers a question about a program that is legal to write, so it
// belongs in a tool rather than in the compiler. The compiler must stay clear
// of the builtin names (`tests/check_compiler_boundary.cmake` forbids the front
// end from reaching `runtime/builtins.h`), and a diagnostic that fires on legal
// code would make the language reject programs it accepts. A separate tool can
// hold both facts without bending either rule.
//
// The rules are advisory, never errors, and a file with diagnostics still
// exits 0:
//
//   * `builtin-shadow` reports a declaration whose name is a builtin
//     (`print`, `len`, ...). Shadowing is legal and the standard library
//     relies on it -- `std.sys` re-exports `time` with `let time = time;` -- so
//     the rule never fires on the re-export idiom (a declaration whose
//     initializer reads the same name, which is how a builtin is surfaced under
//     its own name). It is the Oskel equivalent of pylint's W0622
//     (`redefined-builtin`) and ruff's A001.
//   * `unused-declaration` reports a local `let`/`var`/`const` that is never
//     read. A name starting with `_` is intentionally unused and is skipped;
//     module globals are not reported because another module may read them.
//   * `var-never-reassigned` reports a local `var` that is read but never
//     written after its declaration: `let` says the same thing and the compiler
//     can then reject a later assignment.
//   * `truthy-condition` (opt-in) reports an `if`/`while`/`for`/ternary/`!`
//     condition whose value is a known non-bool. Only `false` and `nil` are
//     falsy in Oskel, so `if (items)` is always true; the rule suggests
//     `len(items) > 0`, `n != 0`, `isError(e)` and so on. It is silent unless
//     named in `[lint] enabled` or on `--enable`, because Oskel's truthiness is
//     deliberate and the idiom `if (x)` for a nil check must stay quiet.
//
// The compiler already warns when a `@MustUse` call is used as a statement
// (`oskel` prints it), so the linter does not duplicate that rule.

// The module probes the front end builds for `import` (`src/frontend/cli_internal.h`),
// forward declared so this header stays free of the compiler's own headers.
struct ModuleScanners;

namespace oskelint {

// One diagnostic. `line`/`col` are the position of the declaration keyword
// (`let`, `var`, `fn`), which is the text `--fix` rewrites. `fixable` says a
// safe automatic rewrite exists: every `var-never-reassigned`, and an
// `unused-declaration` whose initializer has no observable effect.
struct Diagnostic {
  std::string rule;
  std::string message;
  int line = 1;
  int col = 1;
  bool fixable = false;
};

// A lint configuration: the rules a project turns off and the opt-in rules it
// turns on. `oskelint` fills it from the `[lint]` table of the nearest
// `oskel.toml` and from `--disable`/`--enable`.
struct Config {
  std::unordered_set<std::string> disabled;
  // `truthy-condition` is opt-in: it is silent unless named here.
  std::unordered_set<std::string> enabled;
};

// Every rule name the linter can report, in the order `--list-rules` prints.
// One list keeps the CLI, the config validation and the documentation in step.
const std::vector<std::string>& ruleNames();

// The names `registerBuiltins` installs, read from the engine itself rather
// than copied, so the rule cannot drift from the standard library when a
// builtin is added or renamed. `oskelint` links the runtime for this one
// question; it never runs a program.
const std::unordered_set<std::string>& builtinNames();

// Lints `source` as a standalone file. `where` names the file in the messages
// (the entry file's path, so a diagnostic reads like the compiler's).
//
// `scanners` makes an imported enum, interface or class a valid type
// annotation, exactly as the compiler does; a caller without a module tree
// leaves it null and the file is read as if it imported nothing.
//
// Returns the diagnostics in source order. A file that does not parse is not
// the linter's business: `parseError` is set and the caller reports the
// compiler's own message, so `oskelint` never disagrees with `oskel` about
// whether a program is valid.
std::vector<Diagnostic> lint(const std::string& source, const std::string& where,
                             std::string& parseError, const ModuleScanners* scanners = nullptr,
                             const Config& config = {});

// Formats one diagnostic the way the compiler formats its own: the file, the
// position, then the message, with the rule in brackets so a caller can filter.
std::string format(const Diagnostic& diagnostic, const std::string& where);

}  // namespace oskelint
