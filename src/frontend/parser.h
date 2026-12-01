#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "frontend/ast.h"
#include "frontend/lexer.h"

class Parser {
 public:
  explicit Parser(std::vector<Token> tokens, std::string where = "<source>");

  // Parses a whole program: a sequence of statements until end of input.
  StmtPtr parseProgram();

  // Fold `const` declarations after the program has been parsed: evaluate
  // each const initializer at compile time and replace uses of the constant
  // in the top-level statements with literal nodes (see foldConstant).
  void resolveTopLevelConsts(StmtPtr& program);

  // RAII helper: marks the parser as being at program statement level so
  // top-level `const` initializers skip eager folding (they are folded by
  // resolveTopLevelConsts after the whole program is parsed). Nested blocks
  // clear the flag again, keeping their eager per-statement folding.
  class TopLevelScope {
   public:
    explicit TopLevelScope(bool& flag);
    ~TopLevelScope();
    TopLevelScope(const TopLevelScope&) = delete;
    TopLevelScope& operator=(const TopLevelScope&) = delete;

   private:
    bool& flag_;
    bool previous_;
  };

  // Parses a single expression (optionally followed by ';') and requires the
  // end of input. Used by the REPL and by string interpolation.
  ExprPtr parseFullExpression();

  // Makes the `struct` names declared by earlier REPL entries visible to this
  // parser, so a literal (`Point { ... }`) or an annotation written in a later
  // entry is still recognized. A file parse never needs this: every struct is
  // declared in the same source. Only `structNames_` is seeded, so re-declaring
  // a struct in a later entry stays allowed, exactly like redefining a `let`
  // or a `fn`.
  void seedStructNames(const std::unordered_set<std::string>& names) {
    structNames_.insert(names.begin(), names.end());
  }

  // Makes the `class` names declared by earlier REPL entries visible to this
  // parser, so a class name used as a type annotation in a later entry is still
  // recognized (a class desugars to a top-level `fn`, so the parser has no
  // other way to know the name denotes a type). A file parse never needs this.
  void seedClassNames(const std::unordered_set<std::string>& names) {
    classNames_.insert(names.begin(), names.end());
  }

  const std::string& where() const { return where_; }

  // Non-fatal diagnostics raised while folding `const` initializers. An integer
  // overflow in a constant expression wraps around (docs/language.md §2.3), so
  // the program still compiles and runs; the warning just surfaces a value that
  // is almost always a mistake. The CLI prints these to stderr.
  const std::vector<Warning>& warnings() const { return warnings_; }

 private:
  std::vector<Token> tokens_;
  size_t pos_ = 0;
  std::string where_;
  // Records a fold-time warning, ignoring an exact duplicate so a const that
  // `resolveTopLevelConsts` retries does not report the same site twice.
  void warn(const std::string& message, int line, int col) const {
    for (const Warning& existing : warnings_) {
      if (existing.line == line && existing.col == col && existing.message == message) return;
    }
    warnings_.push_back(Warning{message, line, col});
  }
  // Fold-time warnings (see `warn`). `mutable` because `foldConstant` is const.
  mutable std::vector<Warning> warnings_;
  // Folded values of `const` declarations seen so far, used by the parser to
  // evaluate constant expressions at parse time (see foldConstant).
  std::unordered_map<std::string, Value> constValues_;
  // Names of the `struct` types declared so far (PHASE 6.5). A struct name is
  // accepted as a type annotation and lets `Name { ... }` be recognized as a
  // struct literal instead of a variable followed by a block (which would
  // otherwise be ambiguous in `for x in name { ... }`).
  std::unordered_set<std::string> structNames_;
  // Names of the `struct` types actually declared during this parse. Kept
  // apart from `structNames_` (which also holds pre-scanned names) so a
  // redeclaration in the same file is caught while a name merely made visible
  // by the pre-scan is not mistaken for one.
  std::unordered_set<std::string> declaredStructs_;
  // Names of the `class` types declared during this parse, for the same reason
  // as `declaredStructs_`. A class name is a valid type annotation, so it is
  // kept in `classNames_` (not `structNames_`); a class and a struct may still
  // not share a name, and the two sets are checked against each other in both
  // declaration orders.
  std::unordered_set<std::string> declaredClasses_;
  // Names of the `class` types visible as type annotations. Pre-scanned in
  // `parseProgram` (like `structNames_`) so an annotation written before the
  // declaration is accepted, and seeded by the REPL across entries.
  std::unordered_set<std::string> classNames_;
  // True while parseProgram is running at statement level: top-level consts
  // are folded later in resolveTopLevelConsts (after the whole program was
  // parsed), so nested blocks keep folding eagerly during parsing.
  bool atTopLevel_ = false;
  // Number of enclosing `{ ... }` blocks being parsed. `import` is only valid
  // at depth 0 (a program's top level), so an import nested in a block or a
  // function body is rejected at parse time.
  int nestingDepth_ = 0;
  // Current recursion depth of the expression/statement/type walk. The
  // recursive-descent parser consumes one C++ frame per nested construct, so a
  // deeply nested source (e.g. thousands of `(` or `[`) would otherwise
  // overflow the stack and crash instead of reporting an error. Every
  // recursive entry point raises a `CompileError` once this exceeds
  // `kMaxParseDepth` (see DepthGuard). `mutable` so the guard also works from
  // the `const` constant-folding walk.
  mutable int depth_ = 0;

