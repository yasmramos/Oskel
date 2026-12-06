#include "oskelint.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <variant>

#include "frontend/ast.h"
#include "frontend/cli_internal.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"
#include "vm.h"

namespace oskelint {
namespace {

// One name a scope binds. `reportable` marks a local `let`/`var`/`const`: the
// only declarations the unused and reassignment rules speak about. Parameters,
// loop variables and module globals are tracked (so a read resolves to them and
// a nested binding shadows the right name) but never reported.
struct Binding {
  std::string name;
  int line = 1;
  int col = 1;
  bool isVar = false;
  bool reportable = false;
  bool used = false;
  bool assigned = false;
  // The declaration can be deleted without changing behaviour: its initializer
  // has no observable effect. Only consulted for an unused local.
  bool removable = false;
};

// A name that starts with `_` is the language's way of saying "intentionally
// unused": `_ = f();` acknowledges a `@MustUse` discard and `_index` names a
// placeholder. Reporting those would make the rules unusable on real code.
bool isIgnored(const std::string& name) { return !name.empty() && name[0] == '_'; }

// Walks a parsed program once and reports three things:
//
//   * `builtin-shadow` — a declaration whose name is a builtin.
//   * `unused-declaration` — a local `let`/`var`/`const` that is never read.
//   * `var-never-reassigned` — a local `var` that is read but never written
//     after its declaration, so `let` would say what the code means.
//
// A declaration is the only way to introduce a name. `for ... in` binds two
// names, a parameter and a lambda parameter bind one, and a `class`/`struct`/
// `enum` binds its own. A bodyless declaration (`native fn`, `extern "C"`)
// names its parameters for the signature only, so they bind nothing here.
//
// Module globals are never reported: a `let` at the top level is part of the
// module's public surface and another module may read it, and a top-level `var`
// may be assigned from a function declared before it. Only a name a block owns
// is the tool's business.
class LintWalker {
 public:
  LintWalker(const std::unordered_set<std::string>& builtins, std::vector<Diagnostic>& out)
      : builtins_(builtins), out_(out) {}

  void walkProgram(const StmtPtr& program) { walkStmt(program); }

 private:
  void add(const std::string& rule, const std::string& message, int line, int col,
           bool fixable = false) {
    Diagnostic diagnostic;
    diagnostic.rule = rule;
    diagnostic.message = message;
    diagnostic.line = line;
    diagnostic.col = col;
    diagnostic.fixable = fixable;
    out_.push_back(std::move(diagnostic));
  }

  void pushScope() { scopes_.emplace_back(); }

  void popScope() {
    for (const Binding& binding : scopes_.back()) {
      if (!binding.reportable || isIgnored(binding.name)) continue;
      if (!binding.used) {
        add("unused-declaration", "'" + binding.name + "' is declared but never used", binding.line,
            binding.col, binding.removable);
      } else if (binding.isVar && !binding.assigned) {
        add("var-never-reassigned",
            "'" + binding.name + "' is declared 'var' but never reassigned; use 'let'",
            binding.line, binding.col, true);
      }
    }
    scopes_.pop_back();
  }

  Binding* resolve(const std::string& name) {
    for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
      for (auto binding = scope->rbegin(); binding != scope->rend(); ++binding) {
        if (binding->name == name) return &*binding;
      }
    }
    return nullptr;
  }

  // Declares `name` in the current scope and reports a builtin shadow unless
  // the caller already decided the declaration is the re-export idiom.
  void declare(const std::string& name, int line, int col, bool isVar, bool reportable,
               bool checkShadow = true, bool removable = false) {
    if (name.empty() || scopes_.empty()) return;
    if (checkShadow && builtins_.find(name) != builtins_.end()) {
      add("builtin-shadow", "'" + name + "' shadows the builtin '" + name + "'", line, col);
    }
    scopes_.back().push_back(Binding{name, line, col, isVar, reportable, false, false, removable});
  }

