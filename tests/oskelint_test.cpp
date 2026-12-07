// Tests for the `oskelint` tool.
//
// The subject is `oskelint::lint`: an Oskel source in, a list of diagnostics
// out. Each case pins one shape of shadowing (or one shape that must stay
// silent) so a walker that stops descending into a construct is caught here
// rather than by a user.

#include <cstdio>
#include <string>
#include <vector>

#include "oskelint.h"

static int g_failures = 0;

static void check(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_failures;
  } else {
    std::printf("ok: %s\n", what.c_str());
  }
}

// Lints `source` and returns the messages, so a case asserts on the rule name
// and the shadowed builtin rather than on a position it would have to count.
static std::vector<std::string> lintMessages(const std::string& source) {
  std::string parseError;
  const std::vector<oskelint::Diagnostic> diagnostics =
      oskelint::lint(source, "test.oskl", parseError);
  std::vector<std::string> messages;
  for (const oskelint::Diagnostic& diagnostic : diagnostics) {
    messages.push_back(diagnostic.rule + ": " + diagnostic.message);
  }
  return messages;
}

// The same, with a rule configuration: a disabled rule must not reach the
// output, and the rules that stay on must be unaffected.
static std::vector<std::string> lintMessages(const std::string& source,
                                             const oskelint::Config& config) {
  std::string parseError;
  const std::vector<oskelint::Diagnostic> diagnostics =
      oskelint::lint(source, "test.oskl", parseError, nullptr, config);
  std::vector<std::string> messages;
  for (const oskelint::Diagnostic& diagnostic : diagnostics) {
    messages.push_back(diagnostic.rule + ": " + diagnostic.message);
  }
  return messages;
}

// Asserts that `source` produces exactly `expected` messages, in order.
static void expectDiagnostics(const std::string& what, const std::string& source,
                              const std::vector<std::string>& expected) {
  const std::vector<std::string> actual = lintMessages(source);
  if (actual != expected) {
    std::printf("FAIL: %s\n", what.c_str());
    std::printf("  expected %zu, got %zu\n", expected.size(), actual.size());
    for (const std::string& message : expected) {
      std::printf("    expected: %s\n", message.c_str());
    }
    for (const std::string& message : actual) {
      std::printf("    actual:   %s\n", message.c_str());
    }
    ++g_failures;
    return;
  }
  std::printf("ok: %s\n", what.c_str());
}

static void expectSilent(const std::string& what, const std::string& source) {
  expectDiagnostics(what, source, {});
}

// Counts the `truthy-condition` diagnostics under a configuration, so a case
// says how many reports a shape produces without spelling the long message.
static void expectTruthy(const std::string& what, const std::string& source,
                         const oskelint::Config& config, size_t expected) {
  const std::vector<std::string> actual = lintMessages(source, config);
  size_t found = 0;
  for (const std::string& message : actual) {
    if (message.compare(0, std::string("truthy-condition: ").size(), "truthy-condition: ") == 0) {
      ++found;
    }
  }
  if (found != expected) {
    std::printf("FAIL: %s (expected %zu truthy-condition, got %zu)\n", what.c_str(), expected,
                found);
    for (const std::string& message : actual) std::printf("    actual: %s\n", message.c_str());
    ++g_failures;
    return;
  }
  std::printf("ok: %s\n", what.c_str());
}

