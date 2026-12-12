// Tests for the AST -> bytecode compiler (PHASE 2-5).
// Uses no external framework: only assert and a failure counter.

// Release builds define NDEBUG, which would compile every assert() out and
// leave the suite green without testing anything.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "compiler.h"
#include "frontend/diagnostic.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "platform.h"

namespace {

Bytecode compileSource(const std::string& source) {
  auto tokens = lex(source);
  Parser parser(std::move(tokens), "<compiler-test>");
  auto program = parser.parseProgram();
  // Most snippets in this file predate the strict rule and test something else,
  // so the shared helper compiles them the old way; `compileSourceStrict` and
  // `testStrictIsTheDefault` cover the rule itself.
  Compiler compiler;
  compiler.setStrictTypes(false);
  return compiler.compile(program);
}

// Finds a proto by name anywhere in the tree (children are nested), so a test
// can assert on a function's or a method's compiled form without knowing the
// exact child index.
const Bytecode* findProto(const Bytecode& root, const std::string& name) {
  if (root.name == name) return &root;
  for (const std::shared_ptr<Bytecode>& child : root.children) {
    if (child) {
      const Bytecode* found = findProto(*child, name);
      if (found != nullptr) return found;
    }
  }
  return nullptr;
}

// Strict mode is opt-in (`setStrictTypes`), so a helper of its own keeps the
// default-mode tests untouched.
Bytecode compileSourceStrict(const std::string& source) {
  auto tokens = lex(source);
  Parser parser(std::move(tokens), "<compiler-test>");
  auto program = parser.parseProgram();
  Compiler compiler;
  compiler.setStrictTypes(true);
  return compiler.compile(program);
}

void expectStrictErrorContaining(const std::string& source, const char* needle, const char* what) {
  try {
    compileSourceStrict(source);
  } catch (const CompileError& error) {
    if (error.message.find(needle) != std::string::npos) return;
    std::fprintf(stderr, "expected %s in the strict-mode error for %s, got: %s\n", needle, what,
                 error.message.c_str());
    std::exit(1);
  }
  std::fprintf(stderr, "expected a strict-mode CompileError for %s\n", what);
  std::exit(1);
}

void expectCompileError(const std::string& source, const char* what) {
  try {
    compileSource(source);
  } catch (const CompileError&) {
    return;
  }
  std::fprintf(stderr, "expected CompileError for %s\n", what);
  std::exit(1);
}
// Like `expectCompileError`, but the message must also contain `needle`. The
// assignment rule is written twice (a union probe and the plain path), so a
// message pin keeps the two from drifting apart while they are unified.
void expectCompileErrorContaining(const std::string& source, const char* needle, const char* what) {
  try {
    compileSource(source);
  } catch (const CompileError& error) {
    if (error.message.find(needle) != std::string::npos) return;
    std::fprintf(stderr, "expected %s in the error for %s, got: %s\n", needle, what,
                 error.message.c_str());
    std::exit(1);
  }
  std::fprintf(stderr, "expected CompileError for %s\n", what);
  std::exit(1);
}

void expectCompilesStrict(const std::string& source) {
  try {
    compileSourceStrict(source);
  } catch (const CompileError& error) {
    std::fprintf(stderr, "expected strict mode to accept %s, got: %s\n", source.c_str(),
                 error.message.c_str());
    std::exit(1);
  }
}

void expectCompiles(const std::string& source) {
  try {
    compileSource(source);
  } catch (const CompileError& error) {
    std::fprintf(stderr, "unexpected CompileError for \"%s\": %s\n", source.c_str(),
                 error.message.c_str());
    std::exit(1);
  }
}

// Compiles `source` and returns the warnings the compiler collected, so a test
// can assert on a non-fatal diagnostic (PHASE 6.7.5) without running the VM.
std::vector<Warning> compileWarnings(const std::string& source) {
  auto tokens = lex(source);
  Parser parser(std::move(tokens), "<compiler-test>");
  auto program = parser.parseProgram();
  Compiler compiler;
  // The snippets predate the strict rule; the rule itself has its own tests.
  compiler.setStrictTypes(false);
  compiler.compile(program);
  return compiler.warnings();
}

// Parses `source` and returns the parser's fold-time warnings (const overflow).
std::vector<Warning> parseWarnings(const std::string& source) {
  auto tokens = lex(source);
  Parser parser(std::move(tokens), "<compiler-test>");
  parser.parseProgram();
  return parser.warnings();
}

void testArithmeticAndPrint() {
  Bytecode bc = compileSource("let x = 1 + 2;\nprint(x);\n");

  // 0 LOADK 0, 1 LOADK 1, 2 ADD 0, 3 SETGLOBAL 0,
  // 4 GETGLOBAL "print", 5 GETGLOBAL "x", 6 CALL 0, 7 HALT
  assert(bc.code.size() == 8);

  assert(bc.code[0].op == OpCode::LOADK);
  assert(bc.code[0].a == 0 && bc.code[0].b == 0);
  assert(bc.code[1].op == OpCode::LOADK);
  assert(bc.code[1].a == 1 && bc.code[1].b == 1);
  assert(bc.code[2].op == OpCode::ADD);
  assert(bc.code[2].a == 0 && bc.code[2].b == 0 && bc.code[2].c == 1);
  assert(bc.code[3].op == OpCode::SETGLOBAL);
  assert(bc.code[3].a == 0 && bc.code[3].b == 2);
  assert(bc.code[4].op == OpCode::GETGLOBAL);
  assert(bc.code[4].a == 0 && bc.code[4].b == 3);  // "print"
  assert(bc.code[5].op == OpCode::GETGLOBAL);
  assert(bc.code[5].a == 1 && bc.code[5].b == 2);  // "x"
  assert(bc.code[6].op == OpCode::CALL);
  assert(bc.code[6].a == 0 && bc.code[6].b == 1);
  assert(bc.code[7].op == OpCode::HALT);

  assert(bc.constants.size() == 4);
  assert(bc.constants[0].isInt() && bc.constants[0].asInt() == 1);
  assert(bc.constants[1].isInt() && bc.constants[1].asInt() == 2);
  assert(bc.constants[2].isStr() && bc.constants[2].asStr() == "x");
  assert(bc.constants[3].isStr() && bc.constants[3].asStr() == "print");
  assert(bc.numRegisters == 2);
}

void testNumericConstantTypes() {
  Bytecode bc = compileSource("let a = 1;\nlet b = 1.0;\n");

  // int and double must not be merged in the constant pool. Global names share
  // the pool, so the layout is 1, "a", 1.0, "b".
  assert(bc.constants.size() == 4);
  assert(bc.constants[0].isInt() && bc.constants[0].asInt() == 1);
  assert(bc.constants[2].isDouble() && bc.constants[2].asDouble() == 1.0);
}

void testLeftAssociativePrecedence() {
  Bytecode bc = compileSource("print(1 + 2 * 3);\n");
  // GETGLOBAL "print", LOADK 1, LOADK 2, LOADK 3, MUL, ADD, CALL 0, 1, HALT
  assert(bc.code.size() == 8);
  assert(bc.code[0].op == OpCode::GETGLOBAL);  // "print"
  assert(bc.code[1].op == OpCode::LOADK);
  assert(bc.code[2].op == OpCode::LOADK);
  assert(bc.code[3].op == OpCode::LOADK);
  assert(bc.code[4].op == OpCode::MUL);
  assert(bc.code[5].op == OpCode::ADD);
  assert(bc.code[6].op == OpCode::CALL);
  assert(bc.code[6].a == 0 && bc.code[6].b == 1);
  assert(bc.code[7].op == OpCode::HALT);
  assert(bc.numRegisters == 4);
}

void testStringConstant() {
  Bytecode bc = compileSource("let greeting = \"hi\";\n");

  assert(bc.code.size() == 3);
  assert(bc.code[0].op == OpCode::LOADK);
  assert(bc.code[0].a == 0 && bc.code[0].b == 0);
  assert(bc.code[1].op == OpCode::SETGLOBAL);
  assert(bc.code[1].a == 0 && bc.code[1].b == 1);
  assert(bc.code[2].op == OpCode::HALT);

  // Strings and global names share the same tagged pool.
  assert(bc.constants.size() == 2);
  assert(bc.constants[0].isStr() && bc.constants[0].asStr() == "hi");
  assert(bc.constants[1].isStr() && bc.constants[1].asStr() == "greeting");
  assert(bc.numRegisters == 1);
}

void testNewlineNormalization() {
  // CRLF and lone CR are folded to LF before lexing, so string literals and
  // line numbers are identical on every platform.
  auto crlf = lex("\"a\r\nb\"");
  assert(crlf.size() == 2);
  assert(crlf[0].parts.size() == 1 && crlf[0].parts[0].text == "a\nb");

  auto cr = lex("\"a\rb\"");
  assert(cr[0].parts.size() == 1 && cr[0].parts[0].text == "a\nb");

  auto lines = lex("a\r\nb");
  assert(lines.size() == 3);
  assert(lines[0].line == 1 && lines[1].line == 2);
}

// Normalising the source before lexing must not move a token. `\r` sits at the
// end of a line, so folding `\r\n` to `\n` cannot change a column *within*
// that line, and a lone `\r` is a line break in the lexer and in
// `lineText` alike -- the two agree, which is what a diagnostic needs
// (BACKLOG §11 item 1).
void testNewlineNormalizationKeepsPositions() {
  const std::string lf = "let a = 1;\nlet b = ;\n";
  const std::string crlf = "let a = 1;\r\nlet b = ;\r\n";
  const std::string cr = "let a = 1;\rlet b = ;\r";

  const auto positions = [](const std::string& source) {
    std::vector<std::pair<int, int>> result;
    for (const Token& token : lex(source)) {
      result.push_back({token.line, token.col});
    }
    return result;
  };

  const auto expected = positions(lf);
  assert(positions(crlf) == expected);
  assert(positions(cr) == expected);
}

void testBoolAndNilLiterals() {
  Bytecode bc = compileSource("let a = true;\nlet b = false;\nlet c = nil;\n");

  assert(bc.code.size() == 7);
  assert(bc.code[0].op == OpCode::LOADK);
  assert(bc.code[2].op == OpCode::LOADK);
  assert(bc.code[4].op == OpCode::LOADK);
  assert(bc.code[6].op == OpCode::HALT);

  // All literals share the tagged pool with global names, in source order:
  // true, "a", false, "b", nil, "c".
  assert(bc.constants.size() == 6);
  assert(bc.constants[0].isBool() && bc.constants[0].asBool());
  assert(bc.constants[2].isBool() && !bc.constants[2].asBool());
  assert(bc.constants[4].isNil());
}

void testVarWithoutInitializer() {
  Bytecode bc = compileSource("var x;\n");

  // `var x;` must load an explicit nil constant, not leave the register
  // undefined.
  assert(bc.code.size() == 3);
  assert(bc.code[0].op == OpCode::LOADK);
  assert(bc.code[0].a == 0);
  assert(bc.code[1].op == OpCode::SETGLOBAL);
  assert(bc.code[2].op == OpCode::HALT);
  assert(bc.constants.size() == 2 && bc.constants[0].isNil());
}

void testModuloAndPower() {
  Bytecode bc = compileSource("let a = 5 % 2;\nlet b = 2 ** 8;\n");

  // Each `let` uses LOADK, LOADK, operator and SETGLOBAL.
  assert(bc.code.size() == 9);
  assert(bc.code[2].op == OpCode::MOD);
  assert(bc.code[6].op == OpCode::POW);
}

void testComparisons() {
  Bytecode bc = compileSource(
      "let a = 1 == 2;\n"
      "let b = 1 != 2;\n"
      "let c = 1 < 2;\n"
      "let d = 1 <= 2;\n"
      "let e = 1 > 2;\n"
      "let f = 1 >= 2;\n");

  // Each comparison takes 4 instructions: LOADK, LOADK, op, SETGLOBAL.
  assert(bc.code[2].op == OpCode::EQ);
  assert(bc.code[6].op == OpCode::NEQ);
  assert(bc.code[10].op == OpCode::LT);
  assert(bc.code[14].op == OpCode::LTE);
  assert(bc.code[18].op == OpCode::GT);
  assert(bc.code[22].op == OpCode::GTE);
}

void testUnaryOperators() {
  Bytecode neg = compileSource("let y = -5;\n");
  assert(neg.code.size() == 4);
  assert(neg.code[0].op == OpCode::LOADK);
  assert(neg.code[1].op == OpCode::UNOP);
  assert(neg.code[1].a == 0 && neg.code[1].b == 0);
  assert(neg.code[1].c == static_cast<int>(UnaryOp::Negate));

  Bytecode notBc = compileSource("let y = !1;\n");
  assert(notBc.code.size() == 4);
  assert(notBc.code[1].op == OpCode::UNOP);
  assert(notBc.code[1].c == static_cast<int>(UnaryOp::Not));

  // `+x` emits no instruction.
  Bytecode plus = compileSource("let y = +5;\n");
  assert(plus.code.size() == 3);
  assert(plus.code[0].op == OpCode::LOADK);
  assert(plus.code[1].op == OpCode::SETGLOBAL);
}

void testCompoundAssignment() {
  Bytecode bc = compileSource("var x = 1;\nx += 2;\n");

  // LOADK, SETGLOBAL, GETGLOBAL, LOADK, ADD, SETGLOBAL, HALT
  assert(bc.code.size() == 7);
  assert(bc.code[2].op == OpCode::GETGLOBAL);
  assert(bc.code[2].a == 0 && bc.code[2].b == 1);
  assert(bc.code[3].op == OpCode::LOADK);
  assert(bc.code[4].op == OpCode::ADD);
  assert(bc.code[4].a == 0 && bc.code[4].b == 0 && bc.code[4].c == 1);
  assert(bc.code[5].op == OpCode::SETGLOBAL);
  assert(bc.code[5].a == 0 && bc.code[5].b == 1);
  assert(bc.code[6].op == OpCode::HALT);
}

void testCompoundBitwiseAssignment() {
  // `x op= v` for the bitwise operators lowers to the existing BAND/BOR/BXOR/
  // SHL/SHR opcodes, so the bytecode is exactly `x = x op v`: GETGLOBAL,
  // LOADK, op, SETGLOBAL. No new opcode (the budget stays 39/40).
  struct Case {
    const char* source;
    OpCode expected;
  };
  const Case cases[] = {
      {"var x = 6;\nx &= 3;\n", OpCode::BAND},
      {"var x = 6;\nx |= 3;\n", OpCode::BOR},
      {"var x = 6;\nx ^= 3;\n", OpCode::BXOR},
      {"var x = 6;\nx <<= 3;\n", OpCode::SHL},
      {"var x = 6;\nx >>= 3;\n", OpCode::SHR},
  };
  for (const Case& testCase : cases) {
    Bytecode bc = compileSource(testCase.source);
    // LOADK, SETGLOBAL, GETGLOBAL, LOADK, op, SETGLOBAL, HALT
    assert(bc.code.size() == 7);
    assert(bc.code[2].op == OpCode::GETGLOBAL);
    assert(bc.code[3].op == OpCode::LOADK);
    assert(bc.code[4].op == testCase.expected);
    assert(bc.code[4].a == 0 && bc.code[4].b == 0 && bc.code[4].c == 1);
    assert(bc.code[5].op == OpCode::SETGLOBAL);
    assert(bc.code[6].op == OpCode::HALT);
  }

  // A compound bitwise assignment to an immutable binding is rejected, like
  // every other compound form.
  expectCompileError("let x = 1;\nx &= 2;\n", "immutable compound bitwise assignment");
  expectCompileError("{ let x = 1; x <<= 2; }\n",
                     "local immutable compound bitwise assignment");
}

void testLetReassignment() {
  expectCompileError("let x = 10;\nx = 20;\n", "immutable reassignment");
  expectCompileError("let x = 10;\nx += 1;\n", "immutable compound assignment");

  // Redeclaring with `var` lifts the restriction.
  Bytecode bc = compileSource("let x = 10;\nvar x = 20;\nx = 30;\n");
  assert(!bc.code.empty());
}

void testAssignment() {
  Bytecode bc = compileSource("x = 5;\n");

  assert(bc.code.size() == 3);
  assert(bc.code[0].op == OpCode::LOADK);
  assert(bc.code[1].op == OpCode::SETGLOBAL);
  assert(bc.code[1].a == 0 && bc.code[1].b == 1);
  assert(bc.code[2].op == OpCode::HALT);
  assert(bc.numRegisters == 1);
}

// The assignment rule has two entry points: the plain path and the union
// probe, which calls `assignError` per member instead of aborting on the first
// miss. They are duplicated today (BACKLOG §3 item 1), so the messages are
// pinned here: a union that fails must report the same diagnostic a plain
// assignment would, and the two nullable hints must not drift apart.
void testAssignmentErrorsAreSpecific() {
  // Plain target: the hint names the target type.
  expectCompileErrorContaining("let x: int? = nil;\nlet y: int = x;\n",
                               "a nullable value is not allowed here (use 'int?')",
                               "a nullable value into a plain int");
  expectCompileErrorContaining("let x: int = nil;\n", "cannot assign 'nil' to 'int'",
                               "nil into a plain int");
  expectCompileErrorContaining("let s: string = nil;\n",
                               "a nullable value is not allowed here (use 'string?')",
                               "nil into a plain string");

  // Union target: the hint cannot name one alternative, so it offers both
  // spellings.
  expectCompileErrorContaining("let x: int? = nil;\nlet y: int|string = x;\n",
                               "a nullable value is not allowed here (add '| nil' or '?')",
                               "a nullable value into a non-nullable union");
  expectCompileErrorContaining("let x: int|string = nil;\n",
                               "a nullable value is not allowed here (add '| nil' or '?')",
                               "nil into a non-nullable union");

  // A union whose members all miss reports the union as a whole: naming one
  // member ('string') points at a type the caller never wrote at that site.
  expectCompileErrorContaining("let u: int|string = 1;\nlet v: int = u;\n",
                               "cannot assign 'int | string' to 'int'", "a union into an int");

  // The nullable union and the union-to-union cases are allowed.
  expectCompiles("let x: int|string|nil = nil;\nprint(x);\n");
  expectCompiles("let u: int|string = 1;\nlet v: int|string = u;\nprint(v);\n");
  expectCompiles("let x: int|string = 1;\nlet y: int|string|nil = x;\nprint(y);\n");
}

void testConstantDeduplication() {
  Bytecode bc = compileSource("print(1 + 1);\n");

  // The compiler resolves the callee (`"print"`) before the argument (1), so
  // the pool order is ["print", 1]. The two `1` literals deduplicate to one
  // entry.
  assert(bc.constants.size() == 2);
  assert(bc.constants[0].isStr() && bc.constants[0].asStr() == "print");
  assert(bc.constants[1].isInt() && bc.constants[1].asInt() == 1);
}

// --------------------------------------------------------- PHASE 5: control

void testIfElseJumps() {
  Bytecode bc = compileSource("if (true) { print(1); } else { print(2); }\n");

  assert(bc.code.size() == 10);
  assert(bc.code[0].op == OpCode::LOADK);
  assert(bc.code[1].op == OpCode::JMP_IF_FALSE);
  assert(bc.code[1].a == 0 && bc.code[1].jump == 6);  // <-- 6, no 7
  assert(bc.code[2].op == OpCode::GETGLOBAL);  // "print"
  assert(bc.code[3].op == OpCode::LOADK);
  assert(bc.code[4].op == OpCode::CALL);
  assert(bc.code[4].a == 0 && bc.code[4].b == 1);
  assert(bc.code[5].op == OpCode::JMP);
  assert(bc.code[5].jump == 9);  // <-- 9, no 11
  assert(bc.code[6].op == OpCode::GETGLOBAL);  // "print"
  assert(bc.code[7].op == OpCode::LOADK);
  assert(bc.code[8].op == OpCode::CALL);
  assert(bc.code[8].a == 0 && bc.code[8].b == 1);
  assert(bc.code[9].op == OpCode::HALT);
  assert(bc.numLocals == 0);
}

void testIfWithoutElse() {
  Bytecode bc = compileSource("if (false) { print(1); }\n");

  // LOADK false, JMP_IF_FALSE, GETGLOBAL "print", LOADK 1, CALL 0, 1, HALT
  assert(bc.code.size() == 6);
  assert(bc.code[1].op == OpCode::JMP_IF_FALSE);
  assert(bc.code[1].jump == 5);  // to HALT
  assert(bc.code[5].op == OpCode::HALT);
}

void testWhileBackpatch() {
  Bytecode bc = compileSource("while (false) { print(1); }\n");

  // ARENA_MARK, DECLLOCAL (the mark's slot), LOADK false, JMP_IF_FALSE,
  // GETGLOBAL "print", LOADK 1, CALL 0, 1, GETLOCAL, ARENA_RELEASE, JMP,
  // GETLOCAL, ARENA_RELEASE, HALT.
  //
  // The pair is the implicit arena scope (PHASE 14.1): the compiler wraps a
  // loop whose iteration keeps its allocations to itself, and the release runs
  // at the back edge *and* once after the loop, so a `break` -- or the final
  // condition's own temporaries -- is handed back too.
  assert(bc.code.size() == 13);
  assert(bc.code[0].op == OpCode::ARENA_MARK);
  assert(bc.code[1].op == OpCode::DECLLOCAL);  // the mark's local
  assert(bc.code[2].op == OpCode::LOADK);
  assert(bc.code[3].op == OpCode::JMP_IF_FALSE);
  assert(bc.code[3].jump == 10);               // leaves the loop
  assert(bc.code[4].op == OpCode::GETGLOBAL);  // "print"
  assert(bc.code[5].op == OpCode::LOADK);
  assert(bc.code[6].op == OpCode::CALL);
  assert(bc.code[7].op == OpCode::GETLOCAL);  // the mark back
  assert(bc.code[8].op == OpCode::ARENA_RELEASE);
  assert(bc.code[9].op == OpCode::JMP);
  assert(bc.code[9].jump == 2);  // goes back to re-evaluate the condition
  assert(bc.code[10].op == OpCode::GETLOCAL);
  assert(bc.code[11].op == OpCode::ARENA_RELEASE);  // a `break`'s and the exit's
  assert(bc.code[12].op == OpCode::HALT);
  assert(bc.numLocals == 1);
}

void testForBackpatch() {
  Bytecode bc = compileSource("for (var i = 0; i < 3; i += 1) { print(i); }\n");

  // LOADK 0, DECLLOCAL (i), ARENA_MARK, DECLLOCAL (the mark), GETLOCAL, LOADK 3,
  // LT, JMP_IF_FALSE, GETGLOBAL "print", GETLOCAL, CALL 0, 1,
  // GETLOCAL (the mark), ARENA_RELEASE, GETLOCAL, LOADK 1, ADD, SETLOCAL, JMP,
  // GETLOCAL (the mark), ARENA_RELEASE, HALT
  assert(bc.code.size() == 21);
  assert(bc.code[1].op == OpCode::DECLLOCAL);
  assert(bc.code[1].a == 0 && bc.code[1].b == 0);
  // The mark opens after the initializer and closes at the step, so a
  // `continue` -- which jumps to the step -- runs the release too.
  assert(bc.code[2].op == OpCode::ARENA_MARK);
  assert(bc.code[3].op == OpCode::DECLLOCAL);
  assert(bc.code[3].b == 1);  // the mark's own slot, after `i`
  assert(bc.code[4].op == OpCode::GETLOCAL);
  assert(bc.code[6].op == OpCode::LT);
  assert(bc.code[7].op == OpCode::JMP_IF_FALSE);
  assert(bc.code[7].jump == 18);               // leaves to the exit release
  assert(bc.code[8].op == OpCode::GETGLOBAL);  // "print"
  assert(bc.code[9].op == OpCode::GETLOCAL);
  assert(bc.code[10].op == OpCode::CALL);
  assert(bc.code[11].op == OpCode::GETLOCAL);
  assert(bc.code[12].op == OpCode::ARENA_RELEASE);
  assert(bc.code[16].op == OpCode::SETLOCAL);
  assert(bc.code[16].b == 0);
  assert(bc.code[17].op == OpCode::JMP);
  assert(bc.code[17].jump == 4);  // goes back to the condition
  assert(bc.code[19].op == OpCode::ARENA_RELEASE);
  assert(bc.code[20].op == OpCode::HALT);

  // The `for` initializer is local, not global; the mark takes a second slot.
  assert(bc.numLocals == 2);
  assert(bc.numRegisters == 2);
}

void testScalarAssignmentLoopHasNoArenaScope() {
  // `arith`'s shape: both locals are int, so every expression in the body is
  // scalar and the loop allocates nothing. It must not pay for the implicit
  // arena pair -- one `oskel_arena_rewind` call per turn cost 14x on the
  // `arith` benchmark (175 ms against 12 ms for the same program). The pair
  // exists for garbage, and this loop makes none.
  Bytecode bc = compileSource(
      "fn arith(): int {\n"
      "  var s = 0;\n"
      "  var i = 0;\n"
      "  while (i < 20000000) {\n"
      "    s = s + i * 2;\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "print(arith());\n");
  const Bytecode* arith = findProto(bc, "arith");
  assert(arith != nullptr);
  for (const Instruction& in : arith->code) {
    assert(in.op != OpCode::ARENA_MARK);
    assert(in.op != OpCode::ARENA_RELEASE);
  }

  // A loop that builds a string still allocates, so the pair stays: the fix
  // must not turn the scope off for the loops it exists for. `str(i)` is a
  // builtin that keeps nothing, so the body is eligible, and its result is
  // not scalar, so the iteration has garbage to hand back.
  Bytecode str = compileSource(
      "fn width(n: int): int {\n"
      "  var total = 0;\n"
      "  var i = 0;\n"
      "  while (i < n) {\n"
      "    total = total + len(str(i));\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return total;\n"
      "}\n"
      "print(width(3));\n");
  const Bytecode* width = findProto(str, "width");
  assert(width != nullptr);
  bool sawMark = false;
  for (const Instruction& in : width->code) {
    if (in.op == OpCode::ARENA_MARK) sawMark = true;
  }
  assert(sawMark);
}

void testBreakAndContinueBackpatch() {
  // None of these bodies can allocate, so the implicit arena scope (PHASE 14.1)
  // is not emitted and the shape is the pre-14.1 one: the pair only pays for
  // itself where there is garbage to hand back.
  Bytecode brk = compileSource("while (true) { break; }\n");
  // LOADK, JMP_IF_FALSE, JMP (break), JMP (back), HALT
  assert(brk.code.size() == 5);
  assert(brk.code[2].op == OpCode::JMP && brk.code[2].jump == 4);
  assert(brk.code[3].op == OpCode::JMP && brk.code[3].jump == 0);

  Bytecode cont = compileSource("while (true) { continue; }\n");
  assert(cont.code.size() == 5);
  assert(cont.code[2].op == OpCode::JMP && cont.code[2].jump == 0);

  // In a `for`, `continue` jumps to the step, not to the condition.
  Bytecode forCont = compileSource("for (;;) { continue; }\n");
  // JMP (continue -> step), JMP (back), HALT
  assert(forCont.code.size() == 3);
  assert(forCont.code[0].op == OpCode::JMP && forCont.code[0].jump == 1);
  assert(forCont.code[1].op == OpCode::JMP && forCont.code[1].jump == 0);

  expectCompileError("break;\n", "break outside loop");
  expectCompileError("continue;\n", "continue outside loop");
}

void testDoWhileBackpatch() {
  Bytecode bc = compileSource("do { print(1); } while (false);\n");

  // Body first, then the condition: ARENA_MARK, DECLLOCAL, GETGLOBAL "print",
  // LOADK 1, CALL 0, 1, GETLOCAL, ARENA_RELEASE, LOADK false, JMP_IF_TRUE (back
  // to the body), GETLOCAL, ARENA_RELEASE, HALT.
  //
  // `print(1)` can allocate, so the implicit arena scope (PHASE 14.1) is here.
  assert(bc.code.size() == 12);
  assert(bc.code[0].op == OpCode::ARENA_MARK);
  assert(bc.code[1].op == OpCode::DECLLOCAL);  // the mark's local
  assert(bc.code[2].op == OpCode::GETGLOBAL);  // "print"
  assert(bc.code[3].op == OpCode::LOADK);
  assert(bc.code[4].op == OpCode::CALL);
  assert(bc.code[5].op == OpCode::GETLOCAL);
  assert(bc.code[6].op == OpCode::ARENA_RELEASE);  // the body's, before the test
  assert(bc.code[7].op == OpCode::LOADK);
  assert(bc.code[8].op == OpCode::JMP_IF_TRUE);
  assert(bc.code[8].jump == 2);  // loops back to the top of the body
  assert(bc.code[9].op == OpCode::GETLOCAL);
  assert(bc.code[10].op == OpCode::ARENA_RELEASE);
  assert(bc.code[11].op == OpCode::HALT);
  // The loop is a post-test one: nothing jumps past the body before it runs
  // once, and the body really is the first thing after the mark.
  for (const Instruction& ins : bc.code) assert(ins.op != OpCode::JMP_IF_FALSE);

  // `continue` and `break` with an empty body allocate nothing, so neither
  // carries the pair and both keep the pre-14.1 shape.

  // `continue` jumps to the condition, not to the top of the body.
  Bytecode cont = compileSource("do { continue; } while (false);\n");
  // JMP (continue -> condition), LOADK false, JMP_IF_TRUE, HALT
  assert(cont.code.size() == 4);
  assert(cont.code[0].op == OpCode::JMP && cont.code[0].jump == 1);
  assert(cont.code[1].op == OpCode::LOADK);
  assert(cont.code[2].op == OpCode::JMP_IF_TRUE && cont.code[2].jump == 0);

  // `break` leaves the loop.
  Bytecode brk = compileSource("do { break; } while (true);\n");
  // JMP (break -> after), LOADK true, JMP_IF_TRUE (back), HALT
  assert(brk.code.size() == 4);
  assert(brk.code[0].op == OpCode::JMP && brk.code[0].jump == 3);
  assert(brk.code[2].op == OpCode::JMP_IF_TRUE && brk.code[2].jump == 0);

  // An empty body is a valid post-test loop, and `do`/`while` may appear
  // outside a function (unlike `defer`).
  expectCompiles("do { } while (false);\n");
}

void testBracelessBodies() {
  // A brace-less body compiles to the exact bytecode of the brace form: the
  // single statement is wrapped in a block, so nothing downstream changes.
  auto sameCode = [](const std::string& braced, const std::string& braceless) {
    Bytecode a = compileSource(braced);
    Bytecode b = compileSource(braceless);
    assert(a.code.size() == b.code.size());
    for (size_t i = 0; i < a.code.size(); ++i) {
      assert(a.code[i].op == b.code[i].op);
      assert(a.code[i].a == b.code[i].a);
      assert(a.code[i].b == b.code[i].b);
      assert(a.code[i].c == b.code[i].c);
      assert(a.code[i].jump == b.code[i].jump);
    }
  };

  sameCode("if (true) { print(1); }\n", "if (true) print(1);\n");
  sameCode("if (true) { print(1); } else { print(2); }\n",
           "if (true) print(1); else print(2);\n");
  sameCode("while (false) { print(1); }\n", "while (false) print(1);\n");
  sameCode("for (var i = 0; i < 3; i += 1) { print(i); }\n",
           "for (var i = 0; i < 3; i += 1) print(i);\n");
  sameCode("for i in 0..3 { print(i); }\n", "for i in 0..3 print(i);\n");

  // A brace-less `else if` chain still parses, and `else` binds to the nearest
  // `if` (C dangling-else semantics): the `else` belongs to the inner `if`.
  expectCompiles("if (true) if (false) print(1); else print(2);\n");
  // A brace-less body must still be a single, complete statement.
  expectCompileError("if (true) print(1) print(2);\n", "missing ';' in brace-less body");
}

void testSwitchBytecode() {
  // `switch (2) { case 1: {...} case 2: {...} }` compiles the subject once,
  // compares each label with EQ, jumps to the matching body and skips the rest.
  Bytecode bc = compileSource(
      "switch (2) {\n"
      "  case 1: { print(\"one\"); }\n"
      "  case 2: { print(\"two\"); }\n"
      "}\n");

  // LOADK (subject) is the first instruction; each case compares with EQ.
  assert(bc.code[0].op == OpCode::LOADK && bc.code[0].b == 0);
  size_t eqCount = 0;
  for (const Instruction& instruction : bc.code) {
    if (instruction.op == OpCode::EQ) ++eqCount;
  }
  assert(eqCount == 2);  // one comparison per literal label
  assert(bc.code.back().op == OpCode::HALT);
}

void testSwitchRangeUsesIn() {
  // A range label compiles to `IN` (membership), not `EQ`.
  Bytecode bc = compileSource(
      "switch (5) {\n"
      "  case 1..=10: { print(\"in\"); }\n"
      "}\n");
  size_t inCount = 0;
  size_t eqCount = 0;
  for (const Instruction& instruction : bc.code) {
    if (instruction.op == OpCode::IN) ++inCount;
    if (instruction.op == OpCode::EQ) ++eqCount;
  }
  assert(inCount == 1);
  assert(eqCount == 0);
}

void testSwitchErrors() {
  expectCompileError("case 1: {}\n", "case outside switch");
  expectCompileError("default: {}\n", "default outside switch");
  expectCompileError("switch (1) { case f(): {} }\n",
                     "case label must be a literal, a range or a 'const' name");
  expectCompileError("switch (1) { case x: {} }\n",
                     "case label name must be an immutable 'const' or 'let' binding");
  expectCompileError("var x = 1;\nswitch (1) { case x: {} }\n",
                     "case label name must be an immutable 'const' or 'let' binding");
  expectCompileError("switch (1) { default: {} default: {} }\n", "duplicate default");
  expectCompileError("switch (1) { case 1 }\n", "missing ':' after case label");
  expectCompileError("switch (1) { case 1: {} }\nswitch (2) { case 2: { break; } }\n",
                     "break outside loop inside a switch");
  expectCompileError("switch (1) { case 1: {} }\nswitch (2) { case 2: { continue; } }\n",
                     "continue outside loop inside a switch");
}

void testSwitchSignedLabels() {
  // A leading sign on a numeric label is accepted.
  expectCompiles("switch (1) { case -1: {} case +2: {} }\n");
}

void testDeferCompiles() {
  // `defer { ... }` compiles: the block is inlined at the scope exit, so on
  // the `return` path the deferred call is emitted just before the RETURN.
  Bytecode bc = compileSource(
      "fn f() {\n"
      "  defer { print(\"cleanup\"); }\n"
      "  return 1;\n"
      "}\n");

  assert(bc.children.size() == 1);
  const Bytecode& proto = *bc.children[0];
  // Find the first RETURN; the deferred CALL must be the instruction before it.
  size_t firstReturn = proto.code.size();
  for (size_t i = 0; i < proto.code.size(); ++i) {
    if (proto.code[i].op == OpCode::RETURN) {
      firstReturn = i;
      break;
    }
  }
  assert(firstReturn > 0);
  assert(proto.code[firstReturn - 1].op == OpCode::CALL);
}

void testDeferRunsOnFallThrough() {
  // Falling off the end of the function runs the deferred block before the
  // implicit nil return, so the deferred call precedes the epilogue.
  Bytecode bc = compileSource(
      "fn f() {\n"
      "  defer { print(\"cleanup\"); }\n"
      "  var x = 1;\n"
      "}\n");
  assert(bc.children.size() == 1);
  const Bytecode& proto = *bc.children[0];
  // The epilogue is `LOADK nil; RETURN`; the deferred CALL runs just before it.
  assert(proto.code.back().op == OpCode::RETURN);
  assert(proto.code[proto.code.size() - 2].op == OpCode::LOADK);
  assert(proto.code[proto.code.size() - 3].op == OpCode::CALL);
}

void testDeferErrors() {
  expectCompileError("defer { print(\"x\"); }\n", "defer outside a function");
  expectCompileError("fn f() { defer print(\"x\"); }\n", "defer requires a block");
  expectCompileError("fn f() { defer { return 1; } return 2; }\n",
                     "return inside a defer block");
  expectCompileError("fn f() { for i in 0..3 { defer { break; } } }\n",
                     "break inside a defer block");
  expectCompileError("fn f() { for i in 0..3 { defer { continue; } } }\n",
                     "continue inside a defer block");
}

void testDeferNestedConstructsCompile() {
  // A loop inside the deferred block may break: it is nested past the boundary.
  expectCompiles(
      "fn f() {\n"
      "  defer { for i in 0..3 { if (i == 1) { break; } } }\n"
      "}\n");
  // A nested function inside the deferred block may return.
  expectCompiles(
      "fn f() {\n"
      "  defer { var g = () => { return 1; }; }\n"
      "}\n");
}

void testDeferRunsBeforeTryPropagation() {
  // `try` propagates by emitting a RETURN, so it leaves the enclosing block
  // early. The block's deferred call must be emitted before that RETURN, which
  // is the same order `return` gets (tests/70_try_defer.oskl pins the run-time
  // behaviour, this pins the emission order).
  Bytecode bc = compileSource(
      "fn fails() { return error(\"x\"); }\n"
      "fn f() {\n"
      "  if (true) {\n"
      "    defer { print(\"cleanup\"); }\n"
      "    let v = try fails();\n"
      "  }\n"
      "  return 1;\n"
      "}\n");
  const Bytecode* fProto = nullptr;
  for (const auto& child : bc.children) {
    if (child->name == "f") fProto = child.get();
  }
  assert(fProto != nullptr);
  // `try` emits RETURN, so the proto has the propagation one and `return 1`.
  // The deferred CALL must immediately precede the propagation RETURN.
  size_t firstReturn = fProto->code.size();
  for (size_t i = 0; i < fProto->code.size(); ++i) {
    if (fProto->code[i].op == OpCode::RETURN) {
      firstReturn = i;
      break;
    }
  }
  assert(firstReturn > 0 && "try must emit a RETURN");
  assert(fProto->code[firstReturn - 1].op == OpCode::CALL &&
         "the block's defer must run before the try propagation RETURN");
}

void testCatchKeepsDeferInScope() {
  // `catch` does not leave the scope (it is `$isError` + a conditional MOVE),
  // so a `defer` in the same block still runs at the block's normal exit, after
  // the recovered value is produced.
  expectCompiles(
      "fn f() {\n"
      "  {\n"
      "    defer { print(\"cleanup\"); }\n"
      "    let v = error(\"x\") catch 0;\n"
      "  }\n"
      "  return 1;\n"
      "}\n");
}

void testBlockScopingBytecode() {
  Bytecode bc = compileSource(
      "{\n"
      "  var x = 1;\n"
      "  x = 2;\n"
      "}\n");

  // LOADK, DECLLOCAL, LOADK, SETLOCAL, HALT
  assert(bc.code.size() == 5);
  assert(bc.code[1].op == OpCode::DECLLOCAL);
  assert(bc.code[1].b == 0);
  assert(bc.code[3].op == OpCode::SETLOCAL);
  assert(bc.code[3].b == 0);
  assert(bc.numLocals == 1);
}

void testShadowingSlots() {
  Bytecode bc = compileSource(
      "{\n"
      "  let x = 1;\n"
      "  {\n"
      "    let x = 2;\n"
      "    print(x);\n"
      "  }\n"
      "  print(x);\n"
      "}\n");

  // The inner block uses a different slot for its `x`.
  assert(bc.code[3].op == OpCode::DECLLOCAL && bc.code[3].b == 1);
  assert(bc.code[4].op == OpCode::GETGLOBAL);  // "print"
  assert(bc.numLocals == 2);
}

void testLocalImmutableAssignment() {
  expectCompileError("{ let x = 1; x = 2; }\n", "local immutable reassignment");
  expectCompileError("{ let x = 1; x += 2; }\n", "local immutable compound assignment");
}

void testLogicalShortCircuit() {
  Bytecode andBc = compileSource("let a = 1 && 2;\n");
  // LOADK, JMP_IF_FALSE, LOADK, MOVE, SETGLOBAL, HALT
  assert(andBc.code.size() == 6);
  assert(andBc.code[1].op == OpCode::JMP_IF_FALSE);
  assert(andBc.code[1].jump == 4);  // if the left side is falsy, the right side is not evaluated
  assert(andBc.code[2].op == OpCode::LOADK && andBc.code[2].b == 1);
  assert(andBc.code[3].op == OpCode::MOVE);
  assert(andBc.code[3].a == 0 && andBc.code[3].b == 1);

  Bytecode orBc = compileSource("let a = 1 || 2;\n");
  assert(orBc.code.size() == 6);
  assert(orBc.code[1].op == OpCode::JMP_IF_TRUE);
  assert(orBc.code[1].jump == 4);
}

void testTernary() {
  Bytecode bc = compileSource("let a = true ? 1 : 2;\n");

  // LOADK, JMP_IF_FALSE, LOADK, MOVE, JMP, LOADK, MOVE, SETGLOBAL, HALT
  assert(bc.code.size() == 9);
  assert(bc.code[0].op == OpCode::LOADK);
  assert(bc.code[1].op == OpCode::JMP_IF_FALSE);
  assert(bc.code[1].jump == 5);
  assert(bc.code[3].op == OpCode::MOVE);
  assert(bc.code[4].op == OpCode::JMP);
  assert(bc.code[4].jump == 7);
  assert(bc.code[6].op == OpCode::MOVE);
  assert(bc.code[7].op == OpCode::SETGLOBAL);
}

void testBitwiseOps() {
  Bytecode bc = compileSource(
      "let a = 1 & 2;\n"
      "let b = 1 | 2;\n"
      "let c = 1 ^ 2;\n"
      "let d = 1 << 2;\n"
      "let e = 1 >> 2;\n"
      "let f = ~1;\n");

  assert(bc.code[2].op == OpCode::BAND);
  assert(bc.code[6].op == OpCode::BOR);
  assert(bc.code[10].op == OpCode::BXOR);
  assert(bc.code[14].op == OpCode::SHL);
  assert(bc.code[18].op == OpCode::SHR);
  assert(bc.code[21].op == OpCode::UNOP);
  assert(bc.code[21].a == 0 && bc.code[21].b == 0);
  assert(bc.code[21].c == static_cast<int>(UnaryOp::BitNot));
}

void testFunctionProtosAndCalls() {
  Bytecode bc = compileSource(
      "fn add(a, b) { return a + b; }\n"
      "let r = add(2, 3);\n");

  // The declaration becomes a child proto, not a constant.
  assert(bc.children.size() == 1);
  const Bytecode& add = *bc.children[0];
  assert(add.name == "add");
  assert(add.numParams == 2);
  assert(add.numLocals == 2);
  assert(add.numRegisters == 2);

  // Parameters arrive in R0/R1 and are boxed into cells by the prologue.
  assert(add.code.size() == 8);
  assert(add.code[0].op == OpCode::DECLLOCAL);
  assert(add.code[0].a == 0 && add.code[0].b == 0);
  assert(add.code[1].op == OpCode::DECLLOCAL);
  assert(add.code[1].a == 1 && add.code[1].b == 1);
  assert(add.code[2].op == OpCode::GETLOCAL && add.code[2].b == 0);
  assert(add.code[3].op == OpCode::GETLOCAL && add.code[3].b == 1);
  assert(add.code[4].op == OpCode::ADD);
  assert(add.code[4].a == 0 && add.code[4].b == 0 && add.code[4].c == 1);
  assert(add.code[5].op == OpCode::RETURN && add.code[5].a == 0);

  // Falling off the end returns nil.
  assert(add.code[6].op == OpCode::LOADK);
  assert(add.code[7].op == OpCode::RETURN);

  // The root instantiates the proto and stores it as a global.
  assert(bc.code[0].op == OpCode::CLOSURE);
  assert(bc.code[0].a == 0 && bc.code[0].b == 0);
  assert(bc.code[1].op == OpCode::SETGLOBAL);

  // Callee and arguments occupy a contiguous window; `b` is the arity.
  bool sawCall = false;
  for (const Instruction& instruction : bc.code) {
    if (instruction.op == OpCode::CALL) {
      sawCall = true;
      assert(instruction.a == 0);
      assert(instruction.b == 2);
    }
  }
  assert(sawCall);
}

void testFunctionHoisting() {
  // A call may precede the declaration: the compiler emits every top-level
  // `fn` before the statements that use it.
  Bytecode bc = compileSource(
      "let r = add(1, 2);\n"
      "fn add(a, b) { return a + b; }\n");
  assert(bc.children.size() == 1);
  assert(bc.code[0].op == OpCode::CLOSURE);
  assert(bc.code[1].op == OpCode::SETGLOBAL);
}

void testMultiArgumentPrint() {
  // Only the single-argument form used PRINT; now every arity is a CALL.
  Bytecode bc = compileSource("print(1, 2);\n");
  assert(bc.code.size() == 5);
  assert(bc.code[0].op == OpCode::GETGLOBAL);
  assert(bc.code[1].op == OpCode::LOADK);
  assert(bc.code[2].op == OpCode::LOADK);
  assert(bc.code[3].op == OpCode::CALL);
  assert(bc.code[3].a == 0 && bc.code[3].b == 2);
  assert(bc.code[4].op == OpCode::HALT);
}

bool hasOp(const Bytecode& bc, OpCode op, int b) {
  for (const Instruction& instruction : bc.code) {
    if (instruction.op == op && instruction.b == b) return true;
  }
  return false;
}

// ------------------------------------------------- PHASE 6b: where captures live

void testCaptureLivesInTheFunctionThatUsesTheVariable() {
  // `n` is a parameter of makeAdder, and the lambda is the function that uses
  // it. The capture belongs to the lambda and points at makeAdder's local
  // slot; makeAdder itself captures nothing.
  Bytecode bc = compileSource("fn makeAdder(n) { return x => x + n; }\n");
  assert(bc.upvalues.empty());
  assert(bc.children.size() == 1);

  const Bytecode& makeAdder = *bc.children[0];
  assert(makeAdder.upvalues.empty());
  assert(makeAdder.children.size() == 1);

  const Bytecode& lambda = *makeAdder.children[0];
  assert(lambda.upvalues.size() == 1);
  assert(lambda.upvalues[0].inParentLocal);
  assert(lambda.upvalues[0].index == 0);
  assert(hasOp(lambda, OpCode::GETUPVAL, 0));
  // The captured variable is read through the upvalue, not as a local or global.
  assert(!hasOp(makeAdder, OpCode::GETUPVAL, 0));
}

void testNestedCaptureIsReexportedByTheMiddleFunction() {
  // The lambda uses `n` from two levels up. The middle function captures it
  // from its parent's local slot, and the lambda reaches it through the middle
  // function's upvalue, so both share one cell.
  Bytecode bc = compileSource(
      "fn outer(n) {\n"
      "  fn middle() { return () => n; }\n"
      "  return middle;\n"
      "}\n");
  const Bytecode& outer = *bc.children[0];
  assert(outer.upvalues.empty());

  const Bytecode& middle = *outer.children[0];
  assert(middle.upvalues.size() == 1);
  assert(middle.upvalues[0].inParentLocal && middle.upvalues[0].index == 0);

  const Bytecode& lambda = *middle.children[0];
  assert(lambda.upvalues.size() == 1);
  assert(!lambda.upvalues[0].inParentLocal);
  assert(lambda.upvalues[0].index == 0);
}

void testCapturesFollowOrderOfFirstUse() {
  // A parameter and a local of the enclosing function are captured separately,
  // each from its own slot, in the order the lambda first uses them.
  Bytecode bc = compileSource("fn f(a) { let y = 2; return () => y + a; }\n");
  const Bytecode& lambda = *bc.children[0]->children[0];
  assert(lambda.upvalues.size() == 2);
  assert(lambda.upvalues[0].inParentLocal && lambda.upvalues[0].index == 1);  // y
  assert(lambda.upvalues[1].inParentLocal && lambda.upvalues[1].index == 0);  // a
}

void testVariableUsedTwiceIsCapturedOnce() {
  Bytecode bc = compileSource("fn f(n) { return () => n + n; }\n");
  const Bytecode& lambda = *bc.children[0]->children[0];
  assert(lambda.upvalues.size() == 1);
}

void testFunctionCapturesLocalOfTheMainChunk() {
  // A block-local variable of the main chunk is capturable. Top-level `let`s
  // are globals and are never captured.
  Bytecode bc = compileSource("{ let k = 1; fn g() { return k; } }\n");
  assert(bc.upvalues.empty());
  const Bytecode& g = *bc.children[0];
  assert(g.upvalues.size() == 1);
  assert(g.upvalues[0].inParentLocal && g.upvalues[0].index == 0);

  Bytecode globals = compileSource("let k = 1;\nfn g() { return k; }\n");
  assert(globals.children[0]->upvalues.empty());
}

void testNothingIsCapturedFromTheOutermostFunction() {
  // A function directly under the main chunk with no enclosing local captures
  // nothing: free names are globals.
  Bytecode bc = compileSource("fn f() { return missing; }\n");
  assert(bc.children[0]->upvalues.empty());
}

void testUnsupportedConstructs() {
  // Every expression and statement form of the language now has a bytecode
  // encoding; the only remaining compile-time rejection is `return` outside a
  // function body.
  expectCompileError("return 1;\n", "return statement");
}

void testPhase6ConstructsCompile() {
  // Collections, iteration, interpolation, ranges, `in`, indexing and members
  // are all part of the bytecode pipeline since PHASE 6.
  expectCompiles("let x = [1, 2];\n");
  expectCompiles("let m = {a: 1};\n");
  expectCompiles("let s = \"a${b}\";\n");
  expectCompiles("let r = 1..2;\n");
  // `for-in` accepts an optional pair of parentheses; the classic `for` header
  // is unaffected.
  expectCompiles("for x in 1..2 { print(x); }\n");
  expectCompiles("for (x in 1..2) { print(x); }\n");
  expectCompiles("for (var i = 0; i < 2; i += 1) { print(i); }\n");
  expectCompiles("let x = 1 in 2;\n");
  expectCompiles("let a = 1;\nlet x = a[0];\n");
  expectCompiles("let m = 1;\nlet x = m.a;\n");
  expectCompiles("switch (1) { case 1: {} default: {} }\n");
}

void testNestedFunctionDeclarationsAreSupported() {
  // Regression guard: nested and block-level `fn` declarations compile since
  // PHASE 6b; they must not be reported as unsupported constructs anymore.
  expectCompiles("fn outer() { fn inner() {} }\n");
  expectCompiles("{ fn f() {} }\n");
  expectCompiles("let f = x => x;\n");
}

void testTypeAnnotationsAreErased() {
  // PHASE 6.5: type annotations are compile-time metadata. A declaration with
  // an annotation must produce exactly the same bytecode as the same
  // declaration without it, so the register VM and the AOT backend never see
  // types (DEVELOPMENT.md §3).
  Bytecode annotated = compileSource("let x: int = 5;\n");
  Bytecode plain = compileSource("let x = 5;\n");
  assert(annotated.code.size() == plain.code.size());
  for (size_t i = 0; i < plain.code.size(); ++i) {
    assert(annotated.code[i].op == plain.code[i].op);
    assert(annotated.code[i].a == plain.code[i].a);
    assert(annotated.code[i].b == plain.code[i].b);
    assert(annotated.code[i].c == plain.code[i].c);
  }
  assert(annotated.numRegisters == plain.numRegisters);
  assert(annotated.numLocals == plain.numLocals);

  // The same holds for a typed parameter and return annotation.
  Bytecode typedFn = compileSource("fn f(a: int): int { return a; }\n");
  Bytecode plainFn = compileSource("fn f(a) { return a; }\n");
  const Bytecode& typedChild = *typedFn.children[0];
  const Bytecode& plainChild = *plainFn.children[0];
  assert(typedChild.code.size() == plainChild.code.size());
  assert(typedChild.numParams == plainChild.numParams);
}

void testTypeAnnotationsAccepted() {
  expectCompiles("let x: int = 5;\n");
  expectCompiles("let x: float = 5;\n");       // int widens to float
  expectCompiles("let x: string? = nil;\n");   // nil fits a nullable target
  expectCompiles("var x: any = 1;\nvar y: any = \"s\";\n");
  expectCompiles("fn f(a: int, b: string): bool { return true; }\n");
  expectCompiles("let f = (x: int) => x;\n");
  expectCompiles("var x: int?;\nx = 3;\n");
}

void testUnionTypes() {
  // PHASE 6.7.4: `T | E` is a compile-time-only type, erased before the
  // bytecode. The same program with and without the annotation compiles to the
  // same instructions (the annotation is metadata, like every other type).
  Bytecode annotated = compileSource("let x: int | string = 1;\n");
  Bytecode plain = compileSource("let x = 1;\n");
  assert(annotated.code.size() == plain.code.size());

  // Every alternative is accepted, and `nil` folds into nullability.
  expectCompiles("let a: int | string = 1;\n");
  expectCompiles("let a: int | string = \"s\";\n");
  expectCompiles("let a: int | nil = nil;\n");
  expectCompiles("let a: int | string | nil = nil;\n");
  expectCompiles("var a: int | string = 1;\na = \"s\";\n");
  expectCompiles("fn f(x: int | string) {}\nf(1);\nf(\"s\");\n");
  expectCompiles("fn f(): int | error { return 1; }\n");
  // `int` widens to `float`, so a union containing `float` accepts an int.
  expectCompiles("let a: float | string = 1;\n");
  // A union is assignable to a wider union that contains all its members.
  expectCompiles("let a: int | string = 1;\nlet b: int | string | bool = a;\n");

  // A value that fits no alternative is rejected.
  expectCompileError("let a: int | string = true;\n", "bool into int | string");
  expectCompileError("let a: int | string = 1.5;\n", "float into int | string");
  expectCompileError("let a: int | string = nil;\n", "nil into non-nullable union");
  expectCompileError("fn f(): int | string { return true; }\n", "return not in the union");
  // A union must fit a narrower target as a whole, not member by member.
  expectCompileError("let a: int | string = 1;\nlet b: int = a;\n",
                     "union does not fit a single type");

  // A union has no C representation, so it is rejected at every FFI boundary.
  expectCompileError("extern \"C\" { fn f(x: int | float): int; }\n", "union extern parameter");
  expectCompileError("extern \"C\" { fn f(): int | float; }\n", "union extern return");
  expectCompileError("native fn f(x: int | string): int;\n", "union native parameter");
  expectCompileError("struct S { v: int | string; }\n", "union struct field");
  expectCompileError("fn f(): void | int { return 1; }\n", "void union member");
}

// PHASE 6.7.4: flow-sensitive narrowing. `if (type(x) == "T")` makes `x` a `T`
// inside the branch, so a union value can be used where one alternative is
// required. The narrowing is compile-time metadata only, so it changes no
// instruction; a branch that cannot fall through keeps the negation in force on
// the code after the `if`.
void testUnionNarrowing() {
  // The then branch narrows to the checked alternative, the else branch to the
  // complement of the union.
  expectCompiles(
      "fn f(v: int | string): int {\n"
      "  if (type(v) == \"int\") { let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n");
  expectCompiles(
      "fn f(v: int | string): int {\n"
      "  if (type(v) == \"int\") { return 0; } else { let s: string = v; return len(s); }\n"
      "}\n");
  // `!=` swaps the branches, and the reversed operand order is the same check.
  expectCompiles(
      "fn f(v: int | string): int {\n"
      "  if (type(v) != \"int\") { return 0; } else { let n: int = v; return n; }\n"
      "}\n");
  expectCompiles(
      "fn f(v: int | string): int {\n"
      "  if (\"int\" == type(v)) { let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n");
  // `isError` and `!isError`.
  expectCompiles(
      "fn f(v: int | error): int {\n"
      "  if (isError(v)) { return 0; } else { let n: int = v; return n; }\n"
      "}\n");
  expectCompiles(
      "fn f(v: int | error): int {\n"
      "  if (!isError(v)) { let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n");
  // A guard clause keeps the negation after the `if`.
  expectCompiles(
      "fn f(v: int | error): int {\n"
      "  if (isError(v)) { return 0; }\n"
      "  let n: int = v;\n"
      "  return n;\n"
      "}\n");
  // `&&` narrows both operands, and composes two checks on one variable.
  expectCompiles(
      "fn f(v: int | string, w: int | error): int {\n"
      "  if (type(v) == \"int\" && !isError(w)) { let a: int = v; let b: int = w; return a + b; }\n"
      "  return 0;\n"
      "}\n");
  expectCompiles(
      "fn f(v: int | string | bool): int {\n"
      "  if (type(v) != \"int\" && type(v) != \"string\") { let b: bool = v; return 0; }\n"
      "  return 0;\n"
      "}\n");
  // `||` proves both operands false in its else branch, and nothing in its
  // true one.
  expectCompiles(
      "fn f(v: int | string | bool): int {\n"
      "  if (type(v) == \"int\" || type(v) == \"string\") { return 0; }\n"
      "  else { let b: bool = v; return 0; }\n"
      "}\n");
  expectCompileError(
      "fn f(v: int | string): int {\n"
      "  if (type(v) == \"int\" || type(v) == \"string\") { let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n",
      "a true disjunction proves neither side");
  // `x != nil` drops the `?`.
  expectCompiles(
      "fn f(v: string?): string {\n"
      "  if (v != nil) { let s: string = v; return s; }\n"
      "  return \"\";\n"
      "}\n");
  // An `any`/unannotated value narrows to the checked alternative too: the
  // check is a run-time guarantee, so the assumption is sound.
  expectCompiles(
      "fn f(v: any): int {\n"
      "  if (type(v) == \"int\") { let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n");
  // A global narrows like a local.
  expectCompiles(
      "var g: int | string = 1;\n"
      "if (type(g) == \"int\") { let n: int = g; }\n");

  // Without a check the union still does not fit a single type.
  expectCompileError("fn f(v: int | string): int { return v; }\n", "no narrowing");
  // The narrowing does not escape a branch that falls through.
  expectCompileError(
      "fn f(v: int | string): int {\n"
      "  if (type(v) == \"int\") { }\n"
      "  let n: int = v;\n"
      "  return n;\n"
      "}\n",
      "narrowing does not escape a falling-through branch");
  // Reassigning the alternative inside the branch clears the narrowing.
  expectCompileError(
      "fn f(v: int | string): int {\n"
      "  if (type(v) == \"int\") { v = \"s\"; let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n",
      "reassignment clears the narrowing");
  // A shadowing binding keeps its own type.
  expectCompileError(
      "fn f(v: int | string): int {\n"
      "  if (type(v) == \"int\") { let v = \"s\"; let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n",
      "a shadowing let is not narrowed");
  // A member access is not a simple variable and is not narrowed.
  expectCompileError(
      "struct S { v: int | string; }\n"
      "fn f(s: S): int {\n"
      "  if (type(s.v) == \"int\") { let n: int = s.v; return n; }\n"
      "  return 0;\n"
      "}\n",
      "a member is not narrowed");
  // A user `type`/`isError` shadows the builtin, so the check proves nothing.
  expectCompileError(
      "fn type(x: any): string { return \"int\"; }\n"
      "fn f(v: int | string): int {\n"
      "  if (type(v) == \"int\") { let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n",
      "a shadowed type() does not narrow");
  expectCompileError(
      "fn isError(x: any): bool { return false; }\n"
      "fn f(v: int | error): int {\n"
      "  if (isError(v)) { return 0; }\n"
      "  let n: int = v;\n"
      "  return n;\n"
      "}\n",
      "a shadowed isError() does not narrow");
  // A slot a scope hands back is reused by a later sibling scope; the new
  // binding must not inherit the old narrowing (the string-to-int error is the
  // proof: a stale `int` would have accepted it).
  expectCompileErrorContaining(
      "fn f(): string {\n"
      "  { var a: any = 1; a = 2; }\n"
      "  let b: string = \"s\";\n"
      "  let n: int = b;\n"
      "  return b;\n"
      "}\n",
      "cannot assign 'string' to 'int'", "a reused slot keeps the new binding's type");

  // Narrowing emits no instruction: the same program with an `any` parameter
  // (which needs no narrowing) compiles to the same code.
  Bytecode narrowed = compileSource(
      "fn f(v: int | string): int {\n"
      "  if (type(v) == \"int\") { let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n");
  Bytecode plain = compileSource(
      "fn f(v: any): int {\n"
      "  if (type(v) == \"int\") { let n: int = v; return n; }\n"
      "  return 0;\n"
      "}\n");
  assert(narrowed.code.size() == plain.code.size());
  assert(narrowed.children.size() == plain.children.size());
  assert(narrowed.children[0]->code.size() == plain.children[0]->code.size());
}

// Captures stderr so a test can assert on the exact snippet a diagnostic
// prints. The alignment of the `|` guide lines and the `^` caret is part of the
// contract: a caret must sit under the character the column points at.
class CapturingPlatform : public Platform {
 public:
  void write(int, const char* data, std::size_t length) override { out.append(data, length); }
  void writeErr(const char* data, std::size_t length) override { out.append(data, length); }
  void flush(int) override {}
  std::size_t read(int, char*, std::size_t) override { return 0; }
  int open(const char*, OpenMode, unsigned) override { return kInvalidFd; }
  void close(int) override {}
  bool seek(int, std::int64_t, SeekOrigin) override { return false; }
  [[noreturn]] void exit(int) override { std::abort(); }
  void* alloc(std::size_t, std::size_t) override { return nullptr; }
  void dealloc(void*) override {}
  void* lookupSymbol(const char*) override { return nullptr; }
  std::uint64_t physicalMemory() const override { return 0; }

  std::string out;
};

// Every line of a snippet must place its `|` (and the `^` after it) at the same
// column, and the caret must line up with the offending character.
void testDiagnosticSnippetAlignment() {
  const std::string source = "fn g() {\n  f();\n}\n";
  CapturingPlatform platform;
  printCompileError("<test>", source, CompileError{"boom", 2, 4}, platform);

  // Split into lines: header, guide, code, guide.
  std::vector<std::string> lines;
  std::string current;
  for (char c : platform.out) {
    if (c == '\n') {
      lines.push_back(current);
      current.clear();
    } else {
      current += c;
    }
  }
  assert(lines.size() == 4);
  // The `|` of the code line and of both guide lines share one column.
  assert(lines[1].find('|') == lines[2].find('|'));
  assert(lines[3].find('|') == lines[2].find('|'));
  // The caret points at column 4 of the code line ("  f();" -> index 3). The
  // guide line is `|` + ' ' + spaces + '^', so text index i sits at
  // `bar + 2 + i`.
  assert(lines[3].find('^') == lines[2].find('|') + 2 + 3);
}

// The lexer folds CRLF and a lone CR to LF before lexing, but the snippet reads
// the original source. `lineText` must therefore treat all three line endings as
// breaks, or a file that ends in a lone CR (or uses CR-only endings) reports a
// diagnostic on a line the snippet cannot find, printing an empty code line and
// a caret with nothing under it.
void testDiagnosticSnippetLineEndings() {
  auto snippetFor = [](const std::string& source, int line, int col) {
    CapturingPlatform platform;
    printCompileError("<test>", source, CompileError{"boom", line, col}, platform);
    std::vector<std::string> lines;
    std::string current;
    for (char c : platform.out) {
      if (c == '\n') {
        lines.push_back(current);
        current.clear();
      } else {
        current += c;
      }
    }
    return lines;
  };

  // CRLF: the caret sits under the offending character on the second line.
  std::vector<std::string> crlf = snippetFor("let x = 1;\r\nlet y = ;\r\n", 2, 9);
  assert(crlf.size() == 4);
  assert(crlf[2].find("let y = ;") != std::string::npos);
  assert(crlf[3].find('^') == crlf[2].find('|') + 2 + 8);

  // Lone CR, including the one that ends the file: the line must still be found.
  std::vector<std::string> cr = snippetFor("let a = 1;\rlet b = ;\r", 2, 9);
  assert(cr.size() == 4);
  assert(cr[2].find("let b = ;") != std::string::npos);
  assert(cr[3].find('^') == cr[2].find('|') + 2 + 8);
}

// The compiler counts a column in UTF-8 bytes while the terminal prints a
// multi-byte character as one column, so the caret must be built from the
// code-point count of the prefix, not from its byte length.
void testDiagnosticSnippetUtf8Caret() {
  // `;` sits at byte column 13 (the `é` is two bytes) but at code-point column
  // 12, which is where the caret must land.
  const std::string source = "let s = \"\xC3\xA9\";\n";
  CapturingPlatform platform;
  printCompileError("<test>", source, CompileError{"boom", 1, 13}, platform);

  std::vector<std::string> lines;
  std::string current;
  for (char c : platform.out) {
    if (c == '\n') {
      lines.push_back(current);
      current.clear();
    } else {
      current += c;
    }
  }
  assert(lines.size() == 4);
  const std::size_t bar = lines[2].find('|');
  const std::size_t semicolon = lines[2].find(';');
  assert(semicolon != std::string::npos);
  // The caret is one byte before the `;` because the two-byte `é` occupies one
  // column; comparing byte offsets would put it two bytes past the token.
  assert(lines[3].find('^') == semicolon - 1);
  assert(lines[3].find('^') == bar + 2 + 11);
}

// The runtime stack trace must stay bounded: a deep (often infinite) recursion
// builds thousands of frames, and printing them all buries the error. The
// printer keeps the first and last ten frames and elides the middle.
void testRuntimeTraceElision() {
  const std::string source = "fn f() {}\n";

  auto traceFor = [&](std::size_t depth) {
    RuntimeError error;
    error.message = "boom";
    error.line = 1;
    error.col = 1;
    // Innermost frame first, matching how the VM records the stack.
    for (std::size_t i = 0; i < depth; ++i) {
      error.stack.push_back(Frame{"f" + std::to_string(i), static_cast<int>(i) + 1, 1});
    }
    CapturingPlatform platform;
    printRuntimeError("<test>", source, error, platform);
    return platform.out;
  };

  auto countLines = [](const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
      ++count;
      pos += needle.size();
    }
    return count;
  };

  // A shallow trace is printed whole: no elision marker, one line per frame.
  const std::string shallow = traceFor(5);
  assert(shallow.find("...") == std::string::npos);
  assert(countLines(shallow, "  at f") == 5);

  // The boundary is exactly 10 + 10: 20 frames still print whole, 21 elide one.
  const std::string twenty = traceFor(20);
  assert(twenty.find("...") == std::string::npos);
  assert(countLines(twenty, "  at f") == 20);
  const std::string twentyOne = traceFor(21);
  assert(twentyOne.find("... 1 more ...") != std::string::npos);
  assert(countLines(twentyOne, "  at f") == 20);

  // A deep trace keeps 10 + 10 frames and reports the number elided.
  const std::string deep = traceFor(2000);
  assert(deep.find("... 1980 more ...") != std::string::npos);
  assert(countLines(deep, "  at f") == 20);
  // The outermost frame is printed first and the innermost frame last.
  assert(deep.find("  at f1999 (") < deep.find("  at f0 ("));
}

void testMustUse() {
  // PHASE 6.7.5: `@MustUse` is compile-time metadata that produces a warning,
  // never an error, when a call result is discarded. The annotation adds no
  // bytecode, so the same program with and without it compiles identically.
  Bytecode annotated = compileSource("@MustUse fn f(): int { return 1; }\n_ = f();\n");
  Bytecode plain = compileSource("fn f(): int { return 1; }\n_ = f();\n");
  assert(annotated.code.size() == plain.code.size());

  // Discarding the result warns; the warning names the function and the line.
  std::vector<Warning> warned = compileWarnings("@MustUse fn f(): int { return 1; }\nf();\n");
  assert(warned.size() == 1);
  assert(warned[0].line == 2);
  assert(warned[0].message.find("f") != std::string::npos);

  // `_ = f();` acknowledges the discard, so it does not warn.
  assert(compileWarnings("@MustUse fn f(): int { return 1; }\n_ = f();\n").empty());
  // Using the result (binding it, returning it) does not warn.
  assert(compileWarnings("@MustUse fn f(): int { return 1; }\nlet x = f();\n").empty());
  assert(compileWarnings("@MustUse fn f(): int { return 1; }\nprint(f());\n").empty());
  // A plain function never warns, even when its result is discarded.
  assert(compileWarnings("fn f(): int { return 1; }\nf();\n").empty());

  // A local declaration (inside a function body) is tracked too.
  std::vector<Warning> localWarned = compileWarnings(
      "fn outer() {\n  @MustUse fn inner(): int { return 1; }\n  inner();\n}\nouter();\n");
  assert(localWarned.size() == 1);
  assert(localWarned[0].line == 3);

  // A shadowing binding is a different function, so the flag does not leak.
  assert(compileWarnings(
             "@MustUse fn f(): int { return 1; }\n"
             "fn g() {\n  fn f(): int { return 2; }\n  f();\n}\n")
             .empty());

  // Declaration order does not matter: a hoisted function compiled before the
  // `@MustUse` declaration still warns (functions are hoisted, so the call in
  // `g` resolves to the top-level `f`).
  assert(compileWarnings("fn g() { f(); }\n@MustUse fn f(): int { return 1; }\n").size() == 1);

  // `@MustUse` is accepted on a `native fn` too.
  assert(compileWarnings("@MustUse native fn f(x: int): int;\n_ = f(1);\n").empty());
  assert(compileWarnings("@MustUse native fn f(x: int): int;\nf(1);\n").size() == 1);

  // Only `@MustUse` is known; an unknown attribute is a compile error, and an
  // attribute must precede a function declaration.
  expectCompileError("@unknown fn f() {}\n", "unknown attribute");
  expectCompileError("@MustUse\nlet x = 1;\n", "attribute before a non-function");
  expectCompileError("@MustUse\nstruct S { x: int; }\n", "attribute before a struct");
}

void testDeprecated() {
  // `@Deprecated` is compile-time metadata that warns at every use of the
  // name. The annotation adds no bytecode, so the same program with and
  // without it compiles identically.
  Bytecode annotated = compileSource("@Deprecated fn f(): int { return 1; }\nprint(f());\n");
  Bytecode plain = compileSource("fn f(): int { return 1; }\nprint(f());\n");
  assert(annotated.code.size() == plain.code.size());

  // The warning names the function and points at the use.
  std::vector<Warning> warned =
      compileWarnings("@Deprecated fn f(): int { return 1; }\nprint(f());\n");
  assert(warned.size() == 1);
  assert(warned[0].line == 2);
  assert(warned[0].message == "function 'f' is deprecated");

  // A reference is a use even when it is not called directly.
  assert(
      compileWarnings("@Deprecated fn f(): int { return 1; }\nlet g = f;\nprint(g());\n").size() ==
      1);
  // A plain function never warns.
  assert(compileWarnings("fn f(): int { return 1; }\nprint(f());\n").empty());

  // Recursion inside the deprecated body is not a use the author can remove,
  // so only the outside call warns.
  assert(compileWarnings("@Deprecated fn f(n: int): int {\n  if (n <= 1) { return 1; }\n"
                         "  return n * f(n - 1);\n}\nprint(f(3));\n")
             .size() == 1);

  // A shadowing binding is a different value, so the flag does not leak.
  assert(compileWarnings("@Deprecated fn f(): int { return 1; }\n"
                         "fn g(): int {\n  let f = 5;\n  return f;\n}\nprint(g());\n")
             .empty());

  // A local function is tracked too.
  std::vector<Warning> local = compileWarnings(
      "fn outer(): int {\n  @Deprecated fn inner(): int { return 1; }\n"
      "  return inner();\n}\nprint(outer());\n");
  assert(local.size() == 1);
  assert(local[0].line == 3);

  // Reassigning the name drops the flag: it no longer holds the function. The
  // read on the right of `f = f` is still a use, so that form warns.
  assert(compileWarnings("@Deprecated fn f(x: int): int { return x; }\nf = (x) => x + 1;\n"
                         "print(f(1));\n")
             .empty());
  assert(compileWarnings("@Deprecated fn f(x: int): int { return x; }\nf = f;\nprint(f(1));\n")
             .size() == 1);

  // A `native fn` carries the flag as well.
  assert(compileWarnings("@Deprecated native fn f(x: int): int;\nf(1);\n").size() == 1);

  // `forRemoval = true` is the same warning with a stronger wording, and the
  // flag is still compile-time metadata: the bytecode does not change.
  std::vector<Warning> removing =
      compileWarnings("@Deprecated(forRemoval = true) fn f(): int { return 1; }\nprint(f());\n");
  assert(removing.size() == 1);
  assert(removing[0].message == "function 'f' is deprecated and will be removed");
  Bytecode removingCode =
      compileSource("@Deprecated(forRemoval = true) fn f(): int { return 1; }\nprint(f());\n");
  assert(removingCode.code.size() == plain.code.size());

  // An explicit `forRemoval = false` and an empty argument list are the plain
  // wording, so a project can spell the default out.
  assert(
      compileWarnings("@Deprecated(forRemoval = false) fn f(): int { return 1; }\nprint(f());\n")[0]
          .message == "function 'f' is deprecated");
  assert(compileWarnings("@Deprecated() fn f(): int { return 1; }\nprint(f());\n")[0].message ==
         "function 'f' is deprecated");

  // The flag is tracked on a local function and on a `native fn` too.
  std::vector<Warning> removingLocal = compileWarnings(
      "fn outer(): int {\n  @Deprecated(forRemoval = true) fn inner(): int { return 1; }\n"
      "  return inner();\n}\nprint(outer());\n");
  assert(removingLocal.size() == 1);
  assert(removingLocal[0].message == "function 'inner' is deprecated and will be removed");
  assert(compileWarnings("@Deprecated(forRemoval = true) native fn f(x: int): int;\nf(1);\n")[0]
             .message == "function 'f' is deprecated and will be removed");

  // A shadowing binding is a different value and does not inherit it.
  assert(compileWarnings("@Deprecated(forRemoval = true) fn f(): int { return 1; }\n"
                         "fn g(): int {\n  let f = 5;\n  return f;\n}\nprint(g());\n")
             .empty());

  // Hoisting: the call is compiled before the declaration that follows it.
  assert(compileWarnings("fn g(): int { return f(); }\n@Deprecated fn f(): int { return 1; }\n"
                         "print(g());\n")
             .size() == 1);

  // The attribute applies only to a function and cannot be repeated. Its one
  // field is `forRemoval`, a boolean given once; an unknown field is an error,
  // so a typo cannot silently drop the annotation. Its name is reserved.
  expectCompileError("@Deprecated\nlet x = 1;\n", "'@Deprecated' applies only to a function");
  expectCompileError("@Deprecated\nstruct S { x: int; }\n",
                     "'@Deprecated' applies only to a function");
  expectCompileError("@Deprecated\nclass C {}\n", "'@Deprecated' applies only to a function");
  expectCompileError("@Deprecated\nenum E { A }\n", "'@Deprecated' applies only to a function");
  expectCompileError("@Deprecated(since = \"1.0\")\nfn f() {}\n",
                     "unknown '@Deprecated' field 'since'");
  expectCompileError("@Deprecated(forRemoval = 1)\nfn f() {}\n",
                     "'forRemoval' needs 'true' or 'false'");
  expectCompileError("@Deprecated(forRemoval = true, forRemoval = false)\nfn f() {}\n",
                     "'forRemoval' is given twice");
  expectCompileError("@Deprecated(forRemoval)\nfn f() {}\n", "expected '=' after 'forRemoval'");
  expectCompileError("@Deprecated\n@Deprecated\nfn f() {}\n", "applied twice");
  expectCompileError("@interface Deprecated {}\n", "reserved annotation name");

  // Across a module boundary the flag travels with the export, so every import
  // form warns at its own use site.
  auto parseModule = [](const std::string& source) {
    return Parser(lex(source), "<module>").parseProgram();
  };
  auto moduleWarnings = [&](const std::string& program) {
    Compiler compiler;
    compiler.setStrictTypes(false);
    compiler.setImportLoader([&](const std::string& path, int, int) -> Compiler::ImportedSource {
      if (path == "dep.m") {
        return Compiler::ImportedSource{
            parseModule("@Deprecated\nfn old(x: int): int { return x; }\n"
                        "@Deprecated(forRemoval = true)\n"
                        "fn retiring(x: int): int { return x + 100; }\n"
                        "fn fresh(x: int): int { return x; }\n"),
            true};
      }
      throw CompileError{"module '" + path + "' not found", 1, 1};
    });
    compiler.compile(parseModule(program));
    return compiler.warnings();
  };
  std::vector<Warning> qualified = moduleWarnings("import dep.m;\nprint(dep.m.old(1));\n");
  assert(qualified.size() == 1);
  assert(qualified[0].message == "function 'old' is deprecated");
  assert(moduleWarnings("import dep.m;\nprint(dep.m.fresh(1));\n").empty());
  assert(moduleWarnings("import dep.m.*;\nprint(old(1));\n").size() == 1);
  assert(moduleWarnings("import { old } from dep.m;\nprint(old(1));\n").size() == 1);
  // A `forRemoval` export keeps the stronger wording on the other side.
  std::vector<Warning> retiring = moduleWarnings("import dep.m;\nprint(dep.m.retiring(1));\n");
  assert(retiring.size() == 1);
  assert(retiring[0].message == "function 'retiring' is deprecated and will be removed");
  assert(moduleWarnings("import dep.m.*;\nprint(retiring(1));\n")[0].message ==
         "function 'retiring' is deprecated and will be removed");
  // A hoisted function reads the name before the wildcard import is compiled.
  assert(moduleWarnings("fn early(): int { return old(1); }\nimport dep.m.*;\nprint(early());\n")
             .size() == 1);
}

void testAnnotations() {
  // A `@interface` declaration and its uses are compile-time metadata: they
  // emit no bytecode, so the annotated program is byte for byte the plain one.
  Bytecode annotated = compileSource(
      "@interface Marker {}\n"
      "@Marker\n"
      "fn f(): int { return 1; }\n"
      "print(f());\n");
  Bytecode plain = compileSource("fn f(): int { return 1; }\nprint(f());\n");
  assert(annotated.code.size() == plain.code.size());

  // A use may precede the declaration, and a field default fills an omitted
  // argument.
  compileSource(
      "@Route(path = \"/users\")\n"
      "fn handler() {}\n"
      "@interface Route {\n"
      "  path: string = \"/\";\n"
      "  count: int = 1;\n"
      "}\n");

  // Every declaration kind accepts a user annotation, including a class (its
  // desugared constructor carries it).
  compileSource(
      "@Tag(level = 2)\n"
      "struct S { x: int; }\n"
      "@Tag\n"
      "enum E { A }\n"
      "@Tag\n"
      "class C { x: int; }\n"
      "@interface Tag { level: int = 1; }\n");

  // An enum member folds to its integer value and is accepted for an enum
  // typed field.
  compileSource(
      "enum Color { RED, GREEN }\n"
      "@interface Paint { color: Color = Color.RED; }\n"
      "@Paint(color = Color.GREEN)\n"
      "fn f() {}\n");

  // A union field accepts any alternative, and a nullable field accepts nil.
  compileSource(
      "@interface Flexible { v: int | string = 1; }\n"
      "@Flexible(v = \"x\")\n"
      "fn f() {}\n"
      "@interface Maybe { v: string? = nil; }\n"
      "@Maybe\n"
      "fn g() {}\n");

  expectCompileError("@unknown fn f() {}\n", "unknown attribute");
  expectCompileError("@interface Marker {}\n@interface Marker {}\n", "already declared");
  expectCompileError("@interface Marker {}\n@Marker @Marker fn f() {}\n", "applied twice");
  expectCompileError("@interface R { p: string; }\n@R fn f() {}\n", "requires a value");
  expectCompileError("@interface R { p: string = \"/\"; }\n@R(q = 1) fn f() {}\n", "has no field");
  expectCompileError("@interface R { p: string = \"/\"; }\n@R(p = 1) fn f() {}\n", "cannot use");
  expectCompileError("@interface R { p: string = \"/\"; }\n@R(p = foo()) fn f() {}\n",
                     "compile-time constant");
  expectCompileError("@interface R { p: string = foo(); }\nfn f() {}\n",
                     "default for annotation field");
  expectCompileError("@interface R { p: string; }\nfn f() { @R fn g() {} }\n",
                     "only allowed on a top-level");
  expectCompileError("@interface R { p: string; }\n@R\nlet x = 1;\n", "annotation must precede");
  expectCompileError("@interface interface {}\n", "expected an annotation name");
  expectCompileError("@interface MustUse {}\n", "reserved annotation name");
  expectCompileError("@interface Test {}\n", "reserved annotation name");
  expectCompileError("@interface R {}\ninterface R {}\n", "already declared as an annotation");
  expectCompileError("interface R {}\n@interface R {}\n", "already declared as a type");
}

void testTestAttribute() {
  // `@Test` is metadata on a top-level function. The parser records it so the
  // front end can list it, and the compiler emits the same bytecode as an
  // ordinary function: there is no test opcode and no runtime dependency.
  auto program = Parser(lex("@Test\nfn first() {}\nfn helper() {}\n@Test\nfn second(): void {}\n"),
                        "<compiler-test>")
                     .parseProgram();
  const auto* block = std::get_if<BlockStmt>(&program->node);
  assert(block != nullptr);
  std::vector<std::string> tests;
  for (const StmtPtr& child : block->stmts) {
    if (const auto* fn = std::get_if<FnDeclStmt>(&child->node); fn != nullptr && fn->isTest) {
      tests.push_back(fn->name);
    }
  }
  assert(tests.size() == 2);
  assert(tests[0] == "first" && tests[1] == "second");

  Bytecode annotated = compileSource("@Test\nfn f() {}\n");
  Bytecode plain = compileSource("fn f() {}\n");
  assert(annotated.code.size() == plain.code.size());

  // A test is a callable with no inputs and no result: the harness calls it as
  // `f();`, so parameters or a return value would make the generated runner
  // invalid.
  expectCompileErrorContaining("@Test\nfn f(x: int) {}\n", "takes no parameters",
                               "test with a parameter");
  expectCompileErrorContaining("@Test\nfn f(): int { return 1; }\n", "must return 'void'",
                               "test returning a value");
  expectCompiles("@Test\nfn f(): void {}\n");

  // Placement is checked at parse time, so a misplaced attribute is a normal
  // diagnostic instead of a silently ignored annotation.
  expectCompileErrorContaining("@Test\nstruct S { x: int; }\n", "applies only to a function",
                               "test on a struct");
  expectCompileErrorContaining("@Test\nasync fn f() {}\n", "cannot be combined with 'async'",
                               "async test");
  expectCompileErrorContaining("@Test\nnative fn f();\n", "with a body",
                               "test on a native declaration");
  expectCompileErrorContaining("@Test\n@Test\nfn f() {}\n", "applied twice",
                               "duplicate test attribute");
  expectCompileErrorContaining("fn g() { @Test fn f() {} }\n", "top-level function",
                               "nested test attribute");
  expectCompileErrorContaining("@Test(x = 1)\nfn f() {}\n", "does not take arguments",
                               "test with arguments");
}

void testTypeMismatchErrors() {
  expectCompileError("let x: int = \"s\";\n", "string into int");
  expectCompileError("let x: int = 1.5;\n", "float into int");
  expectCompileError("let x: int = nil;\n", "nil into non-nullable");
  expectCompileError("var x = 0;\nx = \"s\";\n", "inferred type mismatch");
  expectCompileError("fn f(): int { return \"s\"; }\n", "return type mismatch");
  expectCompileError("fn f(): int { return; }\n", "bare return in typed function");
  expectCompileError("let x: integer = 1;\n", "unknown type name");
}

void testClassSugar() {
  // PHASE 6.8: a `class` is pure parser sugar. The parser rewrites it into the
  // map-plus-closures idiom through generated field and method builders, so it
  // adds no opcode and no special-case lowering. Only the child proto names
  // differ (the parser names the method lambdas `Point.sum` for diagnostics).
  const std::string classSource =
      "class Point {\n"
      "  x: int;\n"
      "  y: int;\n"
      "  fn init(x: int, y: int) { self.x = x; self.y = y; }\n"
      "  fn sum(): int { return self.x + self.y; }\n"
      "}\n"
      "let p = Point(3, 4);\n"
      "print(p.sum());\n";

  Bytecode fromClass = compileSource(classSource);

  // The class expands into its constructor and the two builders it calls. The
  // builders are ordinary top-level functions, so the VM and AOT backend see
  // nothing class-specific.
  assert(findProto(fromClass, "$class$fields$Point") != nullptr);
  assert(findProto(fromClass, "$class$methods$Point") != nullptr);

  // The class name is the constructor proto; its parameters are `init`'s.
  const Bytecode* ctor = findProto(fromClass, "Point");
  assert(ctor != nullptr);
  assert(ctor->numParams == 2);

  // Every method is a named child proto (named for diagnostics); a user lambda
  // stays `<anonymous>`, so the name never leaks a wrong attribution.
  assert(findProto(fromClass, "Point.init") != nullptr);
  assert(findProto(fromClass, "Point.sum") != nullptr);
  assert(findProto(fromClass, "<anonymous>") == nullptr);

  // A method's return annotation is erased like a function's: the body's
  // instruction stream is identical with and without it.
  Bytecode annotated = compileSource("class C { fn m(): int { return 1; } }\n");
  Bytecode plain = compileSource("class C { fn m() { return 1; } }\n");
  const Bytecode* annotatedM = findProto(annotated, "C.m");
  const Bytecode* plainM = findProto(plain, "C.m");
  assert(annotatedM != nullptr && plainM != nullptr);
  assert(annotatedM->code.size() == plainM->code.size());

  // A class and a struct may not share a name, in either order (a class name is
  // a valid type annotation, so the two would be ambiguous).
  expectCompileError("struct Point { x: int; }\nclass Point { y: int; }\n",
                     "class after struct with the same name");
  expectCompileError("class Point { y: int; }\nstruct Point { x: int; }\n",
                     "struct after class with the same name");
  expectCompileError("class Point { x: int; }\nclass Point { y: int; }\n",
                     "duplicate class name");
  expectCompileError("class C { self; }\n", "self as a class field");
  expectCompileError("class C { x: Nope; }\n", "unknown field type in a class");

  // A field annotation is enforced on assignment, like a struct literal's
  // field. `self.field = value` is checked inside a method...
  expectCompileError("class P {\n  x: int;\n  fn init() { self.x = \"s\"; }\n}\n",
                     "wrong type assigned to a field of self");
  // ...and `instance.field = value` through a binding that names the class,
  // whether the binding is annotated or inferred from the constructor call.
  expectCompileError("class P { x: int; }\nlet p = P();\np.x = \"s\";\n",
                     "wrong type assigned to a field through an inferred binding");
  expectCompileError("class P { x: int; }\nlet p: P = P();\np.x = \"s\";\n",
                     "wrong type assigned to a field through an annotated binding");
  // A correct write of every accepted shape compiles, and an unannotated field
  // accepts any value (its type is not declared).
  expectCompiles(
      "class P {\n  x: int;\n  ratio: double;\n  free;\n  fn init() {\n"
      "    self.x = 1;\n    self.ratio = 2;\n    self.free = \"any\";\n"
      "  }\n}\nlet p = P();\np.x = 3;\np.ratio = 1.5;\np.free = nil;\n");
  // A class instance is a map, so a key the class never declared can be added;
  // that is not a declared field, so no type is known and no check applies.
  expectCompiles("class P { x: int; }\nlet p = P();\np.extra = \"later\";\n");
  // A local `self` the user declares shadows the method's instance, so the
  // field check must not fire against the class shape.
  expectCompiles(
      "class P {\n  x: int;\n  fn f() { let self = {x: \"s\"}; self.x = \"t\"; }\n}\n");
  // A lambda written inside a method captures that method's `self`, so it
  // inherits the owner class and its field writes are checked too.
  expectCompileError(
      "class P {\n  x: int;\n  fn f() { let g = () => { self.x = \"s\"; }; g(); }\n}\n",
      "wrong type assigned to a field of self from a nested lambda");
  expectCompiles(
      "class P {\n  x: int;\n  fn f() { let g = () => { self.x = 1; }; g(); }\n}\n");
  // A lambda that declares its own `self` parameter shadows the method's
  // instance, so its field write is that parameter's, not the class's.
  expectCompiles(
      "class P {\n  x: int;\n  fn f() { let g = (self) => { self.x = \"s\"; }; g({x: 1}); }\n}\n");
  // A plain map has no declared field type at all.
  expectCompiles("var m = {a: 1};\nm.a = \"text\";\n");
}

void testFloatLiteralRange() {
  // A representable subnormal is a valid literal: `strtod` reports ERANGE for
  // underflow too, but only a value outside the finite range is an error.
  expectCompiles("let a = 1e-320;\n");
  expectCompiles("let a = 4.9e-324;\n");
  expectCompiles("let a = 1e-45f;\n");
  expectCompiles("let a = 0e400;\n");
  expectCompiles("let a = 0.0e-400;\n");
  // Overflow to infinity and underflow to zero are out of range.
  expectCompileError("let a = 1e400;\n", "double literal overflow");
  expectCompileError("let a = 1e-400;\n", "double literal underflow to zero");
  // A `float` literal is narrowed to binary32 before the range check.
  expectCompileError("let a = 1e40f;\n", "float literal overflow");
  expectCompileError("let a = 1e-320f;\n", "float literal underflow to zero");
}

void testIntegerLiteralAtInt64Min() {
  // `-9223372036854775808` is the smallest `int`, but its magnitude (2^63) has
  // no positive 64-bit representation. The lexer flags such a literal and the
  // parser accepts it only directly under a unary minus.
  expectCompiles("let a = -9223372036854775808;\n");
  expectCompiles("let a = -0x8000000000000000;\n");
  expectCompiles("let a = - 9223372036854775808;\n");
  // The bare magnitude is out of range, in any base.
  expectCompileError("let a = 9223372036854775808;\n", "bare 2^63 decimal");
  expectCompileError("let a = 0x8000000000000000;\n", "bare 2^63 hex");
  expectCompileError("let a = 0b1000000000000000000000000000000000000000000000000000000000000000;\n",
                     "bare 2^63 binary");
  // A magnitude above 2^63 overflows the unsigned read too.
  expectCompileError("let a = -9223372036854775809;\n", "magnitude above 2^63");
  expectCompileError("let a = 0xFFFFFFFFFFFFFFFF;\n", "hex magnitude above 2^63");

  // `**` and the postfix operators bind tighter than unary minus, so the
  // literal is not the direct operand there and the bare magnitude is rejected
  // with the range error (not a stray syntax error).
  expectCompileError("let a = -9223372036854775808 ** 2;\n", "2^63 under **");
  expectCompileError("let a = -9223372036854775808!!;\n", "2^63 under postfix !!");
  // A parenthesized literal is an ordinary operand again.
  expectCompiles("let a = (-9223372036854775808) ** 2;\n");

  // The folded value is exactly INT64_MIN, and it is a plain `int`.
  Bytecode bc = compileSource("let a = -9223372036854775808;\n");
  bool found = false;
  for (const Value& constant : bc.constants) {
    if (constant.isInt() && constant.asInt() == INT64_MIN) found = true;
  }
  assert(found);
}

void testConstOverflowWarning() {
  // A const initializer that overflows wraps around (like the runtime) but
  // raises a non-fatal warning instead of failing silently.
  auto warns = [](const std::string& source) {
    return !parseWarnings(source).empty();
  };
  assert(warns("const x = 9223372036854775807 + 1;\n"));
  assert(warns("const x = 9223372036854775807 * 2;\n"));
  assert(warns("const x = 2 ** 64;\n"));
  assert(warns("const x = 3 ** 40;\n"));
  assert(warns("const x = -(-9223372036854775807 - 1);\n"));
  // Folding to a value that does fit stays silent, even when intermediate
  // operands are large, and a plain literal never warns.
  assert(!warns("const x = 10 * 2;\n"));
  assert(!warns("const x = 2 ** 62;\n"));
  assert(!warns("const x = 9223372036854775807;\n"));
  assert(!warns("const x = 0 - 9223372036854775807;\n"));
  // A shift drops high bits by design and is not an arithmetic overflow.
  assert(!warns("const x = 1 << 63;\n"));

  // The warning does not stop the program: the const still compiles and its
  // value matches the wrapped result the same expression yields at run time.
  Bytecode bc = compileSource("const x = 2 ** 64;\nlet y = x;\n");
  bool found = false;
  for (const Value& constant : bc.constants) {
    if (constant.isInt() && constant.asInt() == 0) found = true;
  }
  assert(found);
}

void testLambdaHeadIsParsedWithTheTypeGrammar() {
  // `atLambda` used to scan for `: Ident [?]`, so a lambda whose parameter
  // carried a union, a callback signature or a qualified type was read as a
  // parenthesized expression and failed to parse. The head is now parsed with
  // the real annotation grammar and the stream restored.
  auto lambdas = [](const std::string& source) { return compileSource(source).children.size(); };
  assert(lambdas("let f = (x: int | string) => x;\n") == 1);
  assert(lambdas("let f = (g: fn(int): int) => g(1);\n") == 1);
  assert(lambdas("let f = (x: int?) => x;\n") == 1);
  // The bare-parameter form takes the same annotation grammar.
  assert(lambdas("let f = x: int | string => x;\n") == 1);
  // A parenthesized expression is still an expression, not a lambda head.
  assert(lambdas("let x = (1 + 2) * 3;\n") == 0);
  assert(lambdas("let y = (1);\n") == 0);
  assert(lambdas("let z = c ? a : b;\n") == 0);
  // A head that does not parse keeps its own diagnostic instead of being read
  // as an expression with a stray ':'.
  expectCompileErrorContaining("let f = (x: Nope) => x;\n", "unknown type name", "lambda head");
  expectCompileErrorContaining("let f = x: Nope => x;\n", "unknown type name", "lambda head");
}

void testLogicalAssignmentBytecode() {
  // `x ??= v` (PHASE 6.5 operators, compound form): read the target once,
  // compare against nil with NEQ, and short-circuit with JMP_IF_TRUE. No new
  // opcode: the same `LOADK nil` + `NEQ` + jump shape as `??`.
  Bytecode coalesce = compileSource("var x = nil;\nx ?\?= 1;\n");
  bool sawNeq = false;
  bool sawJmpIfTrue = false;
  bool sawSetGlobal = false;
  for (const Instruction& ins : coalesce.code) {
    if (ins.op == OpCode::NEQ) sawNeq = true;
    if (ins.op == OpCode::JMP_IF_TRUE) sawJmpIfTrue = true;
    if (ins.op == OpCode::SETGLOBAL) sawSetGlobal = true;
  }
  assert(sawNeq && "?\?= must compare the target against nil");
  assert(sawJmpIfTrue && "?\?= must skip the write-back when the target is not nil");
  assert(sawSetGlobal && "?\?= must write the target back");

  // `x ||= v` tests truthiness: JMP_IF_TRUE skips the assignment.
  Bytecode orAssign = compileSource("var x = 0;\nx ||= 1;\n");
  bool orJmpIfTrue = false;
  for (const Instruction& ins : orAssign.code) {
    if (ins.op == OpCode::JMP_IF_TRUE) orJmpIfTrue = true;
  }
  assert(orJmpIfTrue && "||= must skip the write-back when the target is truthy");

  // `x &&= v` tests truthiness: JMP_IF_FALSE skips the assignment.
  Bytecode andAssign = compileSource("var x = 1;\nx &&= 0;\n");
  bool andJmpIfFalse = false;
  for (const Instruction& ins : andAssign.code) {
    if (ins.op == OpCode::JMP_IF_FALSE) andJmpIfFalse = true;
  }
  assert(andJmpIfFalse && "&&= must skip the write-back when the target is falsy");

  // On an index target the element is read once (GETTABLE) and written back
  // once (SETTABLE). The array literal `[nil]` itself contributes one SETTABLE,
  // so the assignment adds exactly one of each.
  Bytecode indexed = compileSource("var a = [nil];\na[0] ?\?= 1;\n");
  int getTable = 0;
  int setTable = 0;
  for (const Instruction& ins : indexed.code) {
    if (ins.op == OpCode::GETTABLE) ++getTable;
    if (ins.op == OpCode::SETTABLE) ++setTable;
  }
  assert(getTable == 1 && "the index target must be read once");
  assert(setTable == 2 && "one SETTABLE for the literal plus one write-back");

  // The target is read once on the variable path too: one GETGLOBAL.
  int getGlobal = 0;
  for (const Instruction& ins : coalesce.code) {
    if (ins.op == OpCode::GETGLOBAL) ++getGlobal;
  }
  assert(getGlobal == 1 && "the variable target must be read once");

  expectCompiles("var x = nil;\nx ?\?= 1;\n");
  expectCompiles("var x = false;\nx ||= true;\n");
  expectCompiles("var x = true;\nx &&= false;\n");
}

void testLogicalAssignmentErrors() {
  // The target must be assignable and mutable, exactly like `=`.
  expectCompileError("let x = 1;\nx ||= 2;\n", "||= on an immutable binding");
  expectCompileError("let m = {a: nil};\nm?.a ?\?= 2;\n", "?\?= on a safe member access");
}

void testNullCoalesceBytecode() {
  // PHASE 6.5: `a ?? b` lowers to existing opcodes only (no new opcode).
  // LOADK a; LOADK nil; EQ isNil, a, nil; JMP_IF_FALSE isNil -> end;
  // <b>; MOVE a, b; end: ...  The right-hand side is skipped when `a` != nil.
  Bytecode bc = compileSource("let x = a ?? b;\n");

  bool sawEq = false;
  bool sawJmpIfFalse = false;
  for (const Instruction& instruction : bc.code) {
    if (instruction.op == OpCode::EQ) sawEq = true;
    if (instruction.op == OpCode::JMP_IF_FALSE) sawJmpIfFalse = true;
  }
  assert(sawEq && "?? must compare against nil with EQ");
  assert(sawJmpIfFalse && "?? must short-circuit with JMP_IF_FALSE");

  expectCompiles("let x = nil ?? 1 ?? 2;\n");
}

void testSafeMemberBytecode() {
  // `a?.b` lowers to EQ nil + JMP_IF_TRUE + GETTABLE, all existing opcodes.
  Bytecode bc = compileSource("let x = a?.b;\n");
  bool sawEq = false;
  bool sawJmpIfTrue = false;
  bool sawGetTable = false;
  for (const Instruction& instruction : bc.code) {
    if (instruction.op == OpCode::EQ) sawEq = true;
    if (instruction.op == OpCode::JMP_IF_TRUE) sawJmpIfTrue = true;
    if (instruction.op == OpCode::GETTABLE) sawGetTable = true;
  }
  assert(sawEq && "?. must compare the receiver against nil");
  assert(sawJmpIfTrue && "?. must skip the lookup when the receiver is nil");
  assert(sawGetTable && "?. must still perform the member lookup otherwise");

  // A plain member access must not add the nil guard.
  Bytecode plain = compileSource("let x = a.b;\n");
  bool plainHasEq = false;
  for (const Instruction& instruction : plain.code) {
    if (instruction.op == OpCode::EQ) plainHasEq = true;
  }
  assert(!plainHasEq && "plain `.` must not emit a nil guard");

  // A safe member access is not an assignment target.
  expectCompileError("a?.b = 1;\n", "safe member assignment");
}

void testSliceBytecode() {
  // `a[start:end]` lowers to a call to the hidden `$slice` helper, so slicing
  // adds no opcode to the budget (§3.3).
  Bytecode bc = compileSource("let x = [1, 2, 3][0:2];\n");
  bool sawGetGlobalSlice = false;
  for (const Instruction& instruction : bc.code) {
    if (instruction.op == OpCode::GETGLOBAL) {
      const Value& name = bc.constants[static_cast<size_t>(instruction.b)];
      if (name.isStr() && name.asStr() == "$slice") sawGetGlobalSlice = true;
    }
  }
  assert(sawGetGlobalSlice && "slicing must call the $slice helper");

  // Every form parses and compiles; an omitted bound passes nil.
  expectCompiles("let a = [1, 2, 3];\nlet b = a[:];\n");
  expectCompiles("let a = [1, 2, 3];\nlet b = a[1:];\n");
  expectCompiles("let a = [1, 2, 3];\nlet b = a[:2];\n");
  expectCompiles("let a = [1, 2, 3];\nlet b = a[0:2];\n");
  expectCompiles("let s = \"hello\";\nlet t = s[1:3];\n");
  // An optional step: `[a:b:s]`, `[::s]`, `[::-1]`.
  expectCompiles("let a = [1, 2, 3];\nlet b = a[0:3:2];\n");
  expectCompiles("let a = [1, 2, 3];\nlet b = a[::2];\n");
  expectCompiles("let a = [1, 2, 3];\nlet b = a[::-1];\n");

  // A slice is read-only.
  expectCompileError("let a = [1, 2, 3];\na[0:1] = [9];\n", "assignment to a slice");
}

void testNonNullBytecode() {
  // `a!!` lowers to a call to the hidden `$nonNull` helper (no new opcode).
  Bytecode bc = compileSource("let x = a!!;\n");
  bool sawGetGlobalNonNull = false;
  for (const Instruction& instruction : bc.code) {
    if (instruction.op == OpCode::GETGLOBAL) {
      const Value& name = bc.constants[static_cast<size_t>(instruction.b)];
      if (name.isStr() && name.asStr() == "$nonNull") sawGetGlobalNonNull = true;
    }
  }
  assert(sawGetGlobalNonNull && "!! must call the $nonNull helper");
  expectCompiles("let s: string? = \"x\";\nlet t = s!!;\n");
}

void testStructDeclEmitsNoBytecode() {
  // PHASE 6.5: a `struct` declaration is pure compile-time metadata. It must
  // emit no bytecode, so a program with the declaration has the same code as
  // the same program without it (only the literal lowers, to a map).
  Bytecode withDecl =
      compileSource("struct Point { x: int; y: int; }\nlet p = Point { x: 1, y: 2 };\n");
  Bytecode withoutDecl = compileSource("let p = {x: 1, y: 2};\n");
  assert(withDecl.code.size() == withoutDecl.code.size());
  for (size_t i = 0; i < withoutDecl.code.size(); ++i) {
    assert(withDecl.code[i].op == withoutDecl.code[i].op);
    assert(withDecl.code[i].a == withoutDecl.code[i].a);
    assert(withDecl.code[i].b == withoutDecl.code[i].b);
    assert(withDecl.code[i].c == withoutDecl.code[i].c);
  }
  assert(withDecl.numRegisters == withoutDecl.numRegisters);
}

void testStructLiteralLowersToTable() {
  // The literal is a NEWTABLE followed by one SETTABLE per field; no new
  // opcode is introduced (DEVELOPMENT.md §3.3).
  Bytecode bc = compileSource("struct Point { x: int; y: int; }\nlet p = Point { x: 1, y: 2 };\n");
  bool sawNewTable = false;
  int setTables = 0;
  for (const Instruction& ins : bc.code) {
    if (ins.op == OpCode::NEWTABLE) sawNewTable = true;
    if (ins.op == OpCode::SETTABLE) ++setTables;
  }
  assert(sawNewTable && "a struct literal must build a table");
  assert(setTables == 2 && "one SETTABLE per field");
}

void testStructErrors() {
  // A literal must match the declaration exactly.
  expectCompileError("struct P { x: int; y: int; }\nlet p = P { x: 1 };\n", "a missing field");
  expectCompileError("struct P { x: int; }\nlet p = P { x: 1, z: 2 };\n", "an unknown field");
  expectCompileError("struct P { x: int; }\nlet p = P { x: \"no\" };\n", "a wrong field type");
  // The declaration itself.
  expectCompileError("struct P { x: int; x: int; }\n", "a duplicate field");
  expectCompileError("struct P { x: int; }\nstruct P { y: int; }\n", "a duplicate struct");
  expectCompileError("fn f() { struct P { x: int; } }\n", "a nested struct declaration");
}

void testStructNamesAreUsableAsTypes() {
  // A struct name is a valid annotation, and a struct declared later in the
  // file is visible earlier, like a hoisted `fn`.
  expectCompiles("struct P { x: int; }\nlet p: P = P { x: 1 };\n");
  expectCompiles("fn make() { return P { x: 1 }; }\nstruct P { x: int; }\n");
}

void testTryCatchBytecode() {
  // `e catch d` (PHASE 6.7.3): evaluate the operand, test it with the hidden
  // `$isError` helper, and on failure evaluate the fallback and MOVE it over
  // the result. No new opcode is introduced (§3.3).
  Bytecode bc = compileSource("fn f() { return 1; }\nlet x = f() catch 0;\n");
  bool sawIsErrorCall = false;
  bool sawConditionalJump = false;
  bool sawMove = false;
  for (const Instruction& ins : bc.code) {
    if (ins.op == OpCode::CALL) sawIsErrorCall = true;
    if (ins.op == OpCode::JMP_IF_FALSE) sawConditionalJump = true;
    if (ins.op == OpCode::MOVE) sawMove = true;
  }
  assert(sawIsErrorCall && "catch must test the operand with $isError");
  assert(sawConditionalJump && "catch must branch on the failure");
  assert(sawMove && "catch must move the fallback into the result");

  // `try e`: a failed operand returns the error from the enclosing function.
  // The lowering is `CALL $isError` + `JMP_IF_FALSE` + `RETURN`.
  Bytecode tb = compileSource("fn g() { return error(\"x\"); }\nfn f() { return try g(); }\n");
  const Bytecode* fProto = nullptr;
  for (const auto& child : tb.children) {
    if (child->name == "f") fProto = child.get();
  }
  assert(fProto != nullptr);
  bool sawReturn = false;
  bool sawTryCall = false;
  for (const Instruction& ins : fProto->code) {
    if (ins.op == OpCode::CALL) sawTryCall = true;
    if (ins.op == OpCode::RETURN) sawReturn = true;
  }
  assert(sawTryCall && sawReturn);
  // The normal return must survive the conditional RETURN of `try`.
  int returns = 0;
  for (const Instruction& ins : fProto->code) {
    if (ins.op == OpCode::RETURN) ++returns;
  }
  assert(returns >= 2 && "`return try f();` must emit its own RETURN too");
}

void testTryCatchErrors() {
  // `try` propagates by returning, so it needs a function to return from.
  expectCompileError("let x = try 5;\n", "try outside a function");
  // And it is rejected inside a `defer` block, like `return`.
  expectCompileError("fn f() { defer { let x = try 5; } return 1; }\n",
                     "try inside a defer block");
  // `catch` on its own is always fine, even outside a function.
  expectCompiles("let x = error(\"a\") catch 0;\n");
}

void testVoidReturnType() {
  // `void` is a return-only annotation. A function that falls off the end or
  // uses a bare `return;` compiles, and it still emits the implicit nil return
  // (void is metadata only, so no opcode is added).
  expectCompiles("fn f(): void { print(1); }\n");
  expectCompiles("fn f(): void { return; }\n");
  expectCompiles("fn f(x: int): void { if (x > 0) { return; } print(x); }\n");

  Bytecode bc = compileSource("fn f(): void { return; }\nf();\n");
  const Bytecode* fProto = nullptr;
  for (const auto& child : bc.children) {
    if (child->name == "f") fProto = child.get();
  }
  assert(fProto != nullptr);
  bool sawReturn = false;
  for (const Instruction& ins : fProto->code) {
    if (ins.op == OpCode::RETURN) sawReturn = true;
  }
  assert(sawReturn && "a void function still emits a RETURN");

  // A void value is not a value: `var x = voidFn();` stays untyped (like
  // `var x = nil`), so a later assignment is allowed and no bogus type sticks.
  expectCompiles("fn f(): void {}\nvar x = f();\nx = 5;\n");
}

void testVoidErrors() {
  // Returning a value from a void function is rejected.
  expectCompileError("fn f(): void { return 1; }\n", "return a value from void");
  // `void` is not valid on a variable, a parameter or a struct field.
  expectCompileError("let x: void = nil;\n", "void variable");
  expectCompileError("fn f(x: void) {}\n", "void parameter");
  expectCompileError("struct S { v: void; }\n", "void struct field");
  // `void` has no value, so a nullable `void?` is meaningless.
  expectCompileError("fn f(): void? {}\n", "nullable void");
}

void testFfiTypeVocabulary() {
  // Pointers and fixed-width/unsigned integers are accepted type names
  // (PHASE 6.6). They are erased before the bytecode, so a signature using them
  // compiles exactly like one using `int`.
  expectCompiles("native fn strlen(s: cstring): size_t;\n");
  expectCompiles("native fn free(p: ptr): void;\n");
  expectCompiles("let p: ptr = nil;\n");
  expectCompiles("let s: cstring = nil;\n");

  // `nil` is the NULL of a pointer parameter, even without a `?`.
  expectCompiles("native fn free(p: ptr): void;\nfree(nil);\n");

  // `cstring` upcasts to `ptr` (to `void*`); the reverse is not implicit.
  expectCompiles("fn f(s: cstring) { let p: ptr = s; }\n");
  expectCompileError("fn f(p: ptr) { let s: cstring = p; }\n", "ptr does not downcast to cstring");

  // The integer family is mutually assignable and widens to float/double.
  expectCompiles("let a: int32 = 1;\nlet b: int = a;\nlet c: size_t = b;\nlet d: double = c;\n");
  expectCompiles("let a: uint = 1;\nlet b: int64 = a;\nlet c: float = b;\n");
  expectCompileError("let x: size_t = \"nope\";\n", "string is not an integer");
  expectCompileError("let x: ptr = 5;\n", "int is not a pointer");
  expectCompileError("let x: cstring = \"hi\";\n", "a string is not a cstring");

  // A string is not an owned `cstring` binding, but it is a valid `const char *`
  // *argument*: it is NUL-terminated and stays alive for the whole call.
  expectCompiles("native fn strlen(s: cstring): size_t;\nlet n = strlen(\"hi\");\n");
  expectCompiles("extern \"C\" { fn strlen(s: cstring): size_t; }\nprint(strlen(\"hi\"));\n");
  // A nullable string is not a valid `cstring` argument: it may be nil.
  expectCompileError("native fn strlen(s: cstring): size_t;\nlet s: string? = nil;\nstrlen(s);\n",
                     "argument 1");

  // A `native fn` return type feeds inference: the result is a `size_t`.
  expectCompiles("native fn strlen(s: cstring): size_t;\nlet n: int = strlen(nil);\n");
}

void testExternBlock() {
  // An `extern "C"` block declares C functions. Each declaration follows the
  // `native fn` path, so a block compiles to exactly the bytecode of the
  // equivalent top-level `native fn` declarations (no dedicated opcode).
  Bytecode block = compileSource("extern \"C\" {\n  fn f(): int;\n}\n");
  Bytecode native = compileSource("native fn f(): int;\n");
  assert(block.code.size() == native.code.size());
  for (size_t i = 0; i < block.code.size(); ++i) {
    assert(block.code[i].op == native.code[i].op);
    assert(block.code[i].a == native.code[i].a);
    assert(block.code[i].b == native.code[i].b);
  }

  // The declaration is hoisted, so a function may call one declared later and
  // the call is checked against the signature.
  expectCompiles(
      "fn g(): double { return h(2.0); }\n"
      "extern \"C\" {\n  fn h(x: double): double;\n}\n");

  // `extern fn ...;` is sugar for a one-entry `extern "C"` block: both spellings
  // compile to the same bytecode, so the single-line form adds no new path.
  Bytecode single = compileSource("extern fn f(): int;\n");
  assert(single.code.size() == block.code.size());
  for (size_t i = 0; i < single.code.size(); ++i) {
    assert(single.code[i].op == block.code[i].op);
    assert(single.code[i].a == block.code[i].a);
    assert(single.code[i].b == block.code[i].b);
  }
  // The single-line form hoists too, and a call is checked against it.
  expectCompiles("fn g(): int { return h(2); }\nextern fn h(x: int): int;\n");

  // A `string` parameter is a valid `const char *`, exactly like `cstring`.
  expectCompiles("extern fn strlen(s: string): size_t;\nprint(strlen(\"hi\"));\n");
  expectCompiles("extern \"C\" { fn puts(s: string): int; }\nputs(\"hi\");\n");
  // A `string` is not a valid return type: C returns a `cstring`.
  expectCompileError("extern fn f(): string;\n", "string return");
  // The single-line form is module-level metadata and bodyless, like the block.
  expectCompileError("fn g() { extern fn f(): int; }\n", "nested single extern");
  expectCompileError("extern fn f(): int { return 1; }\n", "single extern body");
  expectCompileError("extern 42;\n", "single extern without fn");

  // The FFI vocabulary is accepted inside a block, and a `void` result too.
  expectCompiles("extern \"C\" { fn free(p: ptr): void; }\nfree(nil);\n");
  expectCompiles("extern \"C\" { fn strlen(s: cstring): size_t; }\n");

  // The signature is enforced at the call site, like `native fn`.
  expectCompileError("extern \"C\" { fn f(x: int): int; }\nf();\n",
                     "extern call with too few arguments");
  expectCompileError("extern \"C\" { fn f(x: int): int; }\nf(\"s\");\n",
                     "extern call with a wrong argument type");

  // The block is module-level metadata: nesting it is an error, the ABI must be
  // "C", only `fn` declarations are allowed, and a body is rejected.
  expectCompileError("fn g() { extern \"C\" { fn f(): int; } }\n", "nested extern block");
  expectCompileError("extern \"Rust\" { fn f(): int; }\n", "unsupported ABI");
  expectCompileError("extern \"C\" { let x = 1; }\n", "non-fn inside extern");
  expectCompileError("extern \"C\" { fn f(): int { return 1; } }\n", "extern body");
  expectCompileError("extern \"C${1}\" { fn f(): int; }\n", "interpolated ABI");
}

void testExternStructByValueIsAbiGated() {
  // A struct by value crosses the C boundary only where the marshalling's ABI
  // holds: the System V AMD64 register classification. On a target whose ABI
  // passes a struct through memory (the Microsoft x64 ABI on Windows) the
  // declaration is rejected at compile time instead of crashing at the call.
  const char* source =
      "struct Pair { a: int; b: int; }\n"
      "extern \"C\" { fn f(p: Pair): int; }\n";
  if (ffi::kStructByValueSupported) {
    expectCompiles(source);
  } else {
    expectCompileError(source, "struct cannot cross the C boundary by value");
  }
}

void testExternCallbackSignatureIsRecordedOnTheProto() {
  // A callback parameter is recorded as an `isCallback` spec with its scalar
  // parameter and return names, so the runtime can build the trampoline and the
  // AOT backend (PHASE 7) can read the same shape off the proto to emit a
  // compile-time stub. `void` is the default return when none is written.
#if !OSKEL_FFI_CALLBACKS
  expectCompileError("extern \"C\" { fn apply(f: fn(int): int): int; }\n",
                     "callback");
  return;
#endif
  Bytecode bc = compileSource(
      "extern \"C\" {\n"
      "  fn apply(f: fn(int, double): int, x: int): int;\n"
      "  fn visit(f: fn(int): void): void;\n"
      "}\n");
  assert(bc.externs.size() == 2);

  const ExternSymbol& apply = bc.externs[0];
  assert(apply.name == "apply");
  assert(apply.paramTypes.size() == 2);
  assert(apply.paramTypes[0].isCallback);
  assert(apply.paramTypes[0].callbackParams.size() == 2);
  assert(apply.paramTypes[0].callbackParams[0] == "int");
  assert(apply.paramTypes[0].callbackParams[1] == "double");
  assert(apply.paramTypes[0].callbackReturn == "int");
  assert(!apply.paramTypes[1].isCallback);

  const ExternSymbol& visit = bc.externs[1];
  assert(visit.paramTypes.size() == 1);
  assert(visit.paramTypes[0].isCallback);
  assert(visit.paramTypes[0].callbackParams.size() == 1);
  assert(visit.paramTypes[0].callbackReturn == "void");

  // A callback is a parameter only; as a return type it is rejected, and a
  // non-scalar inside a callback signature too.
  expectCompileError("extern \"C\" { fn get(): fn(int): int; }\n", "callback return type");
  expectCompileError("extern \"C\" { fn apply(f: fn(map): int): int; }\n",
                     "non-scalar callback parameter");
}

void testStrictTypesRequiresAnnotations() {
  // The language is heading to strong typing with `any` as the only dynamic
  // type (BACKLOG item 43), so a missing annotation must never be read as
  // "dynamic by default": strict mode makes the author say `any`.
  expectStrictErrorContaining("fn f(a) { return a; }", "needs a type annotation in strict mode",
                              "an untyped parameter");
  expectStrictErrorContaining("fn f(a: int) { return a; }",
                              "needs a return type annotation in strict mode", "an untyped return");
  // A lambda infers its parameter types (a callback's callee, a binding's
  // annotation) and is dynamic when there is none, so it never needs an
  // annotation -- strict mode accepts it, unlike a named `fn`.
  expectCompilesStrict("let f = (x) => x;");
  expectCompilesStrict("fn f(a: int): int { let g = (x) => x; return a; }");

  // `any` is the one spelling that keeps a value dynamic, and a fully written
  // signature compiles -- including the FFI types and a struct by name.
  expectCompilesStrict("fn f(a: any): any { return a; }");
  expectCompilesStrict("fn f(a: int, b: string?): void { }");
  expectCompilesStrict("fn f(a: cstring, b: ptr): int { return 0; }");
  expectCompilesStrict("struct P { x: int }\nfn f(p: P): int { return p.x; }");
  expectCompilesStrict("fn f(a: int...): int { return 0; }");

  // The escape a migrating file uses: a loose compile keeps it building.
  expectCompiles("fn f(a) { return a; }");

  // The rule is about the signature, not the body: an annotated signature with
  // an untyped local is still accepted.
  expectCompilesStrict("fn f(a: int): int { let x = a; return x; }");
}

void testStrictIsTheDefault() {
  // The rule is the default, not a flag: a fresh Compiler rejects an
  // unannotated signature. The escapes are `setStrictTypes(false)` (a whole
  // run) and the file-level marker (one file), never an implicit default.
  auto tokens = lex("fn f(a) { return a; }");
  Parser parser(std::move(tokens), "<compiler-test>");
  auto program = parser.parseProgram();
  Compiler compiler;
  bool threw = false;
  try {
    compiler.compile(program);
  } catch (const CompileError& error) {
    threw = error.message.find("needs a type annotation in strict mode") != std::string::npos;
  }
  assert(threw && "a fresh Compiler must enforce the strict signature rule");
}

void testLooseTypesMarker() {
  // A leading comment opts the file out; nothing else does.
  assert(Compiler::sourceRequestsLooseTypes("// oskel: loose-types\nfn f(a) { return a; }") &&
         "a leading comment must opt out");
  assert(Compiler::sourceRequestsLooseTypes("\n// header\n  // oskel: loose-types\nfn f() {}") &&
         "the marker may sit in a header block");
  assert(!Compiler::sourceRequestsLooseTypes("fn f(a) { return a; }") &&
         "code without the marker stays strict");
  assert(!Compiler::sourceRequestsLooseTypes("fn f(a) { return a; } // oskel: loose-types") &&
         "a trailing comment is not a header");
  assert(!Compiler::sourceRequestsLooseTypes("let s = \"oskel: loose-types\";") &&
         "a string literal is not a comment");
  assert(!Compiler::sourceRequestsLooseTypes("// Strict is the default; see oskel: loose-types for "
                                             "the escape.\nfn f(a) { return a; }") &&
         "a comment that mentions the marker must not opt out");
  assert(!Compiler::sourceRequestsLooseTypes(
             "\n\n\n\n\n\n\n\n\n\n\n// oskel: loose-types\nfn f(a) { return a; }") &&
         "the marker must be near the top");
}

void testCyclicImportIsRejected() {
  // A cycle (a -> b -> a) must be reported as a compile error instead of
  // recursing until the compiler overflows the stack. The loader maps dotted
  // paths to fixed sources, so the cycle is exercised without touching disk.
  auto parseModule = [](const std::string& source) {
    return Parser(lex(source), "<module>").parseProgram();
  };
  // The module fixtures are unannotated and the strict rule is the default, so
  // this loader reports them as loose -- the same escape a migrating file uses.
  auto loose = [&](const std::string& source) {
    return Compiler::ImportedSource{parseModule(source), true};
  };

  Compiler compiler;
  compiler.setImportLoader([&](const std::string& path, int, int) -> Compiler::ImportedSource {
    if (path == "cyclic.a") return loose("import cyclic.b;\nfn a() { return 1; }\n");
    if (path == "cyclic.b") return loose("import cyclic.a;\nfn b() { return 2; }\n");
    throw CompileError{"module '" + path + "' not found", 1, 1};
  });

  bool threw = false;
  try {
    compiler.compile(parseModule("import cyclic.a;\n"));
  } catch (const CompileError& error) {
    threw = true;
    assert(error.message.find("cyclic import detected") != std::string::npos &&
           "the cycle must be named in the message");
  }
  assert(threw && "a cyclic import must raise a CompileError");

  // A self-import is the shortest cycle and must be caught too.
  Compiler selfCompiler;
  selfCompiler.setImportLoader([&](const std::string& path, int, int) -> Compiler::ImportedSource {
    if (path == "cyclic.self") return loose("import cyclic.self;\n");
    throw CompileError{"module '" + path + "' not found", 1, 1};
  });
  bool selfThrew = false;
  try {
    selfCompiler.compile(parseModule("import cyclic.self;\n"));
  } catch (const CompileError& error) {
    selfThrew = true;
    assert(error.message.find("cyclic import detected") != std::string::npos);
  }
  assert(selfThrew && "a self-import must raise a CompileError");
}

void testDeepAstDestructionDoesNotRecurse() {
  // The destructor frees the tree iteratively. A recursive teardown would
  // overflow the stack well before this depth, so the test locks the invariant
  // that a long operator chain stays safe to drop.
  constexpr int kDepth = 100000;
  ExprPtr root = makeExpr(LiteralExpr{}, 1, 1);
  for (int i = 0; i < kDepth; ++i) {
    UnaryExpr unary;
    unary.op = Tok::Bang;
    unary.operand = std::move(root);
    root = makeExpr(std::move(unary), 1, 1);
  }
  root.reset();
  assert(root == nullptr);
}

void testFrameWindowsComeFromOneDerivation() {
  // The VM and the JIT size a frame from `frameRegisters`/`frameLocals`, so a
  // hand-built proto that under-reports its registers still gets one slot per
  // parameter (the caller copies the arguments into R0..R(n-1)).
  Bytecode hand;
  hand.numParams = 3;
  hand.numRegisters = 0;
  assert(hand.frameRegisters() == 3);
  hand.numRegisters = 5;
  assert(hand.frameRegisters() == 5);
  hand.numLocals = -1;  // a corrupt image
  assert(hand.frameLocals() == 0);
  hand.numLocals = 4;
  assert(hand.frameLocals() == 4);

  // The compiler never reports fewer registers than parameters, so for a
  // compiled proto the derivation is just the high-water mark.
  Bytecode bc = compileSource("fn f(a, b, c) { }\n");
  const Bytecode* f = findProto(bc, "f");
  assert(f != nullptr);
  assert(f->numRegisters >= f->numParams);
  assert(f->frameRegisters() == f->numRegisters);
}

}  // namespace