  // RAII guard for the recursive walk. Constructing it enters one nesting level
  // and throws `CompileError` past `kMaxParseDepth`; destroying it leaves the
  // level. Every recursive entry point (expression, statement and type parsing)
  // holds one for the duration of its call, so the depth tracks the real C++
  // stack usage and no input can overflow it.
  class DepthGuard {
   public:
    explicit DepthGuard(const Parser& parser);
    ~DepthGuard();
    DepthGuard(const DepthGuard&) = delete;
    DepthGuard& operator=(const DepthGuard&) = delete;

   private:
    const Parser& parser_;
  };

  bool foldConstant(const Expr& expr, Value& out, std::string& reason) const;

  const Token& peek(size_t ahead = 0) const;
  const Token& previous() const;
  bool check(Tok type) const;
  bool match(Tok type);
  const Token& advance();
  const Token& consume(Tok type, const std::string& message);
  [[noreturn]] void error(const Token& token, const std::string& message) const;
  static std::string describe(const Token& token);

  StmtPtr parseStatement();
  StmtPtr parseVarDecl();
  // `@MustUse fn f() ...` (PHASE 6.7.5): `mustUse` is true when an attribute
  // was parsed before the declaration. Attributes are metadata, so they are
  // stored on the node and never reach the bytecode.
  StmtPtr parseFnDecl(bool mustUse = false);
  // `native fn name(params): ret;` (PHASE 6.5): a bodyless declaration that
  // binds a name to a host-registered native function.
  StmtPtr parseNativeDecl(bool mustUse = false);
  // One or more `@name` attributes before a declaration (PHASE 6.7.5). Only
  // `@MustUse` is known; any other attribute is a compile error. The caller has
  // already consumed the `@`.
  bool parseAttributes();
  // `@MustUse fn f() ...` / `@MustUse native fn f();` (PHASE 6.7.5): parses the
  // attribute list and then the declaration it annotates.
  StmtPtr parseAttributedDecl();
  // `extern "C" { fn ...; }` or `extern fn ...;` (PHASE 6.6): C declarations.
  StmtPtr parseExternDecl();
  // `asm fn name(params): ret { mnemonic operands; ... }` (PHASE 11). The
  // declaration is a native binding whose body is x86-64 assembly. It is
  // module-level metadata like `native fn` and `extern "C"`: the parser keeps
  // the instructions target-neutral, the AOT backend assembles them and the VM
  // reports that they need a native build.
  StmtPtr parseAsmDecl();
  AsmInstruction parseAsmInstruction();
  AsmOperand parseAsmOperand();
  // One bodyless `fn name(params): ret;` in an `extern` declaration. The caller
  // has already consumed the `fn`.
  FnDeclStmt parseExternFnDecl();
  // `struct Name { field: T; ... }` (PHASE 6.5). A data-only declaration.
  StmtPtr parseStructDecl();
  // `class Name { field: T; ...; fn method(...) { ... } }`. A class is sugar
  // over the map-plus-closures idiom: the parser desugars it into an ordinary
  // top-level constructor function, so no AST node, opcode, compiler or VM
  // change is involved (see the definition).
  StmtPtr parseClassDecl();
  // Body that follows a `=>`: a `{ ... }` block, or a single expression that
  // is desugared into a block holding one `return`. `arrow` is the `=>` token.
  StmtPtr parseFunctionBody(const Token& arrow);
  StmtPtr parseIf();
  StmtPtr parseWhile();
  StmtPtr parseDoWhile();
  StmtPtr parseFor();
  // Body of a control-flow statement: a `{ ... }` block, or a single statement
  // wrapped in a block, so the AST/compiler/bytecode match the brace form.
  StmtPtr parseBody();
  StmtPtr parseReturn();
  StmtPtr parseDefer();
  StmtPtr parseImport();
  StmtPtr parseSwitch();
  std::string parseImportPath();
  StmtPtr parseBlock();
  StmtPtr parseExpressionStatement();

  ExprPtr parseExpression();
  ExprPtr parseAssignment();
  ExprPtr parseTernary();
  ExprPtr parseCatch();
  ExprPtr parseNullCoalesce();
  ExprPtr parseOr();
  ExprPtr parseAnd();
  ExprPtr parseBitOr();
  ExprPtr parseBitXor();
  ExprPtr parseBitAnd();
  ExprPtr parseEquality();
  ExprPtr parseComparison();
  ExprPtr parseShift();
  ExprPtr parseRange();
  ExprPtr parseAdditive();
  ExprPtr parseMultiplicative();
  ExprPtr parsePower();
  ExprPtr parseUnary();
  ExprPtr parsePostfix();
  ExprPtr parsePrimary();
  // Parses the `{ field: value, ... }` body of a struct literal whose type
  // name has already been consumed. The parser only builds the node; checking
  // the field names and types against the declaration is the compiler's job.
  ExprPtr parseStructLiteralBody(const std::string& typeName, int line, int col);
  // True when the upcoming tokens start a lambda: `x =>` or `(a, b) =>`.
  bool atLambda() const;
  ExprPtr parseLambda();

  ExprPtr buildString(const Token& token);
  std::vector<Param> parseParams(bool allowBareEllipsis = false, bool* outCVariadic = nullptr);
  // Parses an optional `: <type>` annotation after a name (variable, parameter
  // or return type). Returns an empty TypeRef when no `:` is present. Rejects
  // unknown type names at parse time.
  TypeRef parseTypeAnnotation(bool allowVoid = false);
  // One alternative of a union type (or a whole type when there is no `|`).
  TypeRef parseTypeAlternative(bool allowVoid);
};