  // A declaration is the re-export idiom when its initializer is exactly a read
  // of the same name. Anything else (a literal, a call, a different name) is a
  // real shadow.
  static bool isReexport(const std::string& name, const ExprPtr& init) {
    if (!init) return false;
    const auto* variable = std::get_if<VariableExpr>(&init->node);
    return variable != nullptr && variable->name == name;
  }

  // An initializer whose evaluation cannot be observed: a literal, an array,
  // map or struct literal of such values, or a lambda (creating a closure does
  // not run its body). A call, an index, a member read or an arithmetic
  // expression can raise or read a global, so an unused declaration that uses
  // one stays a diagnostic instead of being deleted.
  static bool isPureInitializer(const ExprPtr& expr) {
    if (!expr) return true;
    return std::visit(
        [](const auto& node) -> bool {
          using T = std::decay_t<decltype(node)>;
          if constexpr (std::is_same_v<T, LiteralExpr>) {
            return true;
          } else if constexpr (std::is_same_v<T, ArrayExpr>) {
            for (const ExprPtr& element : node.elements) {
              if (!isPureInitializer(element)) return false;
            }
            return true;
          } else if constexpr (std::is_same_v<T, MapExpr>) {
            for (const MapEntry& entry : node.entries) {
              if (!isPureInitializer(entry.keyExpr) || !isPureInitializer(entry.value)) {
                return false;
              }
            }
            return true;
          } else if constexpr (std::is_same_v<T, StructLitExpr>) {
            for (const StructLitEntry& entry : node.entries) {
              if (!isPureInitializer(entry.value)) return false;
            }
            return true;
          } else if constexpr (std::is_same_v<T, LambdaExpr>) {
            return true;
          }
          return false;
        },
        expr->node);
  }

  void walkStmt(const StmtPtr& stmt) {
    if (!stmt) return;
    std::visit(
        [&](const auto& node) {
          using T = std::decay_t<decltype(node)>;
          if constexpr (std::is_same_v<T, LetStmt>) {
            // The initializer runs before the name exists, so a self-read
            // (`var x = x;`) resolves to the outer binding.
            walkExpr(node.init);
            const bool local = scopes_.size() > 1;
            declare(node.name, stmt->line, stmt->col, node.kind == Tok::Var, local,
                    !isReexport(node.name, node.init), isPureInitializer(node.init));
          } else if constexpr (std::is_same_v<T, FnDeclStmt>) {
            declare(node.name, stmt->line, stmt->col, false, false);
            // A bodyless declaration (`native fn`, `extern "C"`) names a
            // parameter for the signature only; nothing is bound.
            if (node.body) {
              pushScope();
              for (const Param& param : node.params) {
                declare(param.name, stmt->line, stmt->col, false, false);
              }
              walkStmt(node.body);
              popScope();
            }
          } else if constexpr (std::is_same_v<T, StructDeclStmt> ||
                               std::is_same_v<T, EnumDeclStmt>) {
            // An enum binds its name like a struct does; its members live under
            // it (`len.A`), so they cannot shadow a builtin on their own.
            declare(node.name, stmt->line, stmt->col, false, false);
          } else if constexpr (std::is_same_v<T, BlockStmt>) {
            pushScope();
            for (const StmtPtr& inner : node.stmts) walkStmt(inner);
            popScope();
          } else if constexpr (std::is_same_v<T, IfStmt>) {
            walkExpr(node.condition);
            walkStmt(node.thenBranch);
            walkStmt(node.elseBranch);
          } else if constexpr (std::is_same_v<T, WhileStmt>) {
            walkExpr(node.condition);
            walkStmt(node.body);
          } else if constexpr (std::is_same_v<T, DoWhileStmt>) {
            walkStmt(node.body);
            walkExpr(node.condition);
          } else if constexpr (std::is_same_v<T, ForStmt>) {
            // The init declaration belongs to the loop, not the enclosing
            // block, so `for (var i = ...)` does not leak `i`.
            pushScope();
            walkStmt(node.init);
            walkExpr(node.condition);
            walkExpr(node.step);
            walkStmt(node.body);
            popScope();
          } else if constexpr (std::is_same_v<T, ForInStmt>) {
            walkExpr(node.iterable);
            pushScope();
            declare(node.var, stmt->line, stmt->col, false, false);
            declare(node.valueVar, stmt->line, stmt->col, false, false);
            walkStmt(node.body);
            popScope();
          } else if constexpr (std::is_same_v<T, ReturnStmt>) {
            walkExpr(node.value);
          } else if constexpr (std::is_same_v<T, ExprStmt>) {
            walkExpr(node.expr);
          } else if constexpr (std::is_same_v<T, SwitchStmt>) {
            walkExpr(node.subject);
            for (const SwitchCase& entry : node.cases) {
              for (const ExprPtr& value : entry.values) walkExpr(value);
              walkStmt(entry.body);
            }
            walkStmt(node.defaultBody);
          } else if constexpr (std::is_same_v<T, DeferStmt>) {
            walkStmt(node.body);
          } else if constexpr (std::is_same_v<T, ExternBlockStmt>) {
            // Each declaration binds the C symbol's Oskel name; its parameters
            // are the C side's, not names this program can refer to.
            for (const FnDeclStmt& decl : node.decls) {
              declare(decl.name, stmt->line, stmt->col, false, false);
            }
          }
          // AnnotationDeclStmt lives in the `@` namespace, and BreakStmt,
          // ContinueStmt and ImportStmt bind no value name.
        },
        stmt->node);
  }

