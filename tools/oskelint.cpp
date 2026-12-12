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

// What a binding is known to hold, for the opt-in truthiness rule. Only the
// shapes the parser or a literal make certain are tracked: a call, an index or
// an `any` annotation is Unknown, and a nullable annotation is Unknown too
// because `if (s)` on `string?` is a legitimate nil check.
enum class ValueKind { Unknown, Bool, Nil, Number, String, Array, Map, Range, Function, Error };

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
  ValueKind kind = ValueKind::Unknown;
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
               bool checkShadow = true, bool removable = false,
               ValueKind kind = ValueKind::Unknown) {
    if (name.empty() || scopes_.empty()) return;
    if (checkShadow && builtins_.find(name) != builtins_.end()) {
      add("builtin-shadow", "'" + name + "' shadows the builtin '" + name + "'", line, col);
    }
    scopes_.back().push_back(
        Binding{name, line, col, isVar, reportable, false, false, removable, kind});
  }

  static ValueKind kindOfType(const TypeRef& type) {
    if (type.name.empty() || type.nullable || !type.alternatives.empty()) {
      return ValueKind::Unknown;
    }
    if (type.name == "bool") return ValueKind::Bool;
    if (type.name == "nil") return ValueKind::Nil;
    if (type.name == "int" || type.name == "double" || type.name == "float") {
      return ValueKind::Number;
    }
    if (type.name == "string" || type.name == "cstring") return ValueKind::String;
    if (type.name == "array") return ValueKind::Array;
    if (type.name == "map") return ValueKind::Map;
    if (type.name == "range") return ValueKind::Range;
    if (type.name == "fn" || type.name == "function") return ValueKind::Function;
    if (type.name == "error") return ValueKind::Error;
    return ValueKind::Unknown;
  }

  static const char* kindName(ValueKind kind) {
    switch (kind) {
      case ValueKind::Bool:
        return "bool";
      case ValueKind::Nil:
        return "nil";
      case ValueKind::Number:
        return "number";
      case ValueKind::String:
        return "string";
      case ValueKind::Array:
        return "array";
      case ValueKind::Map:
        return "map";
      case ValueKind::Range:
        return "range";
      case ValueKind::Function:
        return "function";
      case ValueKind::Error:
        return "error";
      default:
        return "value";
    }
  }

  static std::string kindHint(ValueKind kind) {
    switch (kind) {
      case ValueKind::Array:
      case ValueKind::Map:
        return "use `len(x) > 0` to test emptiness";
      case ValueKind::String:
        return "use `len(s) > 0` or `s != nil`";
      case ValueKind::Number:
        return "use `n != 0`";
      case ValueKind::Range:
        return "use `.length > 0`";
      case ValueKind::Function:
        return "use `f != nil`";
      case ValueKind::Error:
        return "use `isError(e)`";
      default:
        return "";
    }
  }

  // The kind of an expression when the parser or a literal makes it certain.
  // A call to an unknown function, an index or an `any` is Unknown on purpose:
  // the rule must not guess.
  ValueKind kindOf(const ExprPtr& expr) {
    if (!expr) return ValueKind::Unknown;
    return std::visit(
        [&](const auto& node) -> ValueKind {
          using T = std::decay_t<decltype(node)>;
          if constexpr (std::is_same_v<T, LiteralExpr>) {
            if (node.value.isNil()) return ValueKind::Nil;
            if (node.value.isBool()) return ValueKind::Bool;
            if (node.value.isNumber()) return ValueKind::Number;
            if (node.value.isStr()) return ValueKind::String;
            if (node.value.isError()) return ValueKind::Error;
            if (node.value.isArray()) return ValueKind::Array;
            if (node.value.isMap()) return ValueKind::Map;
            if (node.value.isRange()) return ValueKind::Range;
            return ValueKind::Unknown;
          } else if constexpr (std::is_same_v<T, InterpExpr>) {
            return ValueKind::String;
          } else if constexpr (std::is_same_v<T, ArrayExpr>) {
            return ValueKind::Array;
          } else if constexpr (std::is_same_v<T, MapExpr>) {
            return ValueKind::Map;
          } else if constexpr (std::is_same_v<T, StructLitExpr>) {
            return ValueKind::Map;
          } else if constexpr (std::is_same_v<T, RangeExpr>) {
            return ValueKind::Range;
          } else if constexpr (std::is_same_v<T, LambdaExpr>) {
            return ValueKind::Function;
          } else if constexpr (std::is_same_v<T, VariableExpr>) {
            const Binding* binding = resolve(node.name);
            return binding != nullptr ? binding->kind : ValueKind::Unknown;
          } else if constexpr (std::is_same_v<T, NonNullExpr>) {
            return kindOf(node.operand);
          } else if constexpr (std::is_same_v<T, TryExpr>) {
            return kindOf(node.operand);
          } else if constexpr (std::is_same_v<T, CatchExpr>) {
            const ValueKind operand = kindOf(node.operand);
            const ValueKind fallback = kindOf(node.fallback);
            return operand == fallback ? operand : ValueKind::Unknown;
          } else if constexpr (std::is_same_v<T, SliceExpr>) {
            return kindOf(node.object);
          } else if constexpr (std::is_same_v<T, UnaryExpr>) {
            if (node.op == Tok::Bang) return ValueKind::Bool;
            if (node.op == Tok::Minus || node.op == Tok::Plus || node.op == Tok::Tilde) {
              return kindOf(node.operand) == ValueKind::Number ? ValueKind::Number
                                                               : ValueKind::Unknown;
            }
            return ValueKind::Unknown;
          } else if constexpr (std::is_same_v<T, BinaryExpr>) {
            switch (node.op) {
              case Tok::EqEq:
              case Tok::BangEq:
              case Tok::Lt:
              case Tok::LtEq:
              case Tok::Gt:
              case Tok::GtEq:
              case Tok::In:
                return ValueKind::Bool;
              case Tok::Plus: {
                const ValueKind left = kindOf(node.lhs);
                const ValueKind right = kindOf(node.rhs);
                if (left == ValueKind::Number && right == ValueKind::Number) {
                  return ValueKind::Number;
                }
                if (left == ValueKind::String && right == ValueKind::String) {
                  return ValueKind::String;
                }
                if (left == ValueKind::Array && right == ValueKind::Array) {
                  return ValueKind::Array;
                }
                return ValueKind::Unknown;
              }
              case Tok::Minus:
              case Tok::Star:
              case Tok::Slash:
              case Tok::Percent:
              case Tok::StarStar:
              case Tok::Amp:
              case Tok::Pipe:
              case Tok::Caret:
              case Tok::Shl:
              case Tok::Shr:
                return kindOf(node.lhs) == ValueKind::Number &&
                               kindOf(node.rhs) == ValueKind::Number
                           ? ValueKind::Number
                           : ValueKind::Unknown;
              default:
                return ValueKind::Unknown;
            }
          } else if constexpr (std::is_same_v<T, TernaryExpr>) {
            const ValueKind thenKind = kindOf(node.thenExpr);
            const ValueKind elseKind = kindOf(node.elseExpr);
            return thenKind == elseKind ? thenKind : ValueKind::Unknown;
          } else if constexpr (std::is_same_v<T, MatchExpr>) {
            // Every arm has to answer the same kind for the value to have one.
            ValueKind common = ValueKind::Unknown;
            bool first = true;
            for (const MatchArm& arm : node.arms) {
              if (!arm.value) return ValueKind::Unknown;
              const ValueKind armKind = kindOf(arm.value);
              if (first) {
                common = armKind;
                first = false;
              } else if (armKind != common) {
                return ValueKind::Unknown;
              }
            }
            if (node.defaultValue) {
              const ValueKind defaultKind = kindOf(node.defaultValue);
              if (first) {
                common = defaultKind;
              } else if (defaultKind != common) {
                return ValueKind::Unknown;
              }
            }
            return common;
          } else if constexpr (std::is_same_v<T, MemberExpr>) {
            if (node.name == "length") return ValueKind::Number;
            return ValueKind::Unknown;
          } else if constexpr (std::is_same_v<T, CallExpr>) {
            const auto* callee = std::get_if<VariableExpr>(&node.callee->node);
            if (callee == nullptr || builtins_.count(callee->name) == 0) {
              return ValueKind::Unknown;
            }
            const std::string& name = callee->name;
            if (name == "len" || name == "ord" || name == "int" || name == "float" ||
                name == "double" || name == "time" || name == "clock" || name == "random") {
              return ValueKind::Number;
            }
            if (name == "str" || name == "repr" || name == "chr" || name == "type") {
              return ValueKind::String;
            }
            if (name == "bool" || name == "isError") return ValueKind::Bool;
            if (name == "error") return ValueKind::Error;
            if (name == "args") return ValueKind::Array;
            return ValueKind::Unknown;
          }
          return ValueKind::Unknown;
        },
        expr->node);
  }

  // The opt-in rule: a condition whose value is known to be a non-bool is
  // always truthy in Oskel, so `if (items)` is not the emptiness test another
  // language taught. Nil is excluded: `if (x)` is the idiomatic nil check.
  void checkTruthy(const ExprPtr& expr, const std::string& context) {
    if (!expr) return;
    const ValueKind kind = kindOf(expr);
    if (kind == ValueKind::Unknown || kind == ValueKind::Bool || kind == ValueKind::Nil) return;
    std::string subject = "a value";
    if (const auto* variable = std::get_if<VariableExpr>(&expr->node)) {
      subject = "'" + variable->name + "'";
    }
    add("truthy-condition",
        "the " + context + " condition tests " + subject + " of type '" + kindName(kind) +
            "', which is always truthy in Oskel (only false and nil are falsy); " + kindHint(kind),
        expr->line, expr->col);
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

  // Walks a `match` pattern: its fixed values are read, and every name it binds
  // is declared in the arm's scope so a shadow is reported like any other.
  void walkPattern(const PatternPtr& pattern) {
    if (!pattern) return;
    std::visit(
        [&](const auto& node) {
          using T = std::decay_t<decltype(node)>;
          if constexpr (std::is_same_v<T, LiteralPattern>) {
            walkExpr(node.value);
          } else if constexpr (std::is_same_v<T, RangePattern>) {
            walkExpr(node.begin);
            walkExpr(node.end);
          } else if constexpr (std::is_same_v<T, BindingPattern>) {
            declare(node.name, pattern->line, pattern->col, false, false);
          } else if constexpr (std::is_same_v<T, ErrorPattern>) {
            if (!node.binding.empty()) {
              declare(node.binding, pattern->line, pattern->col, false, false);
            }
          } else if constexpr (std::is_same_v<T, StructPattern>) {
            for (const auto& field : node.fields) walkPattern(field.second);
          } else if constexpr (std::is_same_v<T, ArrayPattern>) {
            for (const PatternPtr& element : node.elements) walkPattern(element);
            walkPattern(node.rest);
          }
        },
        pattern->node);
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
            const ValueKind kind =
                node.type.name.empty() ? kindOf(node.init) : kindOfType(node.type);
            declare(node.name, stmt->line, stmt->col, node.kind == Tok::Var, local,
                    !isReexport(node.name, node.init), isPureInitializer(node.init), kind);
          } else if constexpr (std::is_same_v<T, FnDeclStmt>) {
            declare(node.name, stmt->line, stmt->col, false, false, true, false,
                    ValueKind::Function);
            // A bodyless declaration (`native fn`, `extern "C"`) names a
            // parameter for the signature only; nothing is bound.
            if (node.body) {
              pushScope();
              for (const Param& param : node.params) {
                declare(param.name, stmt->line, stmt->col, false, false, true, false,
                        kindOfType(param.type));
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
            checkTruthy(node.condition, "if");
            walkStmt(node.thenBranch);
            walkStmt(node.elseBranch);
          } else if constexpr (std::is_same_v<T, WhileStmt>) {
            walkExpr(node.condition);
            checkTruthy(node.condition, "while");
            walkStmt(node.body);
          } else if constexpr (std::is_same_v<T, DoWhileStmt>) {
            walkStmt(node.body);
            walkExpr(node.condition);
            checkTruthy(node.condition, "do-while");
          } else if constexpr (std::is_same_v<T, ForStmt>) {
            // The init declaration belongs to the loop, not the enclosing
            // block, so `for (var i = ...)` does not leak `i`.
            pushScope();
            walkStmt(node.init);
            walkExpr(node.condition);
            checkTruthy(node.condition, "for");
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
          } else if constexpr (std::is_same_v<T, MatchStmt>) {
            walkExpr(node.subject);
            for (const MatchArm& arm : node.arms) {
              // The names a pattern binds live in the arm, so each arm is a
              // scope of its own.
              pushScope();
              for (const PatternPtr& pattern : arm.patterns) walkPattern(pattern);
              walkExpr(arm.guard);
              walkStmt(arm.body);
              popScope();
            }
            walkStmt(node.defaultBody);
          } else if constexpr (std::is_same_v<T, DeferStmt>) {
            walkStmt(node.body);
          } else if constexpr (std::is_same_v<T, ExternBlockStmt>) {
            // Each declaration binds the C symbol's Oskel name; its parameters
            // are the C side's, not names this program can refer to.
            for (const FnDeclStmt& decl : node.decls) {
              declare(decl.name, stmt->line, stmt->col, false, false, true, false,
                      ValueKind::Function);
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
                binding->kind = kindOf(node.value);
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
            if (node.op == Tok::Bang) checkTruthy(node.operand, "negation");
            walkExpr(node.operand);
          } else if constexpr (std::is_same_v<T, BinaryExpr>) {
            walkExpr(node.lhs);
            walkExpr(node.rhs);
          } else if constexpr (std::is_same_v<T, TernaryExpr>) {
            walkExpr(node.condition);
            checkTruthy(node.condition, "ternary");
            walkExpr(node.thenExpr);
            walkExpr(node.elseExpr);
          } else if constexpr (std::is_same_v<T, MatchExpr>) {
            walkExpr(node.subject);
            for (const MatchArm& arm : node.arms) {
              pushScope();
              for (const PatternPtr& pattern : arm.patterns) walkPattern(pattern);
              walkExpr(arm.guard);
              walkExpr(arm.value);
              popScope();
            }
            walkExpr(node.defaultValue);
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
              declare(param.name, expr->line, expr->col, false, false, true, false,
                      kindOfType(param.type));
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
                                                 "var-never-reassigned", "truthy-condition"};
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
  diagnostics.erase(std::remove_if(diagnostics.begin(), diagnostics.end(),
                                   [&config](const Diagnostic& diagnostic) {
                                     if (config.disabled.count(diagnostic.rule) != 0) return true;
                                     // `truthy-condition` is opt-in: it must be named in
                                     // `[lint] enabled` or on `--enable` to run.
                                     if (diagnostic.rule == "truthy-condition" &&
                                         config.enabled.count(diagnostic.rule) == 0) {
                                       return true;
                                     }
                                     return false;
                                   }),
                    diagnostics.end());
  return diagnostics;
}

std::string format(const Diagnostic& diagnostic, const std::string& where) {
  return where + ":" + std::to_string(diagnostic.line) + ":" +
         std::to_string(diagnostic.col) + ": warning: " + diagnostic.message + " [" +
         diagnostic.rule + "]";
}

}  // namespace oskelint
