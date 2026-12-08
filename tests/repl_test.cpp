#include <cassert>
#include <cstdio>
#include <string>

#include "compiler.h"
#include "core/value.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "vm.h"

static int g_failures = 0;

static void check(bool condition, const std::string& what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_failures;
  } else {
    std::printf("ok: %s\n", what.c_str());
  }
}

static StmtPtr parseSource(const std::string& source) {
  Parser parser(lex(source), "<test>");
  return parser.parseProgram();
}

static Bytecode compileSource(const std::string& source) {
  // The entries in this suite predate the strict signature rule (BACKLOG item
  // 43); the default itself is covered by `compiler_test`.
  Compiler compiler;
  compiler.setStrictTypes(false);
  return compiler.compile(parseSource(source));
}

static Bytecode compileReplSource(const std::string& source) {
  // The entries in this suite predate the strict signature rule (BACKLOG item
  // 43); the default itself is covered by `compiler_test`.
  Compiler compiler;
  compiler.setStrictTypes(false);
  return compiler.compileRepl(parseSource(source));
}

// Simulates a REPL session: one compiler and one VM, several entries. Each
// entry is parsed and compiled with the same compiler, so the session state
// (immutability, types, structs, imports) carries from one entry to the next,
// exactly as in the real REPL. Returns the compiler so a test can inspect or
// clear the session.
struct ReplSession {
  Compiler compiler;
  VM vm;

  // The entries in this suite predate the strict signature rule (BACKLOG item
  // 43); the default itself is covered by `compiler_test`.
  ReplSession() { compiler.setStrictTypes(false); }

  // Parses and compiles one entry, then runs it. A compile error propagates.
  Value entry(const std::string& source) {
    Parser parser(lex(source), "<repl>");
    // The REPL hands the session's struct and class names to each entry's parser.
    parser.seedStructNames(compiler.structNames());
    parser.seedClassNames(compiler.classNames());
    parser.seedClassInfos(compiler.classInfos());
    Bytecode bytecode = compiler.compileRepl(parser.parseProgram());
    return vm.run(bytecode);
  }

  // Simulates `:load`: the file runs in the current session (it sees the
  // session's structs, types and imports) and merges its definitions into it.
  // `loader` resolves the file's own imports; the default resolves none.
  Value loadFile(const std::string& source,
                 Compiler::ImportLoader loader = Compiler::ImportLoader{}) {
    Parser parser(lex(source), "<load>");
    parser.seedStructNames(compiler.structNames());
    parser.seedClassNames(compiler.classNames());
    parser.seedClassInfos(compiler.classInfos());
    Bytecode bytecode = compiler.compileLoaded(parser.parseProgram(), std::move(loader), "<load>");
    return vm.run(bytecode);
  }

  long globalInt(const std::string& name) const {
    const Value* value = vm.findGlobal(name);
    return value != nullptr && value->isInt() ? static_cast<long>(value->asInt()) : -1;
  }

  // Reads an integer field of a map global (`Point { x: 3 }` lowers to a map).
  long fieldInt(const std::string& object, const std::string& field) const {
    const Value* value = vm.findGlobal(object);
    if (value == nullptr || !value->isMap()) return -1;
    for (const auto& entry : value->map().entries) {
      if (entry.first == field && entry.second.isInt()) {
        return static_cast<long>(entry.second.asInt());
      }
    }
    return -1;
  }
};

static void testSessionImmutabilityPersists() {
  // `let x` in one entry makes `x` immutable for every later entry: the REPL
  // behaves like one accumulating program, not a sequence of unrelated ones.
  ReplSession session;
  session.entry("let x = 1;");
  bool threw = false;
  try {
    session.entry("x = 2;");
  } catch (const CompileError&) {
    threw = true;
  }
  check(threw, "a `let` from an earlier entry is immutable in a later entry");
  check(session.globalInt("x") == 1, "the rejected assignment left `x` at 1");
}

static void testSessionTypePersists() {
  // A `var x: int` from an earlier entry keeps its type: assigning a string in
  // a later entry is a compile error, as it would be in a single file.
  ReplSession session;
  session.entry("var x: int = 1;");
  bool threw = false;
  try {
    session.entry("x = \"hola\";");
  } catch (const CompileError&) {
    threw = true;
  }
  check(threw, "a type annotation from an earlier entry is enforced later");
}

static void testSessionRedefinitionStillWorks() {
  // Redefining is how a REPL is used, so it stays allowed: the new binding
  // replaces the old one.
  ReplSession session;
  session.entry("let x = 1;");
  session.entry("let x = 2;");
  check(session.globalInt("x") == 2, "redefining a `let` in a later entry wins");
}