  void walkExpr(const ExprPtr& expr) {
    if (!expr) return;
    std::visit(
        [&](const auto& node) {
          using T = std::decay_t<decltype(node)>;
          if constexpr (std::is_same_v<T, VariableExpr>) {
            if (Binding* binding = resolve(node.name)) binding->used = true;
          } else if constexpr (std::is_same_v<T, AssignExpr>) {
            // A plain `=` writes without reading; a compound operator and
            // `++`/`--` read the old value too, so they count as a use.
            const auto* target = std::get_if<VariableExpr>(&node.target->node);
            if (target != nullptr) {
              if (Binding* binding = resolve(target->name)) {
                binding->assigned = true;
                if (node.op != Tok::Eq) binding->used = true;
              }
            } else {
              walkExpr(node.target);
            }
            walkExpr(node.value);
          } else if constexpr (std::is_same_v<T, InterpExpr>) {
            for (const InterpPart& part : node.parts) {
              if (const auto* inner = std::get_if<ExprPtr>(&part.content)) walkExpr(*inner);
            }
          } else if constexpr (std::is_same_v<T, ArrayExpr>) {
            for (const ExprPtr& element : node.elements) walkExpr(element);
          } else if constexpr (std::is_same_v<T, MapExpr>) {
            for (const MapEntry& entry : node.entries) {
              walkExpr(entry.keyExpr);
              walkExpr(entry.value);
            }
          } else if constexpr (std::is_same_v<T, StructLitExpr>) {
            for (const StructLitEntry& entry : node.entries) walkExpr(entry.value);
          } else if constexpr (std::is_same_v<T, UnaryExpr>) {
            walkExpr(node.operand);
          } else if constexpr (std::is_same_v<T, BinaryExpr>) {
            walkExpr(node.lhs);
            walkExpr(node.rhs);
          } else if constexpr (std::is_same_v<T, TernaryExpr>) {
            walkExpr(node.condition);
            walkExpr(node.thenExpr);
            walkExpr(node.elseExpr);
          } else if constexpr (std::is_same_v<T, CallExpr>) {
            walkExpr(node.callee);
            for (const ExprPtr& arg : node.args) walkExpr(arg);
          } else if constexpr (std::is_same_v<T, IndexExpr>) {
            walkExpr(node.object);
            walkExpr(node.index);
          } else if constexpr (std::is_same_v<T, SliceExpr>) {
            walkExpr(node.object);
            walkExpr(node.start);
            walkExpr(node.end);
            walkExpr(node.step);
          } else if constexpr (std::is_same_v<T, MemberExpr>) {
            walkExpr(node.object);
          } else if constexpr (std::is_same_v<T, NonNullExpr>) {
            walkExpr(node.operand);
          } else if constexpr (std::is_same_v<T, AwaitExpr>) {
            walkExpr(node.operand);
          } else if constexpr (std::is_same_v<T, SpawnExpr>) {
            walkExpr(node.operand);
          } else if constexpr (std::is_same_v<T, RangeExpr>) {
            walkExpr(node.start);
            walkExpr(node.end);
          } else if constexpr (std::is_same_v<T, TryExpr>) {
            walkExpr(node.operand);
          } else if constexpr (std::is_same_v<T, CatchExpr>) {
            walkExpr(node.operand);
            walkExpr(node.fallback);
          } else if constexpr (std::is_same_v<T, LambdaExpr>) {
            pushScope();
            for (const Param& param : node.params) {
              declare(param.name, expr->line, expr->col, false, false);
            }
            walkStmt(node.body);
            popScope();
          }
          // LiteralExpr and YieldExpr are leaves.
        },
        expr->node);
  }