int main() {
  testFrameWindowsComeFromOneDerivation();
  testCaptureLivesInTheFunctionThatUsesTheVariable();
  testNestedCaptureIsReexportedByTheMiddleFunction();
  testCapturesFollowOrderOfFirstUse();
  testVariableUsedTwiceIsCapturedOnce();
  testFunctionCapturesLocalOfTheMainChunk();
  testNothingIsCapturedFromTheOutermostFunction();
  testArithmeticAndPrint();
  testNumericConstantTypes();
  testLeftAssociativePrecedence();
  testStringConstant();
  testNewlineNormalization();
  testNewlineNormalizationKeepsPositions();
  testBoolAndNilLiterals();
  testVarWithoutInitializer();
  testModuloAndPower();
  testComparisons();
  testUnaryOperators();
  testCompoundAssignment();
  testCompoundBitwiseAssignment();
  testLetReassignment();
  testAssignment();
  testAssignmentErrorsAreSpecific();
  testConstantDeduplication();
  testIfElseJumps();
  testIfWithoutElse();
  testWhileBackpatch();
  testForBackpatch();
  testScalarAssignmentLoopHasNoArenaScope();
  testBreakAndContinueBackpatch();
  testDoWhileBackpatch();

  testBracelessBodies();
  testSwitchBytecode();
  testSwitchRangeUsesIn();
  testSwitchErrors();
  testSwitchSignedLabels();
  testDeferCompiles();
  testDeferRunsOnFallThrough();
  testDeferErrors();
  testDeferNestedConstructsCompile();
  testDeferRunsBeforeTryPropagation();
  testCatchKeepsDeferInScope();
  testBlockScopingBytecode();
  testShadowingSlots();
  testLocalImmutableAssignment();
  testLogicalShortCircuit();
  testTernary();
  testBitwiseOps();
  testFunctionProtosAndCalls();
  testFunctionHoisting();
  testMultiArgumentPrint();
  testUnsupportedConstructs();
  testPhase6ConstructsCompile();
  testNestedFunctionDeclarationsAreSupported();
  testTypeAnnotationsAreErased();
  testTypeAnnotationsAccepted();
  testUnionTypes();
  testUnionNarrowing();
  testDiagnosticSnippetAlignment();
  testDiagnosticSnippetLineEndings();
  testDiagnosticSnippetUtf8Caret();
  testRuntimeTraceElision();
  testMustUse();
  testDeprecated();
  testAnnotations();
  testTestAttribute();
  testClassSugar();
  testTypeMismatchErrors();
  testFloatLiteralRange();
  testIntegerLiteralAtInt64Min();
  testConstOverflowWarning();
  testLambdaHeadIsParsedWithTheTypeGrammar();
  testNullCoalesceBytecode();
  testLogicalAssignmentBytecode();
  testLogicalAssignmentErrors();
  testSafeMemberBytecode();
  testNonNullBytecode();
  testSliceBytecode();
  testStructDeclEmitsNoBytecode();
  testStructLiteralLowersToTable();
  testStructErrors();
  testStructNamesAreUsableAsTypes();
  testTryCatchBytecode();
  testTryCatchErrors();
  testVoidReturnType();
  testVoidErrors();
  testFfiTypeVocabulary();
  testExternBlock();
  testExternStructByValueIsAbiGated();
  testExternCallbackSignatureIsRecordedOnTheProto();
  testCyclicImportIsRejected();
  testDeepAstDestructionDoesNotRecurse();
  testStrictTypesRequiresAnnotations();
  testStrictIsTheDefault();
  testLooseTypesMarker();

  std::puts("compiler tests passed");
  return 0;
}