static void testSessionStructPersists() {
  // A `struct` declared in one entry must still be a usable literal and
  // annotation in a later entry, like in a single file.
  ReplSession session;
  session.entry("struct Point { x: int; y: int; }");
  session.entry("let p = Point { x: 3, y: 4 };");
  check(session.fieldInt("p", "x") == 3,
        "a struct literal from an earlier entry resolves later");
  session.entry("let q: Point = Point { x: 7, y: 8 };");
  check(session.fieldInt("q", "y") == 8,
        "a struct annotation from an earlier entry resolves later");
}

static void testSessionClassPersists() {
  // A `class` declared in one entry must still be instantiable and usable as
  // an annotation in a later entry. A class desugars to a top-level
  // constructor `fn`, so the session keeps the name in `classNames_` and the
  // REPL seeds it, exactly like a struct name.
  ReplSession session;
  session.entry(
      "class Point {\n"
      "  x: int;\n"
      "  y: int;\n"
      "  fn init(x: int, y: int) { self.x = x; self.y = y; }\n"
      "  fn sum(): int { return self.x + self.y; }\n"
      "}\n");
  session.entry("let p: Point = Point(3, 4);");
  check(session.fieldInt("p", "x") == 3,
        "a class instance from an earlier entry resolves later");
  session.entry("var total = p.sum();");
  check(session.globalInt("total") == 7,
        "a class annotation from an earlier entry resolves later");
}

static void testClassFieldTypePersistsAcrossEntries() {
  // The field annotations travel with the class, so an entry that assigns a
  // wrong-typed value to a field is rejected even though the class was declared
  // in an earlier entry: the session keeps `classDefs_` alongside `classNames_`.
  ReplSession session;
  session.entry(
      "class Point {\n"
      "  x: int;\n"
      "  fn init() { self.x = 0; }\n"
      "}\n");
  bool rejected = false;
  try {
    session.entry("let p = Point();\np.x = \"not an int\";");
  } catch (const CompileError&) {
    rejected = true;
  }
  check(rejected, "a field type from an earlier entry is enforced in a later one");
  // A correct write in the later entry still goes through.
  session.entry("let q = Point();\nq.x = 5;");
  check(session.fieldInt("q", "x") == 5,
        "a correctly typed field write in a later entry still compiles");
}

static void testSessionClassInheritancePersists() {
  // A class from an earlier entry is a valid parent later: the session keeps
  // the effective shape so `extends` and `super` see the inherited fields and
  // methods, while the generated builders remain globals.
  ReplSession session;
  session.entry(
      "class Animal {\n"
      "  name: string;\n"
      "  fn init(name: string) { self.name = name; }\n"
      "  fn speak(): string { return \"...\"; }\n"
      "  fn describe(): string { return self.name + \":\" + self.speak(); }\n"
      "}\n");
  session.entry(
      "class Dog extends Animal {\n"
      "  fn speak(): string { return \"woof\"; }\n"
      "}\n");
  session.entry(
      "class Puppy extends Dog {\n"
      "  fn speak(): string { return \"yip\"; }\n"
      "  fn parentSpeak(): string { return super.speak(); }\n"
      "}\n");
  session.entry("let d: Animal = Puppy(\"Rex\");");
  session.entry("var text = d.describe();");
  const Value* text = session.vm.findGlobal("text");
  check(text != nullptr && text->isStr() && text->asStr() == "Rex:yip",
        "a class from an earlier entry can be extended with super");
  session.entry("var parentText = Puppy(\"Rex\").parentSpeak();");
  const Value* parentText = session.vm.findGlobal("parentText");
  check(parentText != nullptr && parentText->isStr() && parentText->asStr() == "woof",
        "super reads the parent method table across entries");
}

static void testFailedEntryDoesNotPoisonSession() {
  // A definition is committed only when its entry compiles. An entry that
  // imports a module and then fails must not leave that import marked as bound,
  // or the next entry would reference a module whose body never ran.
  ReplSession session;
  session.compiler.setImportLoader(
      [](const std::string& path, int line, int col) -> Compiler::ImportedSource {
        if (path == "sess.mod") {
          return {Parser(lex("fn answer() { return 42; }\n"), "<mod>").parseProgram(), true};
        }
        throw CompileError{"module '" + path + "' not found", line, col};
      });
  bool threw = false;
  try {
    session.entry("import sess.mod; let bad: int = \"hola\";");
  } catch (const CompileError&) {
    threw = true;
  }
  check(threw, "the failing entry is reported");
  // The failed entry left nothing behind: importing again works and the module
  // is reachable.
  session.entry("import sess.mod;");
  session.entry("let got = sess.mod.answer();");
  check(session.globalInt("got") == 42,
        "an import from a failed entry can be imported again cleanly");
}