  const std::unordered_set<std::string>& builtins_;
  std::vector<Diagnostic>& out_;
  std::vector<std::vector<Binding>> scopes_;
};

}  // namespace

const std::unordered_set<std::string>& builtinNames() {
  static const std::unordered_set<std::string> names = [] {
    // The engine installs the standard library itself, so asking it is the one
    // way to get the names without a second list that could drift.
    VM vm;
    std::unordered_set<std::string> result;
    for (const auto& entry : vm.globals()) result.insert(entry.first);
    return result;
  }();
  return names;
}

const std::vector<std::string>& ruleNames() {
  static const std::vector<std::string> names = {"builtin-shadow", "unused-declaration",
                                                 "var-never-reassigned"};
  return names;
}

std::vector<Diagnostic> lint(const std::string& source, const std::string& where,
                             std::string& parseError, const ModuleScanners* scanners,
                             const Config& config) {
  parseError.clear();
  std::vector<Diagnostic> diagnostics;
  try {
    Parser parser(lex(source), where);
    if (scanners != nullptr) installModuleProbes(parser, *scanners);
    StmtPtr program = parser.parseProgram();
    LintWalker walker(builtinNames(), diagnostics);
    walker.walkProgram(program);
  } catch (const std::exception& error) {
    // A program the compiler rejects is not a lint question: report its error
    // and let the caller print it, so `oskelint` and `oskel` agree on validity.
    parseError = error.what();
    diagnostics.clear();
    return diagnostics;
  }
  // A scope closes after the statements it holds, so a diagnostic about a
  // declaration is appended when the block ends. Sorting by position keeps the
  // output in source order, and the rule name breaks a tie at one declaration.
  std::stable_sort(diagnostics.begin(), diagnostics.end(),
                   [](const Diagnostic& left, const Diagnostic& right) {
                     if (left.line != right.line) return left.line < right.line;
                     if (left.col != right.col) return left.col < right.col;
                     return left.rule < right.rule;
                   });
  if (!config.disabled.empty()) {
    diagnostics.erase(std::remove_if(diagnostics.begin(), diagnostics.end(),
                                     [&config](const Diagnostic& diagnostic) {
                                       return config.disabled.count(diagnostic.rule) != 0;
                                     }),
                      diagnostics.end());
  }
  return diagnostics;
}

std::string format(const Diagnostic& diagnostic, const std::string& where) {
  return where + ":" + std::to_string(diagnostic.line) + ":" +
         std::to_string(diagnostic.col) + ": warning: " + diagnostic.message + " [" +
         diagnostic.rule + "]";
}

}  // namespace oskelint