int main() {
  // The engine's own list is the source of truth: a name the rule claims is a
  // builtin must be one `registerBuiltins` installs, and a name that is not
  // installed must not be reported.
  check(oskelint::builtinNames().count("print") == 1, "print is a builtin");
  check(oskelint::builtinNames().count("len") == 1, "len is a builtin");
  check(oskelint::builtinNames().count("sqrt") == 1, "sqrt is a builtin");
  check(oskelint::builtinNames().count("definitelyNotABuiltin") == 0,
        "an ordinary name is not a builtin");

  // Every declaration shape that introduces a name.
  expectDiagnostics("var", "var len = 3;", {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectDiagnostics("let", "let sqrt = 5;", {"builtin-shadow: 'sqrt' shadows the builtin 'sqrt'"});
  expectDiagnostics("const", "const print = 1;",
                    {"builtin-shadow: 'print' shadows the builtin 'print'"});
  expectDiagnostics("fn", "fn str(x) { return x; }",
                    {"builtin-shadow: 'str' shadows the builtin 'str'"});
  expectDiagnostics("fn parameter", "fn f(args) { return args; }",
                    {"builtin-shadow: 'args' shadows the builtin 'args'"});
  expectDiagnostics("lambda parameter", "var f = (ord) => ord;",
                    {"builtin-shadow: 'ord' shadows the builtin 'ord'"});
  expectDiagnostics("struct", "struct type { x: int; }",
                    {"builtin-shadow: 'type' shadows the builtin 'type'"});
  expectDiagnostics("enum", "enum len { A, B }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectSilent("an enum member is not a name of its own", "enum kind { len, print }");
  expectDiagnostics("for-in variable", "for len in [1] { print(len); }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectDiagnostics("for-in key and value", "for k, chr in {} { print(k); }",
                    {"builtin-shadow: 'chr' shadows the builtin 'chr'"});

  // A bodyless declaration names its parameters for the signature only: an
  // `extern "C"` parameter is the C side's, and a `native fn` parameter binds
  // nothing. The declaration's own name, however, does bind a global, so it is
  // a shadow exactly like a `fn`'s.
  expectDiagnostics("extern declaration name", "extern \"C\" {\n  fn len(x: int): int;\n}",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectSilent("extern parameter", "extern \"C\" {\n  fn foo(len: int): int;\n}");
  expectSilent("native fn parameter", "native fn foo(len: int): int;");
  expectDiagnostics("native fn name", "native fn len(x: int): int;",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});

  // Nesting: a declaration inside a block, an if, a loop, a switch, a lambda
  // body or a function body is still reached. A walker that forgot to descend
  // into one of these would report nothing here.
  expectDiagnostics("inside a block", "{ let len = 1; print(len); }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectDiagnostics("inside an if", "if (1) { let len = 1; print(len); }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectDiagnostics("inside a while", "while (0) { let len = 1; print(len); }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectDiagnostics("inside a for",
                    "for (var i = 0; i < 1; i = i + 1) { let len = 1; print(len); }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectDiagnostics("inside a switch", "switch (1) { case 1: { let len = 1; print(len); } }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectDiagnostics("inside a function body", "fn f() { let len = 1; return len; }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});
  expectDiagnostics("inside a lambda body", "var f = () => { let len = 1; return len; };",
                    {"builtin-shadow: 'len' shadows the builtin 'len'"});

  // The re-export idiom is not a shadow: the builtin is being surfaced, not
  // hidden. This is how `std.sys` exports `time`, and a rule that fired here
  // would report the standard library against itself.
  expectSilent("re-export with let", "let time = time;");
  expectSilent("re-export with var", "var print = print;");
  expectSilent("re-export with const", "const len = len;");
  expectDiagnostics("a real shadow after a re-export",
                    "let time = time;\nvar clock = 5;",
                    {"builtin-shadow: 'clock' shadows the builtin 'clock'"});

  // An ordinary name is not reported, and a program with no declaration at all
  // is silent.
  expectSilent("an ordinary name", "var total = 0;");
  expectSilent("an empty program", "");

  // `unused-declaration` speaks about a local binding. A module global is the
  // module's public surface and another module may read it; a name starting
  // with `_` is the language's way of saying "intentionally unused".
  expectDiagnostics("an unused local let", "fn f() { let x = 1; }",
                    {"unused-declaration: 'x' is declared but never used"});
  expectDiagnostics("an unused local const", "fn f() { const x = 1; }",
                    {"unused-declaration: 'x' is declared but never used"});
  expectSilent("a used local", "fn f() { let x = 1; print(x); }");
  expectSilent("a local captured by a lambda",
               "fn f() { let x = 1; let g = () => x; print(g()); }");
  expectSilent("an underscore name", "fn f() { let _ignored = 1; }");
  expectSilent("an unused module global", "let x = 1;");
  expectSilent("an unused parameter", "fn f(x: int): void { }");
  expectSilent("an unused for-in variable", "fn f() { for x in [1] { print(1); } }");
  expectSilent("a for init variable", "fn f() { for (var i = 0; i < 1; i = i + 1) { print(1); } }");
  expectDiagnostics("a local in a top-level block", "{ let x = 1; }",
                    {"unused-declaration: 'x' is declared but never used"});
  // A plain `=` writes without reading, so a write-only binding is unused. A
  // compound operator and `++` read the old value, so they count as a use.
  expectDiagnostics("a write-only local", "fn f() { var x = 1; x = 2; }",
                    {"unused-declaration: 'x' is declared but never used"});
  expectSilent("a compound assignment reads", "fn f() { var x = 1; x += 1; print(x); }");
  expectSilent("an increment reads and writes", "fn f() { var x = 1; x++; print(x); }");

  // `var-never-reassigned` fires only on a local `var` that is read and never
  // written again: `let` says the same thing and the compiler can then reject
  // a later assignment. A module `var` is left alone for the same reason the
  // unused rule leaves a module global alone.
  expectDiagnostics(
      "a var never reassigned", "fn f() { var x = 1; print(x); }",
      {"var-never-reassigned: 'x' is declared 'var' but never reassigned; use 'let'"});
  expectSilent("a var reassigned", "fn f() { var x = 1; x = 2; print(x); }");
  expectSilent("a var with no initializer then assigned", "fn f() { var x; x = 1; print(x); }");
  expectSilent("a let never reassigned", "fn f() { let x = 1; print(x); }");
  expectSilent("a module var never reassigned", "var x = 1; print(x);");
  expectSilent("a var assigned in a lambda",
               "fn f() { var x = 1; let g = () => { x = x + 1; }; g(); print(x); }");

  // The scopes are lexical: an inner declaration is a different binding, and
  // the diagnostic names the one that is actually unused.
  expectSilent("an inner declaration is not the outer one",
               "fn f() { let x = 1; { let x = 2; print(x); } print(x); }");
  expectDiagnostics("the inner binding is the unused one",
                    "fn f() { let x = 1; { let x = 2; } print(x); }",
                    {"unused-declaration: 'x' is declared but never used"});
  expectDiagnostics("the outer binding is the unused one",
                    "fn f() { let x = 1; { let x = 2; print(x); } }",
                    {"unused-declaration: 'x' is declared but never used"});

  // A read inside an `await` or a `spawn` operand is a use too; a walker that
  // does not descend into those nodes would report the binding as unused.
  expectSilent("a read inside await",
               "async fn f(): int { let x = 1; return await g(x); }\n"
               "async fn g(v: int): int { return v; }");
  expectSilent("a read inside spawn",
               "async fn f(): int { let x = 1; let t = spawn g(x); await t; return 0; }\n"
               "async fn g(v: int): int { return v; }");

  // Two rules at one declaration are both reported, in rule-name order, and
  // the diagnostics stay in source order when a scope closes late.
  expectDiagnostics("a shadowed builtin that is unused", "fn f() { var len = 1; }",
                    {"builtin-shadow: 'len' shadows the builtin 'len'",
                     "unused-declaration: 'len' is declared but never used"});
  expectDiagnostics(
      "a shadowed builtin that is never reassigned", "fn f() { var len = 1; print(len); }",
      {"builtin-shadow: 'len' shadows the builtin 'len'",
       "var-never-reassigned: 'len' is declared 'var' but never reassigned; use 'let'"});
  expectDiagnostics("diagnostics stay in source order",
                    "fn f() { let a = 1; print(a); let b = 2; }",
                    {"unused-declaration: 'b' is declared but never used"});

  // A disabled rule is filtered out and the others still fire; the rule list
  // names every rule so the CLI and the config share one vocabulary.
  {
    oskelint::Config config;
    config.disabled.insert("var-never-reassigned");
    const std::vector<std::string> actual =
        lintMessages("fn f() { var len = 1; print(len); }", config);
    check(actual == std::vector<std::string>{"builtin-shadow: 'len' shadows the builtin 'len'"},
          "a disabled rule is filtered out and the others still fire");
  }
  {
    oskelint::Config config;
    config.disabled.insert("builtin-shadow");
    const std::vector<std::string> actual =
        lintMessages("fn f() { var len = 1; print(len); }", config);
    check(actual ==
              std::vector<std::string>{
                  "var-never-reassigned: 'len' is declared 'var' but never reassigned; "
                  "use 'let'"},
          "disabling one rule leaves the other diagnostics intact");
  }
  {
    const std::vector<std::string>& rules = oskelint::ruleNames();
    check(rules == std::vector<std::string>{"builtin-shadow", "unused-declaration",
                                            "var-never-reassigned", "truthy-condition"},
          "ruleNames lists every rule in --list-rules order");
  }

  // `truthy-condition` is opt-in: it must be named in `[lint] enabled` or on
  // `--enable`, so Oskel's deliberate truthiness and the `if (x)` nil check do
  // not turn into a warning by default.
  {
    const std::string arrayCondition = "fn f(xs: array): void { if (xs) { print(1); } }";
    expectSilent("truthy-condition is silent by default", arrayCondition);
    oskelint::Config config;
    config.enabled.insert("truthy-condition");
    expectTruthy("truthy-condition reports an array parameter", arrayCondition, config, 1);
    expectTruthy("truthy-condition reports a string parameter",
                 "fn f(s: string): void { while (s) { break; } }", config, 1);
    expectTruthy("truthy-condition reports a number parameter",
                 "fn f(n: int): void { if (n) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports a numeric literal",
                 "fn f(): void { if (0) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports an empty array literal",
                 "fn f(): void { if ([]) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports a map literal", "fn f(): void { if ({}) { print(1); } }",
                 config, 1);
    expectTruthy("truthy-condition reports a range literal",
                 "fn f(): void { if (1..2) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports an error value",
                 "fn f(): void { let e = error(\"x\"); if (e) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports .length",
                 "fn f(xs: array): void { if (xs.length) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports len()",
                 "fn f(xs: array): void { if (len(xs)) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports a ternary condition",
                 "fn f(xs: array): void { if ((xs ? 1 : 2) == 1) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports a negated value",
                 "fn f(xs: array): void { if (!xs) { print(1); } }", config, 1);
    expectTruthy("truthy-condition reports a local with an array initializer",
                 "fn f(): void { let xs = []; if (xs) { print(1); } }", config, 1);
    expectTruthy("truthy-condition stays silent on a bool parameter",
                 "fn f(b: bool): void { if (b) { print(1); } }", config, 0);
    expectTruthy("truthy-condition stays silent on an any parameter",
                 "fn f(x: any): void { if (x) { print(1); } }", config, 0);
    expectTruthy("truthy-condition stays silent on a nullable parameter",
                 "fn f(s: string?): void { if (s) { print(1); } }", config, 0);
    expectTruthy("truthy-condition stays silent on nil",
                 "fn f(): void { let x = nil; if (x) { print(1); } }", config, 0);
    expectTruthy("truthy-condition stays silent on a comparison",
                 "fn f(s: string): void { if (s == \"\") { print(1); } }", config, 0);
    expectTruthy("truthy-condition stays silent on an unknown call",
                 "fn f(): void { if (maybe()) { print(1); } }", config, 0);
    config.disabled.insert("truthy-condition");
    expectTruthy("truthy-condition can still be disabled", arrayCondition, config, 0);
  }

  // `fixable` is what `--fix` acts on: an unused declaration is removable only
  // when evaluating its initializer cannot be observed.
  const auto fixableOf = [](const std::string& source) {
    std::string parseError;
    const std::vector<oskelint::Diagnostic> diagnostics =
        oskelint::lint(source, "test.oskl", parseError);
    return !diagnostics.empty() && diagnostics.front().fixable;
  };
  check(fixableOf("fn f() { let unused = 1; }"), "a literal initializer is removable");
  check(fixableOf("fn f() { var unused; }"), "a declaration without an initializer is removable");
  check(fixableOf("fn f() { let unused = [1, {a: 2}]; }"), "an aggregate of literals is removable");
  check(fixableOf("fn f() { let unused = () => 1; }"), "a lambda is removable");
  check(!fixableOf("fn f() { let unused = g(); }"), "a call is not removable");
  check(!fixableOf("fn f() { let unused = xs[0]; }"), "an index is not removable");
  check(fixableOf("fn f() { var never = 1; print(never); }"), "var-never-reassigned is fixable");

  // A program the compiler rejects is not a lint question: the parse error is
  // reported through `parseError` and no diagnostics are produced, so the tool
  // never disagrees with `oskel` about whether a program is valid.
  {
    std::string parseError;
    const std::vector<oskelint::Diagnostic> diagnostics =
        oskelint::lint("var x = ;", "test.oskl", parseError);
    check(!parseError.empty(), "a syntax error sets parseError");
    check(diagnostics.empty(), "a syntax error produces no diagnostics");
  }

  if (g_failures != 0) {
    std::printf("%d test(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all oskelint tests passed\n");
  return 0;
}