static void testSessionIsPerCompiler() {
  // The session state belongs to one compiler. A fresh one starts clean, which
  // is what makes a standalone file independent of the REPL.
  ReplSession session;
  session.entry("let x = 1;");
  Compiler fresh;
  bool threw = false;
  try {
    Parser parser(lex("x = 2;"), "<fresh>");
    fresh.compileRepl(parser.parseProgram());
  } catch (const CompileError&) {
    threw = true;
  }
  check(!threw, "a fresh compiler does not inherit another session's bindings");
}

static void testClearSessionForgets() {
  // `:clear` drops the session state with the globals: the name is unknown
  // again, so it can be rebound freely.
  ReplSession session;
  session.entry("let x = 1;");
  session.compiler.clearSession();
  session.vm.clearGlobals();
  bool threw = false;
  try {
    session.entry("let x = 2;");
  } catch (const CompileError&) {
    threw = true;
  }
  check(!threw, "after clearSession a name can be redeclared as a mutable binding");
  check(session.globalInt("x") == 2, "the new binding after clearSession takes effect");
}

static void testLoadMergesSessionState() {
  // `:load` runs a file *in the current session*: the file sees the session's
  // definitions and merges its own into it. A `let` it declares stays
  // immutable for later entries, as in a single file.
  ReplSession session;
  session.loadFile("let z = 10;");
  check(session.globalInt("z") == 10, "a loaded file defines a global");
  bool threw = false;
  try {
    session.entry("z = 20;");
  } catch (const CompileError&) {
    threw = true;
  }
  check(threw, "a `let` from a loaded file is immutable in a later entry");
  check(session.globalInt("z") == 10, "the rejected assignment left `z` at 10");
}

static void testLoadSeesSessionTypes() {
  // The file sees the session's type annotations, and its own merge back.
  ReplSession session;
  session.entry("var n: int = 1;");
  bool threw = false;
  try {
    session.loadFile("n = \"hola\";");
  } catch (const CompileError&) {
    threw = true;
  }
  check(threw, "a loaded file is checked against the session's types");
}

static void testLoadSeesSessionStructs() {
  // A struct declared by an earlier entry is usable as a literal in the file,
  // and a struct declared by the file is usable by a later entry.
  ReplSession session;
  session.entry("struct Point { x: int; y: int; }");
  session.loadFile("let p = Point { x: 3, y: 4 };");
  check(session.fieldInt("p", "y") == 4, "a loaded file sees the session's structs");
  session.loadFile("struct Vec { x: int; y: int; }");
  session.entry("let v = Vec { x: 1, y: 2 };");
  check(session.fieldInt("v", "x") == 1, "a struct from a loaded file reaches later entries");
}

static void testLoadSeesSessionClasses() {
  // A class declared by an earlier entry is instantiable in the file, and a
  // class declared by the file is instantiable by a later entry.
  ReplSession session;
  session.entry("class Point { x: int; fn init(x: int) { self.x = x; } }");
  session.loadFile("let p = Point(3);");
  check(session.fieldInt("p", "x") == 3, "a loaded file sees the session's classes");
  session.loadFile("class Vec { x: int; fn init(x: int) { self.x = x; } }");
  session.entry("let v: Vec = Vec(1);");
  check(session.fieldInt("v", "x") == 1, "a class from a loaded file reaches later entries");
}

static void testLoadSharesModuleCache() {
  // A module imported by a loaded file is compiled once; a later entry that
  // imports it reuses the same body instead of running it again.
  ReplSession session;
  auto loader = [](const std::string& path, int line, int col) -> Compiler::ImportedSource {
    if (path == "load.mod") {
      return {Parser(lex("runs = runs + 1;\nfn bump() { return runs; }\n"), "<mod>").parseProgram(),
              true};
    }
    throw CompileError{"module '" + path + "' not found", line, col};
  };
  session.entry("var runs = 0;");
  session.loadFile("import load.mod;", loader);
  check(session.globalInt("runs") == 1, "a loaded file imports a module once");
  session.entry("import load.mod;");
  check(session.globalInt("runs") == 1, "a later entry reuses the module body, not re-runs it");
}

static void testFailedLoadDoesNotPoisonSession() {
  // A file that fails to compile leaves the session untouched, exactly like a
  // failed REPL entry: the definitions it started are not committed.
  ReplSession session;
  session.entry("let x = 1;");
  bool threw = false;
  try {
    session.loadFile("let y: int = \"hola\";");
  } catch (const CompileError&) {
    threw = true;
  }
  check(threw, "the failing file is reported");
  // `y` was not committed, so a later entry can declare it freely.
  session.entry("let y = 2;");
  check(session.globalInt("y") == 2, "a failed load commits nothing");
}

static void testLoadPreservesGlobals() {
  VM vm;
  // Simular el estado previo del REPL: `let x = 42` ya ejecutado.
  vm.defineGlobal("x", Value(42), false);

  // Simular `:load` con un script que define `y`.
  vm.run(compileSource("let y = 10;"));

  // `x` debe seguir existiendo después del `:load`.
  const Value* x = vm.findGlobal("x");
  const Value* y = vm.findGlobal("y");
  check(x != nullptr, ":load preserves existing global 'x'");
  check(x != nullptr && x->isInt() && x->asInt() == 42,
        ":load preserves the value of 'x' (42)");
  check(y != nullptr, ":load defines new global 'y'");
  check(y != nullptr && y->isInt() && y->asInt() == 10,
        ":load defines 'y' with value 10");
}

static void testClearForgetsGlobals() {
  VM vm;
  vm.run(compileSource("let z = 7;"));
  check(vm.findGlobal("z") != nullptr, "script defines global 'z'");

  // `:clear` must forget every user definition while keeping the VM usable.
  vm.clearGlobals();
  check(vm.findGlobal("z") == nullptr, "clearGlobals() forgets 'z'");
}

static void testSwitchReplChunk() {
  // A `switch` entered at the REPL is compiled with `compileRepl`; the
  // appended ';' the REPL uses to complete a program must not break the switch
  // body, so `parseSwitch` skips stray semicolons between clauses.
  VM vm;
  vm.run(compileReplSource(
      "var result = \"\";\n"
      "switch (2) {\n"
      "  case 1: { result = \"one\"; }\n"
      "  case 2: { result = \"two\"; }\n"
      "  default: { result = \"other\"; }\n"
      "}\n"
      ";\n"));
  const Value* result = vm.findGlobal("result");
  check(result != nullptr && result->isStr() && result->asStr() == "two",
        "switch at the REPL runs the matching case");
}

static void testDeferReplChunk() {
  // A function with a `defer` entered at the REPL is compiled with
  // `compileRepl`. The deferred block must run at the function's exit, and the
  // ';' the REPL appends after the trailing '}' must not disturb it.
  VM vm;
  vm.run(compileReplSource(
      "fn f() {\n"
      "  var trail = [];\n"
      "  defer { trail.push(\"cleanup\"); }\n"
      "  trail.push(\"body\");\n"
      "  return trail;\n"
      "}\n"
      "var result = f();\n"
      ";\n"));
  const Value* result = vm.findGlobal("result");
  check(result != nullptr, "defer at the REPL defines 'result'");
  check(result != nullptr && result->isArray() && result->arr().items.size() == 2,
        "defer at the REPL runs the deferred block after the body");
}

static void testCommentOnlyEntry() {
  // A comment-only or blank entry compiles to a bare HALT: it returns nil and
  // must leave the session untouched, so an accidental empty line in the REPL
  // never drops earlier bindings.
  ReplSession session;
  session.entry("let x = 7;");
  check(session.entry("// nothing to do here").isNil(),
        "a comment-only entry returns nil");
  check(session.entry("").isNil(), "an empty entry returns nil");
  check(session.globalInt("x") == 7, "the session survives a comment-only entry");
}

int main() {
  testLoadPreservesGlobals();
  testClearForgetsGlobals();
  testSwitchReplChunk();
  testDeferReplChunk();
  testSessionImmutabilityPersists();
  testCommentOnlyEntry();
  testSessionTypePersists();
  testSessionRedefinitionStillWorks();
  testSessionStructPersists();
  testSessionClassPersists();
  testClassFieldTypePersistsAcrossEntries();
  testSessionClassInheritancePersists();
  testFailedEntryDoesNotPoisonSession();
  testSessionIsPerCompiler();
  testClearSessionForgets();
  testLoadMergesSessionState();
  testLoadSeesSessionTypes();
  testLoadSeesSessionStructs();
  testLoadSeesSessionClasses();
  testLoadSharesModuleCache();
  testFailedLoadDoesNotPoisonSession();
  if (g_failures != 0) {
    std::printf("%d test(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all repl tests passed\n");
  return 0;
}
